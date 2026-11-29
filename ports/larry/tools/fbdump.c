/* Dump what the display controller is scanning out right now.
 * Root only: DRM_IOCTL_MODE_GETFB hands out the GEM handle to CAP_SYS_ADMIN.
 * usage: fbdump [/dev/dri/card0] > frame.raw   (header line on stderr) */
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

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) { perror(path); return 1; }
    struct drm_mode_card_res res = {0};
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) { perror("resources"); return 1; }
    uint32_t crtcs[16] = {0};
    res.count_fbs = res.count_connectors = res.count_encoders = 0;
    if (res.count_crtcs > 16) res.count_crtcs = 16;
    res.crtc_id_ptr = (uintptr_t)crtcs;
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) { perror("crtcs"); return 1; }
    int done = 0;
    /* legacy CRTC view first, then every plane (atomic drivers keep fb on the plane) */
    uint32_t fbs[64]; int nfb = 0;
    for (uint32_t i = 0; i < res.count_crtcs; i++) {
        struct drm_mode_crtc c = {.crtc_id = crtcs[i]};
        if (!ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c)) {
            fprintf(stderr, "crtc %u fb %u mode_valid %u %ux%u\n", c.crtc_id, c.fb_id, c.mode_valid, c.mode.hdisplay, c.mode.vdisplay);
            if (c.fb_id && nfb < 64) fbs[nfb++] = c.fb_id;
        }
    }
    uint64_t cap = 1;
    struct drm_set_client_cap sc = {.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES, .value = 1};
    ioctl(fd, DRM_IOCTL_SET_CLIENT_CAP, &sc); (void)cap;
    struct drm_mode_get_plane_res pr = {0};
    uint32_t planes[64] = {0};
    if (!ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) && pr.count_planes) {
        if (pr.count_planes > 64) pr.count_planes = 64;
        pr.plane_id_ptr = (uintptr_t)planes;
        if (!ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) {
            for (uint32_t i = 0; i < pr.count_planes; i++) {
                struct drm_mode_get_plane p = {.plane_id = planes[i]};
                if (!ioctl(fd, DRM_IOCTL_MODE_GETPLANE, &p) && p.fb_id) {
                    fprintf(stderr, "plane %u crtc %u fb %u\n", p.plane_id, p.crtc_id, p.fb_id);
                    int seen = 0; for (int k = 0; k < nfb; k++) if (fbs[k] == p.fb_id) seen = 1;
                    if (!seen && nfb < 64) fbs[nfb++] = p.fb_id;
                }
            }
        }
    }
    const char *want = getenv("FB");
    for (int k = 0; k < nfb && !done; k++) {
        if (want && (uint32_t)atoi(want) != fbs[k]) continue;
        struct drm_mode_fb_cmd fb = {.fb_id = fbs[k]};
        if (ioctl(fd, DRM_IOCTL_MODE_GETFB, &fb)) { fprintf(stderr, "getfb %u: %s\n", fbs[k], strerror(errno)); continue; }
        fprintf(stderr, "fb %u %ux%u pitch %u bpp %u depth %u handle %u\n", fb.fb_id, fb.width, fb.height, fb.pitch, fb.bpp, fb.depth, fb.handle);
        if (!fb.handle) continue;
        struct drm_mode_map_dumb map = {.handle = fb.handle};
        if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) { fprintf(stderr, "map_dumb: %s\n", strerror(errno)); continue; }
        size_t size = (size_t)fb.pitch * fb.height;
        void *p = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, map.offset);
        if (p == MAP_FAILED) { fprintf(stderr, "mmap: %s\n", strerror(errno)); continue; }
        fprintf(stderr, "DUMP %u %u %u %u\n", fb.width, fb.height, fb.pitch, fb.bpp);
        size_t off = 0;
        while (off < size) { ssize_t n = write(1, (char *)p + off, size - off); if (n <= 0) break; off += n; }
        munmap(p, size);
        done = 1;
    }
    return done ? 0 : 2;
}
