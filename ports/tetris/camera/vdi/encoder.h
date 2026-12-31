/*
 * A video stream that leaves the driver as H.264.
 *
 * OpenHarmony's recorder takes its pictures in one of two ways.  Asked for "surface YUV"
 * it encodes them itself.  Asked for "surface ES" -- which is what the stock Camera
 * application asks for -- it expects the camera driver to deliver finished H.264: every
 * buffer of the stream's surface holds one access unit, with its size, its time and a
 * key-frame flag attached, and the first one starts with the parameter sets.  The camera
 * service marks the stream as H.264 in both cases; which of the two it is shows in the
 * surface (device.cpp).
 *
 * A StreamEncoder serves one such stream for one capture.  The camera's worker pushes the
 * frames; a thread of its own copies each into the phone's hardware encoder
 * (../../venc/tetris_venc.h), waits for the access unit and puts it on the surface.
 */
#ifndef TETRIS_CAMERA_ENCODER_H
#define TETRIS_CAMERA_ENCODER_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>

#include "surface.h"

struct lv_enc;

namespace Tetris {

// One camera frame: two planes, as the camera daemon delivers them.
struct EncoderFrame {
    const uint8_t *y = nullptr, *c = nullptr;
    uint32_t yStride = 0, cStride = 0;
    bool crFirst = false;           // each colour pair is Cr, Cb (NV21)
    bool turned = false;            // the picture goes into the encoder a half turn round
    int fd = -1;                    // the camera buffer, for the kernel's bracket around reading it
    int64_t timestamp = 0;          // ns
    std::function<void()> done;     // called once the planes are not read any more
};

class StreamEncoder : public std::enable_shared_from_this<StreamEncoder> {
public:
    struct Setup {
        int camera = 0;
        int32_t stream = 0;
        int width = 0, height = 0;
        int fps = 30;
        OHOS::sptr<OHOS::Surface> surface;
        OHOS::BufferRequestConfig config {};
    };

    // What the hardware encoder takes.
    static bool Possible(int width, int height);

    // Starts the encoder's thread, which opens the hardware encoder.  Never fails here: an
    // encoder that does not open takes no frames.
    static std::shared_ptr<StreamEncoder> Start(const Setup &setup);

    // Takes a frame, or says false: the encoder is behind, has failed or is stopped.  A
    // frame that was taken gets its done() call in any case.
    bool Push(EncoderFrame &&frame);

    // No more frames.  Returns at once; the thread ends after the frame it is working on.
    void Stop();

    // Access units that have gone to the surface.
    uint32_t Delivered() const { return delivered_.load(); }

    explicit StreamEncoder(const Setup &setup) : setup_(setup) {}

private:
    void Run();
    bool Open();
    void Close();
    void Encode(EncoderFrame &frame);
    static void Log(void *ctx, int level, const char *text);

    const Setup setup_;

    std::mutex lock_;
    std::condition_variable wake_;
    std::deque<EncoderFrame> queue_;
    bool stop_ = false;
    bool failed_ = false;               // no encoder: frames are refused
    uint32_t refused_ = 0;              // frames that came while the encoder was behind

    std::atomic<uint32_t> delivered_ {0};

    // the thread's own
    lv_enc *enc_ = nullptr;
    const uint8_t *header_ = nullptr;   // the parameter sets, kept by the encoder
    size_t headerSize_ = 0;
    uint32_t sinceKey_ = 0;             // frames since the last key frame
    bool needKey_ = true;
    uint32_t failures_ = 0;             // frames in a row that the encoder did not turn out
    uint32_t reopened_ = 0;
    uint32_t lost_ = 0;                 // frames that were taken and did not become access units
    uint64_t bytes_ = 0;
    int64_t first_ = 0, last_ = 0;      // times of the first and the last access unit, ns
};

}  // namespace Tetris

#endif
