/* The shape of one small control on the panel, as characters -- to see which way up a
 * label or an icon of the user interface is drawn without taking a screenshot.
 * Root only, like fbstat.  The rectangle is limited to 240 x 240 panel pixels: this is for
 * a control, not for the camera's picture.
 *
 * usage: fbglyph X Y W H [STEP]
 *   Prints the rectangle with one character for STEP x STEP pixels (default 3): '#' where
 *   the cell is nearer to the rectangle's brightest value than to its darkest, '.' else.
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

#define LIMIT 240

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: fbglyph X Y W H [STEP]\n");
        return 2;
    }
    int x = atoi(argv[1]), y = atoi(argv[2]), w = atoi(argv[3]), h = atoi(argv[4]), step = argc > 5 ? atoi(argv[5]) : 3;
    if (w < 1 || h < 1 || w > LIMIT || h > LIMIT || step < 1) {
        fprintf(stderr, "a rectangle of at most %d x %d pixels\n", LIMIT, LIMIT);
        return 2;
    }
    int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror("/dev/dri/card0"); return 1; }
    struct drm_set_client_cap sc = {.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES, .value = 1};
    ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &sc);
    struct drm_mode_get_plane_res pr = {0};
    uint32_t planes[64] = {0};
    if (ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) { perror("planes"); return 1; }
    if (pr.count_planes > 64) pr.count_planes = 64;
    pr.plane_id_ptr = (uintptr_t)planes;
    if (ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) { perror("planes"); return 1; }
    for (uint32_t i = 0; i < pr.count_planes; i++) {
        struct drm_mode_get_plane p = {.plane_id = planes[i]};
        if (ioctl(fd, DRM_IOCTL_MODE_GETPLANE, &p) || !p.fb_id) continue;
        struct drm_mode_fb_cmd fb = {.fb_id = p.fb_id};
        if (ioctl(fd, DRM_IOCTL_MODE_GETFB, &fb) || !fb.handle || fb.bpp != 32) continue;
        if (x < 0 || y < 0 || x + w > (int)fb.width || y + h > (int)fb.height) {
            fprintf(stderr, "the rectangle does not fit %u x %u\n", fb.width, fb.height);
            return 2;
        }
        struct drm_mode_map_dumb map = {.handle = fb.handle};
        if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) { perror("map"); return 1; }
        size_t size = (size_t)fb.pitch * fb.height;
        const uint8_t *p8 = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, map.offset);
        if (p8 == MAP_FAILED) { perror("mmap"); return 1; }
        int cols = w / step, rows = h / step;
        static double cell[LIMIT][LIMIT];
        double lo = 255, hi = 0;
        for (int r = 0; r < rows; r++) {
            for (int c = 0; c < cols; c++) {
                unsigned sum = 0;
                for (int dy = 0; dy < step; dy++) {
                    const uint8_t *q = p8 + (size_t)(y + r * step + dy) * fb.pitch + (size_t)(x + c * step) * 4;
                    for (int dx = 0; dx < step; dx++, q += 4) {
                        sum += (q[0] * 29u + q[1] * 150u + q[2] * 77u) >> 8;
                    }
                }
                cell[r][c] = (double)sum / (step * step);
                if (cell[r][c] < lo) lo = cell[r][c];
                if (cell[r][c] > hi) hi = cell[r][c];
            }
        }
        printf("rectangle %d,%d %d x %d, one character for %d x %d pixels; brightness %.0f..%.0f\n", x, y, w, h, step, step, lo, hi);
        for (int r = 0; r < rows; r++) {
            for (int c = 0; c < cols; c++) {
                putchar(cell[r][c] - lo > (hi - lo) / 2 ? '#' : '.');
            }
            putchar('\n');
        }
        munmap((void *)p8, size);
        return 0;
    }
    fprintf(stderr, "no readable frame buffer on a plane\n");
    return 2;
}
