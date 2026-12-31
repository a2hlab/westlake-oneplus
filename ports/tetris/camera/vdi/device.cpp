// See device.h.
//
// Threads.  The camera host service calls in on its own threads; apiLock_ lets one of those
// calls run at a time, and they may wait for the daemon.  The daemon's connection thread
// only queues what it brings (frames, results, shutter, errors).  A worker thread per open
// camera takes that queue: it copies frames into OpenHarmony's buffers, asks for photos
// and makes every callback into the camera service, so that no callback runs inside one
// of the service's own calls.  lock_ guards the state these three share and is never held
// across a call to the daemon, to a surface or to the camera service.  A video stream that
// a recorder wants as H.264 has one more thread while it runs (encoder.h): the worker only
// hands its frames over.
#include "device.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <linux/dma-buf.h>

#include "v1_0/istream_operator_vdi.h"
#include "v1_0/istream_operator_vdi_callback.h"

#include "native_buffer.h"
#include "surface.h"

#include "ability.h"
#include "daemon.h"
#include "encoder.h"
#include "frames.h"
#include "log.h"

namespace Tetris {

using OHOS::sptr;
namespace Vdi = OHOS::VDI::Camera::V1_0;     // its return codes are named like others in OHOS: always Vdi::

namespace {

constexpr uint32_t BLANK_FRAMES = 12;       // the camera starts with a few frames that hold no picture
constexpr uint32_t PREVIEW_QUEUE = 4;       // buffers of a preview or video surface
constexpr uint32_t PHOTO_QUEUE = 3;
constexpr int STILL_MS = 9000;              // a photo that has not arrived by then has failed
constexpr int PHOTO_BUFFER_MS = 3000;       // how long to wait for a free buffer of the photo surface
// The surface of a recorder that wants finished H.264 from the camera driver (OpenHarmony's
// video capture filter, "surface ES").  A recorder that encodes for itself brings the
// input surface of its encoder, under another name, and gets frames.
const char *const RECORDER_SURFACE = "EncoderSurface";

// Cameras whose pictures come a half turn off what their description says.
//
// OpenHarmony goes by the description: it turns the viewfinder and the photos by the
// "sensor orientation" a camera reports, and applications assume the usual values (the
// stock Camera application does for its recordings).  The OnePlus 13's library reports 90
// degrees for the back camera, and the frames it delivers here are upside down by that
// measure (measured; the kernel's device tree gives that sensor's mounting as 270).  Rather
// than report an unusual number, the driver gives such a camera's pictures the half turn
// itself: frames as it copies them, photos by the angle it asks the library for, and a
// point to focus on the other way round.  The environment variable TETRIS_CAMERA_HALF_TURN
// names the cameras: "0", or "0,1".  See the README for how it was measured.
bool HalfTurn(int camera)
{
    const char *list = getenv("TETRIS_CAMERA_HALF_TURN");
    while (list != nullptr && *list != '\0') {
        char *end = nullptr;
        const long id = strtol(list, &end, 10);
        if (end == list) {
            break;
        }
        if (id == camera) {
            return true;
        }
        list = *end == ',' ? end + 1 : end;
        if (*end != ',' && *end != '\0') {
            break;
        }
    }
    return false;
}

int64_t NowMs()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<int64_t>(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

// The daemon answers with 0 or a negative errno value.
int32_t Code(int rc)
{
    switch (rc) {
    case 0:
        return Vdi::NO_ERROR;
    case -EBUSY:
        return Vdi::CAMERA_BUSY;
    case -EINVAL:
        return Vdi::INVALID_ARGUMENT;
    case -ENOMEM:
        return Vdi::INSUFFICIENT_RESOURCES;
    default:
        return Vdi::DEVICE_ERROR;
    }
}

// One camera buffer of the daemon's, as announced with CAMD_BUFFER.
struct Slot {
    int fd = -1;
    void *map = nullptr;        // mapped by the worker when the first frame arrives in it
    camd_buffer info {};
};

// The camera buffers of one stream configuration.
struct BufferSet {
    uint32_t generation = 0;
    std::map<std::pair<int32_t, int32_t>, Slot> slots;     // by stream and slot

    ~BufferSet()
    {
        for (auto &entry : slots) {
            Slot &slot = entry.second;
            if (slot.map != nullptr) {
                munmap(slot.map, slot.info.length);
            }
            if (slot.fd >= 0) {
                close(slot.fd);
            }
        }
    }

    Slot *Find(int32_t stream, int32_t slot)
    {
        auto it = slots.find({stream, slot});
        return it == slots.end() ? nullptr : &it->second;
    }
};

const uint8_t *Map(Slot &slot)
{
    if (slot.map == nullptr && slot.fd >= 0 && slot.info.length > 0) {
        void *p = mmap(nullptr, slot.info.length, PROT_READ, MAP_SHARED, slot.fd, 0);
        if (p == MAP_FAILED) {
            TETRIS_LOGE("camera buffer %{public}d/%{public}d does not map: %{public}d", slot.info.stream, slot.info.slot, errno);
            return nullptr;
        }
        slot.map = p;
    }
    return static_cast<const uint8_t *>(slot.map);
}

// Brackets the reading of a camera buffer, as the kernel wants it for memory it shares
// between devices.
class ReadSync {
public:
    explicit ReadSync(int fd) : fd_(fd) { Tell(DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ); }
    ~ReadSync() { Tell(DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ); }

private:
    void Tell(uint64_t flags)
    {
        struct dma_buf_sync sync = {.flags = flags};
        ioctl(fd_, DMA_BUF_IOCTL_SYNC, &sync);
    }
    int fd_;
};

// A buffer that comes back from a surface may still be read by whoever showed it; the
// file descriptor says when that is over.
void WaitAndClose(int32_t fence)
{
    if (fence < 0) {
        return;
    }
    struct pollfd p = {.fd = fence, .events = POLLIN, .revents = 0};
    poll(&p, 1, 50);
    close(fence);
}

struct Stream {
    int32_t id = 0;
    int32_t width = 0, height = 0;
    int32_t format = 0;                 // the pixel format the camera service asked for
    int kind = CAMD_YUV;                // CAMD_YUV: frames; CAMD_JPEG: photos
    bool preview = false;               // frames for a viewfinder, as opposed to a recorder
    bool h264 = false;                  // the camera service calls it an H.264 stream (every video stream)
    bool toRecorder = false;            // and its surface wants the H.264 itself: see encoder.h
    sptr<OHOS::Surface> surface;        // where the pictures go; none until a buffer queue is attached
    OHOS::BufferRequestConfig config {};
    int32_t captureId = -1;             // the repeating capture that feeds it, or -1
    uint32_t delivered = 0;             // frames handed over in that capture
    uint32_t seen = 0;                  // frames that arrived in that capture
    uint32_t dropped = 0;               // of those, frames no buffer was free for
    std::shared_ptr<StreamEncoder> encoder;     // while a capture feeds a stream that goes to a recorder
};

// Whether a surface is the one of a recorder that takes H.264.  Asks the surface: not to be
// called with the camera's lock held.
bool WantsH264(const Stream &s, const sptr<OHOS::Surface> &surface)
{
    return s.h264 && s.kind == CAMD_YUV && surface != nullptr && surface->GetName() == RECORDER_SURFACE;
}

bool Convertible(int32_t format)
{
    switch (format) {
    case OHOS::GRAPHIC_PIXEL_FMT_RGBA_8888:
    case OHOS::GRAPHIC_PIXEL_FMT_RGBX_8888:
    case OHOS::GRAPHIC_PIXEL_FMT_BGRA_8888:
    case OHOS::GRAPHIC_PIXEL_FMT_BGRX_8888:
    case OHOS::GRAPHIC_PIXEL_FMT_YCRCB_420_SP:
    case OHOS::GRAPHIC_PIXEL_FMT_YCBCR_420_SP:
    case OHOS::GRAPHIC_PIXEL_FMT_YCRCB_420_P:
    case OHOS::GRAPHIC_PIXEL_FMT_YCBCR_420_P:
        return true;
    default:
        return false;
    }
}

bool IsYuv(int32_t format)
{
    return format == OHOS::GRAPHIC_PIXEL_FMT_YCRCB_420_SP || format == OHOS::GRAPHIC_PIXEL_FMT_YCBCR_420_SP ||
        format == OHOS::GRAPHIC_PIXEL_FMT_YCRCB_420_P || format == OHOS::GRAPHIC_PIXEL_FMT_YCBCR_420_P;
}

// Who takes the buffers of a surface.  A consumer that reads the pixels itself (an image
// receiver) says so in the usage it declares; the render service's surfaces declare the
// display instead.
bool ReadByCpu(const sptr<OHOS::Surface> &surface)
{
    const uint64_t usage = surface->GetDefaultUsage();
    return (usage & OHOS::BUFFER_USAGE_CPU_READ) != 0 && (usage & OHOS::BUFFER_USAGE_HW_COMPOSER) == 0;
}

// What to ask a stream's surface for, as OpenHarmony's reference camera driver does: the
// stream's size, memory the CPU can write.
//
// A photo travels as bytes in a buffer of the two-plane YUV layout of the photo's size --
// room for a JPEG of one and a half bytes a pixel -- with its real size attached (see
// DeliverPhoto).
//
// Frames go out in the stream's format, with one exception.  Applications ask for their
// viewfinder in a YUV layout, and what is drawn on this phone's screen goes through a
// graphics library (Mesa) that takes RGB buffers only: a YUV viewfinder would stay black.
// So a preview whose buffers are not read by the application itself gets RGBA buffers; the
// buffer says what it holds, and the render service goes by that.
OHOS::BufferRequestConfig RequestConfig(const Stream &s)
{
    OHOS::BufferRequestConfig c {};
    c.width = s.width;
    c.height = s.height;
    c.strideAlignment = 8;
    if (s.kind == CAMD_JPEG || !Convertible(s.format)) {
        c.format = OHOS::GRAPHIC_PIXEL_FMT_YCRCB_420_SP;
    } else if (s.preview && IsYuv(s.format) && s.surface != nullptr && !ReadByCpu(s.surface)) {
        c.format = OHOS::GRAPHIC_PIXEL_FMT_RGBA_8888;
    } else {
        c.format = s.format;
    }
    c.usage = OHOS::BUFFER_USAGE_CPU_READ | OHOS::BUFFER_USAGE_CPU_WRITE | OHOS::BUFFER_USAGE_MEM_DMA;
    c.timeout = 0;
    return c;
}

// Where a surface buffer is in this process's memory.  Buffers that were asked for with
// CPU access normally arrive mapped.
uint8_t *Address(OHOS::SurfaceBuffer &buffer)
{
    if (buffer.GetVirAddr() == nullptr) {
        buffer.Map();
    }
    return static_cast<uint8_t *>(buffer.GetVirAddr());
}

// Writes a camera frame into a surface buffer in the buffer's own format.
bool Fill(const SourceFrame &src, OHOS::SurfaceBuffer &buffer)
{
    uint8_t *dst = Address(buffer);
    const int64_t stride = buffer.GetStride();
    const int64_t size = buffer.GetSize();
    const int64_t w = src.width, h = src.height;
    if (dst == nullptr || buffer.GetWidth() < w || buffer.GetHeight() < h || stride <= 0) {
        return false;
    }
    const int32_t format = buffer.GetFormat();
    switch (format) {
    case OHOS::GRAPHIC_PIXEL_FMT_RGBA_8888:
    case OHOS::GRAPHIC_PIXEL_FMT_RGBX_8888:
    case OHOS::GRAPHIC_PIXEL_FMT_BGRA_8888:
    case OHOS::GRAPHIC_PIXEL_FMT_BGRX_8888:
        if (stride < w * 4 || stride * (h - 1) + w * 4 > size) {
            return false;
        }
        ToRgba(src, dst, static_cast<uint32_t>(stride),
               format == OHOS::GRAPHIC_PIXEL_FMT_BGRA_8888 || format == OHOS::GRAPHIC_PIXEL_FMT_BGRX_8888);
        return true;
    case OHOS::GRAPHIC_PIXEL_FMT_YCRCB_420_SP:
    case OHOS::GRAPHIC_PIXEL_FMT_YCBCR_420_SP: {
        // brightness rows, then the rows of colour pairs; where exactly, the buffer says --
        // or else right behind the brightness with the same row length
        int64_t yStride = stride, cOffset = stride * h, cStride = stride;
        void *info = nullptr;
        if (buffer.GetPlanesInfo(&info) == OHOS::GSERROR_OK && info != nullptr) {
            const OH_NativeBuffer_Planes *planes = static_cast<const OH_NativeBuffer_Planes *>(info);
            if (planes->planeCount >= 2 && planes->planes[1].offset > 0 && planes->planes[1].rowStride > 0) {
                yStride = planes->planes[0].rowStride > 0 ? planes->planes[0].rowStride : stride;
                cOffset = planes->planes[1].offset;
                cStride = planes->planes[1].rowStride;
                if (planes->planeCount >= 3 && planes->planes[2].offset > 0 && planes->planes[2].offset < planes->planes[1].offset) {
                    cOffset = planes->planes[2].offset;
                }
            }
        }
        if (yStride < w || cStride < w || yStride * (h - 1) + w > cOffset || cOffset + cStride * (h / 2 - 1) + w > size) {
            return false;
        }
        ToSemiPlanar(src, dst, static_cast<uint32_t>(yStride), dst + cOffset, static_cast<uint32_t>(cStride),
                     format == OHOS::GRAPHIC_PIXEL_FMT_YCRCB_420_SP);
        return true;
    }
    case OHOS::GRAPHIC_PIXEL_FMT_YCRCB_420_P:
    case OHOS::GRAPHIC_PIXEL_FMT_YCBCR_420_P: {
        // three planes; the first colour plane is Cb for YCBCR and Cr for YCRCB
        int64_t cStride = (stride + 1) / 2, first = stride * h, second = first + cStride * (h / 2);
        void *info = nullptr;
        if (buffer.GetPlanesInfo(&info) == OHOS::GSERROR_OK && info != nullptr) {
            const OH_NativeBuffer_Planes *planes = static_cast<const OH_NativeBuffer_Planes *>(info);
            if (planes->planeCount >= 3 && planes->planes[1].offset > 0 && planes->planes[2].offset > 0 &&
                planes->planes[1].rowStride > 0) {
                cStride = planes->planes[1].rowStride;
                first = std::min(planes->planes[1].offset, planes->planes[2].offset);
                second = std::max(planes->planes[1].offset, planes->planes[2].offset);
            }
        }
        if (cStride < w / 2 || stride * (h - 1) + w > first || first + cStride * (h / 2 - 1) + w / 2 > second ||
            second + cStride * (h / 2 - 1) + w / 2 > size) {
            return false;
        }
        const bool cbFirst = format == OHOS::GRAPHIC_PIXEL_FMT_YCBCR_420_P;
        ToPlanar(src, dst, static_cast<uint32_t>(stride), dst + (cbFirst ? first : second), dst + (cbFirst ? second : first),
                 static_cast<uint32_t>(cStride));
        return true;
    }
    default:
        return false;
    }
}

// What the worker has to do, in the order it happened.
struct Event {
    enum Kind { FRAME, RESULT, SHUTTER, FAILURE, GONE, STARTED, ENDED } kind = FRAME;
    camd_frame frame {};
    camd_result result {};
    camd_shutter shutter {};
    camd_error error {};
    int32_t captureId = -1;                             // STARTED, ENDED
    std::vector<int32_t> streamIds;                     // STARTED
    std::vector<Vdi::VdiCaptureEndedInfo> ended;        // ENDED
};

// A photo that was asked for.
struct Still {
    int32_t captureId = -1;
    int32_t streamId = -1;
    StillSettings settings;
    bool shutter = false;       // the camera service wants to hear the shutter
    bool sent = false;          // the daemon has it
    int64_t deadline = 0;
};

// A repeating capture: frames to its streams until it is cancelled.
struct Repeat {
    std::vector<int32_t> streams;
    std::vector<Vdi::VdiCaptureEndedInfo> left;         // streams that left it, with their frame counts
};

}  // namespace

class CameraDevice;

namespace {
std::mutex g_registryLock;
sptr<CameraDevice> g_open;          // the camera that is open, if any
}  // namespace

class CameraDevice : public Vdi::ICameraDeviceVdi, public Daemon::Listener {
public:
    CameraDevice(int id, const camd_info &info, const sptr<Vdi::ICameraDeviceVdiCallback> &callback)
        : id_(id), info_(info), turned_(HalfTurn(id)), deviceCallback_(callback)
    {
        controls_.zoom = 1;
    }

