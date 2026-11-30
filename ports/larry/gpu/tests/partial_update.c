/* Buffer age and partial redraw through the OpenHarmony window path.
 *
 *   partial_update --libs DIR [--size WxH] [--frames N]
 *
 * A compositor that repaints only the changed part of the screen relies on:
 *   1. eglQuerySurface(EGL_BUFFER_AGE_KHR) telling the truth: how many frames
 *      ago the buffer it is about to draw into was last presented (0 = never);
 *   2. everything it does not repaint staying in that buffer;
 *   3. eglSetDamageRegionKHR (EGL_KHR_partial_update) not costing it pixels
 *      outside or inside the region.
 * A stack offers this only if it advertises EGL_KHR_partial_update or
 * EGL_EXT_buffer_age; without them the age query fails and every frame has to
 * be drawn in full (then this test only shows that).
 *
 * Same setup as window_surface.c: a consumer surface provides the window and
 * its buffers; the consumer side checks every queued buffer through a CPU
 * mapping and holds it until the next one arrives. It never writes to a buffer.
 *
 * Frames:  F  full scene (glt.h), checked against the scene
 *          S  scissor only:  a scissored clear plus one quad inside a rectangle
 *          D  the same after eglSetDamageRegionKHR for that rectangle
 * S and D frames are checked against a CPU copy of what this buffer held before
 * with the rectangle replaced: "redrawn" pixels inside, "kept" pixels outside.
 * They are only drawn when the reported age is above 0, as a compositor would.
 */
#include "glt.h"

#include <errno.h>
#include <poll.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <native_buffer/native_buffer.h>
#include <native_image/native_image.h>
#include <native_window/external_window.h>

#ifndef EGL_BUFFER_AGE_EXT
#define EGL_BUFFER_AGE_EXT 0x313D
#endif

struct model {
    unsigned long long ino;      /* dma-buf inode: the buffer's identity */
    uint8_t *img;                /* W * H * 4, memory layout of the buffer (top row first) */
    int last_frame;
};

