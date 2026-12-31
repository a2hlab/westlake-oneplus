/*
 * LD_PRELOAD shim for CMF Phone 1 (tetris / MT6878) MediaTek ISP7SP camera HAL.
 *
 * MediaTek's in-process IACameraProvider normally expects Android's binder
 * IAllocator/default service and wraps client native_handles via
 * IGraphicImageBufferHeap::create. Because tetris-camd runs inside the Android
 * chroot without Android's servicemanager or gralloc allocator daemon, this shim:
 *   1. Returns NULL from AServiceManager_{check,waitFor}Service so optional
 *      binder lookups never block.
 *   2. Bypasses GrallocAllocatorAidlV1::Allocator's fatal abort on NULL binder.
 *   3. Answers GrallocHelperAidlV1Imp::query(GrallocRequest*, GrallocStaticInfo*)
 *      directly for NV21/YCbCr_420_888 and BLOB formats with 64-byte stride alignment.
 *   4. Unwraps tetris-camd's tagged native_handle inside
 *      IGraphicImageBufferHeap::create and returns the pre-allocated
 *      IIonImageBufferHeap shared_ptr directly to MediaTek's pipeline.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <new>

struct mtk_shim_handle {
    int version;
    int numFds;
    int numInts;
    int data[8];
    uint64_t magic;
    void *raw_ptr;
    void *ctrl_ptr;
};
static constexpr uint64_t SHIM_MAGIC = 0x5445545249534341ULL;

struct RawSharedPtr {
    void *ptr = nullptr;
    void *ctrl = nullptr;
    RawSharedPtr() = default;
    ~RawSharedPtr() {}
};

static int g_min_log_prio = 6; /* ERROR by default; TETRIS_CAM_HAL_LOG=1 lowers to WARN */

__attribute__((constructor))
static void init_shim_log(void) {
    const char *env = getenv("TETRIS_CAM_HAL_LOG");
    if (env && env[0] == '1') {
        g_min_log_prio = 5;
    }
}

static void add_shared_ref(void *ctrl) {
    if (!ctrl) return;
    auto *owners = reinterpret_cast<std::atomic<long> *>(reinterpret_cast<char *>(ctrl) + 8);
    owners->fetch_add(1, std::memory_order_relaxed);
}

extern "C" __attribute__((visibility("default")))
int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    if (prio >= g_min_log_prio) {
        fprintf(stderr, "[%d/%s] ", prio, tag ? tag : "?");
        va_list ap;
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
        fprintf(stderr, "\n");
    }
    return 0;
}

extern "C" __attribute__((visibility("default")))
void *AServiceManager_waitForService(const char *instance) {
    (void)instance;
    return nullptr;
}

extern "C" __attribute__((visibility("default")))
void *AServiceManager_checkService(const char *instance) {
    (void)instance;
    return nullptr;
}

extern "C" __attribute__((visibility("default")))
void _ZN5NSCam22GrallocAllocatorAidlV19AllocatorC2ERKNS_19GrallocMapperAidlV16MapperE(
    void *self, const void *mapper) {
    void **p = reinterpret_cast<void **>(self);
    p[0] = const_cast<void *>(mapper);
    p[1] = nullptr;
    p[2] = nullptr;
}

extern "C" __attribute__((visibility("default")))
void _ZN5NSCam22GrallocAllocatorAidlV19AllocatorC1ERKNS_19GrallocMapperAidlV16MapperE(
    void *self, const void *mapper) {
    _ZN5NSCam22GrallocAllocatorAidlV19AllocatorC2ERKNS_19GrallocMapperAidlV16MapperE(self, mapper);
}

struct MGrallocRequest {
    int32_t usage;
    int32_t format;
    uint32_t widthInPixels;
    uint32_t heightInPixels;
};

struct MPlane {
    size_t sizeInBytes;
    size_t rowStrideInBytes;
};

struct MPlaneVec {
    MPlane *begin;
    MPlane *end;
    MPlane *cap;
};