    ~CameraDevice() override = default;     // Shut() has run: the worker keeps a reference until then

    int32_t Open();
    // For Close(), for a camera that is taken away, and for a camera service that died.
    void Shut(bool preempted);

    // ICameraDeviceVdi
    int32_t GetStreamOperator(const sptr<Vdi::IStreamOperatorVdiCallback> &callbackObj,
                              sptr<Vdi::IStreamOperatorVdi> &streamOperator) override;
    int32_t UpdateSettings(const std::vector<uint8_t> &settings) override;
    int32_t SetResultMode(Vdi::VdiResultCallbackMode mode) override;
    int32_t GetEnabledResults(std::vector<int32_t> &results) override;
    int32_t EnableResult(const std::vector<int32_t> &results) override;
    int32_t DisableResult(const std::vector<int32_t> &results) override;
    int32_t Close() override;

    // The stream operator's calls (StreamOperator below passes them on).
    int32_t IsStreamsSupported(const std::vector<Vdi::VdiStreamInfo> &infos, Vdi::VdiStreamSupportType &type);
    int32_t CreateStreams(const std::vector<Vdi::VdiStreamInfo> &infos);
    int32_t ReleaseStreams(const std::vector<int32_t> &streamIds);
    int32_t CommitStreams(const std::vector<uint8_t> &modeSetting);
    int32_t GetStreamAttributes(std::vector<Vdi::VdiStreamAttribute> &attributes);
    int32_t AttachBufferQueue(int32_t streamId, const sptr<OHOS::HDI::Camera::V1_0::BufferProducerSequenceable> &producer);
    int32_t DetachBufferQueue(int32_t streamId);
    int32_t Capture(int32_t captureId, const Vdi::VdiCaptureInfo &info, bool isStreaming);
    int32_t CancelCapture(int32_t captureId);

