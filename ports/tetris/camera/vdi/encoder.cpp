// See encoder.h.
#include "encoder.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <thread>

#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/dma-buf.h>

extern "C" {
#include "tetris_venc.h"
}

#include "log.h"

namespace Tetris {

using OHOS::sptr;

namespace {

constexpr size_t MAX_QUEUE = 2;             // frames that wait for the encoder; the camera has few buffers
constexpr int BUFFER_WAIT_MS = 100;         // for a free buffer of the recorder's surface
constexpr uint32_t MAX_FAILURES = 3;        // frames in a row before the encoder is opened afresh
constexpr uint32_t MAX_REOPEN = 2;          // and how often that is tried
constexpr size_t SMALLEST_BUFFER = 65536;

// The hardware encoder of this phone: pictures of up to 1920 x 1088 either way, at up to
// 60 frames a second.
constexpr int LONG_SIDE = 1920, SHORT_SIDE = 1088, SMALLEST_SIDE = 128;

int64_t NowMs()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<int64_t>(t.tv_sec) * 1000 + t.tv_nsec / 1000000;
}

// About what phones of this class write: 17 Mbit/s for 1920 x 1080 at 30 frames a second,
// and in proportion for other sizes and rates.  The recorder's own bit rate setting does
// not reach the camera driver.
unsigned Bitrate(int width, int height, int fps)
{
    const double rate = 17e6 * (static_cast<double>(width) * height * fps) / (1920.0 * 1080 * 30);
    return static_cast<unsigned>(std::min(std::max(rate, 1e6), 40e6));
}

uint8_t *Address(OHOS::SurfaceBuffer &buffer)
{
    if (buffer.GetVirAddr() == nullptr) {
        buffer.Map();
    }
    return static_cast<uint8_t *>(buffer.GetVirAddr());
}

// The reading of one camera buffer: the kernel is told when it starts and when it is
// over, and then the frame's owner is.
struct Reading {
    EncoderFrame &frame;
    bool open = false;