int main(int argc, char **argv)
{
    const char *libs = "/data/local/tmp/gpu/lib";
    int W = 1080, H = 2400, frames = 23;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--libs") && i + 1 < argc) libs = argv[++i];
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &W, &H);
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else { printf("usage: %s --libs DIR [--size WxH] [--frames N]\n", argv[0]); return 2; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("== partial_update: libs %s, window %dx%d, %d frames\n", libs, W, H, frames);

    OH_NativeImage *image = OH_ConsumerSurface_Create();
    if (!image) { printf("OH_ConsumerSurface_Create failed\n"); return 1; }
    OHNativeWindow *win = OH_NativeImage_AcquireNativeWindow(image);
    if (!win) { printf("OH_NativeImage_AcquireNativeWindow failed\n"); return 1; }
    const uint64_t usage = NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_MEM_DMA;
    OH_NativeWindow_NativeWindowHandleOpt(win, SET_BUFFER_GEOMETRY, (int32_t)W, (int32_t)H);
    OH_NativeWindow_NativeWindowHandleOpt(win, SET_FORMAT, (int32_t)NATIVEBUFFER_PIXEL_FMT_RGBA_8888);
    OH_NativeWindow_NativeWindowHandleOpt(win, SET_USAGE, usage);

    if (glt_load(libs))
        return 1;
    struct glt_ctx c;
    if (glt_init(&c, EGL_WINDOW_BIT | EGL_PBUFFER_BIT))
        return 1;
    EGLSurface surf = egl.CreateWindowSurface(c.dpy, c.cfg, (EGLNativeWindowType)win, NULL);
    if (surf == EGL_NO_SURFACE) { printf("eglCreateWindowSurface failed: 0x%x\n", egl.GetError()); return 1; }
    if (!egl.MakeCurrent(c.dpy, surf, surf, c.ctx)) { printf("eglMakeCurrent(window) failed: 0x%x\n", egl.GetError()); return 1; }

    const char *eext = egl.QueryString(c.dpy, EGL_EXTENSIONS);
    const int has_pu = eext && strstr(eext, "EGL_KHR_partial_update");
    const int has_age = eext && strstr(eext, "EGL_EXT_buffer_age");
    const int has_swd = eext && strstr(eext, "swap_buffers_with_damage");
    EGLBoolean (*set_damage)(EGLDisplay, EGLSurface, EGLint *, EGLint) =
        (EGLBoolean (*)(EGLDisplay, EGLSurface, EGLint *, EGLint))egl.GetProcAddress("eglSetDamageRegionKHR");
    printf("advertised: EGL_KHR_partial_update %s, EGL_EXT_buffer_age %s, swap_buffers_with_damage %s; eglSetDamageRegionKHR %s\n",
           has_pu ? "yes" : "no", has_age ? "yes" : "no", has_swd ? "yes" : "no", set_damage ? "found" : "not found");

    GLuint p_color = glt_program(scene_vs, scene_fs_color);
    struct model models[8];
    int nmodels = 0;
    memset(models, 0, sizeof models);
    uint8_t *expect = malloc((size_t)W * H * 4);
    OHNativeWindowBuffer *held = NULL;
    long bad = 0;
    int n_full = 0, n_scissor = 0, n_damage = 0, age_wrong = 0, age_failed = 0;

    for (int f = 0; f < frames; f++) {
        /* ---- producer */
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        EGLint age = -1;
        EGLint age_err = 0;
        if (!egl.QuerySurface(c.dpy, surf, EGL_BUFFER_AGE_EXT, &age)) {
            age_err = egl.GetError();
            age = -1;
            age_failed++;
        }
        char mode = f < 3 ? 'F' : "SDDSF"[(f - 3) % 5];
        const char *why = "";
        if (mode != 'F' && age <= 0) {
            mode = 'F';
            why = age < 0 ? " (no buffer age: everything has to be redrawn)" : " (age 0: new buffer, everything has to be redrawn)";
        }
        /* the rectangle of this frame, GL coordinates (origin bottom left) */
        int rw = 200 + 53 * (f % 5), rh = 300 + 211 * (f % 4);
        int rx = 37 + 61 * (f % 7), ry = 101 + 113 * (f % 11);
        if (rx + rw > W) rw = W - rx;
        if (ry + rh > H) rh = H - ry;
        const struct rect inner = { rx + rw / 4, ry + rh / 4, rx + rw - rw / 4, ry + rh - rh / 4 };
        const uint8_t c1[4] = { (uint8_t)(f * 37 + 11), (uint8_t)(f * 59 + 3), (uint8_t)(f * 83 + 7), 255 };
        const uint8_t c2[4] = { (uint8_t)(255 - c1[0]), (uint8_t)(c1[1] ^ 0x55), (uint8_t)(c1[2] + 101), 255 };
        EGLBoolean damage_ok = EGL_TRUE;
        EGLint damage_err = 0;
        if (mode == 'F') {
            scene_draw(W, H, 0);
            n_full++;
        } else {
            if (mode == 'D') {
                EGLint rects[4] = { rx, ry, rw, rh };
                damage_ok = set_damage ? set_damage(c.dpy, surf, rects, 1) : EGL_FALSE;
                if (!damage_ok) { damage_err = egl.GetError(); bad++; }
                n_damage++;
            } else {
                n_scissor++;
            }
            gl.Viewport(0, 0, W, H);
            gl.Disable(GL_BLEND);
            gl.Disable(GL_DEPTH_TEST);
            gl.Enable(GL_SCISSOR_TEST);
            gl.Scissor(rx, ry, rw, rh);
            gl.ClearColor(c1[0] / 255.0f, c1[1] / 255.0f, c1[2] / 255.0f, 1.0f);
            gl.Clear(GL_COLOR_BUFFER_BIT);
            gl.UseProgram(p_color);
            gl.Uniform4f(gl.GetUniformLocation(p_color, "color"), c2[0] / 255.0f, c2[1] / 255.0f, c2[2] / 255.0f, 1.0f);
            scene_rect(&inner, 0.0f, W, H);
            gl.Disable(GL_SCISSOR_TEST);
        }
        GLenum glerr = gl.GetError();
        if (glerr) bad++;
        if (!egl.SwapBuffers(c.dpy, surf)) {
            printf("frame %d: eglSwapBuffers failed: 0x%x\n", f, egl.GetError());
            bad++;
            break;
        }

        /* ---- consumer */
        OHNativeWindowBuffer *nwb = NULL;
        int fence = -1;
        int ret = OH_NativeImage_AcquireNativeWindowBuffer(image, &nwb, &fence);
        if (ret || !nwb) { printf("frame %d: OH_NativeImage_AcquireNativeWindowBuffer -> %d\n", f, ret); bad++; break; }
        if (fence >= 0) {
            struct pollfd pfd = { .fd = fence, .events = POLLIN };
            if (poll(&pfd, 1, 5000) != 1) { printf("frame %d: fence fd %d did not signal within 5 s\n", f, fence); bad++; }
            close(fence);
        }
        BufferHandle *h = OH_NativeWindow_GetBufferHandleFromNative(nwb);
        if (!h) { printf("frame %d: no buffer handle\n", f); bad++; break; }
        struct stat sb = { 0 };
        fstat(h->fd, &sb);
        struct model *m = NULL;
        for (int k = 0; k < nmodels; k++)
            if (models[k].ino == (unsigned long long)sb.st_ino)
                m = &models[k];
        const int expected_age = m ? f - m->last_frame : 0;
        if (age >= 0 && age != expected_age) { age_wrong++; bad++; }
        if (!m && nmodels < 8) {
            m = &models[nmodels++];
            m->ino = (unsigned long long)sb.st_ino;
            m->img = calloc((size_t)W * H, 4);
        }
        if (!m) { printf("frame %d: more than 8 different buffers\n", f); bad++; break; }

        char agetxt[96];
        if (age >= 0)
            snprintf(agetxt, sizeof agetxt, "buffer age %d (this buffer was last queued %d frames ago)%s", age, expected_age,
                     age == expected_age ? "" : " WRONG");
        else
            snprintf(agetxt, sizeof agetxt, "buffer age query failed, error 0x%x", age_err);
        uint8_t *map = mmap(NULL, h->size, PROT_READ, MAP_SHARED, h->fd, 0);
        if (map == MAP_FAILED) {
            printf("frame %d: mmap of the buffer handle fd: %s\n", f, strerror(errno));
            bad++;
        } else if (mode == 'F') {
            printf("frame %d: %s; F full scene%s, buffer inode %llu\n", f, agetxt, why, m->ino);
            bad += scene_check(map, h->stride, W, H, 0, 1, "   CPU mmap of the window buffer");
        } else {
            /* what the buffer must hold now: its previous content with the rectangle replaced */
            memcpy(expect, m->img, (size_t)W * H * 4);
            for (int y = ry; y < ry + rh; y++) {
                uint8_t *line = expect + (size_t)(H - 1 - y) * W * 4;
                for (int x = rx; x < rx + rw; x++)
                    memcpy(line + x * 4, in_rect(&inner, x, y) ? c2 : c1, 4);
            }
            long redrawn_bad = 0, kept_bad = 0;
            int bx0 = W, by0 = H, bx1 = -1, by1 = -1;
            for (int row = 0; row < H; row++) {
                const uint8_t *got = map + (size_t)row * h->stride, *want = expect + (size_t)row * W * 4;
                if (!memcmp(got, want, (size_t)W * 4))
                    continue;
                const int y = H - 1 - row;
                for (int x = 0; x < W; x++) {
                    if (!memcmp(got + x * 4, want + x * 4, 4))
                        continue;
                    if (x >= rx && x < rx + rw && y >= ry && y < ry + rh) {
                        redrawn_bad++;
                    } else {
                        kept_bad++;
                        if (x < bx0) bx0 = x;
                        if (x > bx1) bx1 = x;
                        if (row < by0) by0 = row;
                        if (row > by1) by1 = row;
                    }
                }
            }
            printf("frame %d: %s; %s %dx%d at (%d,%d), buffer inode %llu", f, agetxt,
                   mode == 'D' ? "D damage region + scissor" : "S scissor only", rw, rh, rx, ry, m->ino);
            if (mode == 'D')
                printf(", eglSetDamageRegionKHR -> %d%s", damage_ok, damage_ok ? "" : " FAILED");
            if (damage_err)
                printf(" (error 0x%x)", damage_err);
            printf("\n   redrawn area: %ld wrong of %ld pixels; kept area: %ld changed of %ld pixels", redrawn_bad,
                   (long)rw * rh, kept_bad, (long)W * H - (long)rw * rh);
            if (kept_bad)
                printf(" (image columns %d..%d, rows %d..%d from the top)", bx0, bx1, by0, by1);
            printf(" -> %s\n", redrawn_bad || kept_bad ? "FAIL" : "PASS");
            bad += redrawn_bad + kept_bad;
        }
        if (glerr)
            printf("   glGetError 0x%x\n", glerr);
        if (map != MAP_FAILED) {
            for (int row = 0; row < H; row++)
                memcpy(m->img + (size_t)row * W * 4, map + (size_t)row * h->stride, (size_t)W * 4);
            munmap(map, h->size);
        }
        m->last_frame = f;
        if (held)
            OH_NativeImage_ReleaseNativeWindowBuffer(image, held, -1);
        held = nwb;
    }
    if (held)
        OH_NativeImage_ReleaseNativeWindowBuffer(image, held, -1);
    printf("%d frames: %d full, %d scissor only, %d with a damage region; %d different buffers; "
           "buffer age: %d queries failed, %d wrong values\n", n_full + n_scissor + n_damage, n_full, n_scissor, n_damage,
           nmodels, age_failed, age_wrong);

    egl.MakeCurrent(c.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    egl.DestroySurface(c.dpy, surf);
    egl.DestroySurface(c.dpy, c.pbuffer);
    egl.DestroyContext(c.dpy, c.ctx);
    egl.Terminate(c.dpy);
    OH_NativeImage_Destroy(&image);
    printf("== partial_update: %s\n", bad ? "FAIL" : "PASS");
    return bad ? 1 : 0;
}