    // Daemon::Listener: the connection's thread
    void OnBuffer(const camd_buffer &buffer, int fd) override;
    void OnFrame(const camd_frame &frame) override;
    void OnResult(const camd_result &result) override;
    void OnShutter(const camd_shutter &shutter) override;
    void OnError(const camd_error &error) override;
    void OnGone() override;

private:
    bool StreamKind(const Vdi::VdiStreamInfo &info, int &kind) const;
    static sptr<OHOS::Surface> MakeSurface(const sptr<OHOS::HDI::Camera::V1_0::BufferProducerSequenceable> &queue, int kind);
    void LeaveCaptureLocked(Stream &stream);
    camd_start ActiveLocked() const;
    void Restart(const camd_start &list);
    void SendControls(const camd_controls &controls);

    void Work();
    void Handle(const Event &event);
    void HandleFrame(const camd_frame &frame);
    void DeliverFrame(const std::shared_ptr<Stream> &stream, Slot &slot, const camd_frame &frame);
    bool EncodeFrame(const std::shared_ptr<Stream> &stream, const std::shared_ptr<StreamEncoder> &encoder,
                     const std::shared_ptr<BufferSet> &set, Slot &slot, const camd_frame &frame, uint32_t seen);
    bool DeliverPhoto(const std::shared_ptr<Stream> &stream, Slot &slot, const camd_frame &frame, const Still &still);
    void SendStill(const Still &still);
    void FailStill(const Still &still);
    void Release(const camd_frame &frame);
    sptr<Vdi::IStreamOperatorVdiCallback> StreamCallback();
    sptr<Vdi::ICameraDeviceVdiCallback> DeviceCallback();

    const int id_;
    const camd_info info_;
    const bool turned_;                 // the pictures get a half turn here: see HalfTurn()

    std::mutex apiLock_;                // one call of the camera host service at a time

    std::mutex lock_;                   // everything below
    std::condition_variable wake_;      // the worker has something to do
    std::condition_variable done_;      // the worker has ended
    bool closed_ = false;
    bool dead_ = false;                 // the daemon or the camera is gone; only closing is left
    bool stop_ = false;
    bool workerDone_ = true;
    uint32_t epoch_ = 0;                // the daemon connection the camera was opened on
    sptr<Vdi::ICameraDeviceVdiCallback> deviceCallback_;
    sptr<Vdi::IStreamOperatorVdiCallback> streamCallback_;
    std::map<int32_t, std::shared_ptr<Stream>> streams_;
    bool configured_ = false;           // the daemon is configured for exactly streams_
    std::shared_ptr<BufferSet> buffers_;        // of that configuration
    std::shared_ptr<BufferSet> incoming_;       // of a configuration that is being made
    std::map<int32_t, Repeat> captures_;
    std::deque<Still> stills_;          // the first may be with the daemon, the others wait
    std::deque<Event> events_;
    camd_controls controls_ {};
    Vdi::VdiResultCallbackMode resultMode_ = Vdi::PER_FRAME;
    std::vector<int32_t> enabledResults_;

    // the worker's own
    bool haveResult_ = false;
    camd_result lastResult_ {};
};

namespace {

// The stream operator the camera service talks to: the camera itself does the work.
class StreamOperator : public Vdi::IStreamOperatorVdi {
public:
    explicit StreamOperator(const sptr<CameraDevice> &device) : device_(device) {}

    int32_t IsStreamsSupported(Vdi::VdiOperationMode mode, const std::vector<uint8_t> &modeSetting,
                               const std::vector<Vdi::VdiStreamInfo> &infos, Vdi::VdiStreamSupportType &type) override
    {
        return device_->IsStreamsSupported(infos, type);
    }
    int32_t CreateStreams(const std::vector<Vdi::VdiStreamInfo> &streamInfos) override { return device_->CreateStreams(streamInfos); }
    int32_t ReleaseStreams(const std::vector<int32_t> &streamIds) override { return device_->ReleaseStreams(streamIds); }
    int32_t CommitStreams(Vdi::VdiOperationMode mode, const std::vector<uint8_t> &modeSetting) override
    {
        return device_->CommitStreams(modeSetting);
    }
    int32_t GetStreamAttributes(std::vector<Vdi::VdiStreamAttribute> &attributes) override
    {
        return device_->GetStreamAttributes(attributes);
    }
    int32_t AttachBufferQueue(int32_t streamId,
                              const sptr<OHOS::HDI::Camera::V1_0::BufferProducerSequenceable> &bufferProducer) override
    {
        return device_->AttachBufferQueue(streamId, bufferProducer);
    }
    int32_t DetachBufferQueue(int32_t streamId) override { return device_->DetachBufferQueue(streamId); }
    int32_t Capture(int32_t captureId, const Vdi::VdiCaptureInfo &info, bool isStreaming) override
    {
        return device_->Capture(captureId, info, isStreaming);
    }
    int32_t CancelCapture(int32_t captureId) override { return device_->CancelCapture(captureId); }
    int32_t ChangeToOfflineStream(const std::vector<int32_t> &streamIds, const sptr<Vdi::IStreamOperatorVdiCallback> &callbackObj,
                                  sptr<Vdi::IOfflineStreamOperatorVdi> &offlineOperator) override
    {
        return Vdi::METHOD_NOT_SUPPORTED;
    }

private:
    sptr<CameraDevice> device_;
};

}  // namespace

// ---------------------------------------------------------------- open and close

int32_t CameraDevice::Open()
{
    camd_camera which = {.camera = id_};
    int rc = Daemon::Get().Call(CAMD_OPEN, &which, sizeof(which), nullptr, 0, 9000, 3000);
    if (rc != 0) {
        TETRIS_LOGE("camera %{public}d does not open: %{public}d", id_, rc);
        return Code(rc);
    }
    {
        std::lock_guard<std::mutex> guard(lock_);
        epoch_ = Daemon::Get().Epoch();
        workerDone_ = false;
    }
    Daemon::Get().SetListener(this);
    sptr<CameraDevice> self(this);
    std::thread([self] { self->Work(); }).detach();
    TETRIS_LOGI("camera %{public}d open%{public}s", id_, turned_ ? "; its pictures get a half turn here" : "");
    return Vdi::NO_ERROR;
}

void CameraDevice::Shut(bool preempted)
{
    std::lock_guard<std::mutex> api(apiLock_);
    std::vector<sptr<OHOS::Surface>> surfaces;
    sptr<Vdi::ICameraDeviceVdiCallback> callback;
    bool tell;
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (closed_) {
            return;
        }
        closed_ = true;
        stop_ = true;
        for (auto &entry : streams_) {
            if (entry.second->encoder != nullptr) {
                entry.second->encoder->Stop();
                entry.second->encoder.reset();
            }
            if (entry.second->surface != nullptr) {
                surfaces.push_back(entry.second->surface);
            }
        }
        streams_.clear();
        captures_.clear();
        stills_.clear();
        events_.clear();
        buffers_.reset();
        incoming_.reset();
        configured_ = false;
        callback = deviceCallback_;
        tell = !dead_;
        wake_.notify_all();
    }
    Daemon::Get().SetListener(nullptr);
    {
        // The worker may be inside a callback to the camera service; do not wait for long.
        std::unique_lock<std::mutex> hold(lock_);
        done_.wait_for(hold, std::chrono::seconds(2), [this] { return workerDone_; });
    }
    if (tell && Daemon::Get().Epoch() == epoch_) {
        int rc = Daemon::Get().Call(CAMD_CLOSE, nullptr, 0, nullptr, 0, 7000, 0);
        if (rc != 0) {
            TETRIS_LOGE("camera %{public}d does not close: %{public}d", id_, rc);
        }
    }
    for (auto &surface : surfaces) {
        surface->CleanCache();
    }
    TETRIS_LOGI("camera %{public}d closed%{public}s", id_, preempted ? " (taken away)" : "");
    if (preempted && callback != nullptr) {
        callback->OnError(Vdi::DEVICE_PREEMPT, 0);
    }
}

int32_t CameraDevice::Close()
{
    Shut(false);
    std::lock_guard<std::mutex> guard(g_registryLock);
    if (g_open.GetRefPtr() == this) {
        g_open = nullptr;
    }
    return Vdi::NO_ERROR;
}

// ---------------------------------------------------------------- the device interface

int32_t CameraDevice::GetStreamOperator(const sptr<Vdi::IStreamOperatorVdiCallback> &callbackObj,
                                        sptr<Vdi::IStreamOperatorVdi> &streamOperator)
{
    if (callbackObj == nullptr) {
        return Vdi::INVALID_ARGUMENT;
    }
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (closed_) {
            return Vdi::CAMERA_CLOSED;
        }
        streamCallback_ = callbackObj;      // every session brings its own: the newest counts
    }
    streamOperator = new StreamOperator(this);
    return Vdi::NO_ERROR;
}

