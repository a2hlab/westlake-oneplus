// Graphics buffers for SM8750 CamX camera library, directly via Qualcomm's
// /vendor/lib64/libgralloccore.so and /vendor/lib64/libgrallocutils.so.
//
// SM8750 wraps private_handle_t in namespace qtigralloc, while keeping the
// exact same BufferDescriptor layout (+0 name_[3], +24 width_, +28 height_,
// +32 format_, +36 layer_count_, +40 usage_) verified from AllocateBuffer
// and GrallocSnapHelper::Allocate disassembly.
//
// On SM8750 (Android 15), CamX's JPEG aggregator queries QtiMapper5
// (GrallocSnapHelper) for ALLOCATION_SIZE on HAL_PIXEL_FORMAT_BLOB handles.
// Allocating BLOB buffers through GrallocSnapHelper::Allocate + Import gives
// CamX genuine SnapAlloc handles registered in libgrallocutils.so's global map.
#include "bionic_cam_abi.h"

namespace qtigralloc {
struct private_handle_t;
}  // namespace qtigralloc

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
    int ReleaseBuffer(const qtigralloc::private_handle_t *);
    int LockBuffer(const qtigralloc::private_handle_t *, uint64_t);
    int UnlockBuffer(const qtigralloc::private_handle_t *);
};

int GetYUVPlaneInfo(const qtigralloc::private_handle_t *, android_ycbcr *);
}  // namespace gralloc

static_assert(offsetof(gralloc::BufferDescriptor, width_) == 24, "width_ offset");
static_assert(offsetof(gralloc::BufferDescriptor, height_) == 28, "height_ offset");
static_assert(offsetof(gralloc::BufferDescriptor, format_) == 32, "format_ offset");
static_assert(offsetof(gralloc::BufferDescriptor, layer_count_) == 36, "layer_count_ offset");
static_assert(offsetof(gralloc::BufferDescriptor, usage_) == 40, "usage_ offset");

// Exact ABI of aidl::android::hardware::graphics::allocator::AllocationResult
// verified from GrallocSnapHelper::Allocate disassembly in libgrallocutils.so.
struct SnapNativeHandle {
    int32_t *fds_begin;
    int32_t *fds_end;
    int32_t *fds_cap;
    int32_t *ints_begin;
    int32_t *ints_end;
    int32_t *ints_cap;
};

struct SnapAllocationResult {
    int32_t stride;
    uint32_t pad;
    SnapNativeHandle *buf_begin;
    SnapNativeHandle *buf_end;
    SnapNativeHandle *buf_cap;
};

static_assert(sizeof(SnapNativeHandle) == 48, "SnapNativeHandle size");
static_assert(offsetof(SnapAllocationResult, buf_begin) == 8, "AllocationResult::buffers offset");

struct SnapCropRect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};

extern "C" {
void *malloc(size_t);
void free(void *);
void *_ZN7gralloc17GrallocSnapHelper11GetInstanceEv(void);
int _ZN7gralloc17GrallocSnapHelper8AllocateENS_16BufferDescriptorEiPN4aidl7android8hardware8graphics9allocator16AllocationResultE(
    void *self, const gralloc::BufferDescriptor *desc, int count, SnapAllocationResult *out);
int _ZN7gralloc17GrallocSnapHelper6ImportEP13native_handle(void *self, native_handle_t *h);
int _ZN7gralloc17GrallocSnapHelper4FreeEP13native_handle(void *self, native_handle_t *h);
int _ZN7gralloc17GrallocSnapHelper4LockEP13native_handlem15CropRectangle_tiPm(
    void *self, native_handle_t *h, uint64_t usage, SnapCropRect rect, int fence, uint64_t *base);
int _ZN7gralloc17GrallocSnapHelper6UnlockEP13native_handlePv(void *self, native_handle_t *h, void *fence_out);
bool _ZN7gralloc17GrallocSnapHelper16IsBufferImportedEP13native_handle(void *self, native_handle_t *h);
}

static void cxx_delete(void *p)
{
    if (!p) return;
    typedef void (*del_fn)(void *);
    static del_fn fn = nullptr;
    static int resolved = 0;
    if (!resolved) {
        resolved = 1;
        void *libcxx = dlopen("libc++.so", RTLD_NOW);
        if (libcxx) fn = reinterpret_cast<del_fn>(dlsym(libcxx, "_ZdlPv"));
    }
    if (fn) fn(p);
    else free(p);
}

static const qtigralloc::private_handle_t *priv(const native_handle_t *h)
{
    return reinterpret_cast<const qtigralloc::private_handle_t *>(h);
}

