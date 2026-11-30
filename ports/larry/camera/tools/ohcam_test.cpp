/*
 * ohcam-test: use the phone's cameras the way an OpenHarmony application does -- through
 * the camera service -- and report what arrives.  Runs under OpenHarmony as root.
 *
 *   ohcam-test                         the cameras and what the camera service offers for each
 *   ohcam-test CAMERA [SECONDS [SHOTS [PREVIEW_WxH [PHOTO_WxH [PREVIEW_FORMAT [reader|display]]]]]]
 *
 * CAMERA is the position in the list (0, 1, ...).  It opens that camera, runs a preview
 * for SECONDS (default 4), takes SHOTS photos (default 1) and closes everything.  Sizes
 * default to the first the service offers that is no larger than 1920 x 1080 (preview) and
 * the largest (photo).  The last argument says what the preview's consumer declares itself
 * to be: one that reads the pixels (as an application's image receiver does; the default),
 * or the display (as the render service's surfaces do).  The driver gives a reader the
 * format it asked for and the display RGBA.
 *
 * No picture leaves the program.  For preview frames it prints how many arrived, their
 * layout, and the range and mean of the brightness of a few of them; for a photo its size,
 * its dimensions, and whether it starts and ends like a JPEG.
 *
 * The camera service asks for the CAMERA permission; like the framework's own test programs
 * this one takes a native token that carries it.
 */
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

#include "accesstoken_kit.h"
#include "input/camera_input.h"
#include "input/camera_manager.h"
#include "nativetoken_kit.h"
#include "output/camera_output_capability.h"
#include "surface.h"
#include "token_setproc.h"

using namespace OHOS;
using namespace OHOS::CameraStandard;

namespace {
double NowMs()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    static const double start = t.tv_sec * 1e3 + t.tv_nsec / 1e6;
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6 - start;
}

const char *FormatName(int format)
{
    switch (format) {
    case CAMERA_FORMAT_YCBCR_420_888: return "YCBCR_420_888";
    case CAMERA_FORMAT_RGBA_8888: return "RGBA_8888";
    case CAMERA_FORMAT_YUV_420_SP: return "YUV_420_SP (NV21)";
    case CAMERA_FORMAT_NV12: return "NV12";
    case CAMERA_FORMAT_JPEG: return "JPEG";
    default: return "other";
    }
}

class PreviewListener : public IBufferConsumerListener {
public:
    explicit PreviewListener(const sptr<IConsumerSurface> &surface) : surface_(surface) {}
    void OnBufferAvailable() override
    {
        sptr<SurfaceBuffer> buffer;
        int32_t fence = -1;
        int64_t timestamp = 0;
        OHOS::Rect damage;
        if (surface_->AcquireBuffer(buffer, fence, timestamp, damage) != GSERROR_OK || buffer == nullptr) {
            return;
        }
        if (fence >= 0) {
            close(fence);
        }
        int count = ++count_;
        const uint8_t *p = static_cast<const uint8_t *>(buffer->GetVirAddr());
        int w = buffer->GetWidth(), h = buffer->GetHeight(), stride = buffer->GetStride(), format = buffer->GetFormat();
        if (p != nullptr && (count <= 2 || count % 30 == 0)) {
            // brightness: the first plane of a YUV buffer, or the green channel of RGBA
            bool rgba = format == GRAPHIC_PIXEL_FMT_RGBA_8888 || format == GRAPHIC_PIXEL_FMT_BGRA_8888;
            unsigned lo = 255, hi = 0;
            unsigned long long sum = 0;
            for (int y = 0; y < h; y++) {
                const uint8_t *row = p + static_cast<size_t>(y) * stride;
                for (int x = 0; x < w; x++) {
                    unsigned v = rgba ? row[4 * x + 1] : row[x];
                    lo = v < lo ? v : lo;
                    hi = v > hi ? v : hi;
                    sum += v;
                }
            }
            printf("preview frame %3d at %5.0f ms: %d x %d, stride %d, format %d, %u bytes, brightness %u..%u mean %.1f\n", count,
                   NowMs(), w, h, stride, format, buffer->GetSize(), lo, hi, sum / (static_cast<double>(w) * h));
        }
        last_ms_ = NowMs();
        if (count == 1) {
            first_ms_ = last_ms_;
        }
        surface_->ReleaseBuffer(buffer, -1);
    }
    std::atomic<int> count_ {0};
    double first_ms_ = 0, last_ms_ = 0;

private:
    sptr<IConsumerSurface> surface_;
};