void CameraDevice::SendControls(const camd_controls &asked)
{
    camd_controls controls = asked;
    if (turned_ && controls.has_point) {        // a point of the turned picture, in the sensor's own
        controls.point[0] = 1 - controls.point[0];
        controls.point[1] = 1 - controls.point[1];
    }
    int rc = Daemon::Get().Call(CAMD_CONTROLS, &controls, sizeof(controls), nullptr, 0, 3000, 0);
    if (rc != 0) {
        TETRIS_LOGE("camera %{public}d: the controls were not taken: %{public}d", id_, rc);
    }
}

int32_t CameraDevice::UpdateSettings(const std::vector<uint8_t> &settings)
{
    if (settings.empty()) {
        return Vdi::INVALID_ARGUMENT;
    }
    std::lock_guard<std::mutex> api(apiLock_);
    camd_controls controls;
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (closed_) {
            return Vdi::CAMERA_CLOSED;
        }
        controls = controls_;
    }
    bool changed = false;
    if (!ReadSettings(settings, info_, true, controls, nullptr, &changed)) {
        return Vdi::INVALID_ARGUMENT;
    }
    if (changed) {
        {
            std::lock_guard<std::mutex> guard(lock_);
            controls_ = controls;
        }
        TETRIS_LOGI("camera %{public}d: zoom %{public}.2f flash %{public}d focus %{public}d/%{public}u point %{public}d "
                   "exposure %{public}d fps %{public}d-%{public}d", id_, controls.zoom, controls.flash, controls.focus,
                   controls.focus_trigger, controls.has_point, controls.exposure_comp, controls.fps[0], controls.fps[1]);
        SendControls(controls);
    }
    return Vdi::NO_ERROR;       // a setting the camera does not have is no error for the application
}

int32_t CameraDevice::SetResultMode(Vdi::VdiResultCallbackMode mode)
{
    std::lock_guard<std::mutex> guard(lock_);
    resultMode_ = mode;         // results go out when they change, in either mode
    return Vdi::NO_ERROR;
}

int32_t CameraDevice::GetEnabledResults(std::vector<int32_t> &results)
{
    std::lock_guard<std::mutex> guard(lock_);
    results = enabledResults_;
    return Vdi::NO_ERROR;
}

int32_t CameraDevice::EnableResult(const std::vector<int32_t> &results)
{
    std::lock_guard<std::mutex> guard(lock_);
    enabledResults_ = results;
    return Vdi::NO_ERROR;
}

int32_t CameraDevice::DisableResult(const std::vector<int32_t> &results)
{
    std::lock_guard<std::mutex> guard(lock_);
    for (int32_t tag : results) {
        enabledResults_.erase(std::remove(enabledResults_.begin(), enabledResults_.end(), tag), enabledResults_.end());
    }
    return Vdi::NO_ERROR;
}

// ---------------------------------------------------------------- streams

// A photo stream is one that is to be encoded as JPEG; everything else gets frames.
// False when the camera does not deliver the size.
bool CameraDevice::StreamKind(const Vdi::VdiStreamInfo &info, int &kind) const
{
    kind = info.intent_ == Vdi::STILL_CAPTURE || info.encodeType_ == Vdi::ENCODE_TYPE_JPEG ||
        info.format_ == OHOS::GRAPHIC_PIXEL_FMT_BLOB ? CAMD_JPEG : CAMD_YUV;
    return kind == CAMD_JPEG ? IsPhotoSize(info_, info.width_, info.height_) : IsPreviewSize(info_, info.width_, info.height_);
}

sptr<OHOS::Surface> CameraDevice::MakeSurface(const sptr<OHOS::HDI::Camera::V1_0::BufferProducerSequenceable> &queue, int kind)
{
    if (queue == nullptr || queue->producer_ == nullptr) {
        return nullptr;
    }
    sptr<OHOS::IBufferProducer> producer = queue->producer_;
    sptr<OHOS::Surface> surface = OHOS::Surface::CreateSurfaceAsProducer(producer);
    if (surface != nullptr) {
        surface->SetQueueSize(kind == CAMD_JPEG ? PHOTO_QUEUE : PREVIEW_QUEUE);
    }
    return surface;
}

int32_t CameraDevice::IsStreamsSupported(const std::vector<Vdi::VdiStreamInfo> &infos, Vdi::VdiStreamSupportType &type)
{
    if (infos.empty()) {
        return Vdi::INVALID_ARGUMENT;
    }
    type = infos.size() > CAMD_MAX_STREAMS ? Vdi::NOT_SUPPORTED : Vdi::RE_CONFIGURED_REQUIRED;
    for (const auto &info : infos) {
        int kind;
        if (!StreamKind(info, kind)) {
            type = Vdi::NOT_SUPPORTED;
        }
    }
    return Vdi::NO_ERROR;
}

int32_t CameraDevice::CreateStreams(const std::vector<Vdi::VdiStreamInfo> &infos)
{
    std::lock_guard<std::mutex> api(apiLock_);
    std::vector<std::shared_ptr<Stream>> fresh;
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (closed_) {
            return Vdi::CAMERA_CLOSED;
        }
        for (const auto &info : infos) {
            auto s = std::make_shared<Stream>();
            s->id = info.streamId_;
            s->width = info.width_;
            s->height = info.height_;
            s->format = info.format_;
            s->preview = info.intent_ == Vdi::PREVIEW;
            s->h264 = info.encodeType_ == Vdi::ENCODE_TYPE_H264;
            bool again = info.streamId_ < 0 || streams_.count(info.streamId_) != 0;
            for (const auto &other : fresh) {
                again |= other->id == s->id;
            }
            if (again || !StreamKind(info, s->kind)) {
                TETRIS_LOGE("camera %{public}d: no stream %{public}d of %{public}d x %{public}d, format %{public}d, intent %{public}d"
                           "%{public}s", id_, info.streamId_, info.width_, info.height_, info.format_, info.intent_,
                           again ? ": the number is taken" : ": the camera has no such size");
                return Vdi::INVALID_ARGUMENT;
            }
            fresh.push_back(s);
        }
        if (streams_.size() + fresh.size() > CAMD_MAX_STREAMS) {
            TETRIS_LOGE("camera %{public}d: more than %{public}d streams", id_, CAMD_MAX_STREAMS);
            return Vdi::INSUFFICIENT_RESOURCES;
        }
    }
    // A stream may come without its buffer queue (a preview whose surface is made later).
    for (size_t i = 0; i < fresh.size(); i++) {
        fresh[i]->surface = MakeSurface(infos[i].bufferQueue_, fresh[i]->kind);
        fresh[i]->config = RequestConfig(*fresh[i]);
        fresh[i]->toRecorder = WantsH264(*fresh[i], fresh[i]->surface);
        if (fresh[i]->toRecorder && !StreamEncoder::Possible(fresh[i]->width, fresh[i]->height)) {
            TETRIS_LOGE("camera %{public}d: no stream %{public}d: the encoder does not take %{public}d x %{public}d", id_,
                       fresh[i]->id, fresh[i]->width, fresh[i]->height);
            return Vdi::INVALID_ARGUMENT;
        }
        TETRIS_LOGI("camera %{public}d: stream %{public}d: %{public}s %{public}d x %{public}d, format %{public}d (buffers of format "
                   "%{public}d), intent %{public}d, encoding %{public}d%{public}s%{public}s", id_, fresh[i]->id,
                   fresh[i]->kind == CAMD_JPEG ? "photos" : "frames", fresh[i]->width, fresh[i]->height, fresh[i]->format,
                   fresh[i]->config.format, infos[i].intent_, infos[i].encodeType_,
                   fresh[i]->toRecorder ? ": H.264 is made here" : "",
                   fresh[i]->surface == nullptr ? ", no buffer queue yet" : "");
        if (fresh[i]->surface != nullptr) {
            TETRIS_LOGI("camera %{public}d: stream %{public}d goes to surface \"%{public}s\", usage 0x%{public}llx", id_,
                       fresh[i]->id, fresh[i]->surface->GetName().c_str(),
                       static_cast<unsigned long long>(fresh[i]->surface->GetDefaultUsage()));
        }
    }
    std::lock_guard<std::mutex> guard(lock_);
    for (auto &s : fresh) {
        streams_[s->id] = s;
    }
    configured_ = false;
    return Vdi::NO_ERROR;
}

// Lock held.  Takes a stream out of its repeating capture.  With its last stream the
// capture has ended, and the worker tells the camera service.
void CameraDevice::LeaveCaptureLocked(Stream &stream)
{
    auto it = captures_.find(stream.captureId);
    stream.captureId = -1;
    if (stream.encoder != nullptr) {
        stream.delivered = stream.encoder->Delivered();     // one more may follow: the encoder ends on its own
        stream.encoder->Stop();
        stream.encoder.reset();
    }
    if (it == captures_.end()) {
        return;
    }
    Repeat &repeat = it->second;
    repeat.streams.erase(std::remove(repeat.streams.begin(), repeat.streams.end(), stream.id), repeat.streams.end());
    Vdi::VdiCaptureEndedInfo info;
    info.streamId_ = stream.id;
    info.frameCount_ = static_cast<int32_t>(stream.delivered);
    repeat.left.push_back(info);
    if (stream.dropped != 0) {
        TETRIS_LOGI("camera %{public}d: stream %{public}d: %{public}u frames delivered, %{public}u more had no free buffer", id_,
                   stream.id, stream.delivered, stream.dropped);
    }
    if (repeat.streams.empty()) {
        Event e;
        e.kind = Event::ENDED;
        e.captureId = it->first;
        e.ended = repeat.left;
        events_.push_back(std::move(e));
        captures_.erase(it);
        wake_.notify_all();
    }
}

