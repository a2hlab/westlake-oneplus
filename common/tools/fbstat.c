/* Statistics of what the display controller is scanning out right now -- numbers about the
 * picture on the panel without taking the picture off the phone.
 * Root only: DRM_IOCTL_MODE_GETFB hands out the GEM handle to CAP_SYS_ADMIN.
 *
 * usage: fbstat [X Y W H [REPEAT_AFTER_MS]]
 *   The rectangle is in panel pixels; default: the whole panel.  For every frame buffer on
 *   a plane it prints the mean of red, green and blue, the range and mean of the
 *   brightness, and the mean brightness of a 4 x 3 grid of cells.  With REPEAT_AFTER_MS it
 *   reads a second time after that long and says in how many of 192 small cells (12 x 16)
 *   the mean brightness moved by more than 2: a moving picture changes, a still one does not.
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

#define CX 12
#define CY 16

struct stats {
    double r, g, b, mean;
    unsigned lo, hi;
    double grid[3][4];
    double cells[CY][CX];
};

/* 32 bits a pixel, blue first (XRGB8888 as little-endian bytes) */
static void measure(const uint8_t *p, uint32_t pitch, int x0, int y0, int w, int h, struct stats *s)
{
    memset(s, 0, sizeof(*s));
    s->lo = 255;
    double grid_n[3][4] = {{0}}, cell_n[CY][CX] = {{0}};
    unsigned long long r = 0, g = 0, b = 0, sum = 0;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = p + (size_t)(y0 + y) * pitch + (size_t)x0 * 4;
        int gy = y * 3 / h, cy = y * CY / h;
        for (int x = 0; x < w; x++) {
            unsigned bb = row[4 * x], gg = row[4 * x + 1], rr = row[4 * x + 2];
            unsigned v = (rr * 77 + gg * 150 + bb * 29) >> 8;
            r += rr; g += gg; b += bb; sum += v;
            if (v < s->lo) s->lo = v;
            if (v > s->hi) s->hi = v;
            int gx = x * 4 / w, cx = x * CX / w;
            s->grid[gy][gx] += v; grid_n[gy][gx]++;
            s->cells[cy][cx] += v; cell_n[cy][cx]++;
        }
    }
    double n = (double)w * h;
    s->r = r / n; s->g = g / n; s->b = b / n; s->mean = sum / n;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 4; j++) s->grid[i][j] /= grid_n[i][j] ? grid_n[i][j] : 1;
    for (int i = 0; i < CY; i++) for (int j = 0; j < CX; j++) s->cells[i][j] /= cell_n[i][j] ? cell_n[i][j] : 1;
}

static void print(const struct stats *s)
{
    printf("  mean red %.1f green %.1f blue %.1f; brightness %u..%u mean %.1f\n", s->r, s->g, s->b, s->lo, s->hi, s->mean);
    for (int i = 0; i < 3; i++) {
        printf("  grid row %d: %6.1f %6.1f %6.1f %6.1f\n", i, s->grid[i][0], s->grid[i][1], s->grid[i][2], s->grid[i][3]);
    }
}

int main(int argc, char **argv)
{
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("/dev/dri/card0"); return 1; }
    struct drm_set_client_cap sc = {.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES, .value = 1};
    ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &sc);
    struct drm_mode_get_plane_res pr = {0};
    uint32_t planes[64] = {0}, fbs[64];
    int nfb = 0;
    if (ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) { perror("planes"); return 1; }
    if (pr.count_planes > 64) pr.count_planes = 64;
    pr.plane_id_ptr = (uintptr_t)planes;
    if (ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) { perror("planes"); return 1; }
    for (uint32_t i = 0; i < pr.count_planes; i++) {
        struct drm_mode_get_plane p = {.plane_id = planes[i]};
        if (!ioctl(fd, DRM_IOCTL_MODE_GETPLANE, &p) && p.fb_id) {
            int seen = 0;
            for (int k = 0; k < nfb; k++) if (fbs[k] == p.fb_id) seen = 1;
            printf("plane %u shows frame buffer %u\n", p.plane_id, p.fb_id);
            if (!seen && nfb < 64) fbs[nfb++] = p.fb_id;
        }
    }
    int done = 0;
    for (int k = 0; k < nfb; k++) {
        struct drm_mode_fb_cmd fb = {.fb_id = fbs[k]};
        if (ioctl(fd, DRM_IOCTL_MODE_GETFB, &fb)) { printf("frame buffer %u: %s\n", fbs[k], strerror(errno)); continue; }
        printf("frame buffer %u: %u x %u, %u bits a pixel\n", fb.fb_id, fb.width, fb.height, fb.bpp);
        if (!fb.handle || fb.bpp != 32) { printf("  not readable as 32-bit pixels\n"); continue; }
        struct drm_mode_map_dumb map = {.handle = fb.handle};
        if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) { printf("  cannot map: %s\n", strerror(errno)); continue; }
        size_t size = (size_t)fb.pitch * fb.height;
        const uint8_t *p = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, map.offset);
        if (p == MAP_FAILED) { printf("  cannot map: %s\n", strerror(errno)); continue; }
        int x = argc > 4 ? atoi(argv[1]) : 0, y = argc > 4 ? atoi(argv[2]) : 0;
        int w = argc > 4 ? atoi(argv[3]) : (int)fb.width, h = argc > 4 ? atoi(argv[4]) : (int)fb.height;
        if (x < 0 || y < 0 || w < 1 || h < 1 || x + w > (int)fb.width || y + h > (int)fb.height) {
            printf("  the rectangle does not fit\n");
            munmap((void *)p, size);
            continue;
        }
        printf("  rectangle %d,%d %d x %d\n", x, y, w, h);
        static struct stats a, b;
        measure(p, fb.pitch, x, y, w, h, &a);
        print(&a);
        if (argc > 5) {
            usleep((useconds_t)atoi(argv[5]) * 1000);
            measure(p, fb.pitch, x, y, w, h, &b);
            int moved = 0;
            for (int i = 0; i < CY; i++) for (int j = 0; j < CX; j++) {
                double d = a.cells[i][j] - b.cells[i][j];
                moved += d > 2 || d < -2;
            }
            printf("  after %s ms: mean brightness %.1f; %d of %d cells changed\n", argv[5], b.mean, moved, CX * CY);
        }
        munmap((void *)p, size);
        done = 1;
    }
    return done ? 0 : 2;
}
