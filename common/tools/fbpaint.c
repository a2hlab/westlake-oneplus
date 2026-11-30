/* Paint a test pattern straight into the buffer the display controller is scanning out.
 *
 *   fbpaint save FILE              copy the buffer to FILE
 *   fbpaint restore FILE           write FILE back
 *   fbpaint fill RRGGBB            one colour
 *   fbpaint lr RRGGBB RRGGBB       left half, right half
 *   fbpaint tb RRGGBB RRGGBB       top half, bottom half
 *   fbpaint check RRGGBB [RRGGBB]  count the pixels that are not the first colour (lr/tb
 *                                  need the second colour too: "check lr A B", "check tb A B")
 *   fbpaint info                   only print which buffer is on the screen
 *
 * Root only: DRM_IOCTL_MODE_GETFB hands the GEM handle to CAP_SYS_ADMIN, and the buffer is
 * mapped through the display driver's dumb-buffer interface, like fbdump does.  The CPU
 * cache is cleaned over the buffer after writing, so the pixels are in memory when the
 * display controller reads them.
 *
 * Meant for a screen that nobody draws to (display reported off, panel still powered): the
 * picture stays until the system draws its next frame.  With the backlight at 0 nothing of
 * it is visible.  Used on the N30 to check, through the in-cell touch sensor's raw
 * capacitance map, whether the liquid crystal follows the buffer
 * (ports/larry/tools/tp_picture.py).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

static void cache_clean(void *p, size_t n)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = 4u << ((ctr >> 16) & 0xf);
    uintptr_t a = (uintptr_t)p & ~(line - 1), e = (uintptr_t)p + n;
    for (; a < e; a += line) {
        __asm__ volatile("dc cvac, %0" : : "r"(a) : "memory");
    }
    __asm__ volatile("dsb ish" : : : "memory");
}

/* The framebuffer on the first plane that has one. */
static int scanout_fb(int fd, struct drm_mode_fb_cmd *fb)
{
    struct drm_set_client_cap cap = {.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES, .value = 1};
    ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &cap);
    struct drm_mode_get_plane_res pr = {0};
    uint32_t planes[64] = {0};
    if (ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) || pr.count_planes == 0) {
        return -1;
    }
    if (pr.count_planes > 64) {
        pr.count_planes = 64;
    }
    pr.plane_id_ptr = (uintptr_t)planes;
    if (ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) {
        return -1;
    }
    for (uint32_t i = 0; i < pr.count_planes; i++) {
        struct drm_mode_get_plane p = {.plane_id = planes[i]};
        if (ioctl(fd, DRM_IOCTL_MODE_GETPLANE, &p) || p.fb_id == 0) {
            continue;
        }
        memset(fb, 0, sizeof(*fb));
        fb->fb_id = p.fb_id;
        if (ioctl(fd, DRM_IOCTL_MODE_GETFB, fb) == 0 && fb->handle != 0) {
            return 0;
        }
    }
    return -1;
}

static int colour(const char *text, uint32_t *out)
{
    char *end;
    unsigned long v = strtoul(text, &end, 16);
    if (*text == 0 || *end != 0 || v > 0xffffff) {
        return -1;
    }
    /* bytes in memory: R G B A (the composer's buffers are RGBA8888) */
    *out = (uint32_t)((v >> 16) & 0xff) | (uint32_t)(v & 0xff00) | (uint32_t)((v & 0xff) << 16) | 0xff000000u;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: fbpaint save|restore FILE | fill C | lr A B | tb A B | check [lr|tb] A [B] | info\n");
        return 2;
    }
    const char *op = argv[1];
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror("/dev/dri/card0");
        return 1;
    }
    struct drm_mode_fb_cmd fb;
    if (scanout_fb(fd, &fb) != 0) {
        fprintf(stderr, "fbpaint: no framebuffer on any plane\n");
        return 1;
    }
    printf("fb %u %ux%u pitch %u bpp %u\n", fb.fb_id, fb.width, fb.height, fb.pitch, fb.bpp);
    if (strcmp(op, "info") == 0) {
        return 0;
    }
    if (fb.bpp != 32) {
        fprintf(stderr, "fbpaint: only 32 bit buffers\n");
        return 1;
    }
    struct drm_mode_map_dumb map = {.handle = fb.handle};
    if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) {
        perror("map_dumb");
        return 1;
    }
    size_t size = (size_t)fb.pitch * fb.height;
    uint8_t *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, map.offset);
    if (p == MAP_FAILED) {
        perror("mmap");
        return 1;
    }

    if (strcmp(op, "save") == 0 && argc == 3) {
        int out = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (out < 0 || write(out, p, size) != (ssize_t)size) {
            perror(argv[2]);
            return 1;
        }
        close(out);
        printf("saved %zu bytes\n", size);
        return 0;
    }
    if (strcmp(op, "restore") == 0 && argc == 3) {
        int in = open(argv[2], O_RDONLY | O_CLOEXEC);
        size_t off = 0;
        while (in >= 0 && off < size) {
            ssize_t n = read(in, p + off, size - off);
            if (n <= 0) {
                break;
            }
            off += (size_t)n;
        }
        if (off != size) {
            fprintf(stderr, "fbpaint: %s does not hold %zu bytes\n", argv[2], size);
            return 1;
        }
        cache_clean(p, size);
        printf("restored %zu bytes\n", size);
        return 0;
    }

    int checking = strcmp(op, "check") == 0;
    const char *shape = checking ? argv[2] : op;
    char **cols = argv + (checking ? 3 : 2);
    int ncols = argc - (checking ? 3 : 2);
    if (checking && strcmp(shape, "lr") != 0 && strcmp(shape, "tb") != 0) {
        shape = "fill";
        cols = argv + 2;
        ncols = argc - 2;
    }
    uint32_t a = 0, b = 0;
    int split = strcmp(shape, "fill") != 0;
    if ((strcmp(shape, "fill") && strcmp(shape, "lr") && strcmp(shape, "tb")) || ncols != (split ? 2 : 1) ||
        colour(cols[0], &a) != 0 || (split && colour(cols[1], &b) != 0)) {
        fprintf(stderr, "fbpaint: bad arguments\n");
        return 2;
    }
    if (!split) {
        b = a;
    }
    int vertical = strcmp(shape, "tb") == 0;
    unsigned long wrong = 0;
    for (uint32_t y = 0; y < fb.height; y++) {
        uint32_t *row = (uint32_t *)(p + (size_t)y * fb.pitch);
        for (uint32_t x = 0; x < fb.width; x++) {
            uint32_t want = vertical ? (y < fb.height / 2 ? a : b) : (x < fb.width / 2 ? a : b);
            if (checking) {
                wrong += (row[x] & 0x00ffffffu) != (want & 0x00ffffffu);
            } else {
                row[x] = want;
            }
        }
    }
    if (checking) {
        printf("%lu of %lu pixels differ from the pattern\n", wrong, (unsigned long)fb.width * fb.height);
        return wrong ? 3 : 0;
    }
    cache_clean(p, size);
    printf("painted %s\n", shape);
    return 0;
}