// Lock held.  The streams that are to get frames.
camd_start CameraDevice::ActiveLocked() const
{
    camd_start list {};
    for (const auto &entry : streams_) {
        if (entry.second->captureId >= 0 && list.count < CAMD_MAX_STREAMS) {
            list.streams[list.count++] = entry.first;
        }
    }
    return list;
}

// Tells the daemon which streams get frames from now on.
void CameraDevice::Restart(const camd_start &list)
{
    int rc = list.count != 0 ? Daemon::Get().Call(CAMD_START, &list, sizeof(list), nullptr, 0, 5000, 0)
                             : Daemon::Get().Call(CAMD_STOP, nullptr, 0, nullptr, 0, 9000, 0);
    if (rc != 0) {
        TETRIS_LOGE("camera %{public}d: %{public}s: %{public}d", id_, list.count != 0 ? "start" : "stop", rc);
    }
}

int32_t CameraDevice::ReleaseStreams(const std::vector<int32_t> &streamIds)
{
    std::lock_guard<std::mutex> api(apiLock_);
    std::vector<sptr<OHOS::Surface>> surfaces;
    bool wasActive = false, alive;
    camd_start list {};
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (closed_) {
            return Vdi::NO_ERROR;
        }
        for (int32_t id : streamIds) {
            auto it = streams_.find(id);
            if (it == streams_.end()) {
                continue;
            }
            std::shared_ptr<Stream> s = it->second;
            if (s->captureId >= 0) {
                LeaveCaptureLocked(*s);
                wasActive = true;
            }
            // photos of this stream that the daemon does not have yet are not taken
            stills_.erase(std::remove_if(stills_.begin(), stills_.end(),
                                         [id](const Still &still) { return !still.sent && still.streamId == id; }),
                          stills_.end());
            if (s->surface != nullptr) {
                surfaces.push_back(s->surface);
            }
            streams_.erase(it);
            configured_ = false;
        }
        list = ActiveLocked();
        alive = !dead_;
    }
    if (wasActive && alive) {
        Restart(list);
    }
    for (auto &surface : surfaces) {
        surface->CleanCache();
    }
    return Vdi::NO_ERROR;
}

int32_t CameraDevice::CommitStreams(const std::vector<uint8_t> &modeSetting)
{
    std::lock_guard<std::mutex> api(apiLock_);
    camd_configure configure {};
    camd_controls controls;
    bool wasActive = false;
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (closed_) {
            return Vdi::CAMERA_CLOSED;
        }
        if (dead_) {
            return Vdi::DEVICE_ERROR;
        }
        if (streams_.empty()) {
            return Vdi::INVALID_ARGUMENT;
        }
        // a new configuration ends whatever is running
        for (auto &entry : streams_) {
            if (entry.second->captureId >= 0) {
                LeaveCaptureLocked(*entry.second);
                wasActive = true;
            }
            camd_stream &out = configure.streams[configure.count++];
            out.id = entry.first;
            out.kind = entry.second->kind;
            out.width = entry.second->width;
            out.height = entry.second->height;
        }
        configured_ = false;
        buffers_.reset();
        incoming_ = std::make_shared<BufferSet>();
        controls = controls_;
    }
    if (wasActive) {
        Restart(camd_start {});
    }
    // The daemon announces the new buffers (OnBuffer) before it answers.
    int rc = Daemon::Get().Call(CAMD_CONFIGURE, &configure, sizeof(configure), nullptr, 0, 8000, 0);
    size_t count;
    {
        std::lock_guard<std::mutex> guard(lock_);
        std::shared_ptr<BufferSet> set = std::move(incoming_);
        incoming_.reset();
        if (rc == 0 && !closed_ && set != nullptr) {
            buffers_ = set;
            configured_ = true;
        }
        count = set != nullptr ? set->slots.size() : 0;
    }
    if (rc != 0) {
        TETRIS_LOGE("camera %{public}d: the camera does not take these %{public}u streams: %{public}d", id_, configure.count, rc);
        return Code(rc);
    }
    TETRIS_LOGI("camera %{public}d: %{public}u streams configured, %{public}zu camera buffers", id_, configure.count, count);
    // The mode settings are the camera's whole ability with a few controls in between.
    bool changed = false;
    if (!modeSetting.empty() && ReadSettings(modeSetting, info_, false, controls, nullptr, &changed) && changed) {
        {
            std::lock_guard<std::mutex> guard(lock_);
            controls_ = controls;
        }
        SendControls(controls);
    }
    return Vdi::NO_ERROR;
}

int32_t CameraDevice::GetStreamAttributes(std::vector<Vdi::VdiStreamAttribute> &attributes)
{
    std::lock_guard<std::mutex> guard(lock_);
    attributes.clear();
    for (const auto &entry : streams_) {
        const Stream &s = *entry.second;
        Vdi::VdiStreamAttribute a {};
        a.streamId_ = s.id;
        a.width_ = s.width;
        a.height_ = s.height;
        a.overrideFormat_ = s.config.format;
        a.overrideDataspace_ = 0;
        a.producerUsage_ = static_cast<int32_t>(s.config.usage);
        a.producerBufferCount_ = static_cast<int32_t>(s.kind == CAMD_JPEG ? PHOTO_QUEUE : PREVIEW_QUEUE);
        a.maxBatchCaptureCount_ = 1;
        a.maxCaptureCount_ = 1;
        attributes.push_back(a);
    }
    return Vdi::NO_ERROR;
}

int32_t CameraDevice::AttachBufferQueue(int32_t streamId,
                                        const sptr<OHOS::HDI::Camera::V1_0::BufferProducerSequenceable> &producer)
{
    std::lock_guard<std::mutex> api(apiLock_);
    std::shared_ptr<Stream> stream;
    {
        std::lock_guard<std::mutex> guard(lock_);
        auto it = streams_.find(streamId);
        if (closed_ || it == streams_.end()) {
            return closed_ ? Vdi::CAMERA_CLOSED : Vdi::INVALID_ARGUMENT;
        }
        stream = it->second;
    }
    // kind, h264 and the size never change after the stream was made
    sptr<OHOS::Surface> surface = MakeSurface(producer, stream->kind);
    if (surface == nullptr) {
        return Vdi::INVALID_ARGUMENT;
    }
    const bool readByCpu = ReadByCpu(surface);
    const std::string name = surface->GetName();
    const bool toRecorder = WantsH264(*stream, surface);
    if (toRecorder && !StreamEncoder::Possible(stream->width, stream->height)) {
        TETRIS_LOGE("camera %{public}d: stream %{public}d: the encoder does not take %{public}d x %{public}d", id_, streamId,
                   stream->width, stream->height);
        return Vdi::INVALID_ARGUMENT;
    }
    std::lock_guard<std::mutex> guard(lock_);
    auto it = streams_.find(streamId);
    if (it == streams_.end()) {
        return Vdi::INVALID_ARGUMENT;
    }
    Stream &s = *it->second;
    if (s.encoder != nullptr) {         // it writes to the surface before
        s.encoder->Stop();
        s.encoder.reset();
    }
    s.surface = surface;
    s.toRecorder = toRecorder;
    OHOS::BufferRequestConfig config = s.config;
    if (s.kind != CAMD_JPEG && Convertible(s.format)) {
        config.format = s.preview && IsYuv(s.format) && !readByCpu ? OHOS::GRAPHIC_PIXEL_FMT_RGBA_8888 : s.format;
    }
    s.config = config;
    TETRIS_LOGI("camera %{public}d: stream %{public}d has its buffer queue: surface \"%{public}s\", buffers of format %{public}d"
               "%{public}s", id_, streamId, name.c_str(), config.format, toRecorder ? ": H.264 is made here" : "");
    return Vdi::NO_ERROR;
}

int32_t CameraDevice::DetachBufferQueue(int32_t streamId)
{
    std::lock_guard<std::mutex> api(apiLock_);
    sptr<OHOS::Surface> surface;
    {
        std::lock_guard<std::mutex> guard(lock_);
        auto it = streams_.find(streamId);
        if (closed_ || it == streams_.end()) {
            return closed_ ? Vdi::CAMERA_CLOSED : Vdi::INVALID_ARGUMENT;
        }
        surface = it->second->surface;
        it->second->surface = nullptr;      // frames of the stream are dropped until a new queue comes
        it->second->toRecorder = false;
        if (it->second->encoder != nullptr) {
            it->second->encoder->Stop();
            it->second->encoder.reset();
        }
    }
    if (surface != nullptr) {
        surface->CleanCache();
    }
    return Vdi::NO_ERROR;
}

// ---------------------------------------------------------------- captures