    void Tell(uint64_t flags)
    {
        if (frame.fd >= 0) {
            struct dma_buf_sync sync = {.flags = flags};
            ioctl(frame.fd, DMA_BUF_IOCTL_SYNC, &sync);
        }
    }
    void Begin()
    {
        Tell(DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
        open = true;
    }
    void End()
    {
        if (open) {
            Tell(DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
            open = false;
        }
        if (frame.done) {
            frame.done();
            frame.done = nullptr;
        }
    }
    static void Copied(void *ctx) { static_cast<Reading *>(ctx)->End(); }
};

}  // namespace

bool StreamEncoder::Possible(int width, int height)
{
    const int longer = std::max(width, height), shorter = std::min(width, height);
    return width % 2 == 0 && height % 2 == 0 && shorter >= SMALLEST_SIDE && longer <= LONG_SIDE && shorter <= SHORT_SIDE;
}

std::shared_ptr<StreamEncoder> StreamEncoder::Start(const Setup &setup)
{
    auto self = std::make_shared<StreamEncoder>(setup);
    std::thread([self] { self->Run(); }).detach();
    return self;
}

bool StreamEncoder::Push(EncoderFrame &&frame)
{
    std::lock_guard<std::mutex> guard(lock_);
    if (stop_ || failed_) {
        return false;
    }
    if (queue_.size() >= MAX_QUEUE) {
        refused_++;
        return false;
    }
    queue_.push_back(std::move(frame));
    wake_.notify_one();
    return true;
}

void StreamEncoder::Stop()
{
    std::lock_guard<std::mutex> guard(lock_);
    stop_ = true;
    wake_.notify_all();
}

void StreamEncoder::Log(void *ctx, int level, const char *text)
{
    const StreamEncoder *self = static_cast<const StreamEncoder *>(ctx);
    if (level >= LV_LOG_WARN) {
        TETRIS_LOGE("camera %{public}d: stream %{public}d: %{public}s", self->setup_.camera, self->setup_.stream, text);
    } else if (level == LV_LOG_INFO) {
        TETRIS_LOGI("camera %{public}d: stream %{public}d: %{public}s", self->setup_.camera, self->setup_.stream, text);
    }
}

bool StreamEncoder::Open()
{
    const int fps = setup_.fps >= 5 && setup_.fps <= 60 ? setup_.fps : 30;
    lv_params p {};
    p.width = static_cast<unsigned>(setup_.width);
    p.height = static_cast<unsigned>(setup_.height);
    p.fps = static_cast<unsigned>(fps);
    p.bitrate = Bitrate(setup_.width, setup_.height, fps);
    p.rc = LV_RC_VBR;
    p.profile = LV_PROFILE_HIGH;
    p.level = 0;
    // What the camera's frames are: BT.601 with the full range of values, as in a JPEG (the
    // daemon asks the camera for exactly that).  The stream says so, for players that read it.
    p.primaries = 5;
    p.transfer = 6;
    p.matrix = 5;
    p.full_range = 1;
    p.log = Log;
    p.log_ctx = this;
    enc_ = lv_open(&p);
    if (enc_ == nullptr) {
        TETRIS_LOGE("camera %{public}d: stream %{public}d: no hardware encoder for %{public}d x %{public}d at %{public}d frames a "
                   "second", setup_.camera, setup_.stream, setup_.width, setup_.height, fps);
        return false;
    }
    if (lv_header(enc_, &header_, &headerSize_) != 0 || headerSize_ == 0) {
        TETRIS_LOGE("camera %{public}d: stream %{public}d: the encoder gave no parameter sets", setup_.camera, setup_.stream);
        Close();
        return false;
    }
    needKey_ = true;
    sinceKey_ = 0;
    failures_ = 0;
    return true;
}

void StreamEncoder::Close()
{
    if (enc_ != nullptr) {
        lv_close(enc_);
        enc_ = nullptr;
    }
    header_ = nullptr;
    headerSize_ = 0;
}

void StreamEncoder::Run()
{
    if (!Open()) {
        std::lock_guard<std::mutex> guard(lock_);
        failed_ = true;
    }
    for (;;) {
        EncoderFrame frame;
        {
            std::unique_lock<std::mutex> hold(lock_);
            wake_.wait(hold, [this] { return stop_ || !queue_.empty(); });
            if (stop_) {
                break;
            }
            frame = std::move(queue_.front());
            queue_.pop_front();
        }
        Encode(frame);
        if (frame.done) {
            frame.done();
        }
    }
    std::deque<EncoderFrame> rest;
    uint32_t refused;
    {
        std::lock_guard<std::mutex> guard(lock_);
        rest.swap(queue_);
        refused = refused_;
    }
    for (EncoderFrame &frame : rest) {
        if (frame.done) {
            frame.done();
        }
    }
    Close();
    const uint32_t count = delivered_.load();
    const double seconds = count > 1 ? static_cast<double>(last_ - first_) / 1e9 : 0.0;
    TETRIS_LOGI("camera %{public}d: stream %{public}d: H.264 ended: %{public}u access units in %{public}.2f s, %{public}llu bytes, "
               "%{public}u frames came too fast, %{public}u were lost", setup_.camera, setup_.stream, count, seconds,
               static_cast<unsigned long long>(bytes_), refused, lost_);
}

void StreamEncoder::Encode(EncoderFrame &frame)
{
    if (enc_ == nullptr) {
        lost_++;
        return;
    }
    // A buffer of the recorder's surface for the access unit.  The recorder copies each one
    // and gives it back at once, so one is free within a few milliseconds if at all.
    sptr<OHOS::SurfaceBuffer> buffer;
    OHOS::GSError err;
    const int64_t until = NowMs() + BUFFER_WAIT_MS;
    for (;;) {
        int32_t fence = -1;
        OHOS::BufferRequestConfig config = setup_.config;
        err = setup_.surface->RequestBuffer(buffer, fence, config);
        if (fence >= 0) {
            if (err == OHOS::GSERROR_OK && buffer != nullptr) {
                struct pollfd p = {.fd = fence, .events = POLLIN, .revents = 0};
                poll(&p, 1, 50);
            }
            close(fence);
        }
        if (err == OHOS::GSERROR_OK && buffer != nullptr) {
            break;
        }
        bool stop;
        {
            std::lock_guard<std::mutex> guard(lock_);
            stop = stop_;
        }
        if (stop || err != OHOS::GSERROR_NO_BUFFER || NowMs() >= until) {
            if (lost_++ == 0 && !stop) {
                TETRIS_LOGE("camera %{public}d: stream %{public}d: no buffer from the recorder's surface: %{public}d", setup_.camera,
                           setup_.stream, err);
            }
            needKey_ = true;        // a frame is missing: what follows must not build on it
            return;
        }
        usleep(2000);
    }
    uint8_t *out = Address(*buffer);
    const size_t room = buffer->GetSize();
    if (out == nullptr || room < SMALLEST_BUFFER + headerSize_) {
        if (lost_++ == 0) {
            TETRIS_LOGE("camera %{public}d: stream %{public}d: a surface buffer of %{public}zu bytes is no use", setup_.camera,
                       setup_.stream, room);
        }
        setup_.surface->CancelBuffer(buffer);
        needKey_ = true;
        return;
    }

    // One key frame a second, each with the parameter sets in front of it: the recorder
    // takes them from the first access unit it gets, and a player can start at any of them.
    const uint32_t interval = static_cast<uint32_t>(setup_.fps >= 5 && setup_.fps <= 60 ? setup_.fps : 30);
    const bool wantKey = needKey_ || sinceKey_ >= interval;
    const size_t offset = wantKey ? headerSize_ : 0;

    Reading reading {frame};
    lv_frame in {};
    in.y = frame.y;
    in.u = frame.c;
    in.y_stride = frame.yStride;
    in.c_stride = frame.cStride;
    in.chroma = frame.crFirst ? LV_CHROMA_VU : LV_CHROMA_UV;
    in.turned = frame.turned ? 1 : 0;
    in.time_us = static_cast<uint64_t>(frame.timestamp / 1000);
    in.key = wantKey ? 1 : 0;
    in.copied = Reading::Copied;
    in.copied_ctx = &reading;
    size_t size = 0;
    int key = 0;
    reading.Begin();
    const int rc = lv_encode(enc_, &in, out + offset, room - offset, &size, &key);
    reading.End();          // if the encoder did not get as far as reading
    if (rc != 0 || size == 0) {
        setup_.surface->CancelBuffer(buffer);
        lost_++;
        needKey_ = true;
        if (++failures_ >= MAX_FAILURES) {
            TETRIS_LOGE("camera %{public}d: stream %{public}d: the encoder failed %{public}u times in a row (%{public}d)",
                       setup_.camera, setup_.stream, failures_, rc);
            Close();
            if (reopened_++ >= MAX_REOPEN || !Open()) {
                std::lock_guard<std::mutex> guard(lock_);
                failed_ = true;
            }
        }
        return;
    }
    failures_ = 0;
    if (key != 0) {
        if (offset == 0) {
            memmove(out + headerSize_, out, size);      // a key frame nobody asked for
        }
        memcpy(out, header_, headerSize_);
        size += headerSize_;
        sinceKey_ = 1;
        needKey_ = false;
    } else {
        if (offset != 0) {
            memmove(out, out + offset, size);           // asked for a key frame, got none: ask again
        } else {
            sinceKey_++;
        }
    }

    sptr<OHOS::BufferExtraData> extra = buffer->GetExtraData();
    if (extra != nullptr) {
        extra->ExtraSet("dataSize", static_cast<int32_t>(size));
        extra->ExtraSet("isKeyFrame", static_cast<int32_t>(key != 0 ? 1 : 0));
        extra->ExtraSet("timeStamp", static_cast<int64_t>(frame.timestamp));
    }
    OHOS::BufferFlushConfig flush = {
        .damage = {.x = 0, .y = 0, .w = setup_.width, .h = setup_.height},
        .timestamp = frame.timestamp,
        .desiredPresentTimestamp = 0,
    };
    err = setup_.surface->FlushBuffer(buffer, -1, flush);
    if (err != OHOS::GSERROR_OK) {
        if (lost_++ == 0) {
            TETRIS_LOGE("camera %{public}d: stream %{public}d: the recorder's surface does not take the access unit: %{public}d",
                       setup_.camera, setup_.stream, err);
        }
        needKey_ = true;
        return;
    }
    bytes_ += size;
    last_ = frame.timestamp;
    if (delivered_.fetch_add(1) == 0) {
        first_ = frame.timestamp;
        TETRIS_LOGI("camera %{public}d: stream %{public}d: first access unit out: %{public}zu bytes, %{public}s", setup_.camera,
                   setup_.stream, size, key != 0 ? "a key frame with its parameter sets" : "NOT a key frame");
    }
}

}  // namespace Tetris
