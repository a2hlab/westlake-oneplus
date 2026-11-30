// Graphics buffers for the camera library, from the phone's own Qualcomm gralloc core.
//
// The camera library takes its output buffers as Android gralloc handles and maps them
// through the same vendor code, so the buffers have to come from that code.  The
// allocator normally sits behind a HIDL service; libgralloccore.so is what runs inside
// that service, and it can be called directly.
//
// The declarations below are the part of the Qualcomm display HAL (CAF sm8350 family,
// gralloc/gr_buf_mgr.h and gr_buf_descriptor.h) that this file uses, written out so that
// nothing of the C++ library is needed: the descriptor's first member is a std::string
// there, 24 bytes that are all zero for an empty string in the libc++ of 64-bit Android.
#include <cutils/native_handle.h>
#include <hardware/gralloc.h>
#include <stdint.h>
#include <system/graphics.h>

struct private_handle_t;
namespace gralloc {
class BufferDescriptor {
  public:
    uint64_t name_[3] = {0, 0, 0};
    int width_ = -1;
    int height_ = -1;
    int format_ = -1;
    uint32_t layer_count_ = 1;
    uint64_t usage_ = 0;
    const uint64_t id_ = 0;
    uint64_t reserved_size_ = 0;
};
class BufferManager {
  public:
    static BufferManager *GetInstance();
    int AllocateBuffer(const BufferDescriptor &, const native_handle_t **, unsigned int, bool);
    int ReleaseBuffer(const private_handle_t *);
    int LockBuffer(const private_handle_t *, uint64_t);
    int UnlockBuffer(const private_handle_t *);
};
int GetYUVPlaneInfo(const private_handle_t *, android_ycbcr *);
}  // namespace gralloc

static const private_handle_t *priv(const native_handle_t *h)
{
    return reinterpret_cast<const private_handle_t *>(h);
}

extern "C" int gr_alloc(int width, int height, int format, uint64_t usage, const native_handle_t **handle)
{
    gralloc::BufferDescriptor descriptor;
    descriptor.width_ = width;
    descriptor.height_ = height;
    descriptor.format_ = format;
    descriptor.usage_ = usage;
    gralloc::BufferManager *manager = gralloc::BufferManager::GetInstance();
    return manager ? manager->AllocateBuffer(descriptor, handle, 0, false) : -1;
}

extern "C" int gr_free(const native_handle_t *handle)
{
    return gralloc::BufferManager::GetInstance()->ReleaseBuffer(priv(handle));
}

// Maps the buffer for the CPU (once) and drops the CPU's cached copy of what the hardware
// wrote.  usage: GRALLOC_USAGE_SW_READ_OFTEN.
extern "C" int gr_lock(const native_handle_t *handle, uint64_t usage)
{
    return gralloc::BufferManager::GetInstance()->LockBuffer(priv(handle), usage);
}

extern "C" int gr_unlock(const native_handle_t *handle)
{
    return gralloc::BufferManager::GetInstance()->UnlockBuffer(priv(handle));
}

// Plane pointers and strides of a locked YUV buffer, as the allocator laid it out.
extern "C" int gr_ycbcr(const native_handle_t *handle, struct android_ycbcr *out)
{
    android_ycbcr planes[2] = {};
    int rc = gralloc::GetYUVPlaneInfo(priv(handle), planes);
    *out = planes[0];
    return rc;
}