int32_t CameraDevice::Capture(int32_t captureId, const Vdi::VdiCaptureInfo &info, bool isStreaming)
{
    if (captureId < 0 || info.streamIds_.empty()) {
        return Vdi::INVALID_ARGUMENT;
    }
    std::lock_guard<std::mutex> api(apiLock_);
    camd_controls controls;
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (closed_) {
            return Vdi::CAMERA_CLOSED;
        }
        if (dead_ || !configured_) {
            TETRIS_LOGE("camera %{public}d: capture %{public}d: %{public}s", id_, captureId,
                       dead_ ? "the camera is gone" : "the streams are not committed");
            return Vdi::DEVICE_ERROR;
        }
        for (int32_t id : info.streamIds_) {
            auto it = streams_.find(id);
            // a repeating capture is for frames, a single one for photos
            if (it == streams_.end() || (it->second->kind == CAMD_JPEG) == isStreaming) {
                TETRIS_LOGE("camera %{public}d: capture %{public}d: stream %{public}d %{public}s", id_, captureId, id,
                           it == streams_.end() ? "does not exist" : isStreaming ? "is for photos" : "is not for photos");
                return Vdi::INVALID_ARGUMENT;
            }
        }
        controls = controls_;
    }
    // The settings are the camera's whole ability with a few controls in between, or what
    // the application said about its photo.
    StillSettings still;
    bool changed = false;
    if (!info.captureSetting_.empty() && ReadSettings(info.captureSetting_, info_, false, controls, &still, &changed) && changed) {
        {
            std::lock_guard<std::mutex> guard(lock_);
            controls_ = controls;
        }
        SendControls(controls);
    }

    Event started;
    started.kind = Event::STARTED;
    started.captureId = captureId;
    started.streamIds = info.streamIds_;

    if (!isStreaming) {
        std::lock_guard<std::mutex> guard(lock_);
        events_.push_back(std::move(started));      // the worker reports the start, then asks for the photos
        for (int32_t id : info.streamIds_) {
            Still s;
            s.captureId = captureId;
            s.streamId = id;
            s.settings = still;
            s.shutter = info.enableShutterCallback_;
            stills_.push_back(s);
        }
        TETRIS_LOGI("camera %{public}d: capture %{public}d: photo, quality %{public}d, turned %{public}d", id_, captureId,
                   still.quality, still.orientation);
        wake_.notify_all();
        return Vdi::NO_ERROR;
    }

    camd_start list {};
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (captures_.count(captureId) != 0) {
            return Vdi::NO_ERROR;       // it runs already: this was about its settings (the frame rate)
        }
        for (int32_t id : info.streamIds_) {
            Stream &s = *streams_[id];
            if (s.captureId >= 0) {
                LeaveCaptureLocked(s);
            }
            s.captureId = captureId;
            s.delivered = s.seen = s.dropped = 0;
            if (s.toRecorder && s.surface != nullptr) {
                StreamEncoder::Setup setup;
                setup.camera = id_;
                setup.stream = s.id;
                setup.width = s.width;
                setup.height = s.height;
                setup.fps = controls_.fps[1];       // the upper end of the range the application set
                setup.surface = s.surface;
                setup.config = s.config;
                s.encoder = StreamEncoder::Start(setup);
            }
        }
        captures_[captureId].streams = info.streamIds_;
        list = ActiveLocked();
    }
    int rc = Daemon::Get().Call(CAMD_START, &list, sizeof(list), nullptr, 0, 5000, 0);
    std::lock_guard<std::mutex> guard(lock_);
    if (rc != 0) {
        TETRIS_LOGE("camera %{public}d: capture %{public}d does not start: %{public}d", id_, captureId, rc);
        for (int32_t id : info.streamIds_) {
            auto it = streams_.find(id);
            if (it != streams_.end() && it->second->captureId == captureId) {
                it->second->captureId = -1;
                if (it->second->encoder != nullptr) {
                    it->second->encoder->Stop();
                    it->second->encoder.reset();
                }
            }
        }
        captures_.erase(captureId);
        return Code(rc);
    }
    TETRIS_LOGI("camera %{public}d: capture %{public}d: frames to %{public}zu stream(s), %{public}u in all", id_, captureId,
               info.streamIds_.size(), list.count);
    events_.push_back(std::move(started));
    wake_.notify_all();
    return Vdi::NO_ERROR;
}

int32_t CameraDevice::CancelCapture(int32_t captureId)
{
    std::lock_guard<std::mutex> api(apiLock_);
    bool found = false, alive;
    camd_start list {};
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (closed_) {
            return Vdi::NO_ERROR;
        }
        auto it = captures_.find(captureId);
        if (it != captures_.end()) {
            found = true;
            const std::vector<int32_t> ids = it->second.streams;
            for (int32_t id : ids) {
                auto s = streams_.find(id);
                if (s != streams_.end()) {
                    LeaveCaptureLocked(*s->second);     // the last one ends the capture
                }
            }
            captures_.erase(captureId);
        } else {
            // a photo the daemon does not have yet is not taken
            stills_.erase(std::remove_if(stills_.begin(), stills_.end(),
                                         [captureId](const Still &s) { return !s.sent && s.captureId == captureId; }),
                          stills_.end());
        }
        list = ActiveLocked();
        alive = !dead_;
    }
    if (found && alive) {
        Restart(list);
    }
    return Vdi::NO_ERROR;       // also for a capture that is over: the application's stop() must not fail
}

// ---------------------------------------------------------------- from the daemon

void CameraDevice::OnBuffer(const camd_buffer &buffer, int fd)
{
    std::lock_guard<std::mutex> guard(lock_);
    if (incoming_ == nullptr) {
        close(fd);
        return;
    }
    incoming_->generation = buffer.generation;
    Slot &slot = incoming_->slots[{buffer.stream, buffer.slot}];
    if (slot.fd >= 0) {
        close(slot.fd);
    }
    slot.fd = fd;
    slot.info = buffer;
}

void CameraDevice::OnFrame(const camd_frame &frame)
{
    std::lock_guard<std::mutex> guard(lock_);
    if (closed_) {
        return;
    }
    Event e;
    e.kind = Event::FRAME;
    e.frame = frame;
    events_.push_back(std::move(e));
    wake_.notify_all();
}

void CameraDevice::OnResult(const camd_result &result)
{
    std::lock_guard<std::mutex> guard(lock_);
    if (closed_) {
        return;
    }
    if (!events_.empty() && events_.back().kind == Event::RESULT) {
        events_.back().result = result;     // only the newest matters
        return;
    }
    Event e;
    e.kind = Event::RESULT;
    e.result = result;
    events_.push_back(std::move(e));
    wake_.notify_all();
}

void CameraDevice::OnShutter(const camd_shutter &shutter)
{
    std::lock_guard<std::mutex> guard(lock_);
    if (closed_) {
        return;
    }
    Event e;
    e.kind = Event::SHUTTER;
    e.shutter = shutter;
    events_.push_back(std::move(e));
    wake_.notify_all();
}

void CameraDevice::OnError(const camd_error &error)
{
    std::lock_guard<std::mutex> guard(lock_);
    if (closed_) {
        return;
    }
    if (error.code == CAMD_ERROR_DEVICE) {
        dead_ = true;
    }
    Event e;
    e.kind = Event::FAILURE;
    e.error = error;
    events_.push_back(std::move(e));
    wake_.notify_all();
}

void CameraDevice::OnGone()
{
    std::lock_guard<std::mutex> guard(lock_);
    if (closed_ || dead_) {
        return;
    }
    dead_ = true;
    Event e;
    e.kind = Event::GONE;
    events_.push_back(std::move(e));
    wake_.notify_all();
}

// ---------------------------------------------------------------- the worker

sptr<Vdi::IStreamOperatorVdiCallback> CameraDevice::StreamCallback()
{
    std::lock_guard<std::mutex> guard(lock_);
    return closed_ ? nullptr : streamCallback_;
}

sptr<Vdi::ICameraDeviceVdiCallback> CameraDevice::DeviceCallback()
{
    std::lock_guard<std::mutex> guard(lock_);
    return closed_ ? nullptr : deviceCallback_;
}

void CameraDevice::Work()
{
    std::unique_lock<std::mutex> hold(lock_);
    while (!stop_) {
        if (!events_.empty()) {
            Event e = std::move(events_.front());
            events_.pop_front();
            hold.unlock();
            Handle(e);
            hold.lock();
            continue;
        }
        if (!stills_.empty() && !stills_.front().sent) {
            // one photo at a time is with the daemon
            stills_.front().sent = true;
            stills_.front().deadline = NowMs() + STILL_MS;
            Still s = stills_.front();
            hold.unlock();
            SendStill(s);
            hold.lock();
            continue;
        }
        if (!stills_.empty()) {
            const int64_t left = stills_.front().deadline - NowMs();
            if (left <= 0) {
                Still s = stills_.front();
                stills_.pop_front();
                hold.unlock();
                TETRIS_LOGE("camera %{public}d: capture %{public}d: no photo within %{public}d ms", id_, s.captureId, STILL_MS);
                FailStill(s);
                hold.lock();
                continue;
            }
            wake_.wait_for(hold, std::chrono::milliseconds(left));
        } else {
            wake_.wait(hold);
        }
    }
    workerDone_ = true;
    done_.notify_all();
}