class PhotoListener : public IBufferConsumerListener {
public:
    explicit PhotoListener(const sptr<IConsumerSurface> &surface) : surface_(surface) {}
    void OnBufferAvailable() override
    {
        sptr<SurfaceBuffer> buffer;
        int32_t fence = -1;
        int64_t timestamp = 0;
        OHOS::Rect damage;
        if (surface_->AcquireBuffer(buffer, fence, timestamp, damage) != GSERROR_OK || buffer == nullptr) {
            return;
        }
        if (fence >= 0) {
            close(fence);
        }
        const uint8_t *p = static_cast<const uint8_t *>(buffer->GetVirAddr());
        int32_t size = 0;
        bool haveSize = buffer->GetExtraData() != nullptr && buffer->GetExtraData()->ExtraGet("dataSize", size) == GSERROR_OK;
        printf("photo at %.0f ms: buffer of %u bytes, ", NowMs(), buffer->GetSize());
        if (!haveSize || size < 4 || static_cast<uint32_t>(size) > buffer->GetSize() || p == nullptr) {
            printf("no usable size with it (dataSize %s%d)\n", haveSize ? "" : "missing, ", size);
        } else {
            int w = 0, h = 0;
            for (int32_t i = 2; i + 9 < size && p[i] == 0xff;) {      // walk the segments to the frame header
                int len = p[i + 2] << 8 | p[i + 3];
                if (p[i + 1] == 0xc0 || p[i + 1] == 0xc2) {
                    h = p[i + 5] << 8 | p[i + 6];
                    w = p[i + 7] << 8 | p[i + 8];
                    break;
                }
                i += 2 + len;
            }
            printf("picture of %d bytes, starts %02x%02x, ends %02x%02x, %d x %d\n", size, p[0], p[1], p[size - 2], p[size - 1], w, h);
            good_ += p[0] == 0xff && p[1] == 0xd8 && p[size - 2] == 0xff && p[size - 1] == 0xd9 && w > 0;
        }
        count_++;
        surface_->ReleaseBuffer(buffer, -1);
    }
    std::atomic<int> count_ {0}, good_ {0};

private:
    sptr<IConsumerSurface> surface_;
};

class PhotoEvents : public PhotoStateCallback {
public:
    void OnCaptureStarted(const int32_t id) const override { printf("photo %d: capture started at %.0f ms\n", id, NowMs()); }
    void OnCaptureStarted(const int32_t id, uint32_t exposure) const override
    {
        printf("photo %d: capture started at %.0f ms (exposure %u)\n", id, NowMs(), exposure);
    }
    void OnCaptureEnded(const int32_t id, const int32_t frames) const override
    {
        printf("photo %d: capture ended at %.0f ms, %d frame(s)\n", id, NowMs(), frames);
    }
    void OnFrameShutter(const int32_t id, const uint64_t timestamp) const override
    {
        printf("photo %d: shutter at %.0f ms\n", id, NowMs());
    }
    void OnFrameShutterEnd(const int32_t id, const uint64_t timestamp) const override {}
    void OnCaptureReady(const int32_t id, const uint64_t timestamp) const override {}
    void OnEstimatedCaptureDuration(const int32_t duration) const override {}
    void OnCaptureError(const int32_t id, const int32_t code) const override { printf("photo %d: error %d\n", id, code); }
    void OnOfflineDeliveryFinished(const int32_t id) const override {}
    void OnConstellationDrawingState(const int32_t state) const override {}
};

class PreviewEvents : public PreviewStateCallback {
public:
    void OnFrameStarted() const override { printf("preview: started at %.0f ms\n", NowMs()); }
    void OnFrameEnded(const int32_t frames) const override { printf("preview: ended at %.0f ms, %d frames\n", NowMs(), frames); }
    void OnError(const int32_t code) const override { printf("preview: error %d\n", code); }
    void OnSketchStatusDataChanged(const SketchStatusData &data) const override {}
    void OnFramePaused() const override {}
    void OnFrameResumed() const override {}
};

void TakeCameraPermission()
{
    static const char *perms[] = {"ohos.permission.CAMERA"};
    NativeTokenInfoParams info = {
        .dcapsNum = 0,
        .permsNum = 1,
        .aclsNum = 0,
        .dcaps = nullptr,
        .perms = perms,
        .acls = nullptr,
        .processName = "ohcam_test",
        .aplStr = "system_basic",
    };
    SetSelfTokenID(GetAccessTokenId(&info));
    Security::AccessToken::AccessTokenKit::ReloadNativeTokenInfo();
}

