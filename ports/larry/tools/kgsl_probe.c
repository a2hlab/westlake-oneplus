/* Open the Adreno KGSL device (this powers the GPU up and loads its firmware)
 * and print what the kernel driver reports.  Root only; touches nothing else. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

struct kgsl_devinfo {
    unsigned int device_id, chip_id, mmu_enabled;
    unsigned long gmem_gpubaseaddr;
    unsigned int gpu_id;
    unsigned long gmem_sizebytes;
};
struct kgsl_device_getproperty { unsigned int type; void *value; unsigned long sizebytes; };
struct kgsl_drawctxt_create { unsigned int flags, drawctxt_id; };
struct kgsl_drawctxt_destroy { unsigned int drawctxt_id; };
#define KGSL_IOC 0x09
#define IOCTL_KGSL_DEVICE_GETPROPERTY _IOWR(KGSL_IOC, 0x2, struct kgsl_device_getproperty)
#define IOCTL_KGSL_DRAWCTXT_CREATE _IOWR(KGSL_IOC, 0x13, struct kgsl_drawctxt_create)
#define IOCTL_KGSL_DRAWCTXT_DESTROY _IOW(KGSL_IOC, 0x14, struct kgsl_drawctxt_destroy)

int main(void)
{
    int fd = open("/dev/kgsl-3d0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { printf("open /dev/kgsl-3d0: %s\n", strerror(errno)); return 1; }
    struct kgsl_devinfo info = {0};
    struct kgsl_device_getproperty prop = { 1 /* KGSL_PROP_DEVICE_INFO */, &info, sizeof(info) };
    if (ioctl(fd, IOCTL_KGSL_DEVICE_GETPROPERTY, &prop))
        printf("DEVICE_INFO: %s\n", strerror(errno));
    else
        printf("device_id %u chip_id 0x%08x mmu %u gpu_id %u gmem 0x%lx+0x%lx\n", info.device_id,
               info.chip_id, info.mmu_enabled, info.gpu_id, info.gmem_gpubaseaddr, info.gmem_sizebytes);
    /* PREAMBLE | NO_GMEM_ALLOC | PER_CONTEXT_TS | USER_GENERATED_TS: what Mesa asks for */
    struct kgsl_drawctxt_create ctx = { 0x00000040 | 0x00000001 | 0x00000008 | 0x00000004 | 0x00000002, 0 };
    if (ioctl(fd, IOCTL_KGSL_DRAWCTXT_CREATE, &ctx))
        printf("DRAWCTXT_CREATE: %s\n", strerror(errno));
    else {
        printf("draw context %u created\n", ctx.drawctxt_id);
        struct kgsl_drawctxt_destroy d = { ctx.drawctxt_id };
        ioctl(fd, IOCTL_KGSL_DRAWCTXT_DESTROY, &d);
    }
    close(fd);
    return 0;
}