void CameraDevice::Release(const camd_frame &frame)
{
    camd_release release = {.generation = frame.generation, .stream = frame.stream, .slot = frame.slot};
    Daemon::Get().Post(CAMD_RELEASE, &release, sizeof(release));
}

void CameraDevice::SendStill(const Still &still)
{
    camd_still request = {
        .stream = still.streamId,
        .quality = still.settings.quality,
        .orientation = (still.settings.orientation + (turned_ ? 180 : 0)) % 360,
    };
    int rc = -EBUSY;
    // "busy" for a moment: the daemon is still clearing away the photo before
    for (int attempt = 0; attempt < 40 && rc == -EBUSY; attempt++) {
        if (attempt != 0) {
            usleep(50 * 1000);
        }
        rc = Daemon::Get().Call(CAMD_STILL, &request, sizeof(request), nullptr, 0, 3000, 0);
    }
    if (rc == 0) {
        return;
    }
    TETRIS_LOGE("camera %{public}d: capture %{public}d: the photo is refused: %{public}d", id_, still.captureId, rc);
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (!stills_.empty() && stills_.front().sent && stills_.front().captureId == still.captureId &&
            stills_.front().streamId == still.streamId) {
            stills_.pop_front();
        }
    }
    FailStill(still);
}

void CameraDevice::FailStill(const Still &still)
{
    sptr<Vdi::IStreamOperatorVdiCallback> callback = StreamCallback();
    if (callback == nullptr) {
        return;
    }
    Vdi::VdiCaptureErrorInfo error;
    error.streamId_ = still.streamId;
    error.error_ = Vdi::UNKNOWN_ERROR;
    callback->OnCaptureError(still.captureId, {error});
    Vdi::VdiCaptureEndedInfo ended;
    ended.streamId_ = still.streamId;
    ended.frameCount_ = 0;
    callback->OnCaptureEnded(still.captureId, {ended});
}

void CameraDevice::Handle(const Event &event)
{
    switch (event.kind) {
    case Event::FRAME:
        HandleFrame(event.frame);
        break;
    case Event::RESULT: {
        const camd_result &r = event.result;
        if ((r.valid & (CAMD_HAS_AF | CAMD_HAS_AE | CAMD_HAS_FLASH)) == 0 || (haveResult_ && !ResultDiffers(lastResult_, r))) {
            break;
        }
        camd_controls controls;
        {
            std::lock_guard<std::mutex> guard(lock_);
            controls = controls_;
        }
        std::vector<uint8_t> blob;
        sptr<Vdi::ICameraDeviceVdiCallback> callback = DeviceCallback();
        if (callback != nullptr && BuildResult(r, controls, blob)) {
            struct timespec now;
            clock_gettime(CLOCK_REALTIME, &now);
            callback->OnResult(static_cast<uint64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000, blob);
        }
        lastResult_ = r;
        haveResult_ = true;
        break;
    }
    case Event::SHUTTER: {
        int32_t captureId = -1;
        {
            std::lock_guard<std::mutex> guard(lock_);
            if (!stills_.empty() && stills_.front().sent && stills_.front().streamId == event.shutter.stream &&
                stills_.front().shutter) {
                captureId = stills_.front().captureId;
            }
        }
        sptr<Vdi::IStreamOperatorVdiCallback> callback = StreamCallback();
        if (captureId >= 0 && callback != nullptr) {
            callback->OnFrameShutter(captureId, {event.shutter.stream}, static_cast<uint64_t>(event.shutter.timestamp));
        }
        break;
    }
    case Event::FAILURE:
    case Event::GONE: {
        std::deque<Still> lost;
        {
            std::lock_guard<std::mutex> guard(lock_);
            if (event.kind == Event::FAILURE && event.error.code == CAMD_ERROR_STILL) {
                if (!stills_.empty() && stills_.front().sent) {
                    lost.push_back(stills_.front());
                    stills_.pop_front();
                }
            } else {
                lost.swap(stills_);     // the camera is gone, and all photos with it
            }
        }
        for (const Still &s : lost) {
            TETRIS_LOGE("camera %{public}d: capture %{public}d: the photo failed", id_, s.captureId);
            FailStill(s);
        }
        if (event.kind == Event::GONE || event.error.code == CAMD_ERROR_DEVICE) {
            TETRIS_LOGE("camera %{public}d: %{public}s", id_,
                       event.kind == Event::GONE ? "the camera daemon is gone" : "the camera reports a fatal error");
            sptr<Vdi::ICameraDeviceVdiCallback> callback = DeviceCallback();
            if (callback != nullptr) {
                callback->OnError(event.kind == Event::GONE ? Vdi::DEVICE_DISCONNECT : Vdi::FATAL_ERROR, 0);
            }
        }
        break;
    }
    case Event::STARTED: {
        sptr<Vdi::IStreamOperatorVdiCallback> callback = StreamCallback();
        if (callback != nullptr) {
            callback->OnCaptureStarted(event.captureId, event.streamIds);
        }
        break;
    }
    case Event::ENDED: {
        sptr<Vdi::IStreamOperatorVdiCallback> callback = StreamCallback();
        if (callback != nullptr) {
            callback->OnCaptureEnded(event.captureId, event.ended);
        }
        break;
    }
    }
}

void CameraDevice::HandleFrame(const camd_frame &frame)
{
    std::shared_ptr<BufferSet> set;
    std::shared_ptr<Stream> stream;
    std::shared_ptr<StreamEncoder> encoder;
    Still still;
    bool haveStill = false, active = false;
    uint32_t seen = 0;
    {
        std::lock_guard<std::mutex> guard(lock_);
        set = buffers_;
        if (set == nullptr || set->generation != frame.generation) {
            return;         // of an older configuration: its buffers are gone, there is nothing to give back
        }
        auto it = streams_.find(frame.stream);
        if (it != streams_.end()) {
            stream = it->second;
        }
        if (!stills_.empty() && stills_.front().sent && stills_.front().streamId == frame.stream) {
            still = stills_.front();        // a photo stream's frame is the photo that was asked for
            stills_.pop_front();
            haveStill = true;
        } else if (stream != nullptr && stream->kind == CAMD_YUV && stream->captureId >= 0) {
            active = true;
            seen = ++stream->seen;
            encoder = stream->encoder;
        }
    }
    Slot *slot = set->Find(frame.stream, frame.slot);
    if (slot == nullptr) {
        TETRIS_LOGE("camera %{public}d: a frame in a buffer nobody announced: %{public}d/%{public}d", id_, frame.stream, frame.slot);
    } else if (haveStill) {
        if (stream == nullptr || !DeliverPhoto(stream, *slot, frame, still)) {
            FailStill(still);
        }
    } else if (active && encoder != nullptr) {
        if (EncodeFrame(stream, encoder, set, *slot, frame, seen)) {
            return;         // the encoder gives the camera buffer back when it has read it
        }
    } else if (active) {
        DeliverFrame(stream, *slot, frame);
    }
    Release(frame);
}

// A frame of a stream that a recorder gets as H.264: to the stream's encoder.  False when
// the frame does not go there -- the encoder is behind, or the frame is no picture.
bool CameraDevice::EncodeFrame(const std::shared_ptr<Stream> &stream, const std::shared_ptr<StreamEncoder> &encoder,
                               const std::shared_ptr<BufferSet> &set, Slot &slot, const camd_frame &frame, uint32_t seen)
{
    const uint8_t *base = Map(slot);
    const camd_buffer &b = slot.info;
    if (base == nullptr) {
        return false;
    }
    const uint64_t w = static_cast<uint64_t>(stream->width), h = static_cast<uint64_t>(stream->height);
    if (b.stride < w || b.chroma_stride < w || static_cast<uint64_t>(b.stride) * (h - 1) + w > b.chroma_offset ||
        b.chroma_offset + static_cast<uint64_t>(b.chroma_stride) * (h / 2 - 1) + w > b.length) {
        TETRIS_LOGE("camera %{public}d: stream %{public}d: the camera buffer is too small for the picture", id_, stream->id);
        return false;
    }
    if (seen <= BLANK_FRAMES) {
        SourceFrame src = {
            .y = base,
            .c = base + b.chroma_offset,
            .yStride = b.stride,
            .cStride = b.chroma_stride,
            .crFirst = b.cr_first != 0,
            .width = stream->width,
            .height = stream->height,
        };
        ReadSync sync(slot.fd);
        if (IsBlank(src)) {
            return false;
        }
    }
    EncoderFrame out;
    out.y = base;
    out.c = base + b.chroma_offset;
    out.yStride = b.stride;
    out.cStride = b.chroma_stride;
    out.crFirst = b.cr_first != 0;
    out.turned = turned_;
    out.fd = slot.fd;
    out.timestamp = frame.timestamp;
    // The buffer set stays until the encoder has read the frame, whatever becomes of the
    // streams meanwhile; the daemon ignores what is given back of an older configuration.
    out.done = [set, frame] {
        camd_release release = {.generation = frame.generation, .stream = frame.stream, .slot = frame.slot};
        Daemon::Get().Post(CAMD_RELEASE, &release, sizeof(release));
    };
    return encoder->Push(std::move(out));
}