bool ParseSize(const char *text, Size &size)
{
    return text != nullptr && sscanf(text, "%ux%u", &size.width, &size.height) == 2;
}
}  // namespace

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    NowMs();
    TakeCameraPermission();
    sptr<CameraManager> manager = CameraManager::GetInstance();
    if (manager == nullptr) {
        printf("no camera manager\n");
        return 1;
    }
    std::vector<sptr<CameraDevice>> cameras = manager->GetSupportedCameras();
    printf("the camera service lists %zu camera(s)\n", cameras.size());
    for (size_t i = 0; i < cameras.size(); i++) {
        sptr<CameraOutputCapability> can = manager->GetSupportedOutputCapability(cameras[i]);
        printf("camera %zu: id %s, position %d (1 back, 2 front), type %d, connection %d, turned %u degrees\n", i,
               cameras[i]->GetID().c_str(), cameras[i]->GetPosition(), cameras[i]->GetCameraType(),
               cameras[i]->GetConnectionType(), cameras[i]->GetCameraOrientation());
        if (can == nullptr) {
            printf("  nothing offered\n");
            continue;
        }
        if (argc < 2) {
            printf("  preview:");
            for (auto &p : can->GetPreviewProfiles()) {
                printf(" %ux%u/%d", p.GetSize().width, p.GetSize().height, p.GetCameraFormat());
            }
            printf("\n  photo:");
            for (auto &p : can->GetPhotoProfiles()) {
                printf(" %ux%u/%d", p.GetSize().width, p.GetSize().height, p.GetCameraFormat());
            }
            printf("\n  video: %zu profile(s)\n", can->GetVideoProfiles().size());
        }
    }
    if (argc < 2) {
        return cameras.empty() ? 1 : 0;
    }
    size_t which = static_cast<size_t>(atoi(argv[1]));
    int seconds = argc > 2 ? atoi(argv[2]) : 4, shots = argc > 3 ? atoi(argv[3]) : 1;
    if (which >= cameras.size()) {
        printf("no camera %zu\n", which);
        return 1;
    }
    sptr<CameraDevice> camera = cameras[which];
    sptr<CameraOutputCapability> can = manager->GetSupportedOutputCapability(camera);
    if (can == nullptr) {
        return 1;
    }

    // What to ask for: given on the command line, or picked from what is offered.
    Size previewSize = {0, 0}, photoSize = {0, 0};
    int previewFormat = argc > 6 ? atoi(argv[6]) : -1, photoFormat = CAMERA_FORMAT_JPEG;
    bool previewGiven = argc > 4 && ParseSize(argv[4], previewSize), photoGiven = argc > 5 && ParseSize(argv[5], photoSize);
    bool found = false;
    for (auto &p : can->GetPreviewProfiles()) {
        Size s = p.GetSize();
        bool sizeOk = previewGiven ? (s.width == previewSize.width && s.height == previewSize.height) : (s.width <= 1920 && s.height <= 1080);
        if (sizeOk && (previewFormat < 0 || previewFormat == p.GetCameraFormat())) {
            previewSize = s;
            previewFormat = p.GetCameraFormat();
            found = true;
            break;
        }
    }
    if (!found) {
        printf("no preview profile fits\n");
        return 1;
    }
    found = false;
    for (auto &p : can->GetPhotoProfiles()) {
        Size s = p.GetSize();
        if (photoGiven ? (s.width == photoSize.width && s.height == photoSize.height)
                       : (!found || static_cast<uint64_t>(s.width) * s.height > static_cast<uint64_t>(photoSize.width) * photoSize.height)) {
            photoSize = s;
            photoFormat = p.GetCameraFormat();
            found = true;
            if (photoGiven) {
                break;
            }
        }
    }
    if (!found && shots > 0) {
        printf("no photo profile fits\n");
        return 1;
    }
    printf("asking for a preview of %ux%u in %s", previewSize.width, previewSize.height, FormatName(previewFormat));
    if (shots > 0) {
        printf(" and photos of %ux%u in %s", photoSize.width, photoSize.height, FormatName(photoFormat));
    }
    printf("\n");

    int rc = 0;