struct MGrallocStaticInfo {
    int32_t format;
    uint32_t widthInPixels;
    uint32_t heightInPixels;
    uint32_t pad;
    MPlaneVec planes;
    uint8_t isAFBC;
};
static_assert(offsetof(MGrallocStaticInfo, planes) == 0x10, "planes offset");
static_assert(offsetof(MGrallocStaticInfo, isAFBC) == 0x28, "isAFBC offset");

static inline size_t align64(size_t v) { return (v + 63) & ~(size_t)63; }

static void set_planes(MPlaneVec *v, const MPlane *src, size_t n) {
    if (v->begin) ::operator delete(v->begin);
    MPlane *p = static_cast<MPlane *>(::operator new(n * sizeof(MPlane)));
    for (size_t i = 0; i < n; i++) p[i] = src[i];
    v->begin = p;
    v->end = p + n;
    v->cap = p + n;
}

extern "C" __attribute__((visibility("default")))
int _ZNK13GrallocAidlV122GrallocHelperAidlV1Imp5queryEPKN4mcam14GrallocRequestEPNS1_17GrallocStaticInfoEb(
    const void *self, const MGrallocRequest *req, MGrallocStaticInfo *info, bool bRequery)
{
    (void)self;
    (void)bRequery;
    if (!req || !info) return -22;
    uint32_t w = req->widthInPixels;
    uint32_t h = req->heightInPixels;
    int32_t fmt = req->format;
    info->widthInPixels = w;
    info->heightInPixels = h;
    info->isAFBC = 0;
    if (fmt == 0x23 /* YCbCr_420_888 */ || fmt == 0x22 /* IMPL_DEF */ || fmt == 0x11 /* NV21 */) {
        size_t stride = align64(w);
        info->format = 0x11; /* HAL_PIXEL_FORMAT_YCrCb_420_SP (NV21) */
        MPlane pl[2] = { {stride * h, stride}, {stride * (h / 2), stride} };
        set_planes(&info->planes, pl, 2);
    } else if (fmt == 0x21 /* BLOB */) {
        info->format = 0x21;
        MPlane pl[1] = { {(size_t)w * (size_t)h, (size_t)w} };
        set_planes(&info->planes, pl, 1);
    } else {
        size_t bpp = (fmt == 0x20 || fmt == 0x25) ? 2 : 4;
        size_t stride = align64((size_t)w * bpp);
        info->format = fmt;
        MPlane pl[1] = { {stride * h, stride} };
        set_planes(&info->planes, pl, 1);
    }
    return 0;
}

extern "C" __attribute__((visibility("default")))
int _ZNK13GrallocAidlV122GrallocHelperAidlV1Imp5queryEPK13native_handlePN4mcam17GrallocStaticInfoEPN5NSCam18GrallocDynamicInfoE(
    const void *self, const void *handle, MGrallocStaticInfo *sinfo, void *dinfo)
{
    (void)self;
    (void)handle;
    (void)sinfo;
    (void)dinfo;
    return 0;
}

extern "C" __attribute__((visibility("default")))
RawSharedPtr _ZN5NSCam23IGraphicImageBufferHeap6createEPKcjNS_5MSizeEiPPK13native_handleiiiNS_7SecTypeENSt3__110shared_ptrINS_10IIonDeviceEEENSA_IN4mcam7android21AppBufferHandleHolderEEEj(
    const char *caller, uint32_t usage, uint64_t msize, int format,
    const void **buffer, int acq_fence, int rel_fence, int stride,
    int secType, void *ionDev, void *holder, uint32_t rotation)
{
    (void)caller; (void)usage; (void)msize; (void)format;
    (void)acq_fence; (void)rel_fence; (void)stride; (void)secType;
    (void)ionDev; (void)holder; (void)rotation;
    RawSharedPtr out;
    if (buffer && *buffer) {
        const auto *h = reinterpret_cast<const mtk_shim_handle *>(*buffer);
        if (h->magic == SHIM_MAGIC && h->raw_ptr && h->ctrl_ptr) {
            out.ptr = h->raw_ptr;
            out.ctrl = h->ctrl_ptr;
            add_shared_ref(out.ctrl);
            return out;
        }
    }
    fprintf(stderr, "cam_heap_shim: unexpected buffer handle\n");
    return out;
}