void CameraDevice::DeliverFrame(const std::shared_ptr<Stream> &stream, Slot &slot, const camd_frame &frame)
{
    sptr<OHOS::Surface> surface;
    OHOS::BufferRequestConfig config;
    uint32_t seen;
    {
        std::lock_guard<std::mutex> guard(lock_);
        surface = stream->surface;
        config = stream->config;
        seen = stream->seen;
    }
    const uint8_t *base = Map(slot);
    const camd_buffer &b = slot.info;
    if (surface == nullptr || base == nullptr) {
        return;
    }
    const uint64_t w = static_cast<uint64_t>(stream->width), h = static_cast<uint64_t>(stream->height);
    if (b.stride < w || b.chroma_stride < w || static_cast<uint64_t>(b.stride) * (h - 1) + w > b.chroma_offset ||
        b.chroma_offset + static_cast<uint64_t>(b.chroma_stride) * (h / 2 - 1) + w > b.length) {
        TETRIS_LOGE("camera %{public}d: stream %{public}d: the camera buffer is too small for the picture", id_, stream->id);
        return;
    }
    SourceFrame src = {
        .y = base,
        .c = base + b.chroma_offset,
        .yStride = b.stride,
        .cStride = b.chroma_stride,
        .crFirst = b.cr_first != 0,
        .width = stream->width,
        .height = stream->height,
        .turned = turned_,
    };
    ReadSync sync(slot.fd);
    if (seen <= BLANK_FRAMES && IsBlank(src)) {
        return;
    }
    sptr<OHOS::SurfaceBuffer> buffer;
    int32_t fence = -1;
    OHOS::GSError err = surface->RequestBuffer(buffer, fence, config);
    if (err != OHOS::GSERROR_OK || buffer == nullptr) {
        if (fence >= 0) {
            close(fence);
        }
        std::lock_guard<std::mutex> guard(lock_);
        if (stream->dropped++ == 0 && err != OHOS::GSERROR_NO_BUFFER) {
            TETRIS_LOGE("camera %{public}d: stream %{public}d: no buffer from its surface: %{public}d", id_, stream->id, err);
        }
        return;
    }
    WaitAndClose(fence);
    if (!Fill(src, *buffer)) {
        TETRIS_LOGE("camera %{public}d: stream %{public}d: a surface buffer of %{public}d x %{public}d, format %{public}d, row "
                   "%{public}d, %{public}u bytes cannot take the frame", id_, stream->id, buffer->GetWidth(), buffer->GetHeight(),
                   buffer->GetFormat(), buffer->GetStride(), buffer->GetSize());
        surface->CancelBuffer(buffer);
        return;
    }
    OHOS::BufferFlushConfig flush = {
        .damage = {.x = 0, .y = 0, .w = stream->width, .h = stream->height},
        .timestamp = frame.timestamp,
        .desiredPresentTimestamp = 0,
    };
    err = surface->FlushBuffer(buffer, -1, flush);
    std::lock_guard<std::mutex> guard(lock_);
    if (err != OHOS::GSERROR_OK) {
        if (stream->dropped++ == 0) {
            TETRIS_LOGE("camera %{public}d: stream %{public}d: its surface does not take the frame: %{public}d", id_, stream->id, err);
        }
        return;
    }
    if (stream->delivered++ == 0) {
        TETRIS_LOGI("camera %{public}d: stream %{public}d: first frame out (the %{public}u. from the camera)", id_, stream->id, seen);
    }
}

// The photo goes out as the JPEG's bytes at the start of a buffer of the photo surface,
// with its size and what else the camera service reads attached to the buffer.
bool CameraDevice::DeliverPhoto(const std::shared_ptr<Stream> &stream, Slot &slot, const camd_frame &frame, const Still &still)
{
    sptr<OHOS::Surface> surface;
    OHOS::BufferRequestConfig config;
    {
        std::lock_guard<std::mutex> guard(lock_);
        surface = stream->surface;
        config = stream->config;
    }
    const uint8_t *base = Map(slot);
    if (surface == nullptr || base == nullptr || frame.bytes == 0 || frame.bytes > slot.info.length) {
        TETRIS_LOGE("camera %{public}d: capture %{public}d: %{public}s", id_, still.captureId,
                   surface == nullptr ? "the photo stream has no buffer queue" : "the camera delivered no picture");
        return false;
    }
    // The photo surface has few buffers and its reader may still be busy with the last photo.
    sptr<OHOS::SurfaceBuffer> buffer;
    OHOS::GSError err = OHOS::GSERROR_NO_BUFFER;
    const int64_t until = NowMs() + PHOTO_BUFFER_MS;
    for (;;) {
        int32_t fence = -1;
        err = surface->RequestBuffer(buffer, fence, config);
        if (err == OHOS::GSERROR_OK && buffer != nullptr) {
            WaitAndClose(fence);
            break;
        }
        if (fence >= 0) {
            close(fence);
        }
        bool stop;
        {
            std::lock_guard<std::mutex> guard(lock_);
            stop = stop_;
        }
        if (stop || err != OHOS::GSERROR_NO_BUFFER || NowMs() >= until) {
            TETRIS_LOGE("camera %{public}d: capture %{public}d: no buffer of %{public}d x %{public}d, format %{public}d from the "
                       "photo surface: %{public}d", id_, still.captureId, config.width, config.height, config.format, err);
            return false;
        }
        usleep(20 * 1000);
    }
    uint8_t *dst = Address(*buffer);
    if (dst == nullptr || buffer->GetSize() < frame.bytes) {
        TETRIS_LOGE("camera %{public}d: capture %{public}d: a photo of %{public}u bytes and a buffer of %{public}u", id_,
                   still.captureId, frame.bytes, buffer->GetSize());
        surface->CancelBuffer(buffer);
        return false;
    }
    {
        ReadSync sync(slot.fd);
        memcpy(dst, base, frame.bytes);
    }
    sptr<OHOS::BufferExtraData> extra = buffer->GetExtraData();
    if (extra != nullptr) {
        extra->ExtraSet("dataSize", static_cast<int32_t>(frame.bytes));
        extra->ExtraSet("isKeyFrame", static_cast<int32_t>(0));
        extra->ExtraSet("timeStamp", static_cast<int64_t>(frame.timestamp));
        extra->ExtraSet("streamId", stream->id);
        extra->ExtraSet("captureId", still.captureId);
        extra->ExtraSet("imageId", static_cast<int64_t>(still.captureId));
        extra->ExtraSet("dataWidth", stream->width);
        extra->ExtraSet("dataHeight", stream->height);
        extra->ExtraSet("deferredImageFormat", static_cast<int32_t>(1));       // 1: a JPEG
    }
    OHOS::BufferFlushConfig flush = {
        .damage = {.x = 0, .y = 0, .w = stream->width, .h = stream->height},
        .timestamp = frame.timestamp,
        .desiredPresentTimestamp = 0,
    };
    err = surface->FlushBuffer(buffer, -1, flush);
    if (err != OHOS::GSERROR_OK) {
        TETRIS_LOGE("camera %{public}d: capture %{public}d: the photo surface does not take the photo: %{public}d", id_,
                   still.captureId, err);
        return false;
    }
    TETRIS_LOGI("camera %{public}d: capture %{public}d: photo of %{public}u bytes out", id_, still.captureId, frame.bytes);
    sptr<Vdi::IStreamOperatorVdiCallback> callback = StreamCallback();
    if (callback != nullptr) {
        Vdi::VdiCaptureEndedInfo ended;
        ended.streamId_ = stream->id;
        ended.frameCount_ = 1;
        callback->OnCaptureEnded(still.captureId, {ended});
    }
    return true;
}

// ---------------------------------------------------------------- which camera is open

int32_t OpenDevice(int id, const camd_info &info, const sptr<Vdi::ICameraDeviceVdiCallback> &callback,
                   sptr<Vdi::ICameraDeviceVdi> &device)
{
    static std::mutex opening;          // one open at a time
    std::lock_guard<std::mutex> one(opening);
    sptr<CameraDevice> before;
    {
        std::lock_guard<std::mutex> guard(g_registryLock);
        before = g_open;
        g_open = nullptr;
    }
    if (before != nullptr) {
        before->Shut(true);
    }
    sptr<CameraDevice> camera = new CameraDevice(id, info, callback);
    int32_t rc = camera->Open();
    if (rc != Vdi::NO_ERROR) {
        return rc;
    }
    {
        std::lock_guard<std::mutex> guard(g_registryLock);
        g_open = camera;
    }
    device = camera;
    return Vdi::NO_ERROR;
}

void CloseAllDevices()
{
    sptr<CameraDevice> camera;
    {
        std::lock_guard<std::mutex> guard(g_registryLock);
        camera = g_open;
        g_open = nullptr;
    }
    if (camera != nullptr) {
        camera->Shut(false);
    }
}

bool AnyDeviceOpen()
{
    std::lock_guard<std::mutex> guard(g_registryLock);
    return g_open != nullptr;
}

}  // namespace Tetris
