/* What does this kernel's KGSL do with allocation flags the GPU cannot honour?
 *
 * Turnip probes "cached + IO-coherent" memory by allocating a page with
 * KGSL_MEMFLAGS_IOCOHERENT and treating success as support. This prints the
 * flags the kernel echoes back: if IOCOHERENT is missing there, the kernel
 * dropped it silently and CPU-cached mappings are NOT coherent with the GPU
 * (the reason for the upstream fix 7395ae7494de backported in this port).
 *
 *   kgsl_memflags          (opens /dev/kgsl-3d0, allocates and frees two pages)
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/types.h>

/* from the kernel's msm_kgsl.h */
#define KGSL_CACHEMODE_SHIFT 26
#define KGSL_CACHEMODE_MASK 0x0C000000U
#define KGSL_CACHEMODE_WRITEBACK 3
#define KGSL_MEMFLAGS_USE_CPU_MAP (1ULL << 28)
#define KGSL_MEMFLAGS_IOCOHERENT (1ULL << 31)
#define KGSL_IOC_TYPE 0x09
struct kgsl_gpumem_alloc_id {
    unsigned int id;
    unsigned int flags;
    __kernel_size_t size;
    __kernel_size_t mmapsize;
    unsigned long gpuaddr;
    unsigned long __pad[2];
};
struct kgsl_gpumem_free_id {
    unsigned int id;
    unsigned int __pad;
};
#define IOCTL_KGSL_GPUMEM_ALLOC_ID _IOWR(KGSL_IOC_TYPE, 0x34, struct kgsl_gpumem_alloc_id)
#define IOCTL_KGSL_GPUMEM_FREE_ID _IOWR(KGSL_IOC_TYPE, 0x35, struct kgsl_gpumem_free_id)

static void probe(int fd, const char *what, unsigned int flags)
{
    struct kgsl_gpumem_alloc_id a = { .flags = flags, .size = 0x1000 };
    if (ioctl(fd, IOCTL_KGSL_GPUMEM_ALLOC_ID, &a)) {
        printf("%-38s requested 0x%08x -> ioctl failed: %s\n", what, flags, strerror(errno));
        return;
    }
    printf("%-38s requested 0x%08x -> granted 0x%08x: %s (cache mode %u)\n", what, flags, a.flags,
           (a.flags & flags) == flags ? "all requested bits kept" : "REQUESTED BITS DROPPED",
           (a.flags & KGSL_CACHEMODE_MASK) >> KGSL_CACHEMODE_SHIFT);
    struct kgsl_gpumem_free_id f = { .id = a.id };
    ioctl(fd, IOCTL_KGSL_GPUMEM_FREE_ID, &f);
}

int main(void)
{
    int fd = open("/dev/kgsl-3d0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { printf("open /dev/kgsl-3d0: %s\n", strerror(errno)); return 1; }
    probe(fd, "USE_CPU_MAP", (unsigned int)KGSL_MEMFLAGS_USE_CPU_MAP);
    probe(fd, "IOCOHERENT | cache mode WRITEBACK", (unsigned int)KGSL_MEMFLAGS_IOCOHERENT |
                                                   (KGSL_CACHEMODE_WRITEBACK << KGSL_CACHEMODE_SHIFT));
    probe(fd, "cache mode WRITEBACK", KGSL_CACHEMODE_WRITEBACK << KGSL_CACHEMODE_SHIFT);
    close(fd);
    return 0;
}