static int snap_alloc(const gralloc::BufferDescriptor &descriptor, const native_handle_t **handle)
{
    void *snap = _ZN7gralloc17GrallocSnapHelper11GetInstanceEv();
    if (!snap) return -1;

    SnapAllocationResult res = {};
    int rc = _ZN7gralloc17GrallocSnapHelper8AllocateENS_16BufferDescriptorEiPN4aidl7android8hardware8graphics9allocator16AllocationResultE(
        snap, &descriptor, 1, &res);
    if (rc != 0 || !res.buf_begin || res.buf_end <= res.buf_begin) {
        if (res.buf_begin) {
            for (SnapNativeHandle *nh = res.buf_begin; nh < res.buf_end; ++nh) {
                for (int32_t *fd = nh->fds_begin; fd && fd < nh->fds_end; ++fd) {
                    if (*fd >= 0) close(*fd);
                }
                cxx_delete(nh->fds_begin);
                cxx_delete(nh->ints_begin);
            }
            cxx_delete(res.buf_begin);
        }
        return rc ? rc : -1;
    }

    SnapNativeHandle &nh = res.buf_begin[0];
    int nfds = nh.fds_begin ? static_cast<int>(nh.fds_end - nh.fds_begin) : 0;
    int nints = nh.ints_begin ? static_cast<int>(nh.ints_end - nh.ints_begin) : 0;
    native_handle_t *h = static_cast<native_handle_t *>(
        malloc(sizeof(native_handle_t) + static_cast<size_t>(nfds + nints) * sizeof(int)));
    if (!h) {
        for (int i = 0; i < nfds; i++) {
            if (nh.fds_begin[i] >= 0) close(nh.fds_begin[i]);
        }
        cxx_delete(nh.fds_begin);
        cxx_delete(nh.ints_begin);
        cxx_delete(res.buf_begin);
        return -1;
    }
    h->version = static_cast<int>(sizeof(native_handle_t));
    h->numFds = nfds;
    h->numInts = nints;
    for (int i = 0; i < nfds; i++) h->data[i] = nh.fds_begin[i];
    for (int i = 0; i < nints; i++) h->data[nfds + i] = nh.ints_begin[i];
    cxx_delete(nh.fds_begin);
    cxx_delete(nh.ints_begin);
    cxx_delete(res.buf_begin);

    rc = _ZN7gralloc17GrallocSnapHelper6ImportEP13native_handle(snap, h);
    if (rc != 0) {
        for (int i = 0; i < nfds; i++) {
            if (h->data[i] >= 0) close(h->data[i]);
        }
        free(h);
        return rc;
    }
    *handle = h;
    return 0;
}

extern "C" int gr_alloc(int width, int height, int format, uint64_t usage, const native_handle_t **handle)
{
    gralloc::BufferDescriptor descriptor;
    descriptor.width_ = width;
    descriptor.height_ = height;
    descriptor.format_ = format;
    descriptor.usage_ = usage;
    if (format == HAL_PIXEL_FORMAT_BLOB) {
        return snap_alloc(descriptor, handle);
    }
    gralloc::BufferManager *manager = gralloc::BufferManager::GetInstance();
    return manager ? manager->AllocateBuffer(descriptor, handle, 0, false) : -1;
}

extern "C" int gr_free(const native_handle_t *handle)
{
    if (!handle) return 0;
    void *snap = _ZN7gralloc17GrallocSnapHelper11GetInstanceEv();
    native_handle_t *mh = const_cast<native_handle_t *>(handle);
    if (snap && _ZN7gralloc17GrallocSnapHelper16IsBufferImportedEP13native_handle(snap, mh)) {
        return _ZN7gralloc17GrallocSnapHelper4FreeEP13native_handle(snap, mh);
    }
    return gralloc::BufferManager::GetInstance()->ReleaseBuffer(priv(handle));
}

extern "C" int gr_lock(const native_handle_t *handle, uint64_t usage)
{
    void *snap = _ZN7gralloc17GrallocSnapHelper11GetInstanceEv();
    native_handle_t *mh = const_cast<native_handle_t *>(handle);
    if (snap && _ZN7gralloc17GrallocSnapHelper16IsBufferImportedEP13native_handle(snap, mh)) {
        SnapCropRect rect = {0, 0, 0, 0};
        uint64_t base = 0;
        return _ZN7gralloc17GrallocSnapHelper4LockEP13native_handlem15CropRectangle_tiPm(
            snap, mh, usage, rect, -1, &base);
    }
    return gralloc::BufferManager::GetInstance()->LockBuffer(priv(handle), usage);
}

extern "C" int gr_unlock(const native_handle_t *handle)
{
    void *snap = _ZN7gralloc17GrallocSnapHelper11GetInstanceEv();
    native_handle_t *mh = const_cast<native_handle_t *>(handle);
    if (snap && _ZN7gralloc17GrallocSnapHelper16IsBufferImportedEP13native_handle(snap, mh)) {
        return _ZN7gralloc17GrallocSnapHelper6UnlockEP13native_handlePv(snap, mh, nullptr);
    }
    return gralloc::BufferManager::GetInstance()->UnlockBuffer(priv(handle));
}

extern "C" int gr_ycbcr(const native_handle_t *handle, struct android_ycbcr *out)
{
    android_ycbcr planes[2] = {};
    int rc = gralloc::GetYUVPlaneInfo(priv(handle), planes);
    *out = planes[0];
    return rc;
}