#define STEP(what, call)                                                                \
    do {                                                                                \
        double t = NowMs();                                                             \
        rc = (call);                                                                    \
        printf("%-22s %d, took %.0f ms\n", what ":", rc, NowMs() - t);                  \
        if (rc != 0) {                                                                  \
            return 1;                                                                   \
        }                                                                               \
    } while (0)

    sptr<CaptureSession> session = manager->CreateCaptureSession();
    sptr<CameraInput> input = manager->CreateCameraInput(camera);
    if (session == nullptr || input == nullptr) {
        printf("no session or no input\n");
        return 1;
    }
    STEP("open", input->Open());
    STEP("begin config", session->BeginConfig());
    sptr<CaptureInput> captureInput = input;
    STEP("add input", session->AddInput(captureInput));

    sptr<IConsumerSurface> photoSurface = IConsumerSurface::Create();
    sptr<PhotoListener> photoListener = new PhotoListener(photoSurface);
    sptr<PhotoOutput> photoOutput;
    if (shots > 0) {
        sptr<IBufferConsumerListener> listener = photoListener;
        photoSurface->RegisterConsumerListener(listener);
        sptr<IBufferProducer> producer = photoSurface->GetProducer();
        Profile profile(static_cast<CameraFormat>(photoFormat), photoSize);
        photoOutput = manager->CreatePhotoOutput(profile, producer);
        if (photoOutput == nullptr) {
            printf("no photo output\n");
            return 1;
        }
        photoOutput->SetCallback(std::make_shared<PhotoEvents>());
        sptr<CaptureOutput> output = photoOutput;
        STEP("add photo output", session->AddOutput(output));
    }

    sptr<IConsumerSurface> previewSurface = IConsumerSurface::Create();
    const bool asDisplay = argc > 7 && strcmp(argv[7], "display") == 0;
    previewSurface->SetDefaultUsage(asDisplay ? BUFFER_USAGE_MEM_DMA | BUFFER_USAGE_HW_COMPOSER : BUFFER_USAGE_CPU_READ);
    sptr<PreviewListener> previewListener = new PreviewListener(previewSurface);
    sptr<IBufferConsumerListener> listener = previewListener;
    previewSurface->RegisterConsumerListener(listener);
    sptr<IBufferProducer> previewProducer = previewSurface->GetProducer();
    sptr<Surface> previewProducerSurface = Surface::CreateSurfaceAsProducer(previewProducer);
    Profile previewProfile(static_cast<CameraFormat>(previewFormat), previewSize);
    sptr<PreviewOutput> previewOutput = manager->CreatePreviewOutput(previewProfile, previewProducerSurface);
    if (previewOutput == nullptr) {
        printf("no preview output\n");
        return 1;
    }
    previewOutput->SetCallback(std::make_shared<PreviewEvents>());
    sptr<CaptureOutput> output = previewOutput;
    STEP("add preview output", session->AddOutput(output));
    STEP("commit config", session->CommitConfig());
    STEP("start", session->Start());

    for (int s = 0; s < seconds * 10; s++) {
        usleep(100 * 1000);
    }
    int frames = previewListener->count_;
    double span = previewListener->last_ms_ - previewListener->first_ms_;
    printf("%d preview frames in %d s (%.1f per second once they came)\n", frames, seconds, span > 0 ? (frames - 1) * 1000.0 / span : 0);

    for (int i = 0; i < shots; i++) {
        int before = photoListener->count_;
        auto setting = std::make_shared<PhotoCaptureSetting>();
        setting->SetQuality(PhotoCaptureSetting::QualityLevel::QUALITY_LEVEL_HIGH);
        double t = NowMs();
        rc = photoOutput->Capture(setting);
        printf("capture %d: %d\n", i + 1, rc);
        for (int w = 0; rc == 0 && w < 100 && photoListener->count_ == before; w++) {
            usleep(100 * 1000);
        }
        if (photoListener->count_ == before) {
            printf("capture %d: no photo within 10 s\n", i + 1);
        } else {
            printf("capture %d: photo after %.0f ms\n", i + 1, NowMs() - t);
        }
        usleep(500 * 1000);
    }

    STEP("stop", session->Stop());
    STEP("release session", session->Release());
    STEP("release input", input->Release());
    int good = photoListener->good_;
    printf("result: %d preview frames, %d of %d photos good\n", frames, good, shots);
    return frames > 0 && good == shots ? 0 : 1;
}
