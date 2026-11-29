/* The real OpenHarmony window path for one driver stack, without any system UI:
 *
 *   window_surface --libs DIR [--size WxH] [--frames N] [--brief] [--check-every N] [--fd-trace]
 *                  [--preclean NBUFFERS] [--dump-bad PREFIX]
 *
 * A consumer surface (OH_ConsumerSurface_Create, no EGL behind it) gives a real
 * OHNativeWindow whose buffers come from the system buffer allocator. Then:
 *
 *   producer:  eglCreateWindowSurface on that window with the driver under test,
 *              draw the known scene, eglSwapBuffers           (platform_ohos.c)
 *   consumer:  acquire the queued buffer and its fence fd, wait for the fence,
 *     W1       mmap the buffer handle's fd and check every pixel on the CPU;
 *     W2       import the same buffer with eglCreateImageKHR(EGL_NATIVE_BUFFER_OHOS),
 *              sample it into a framebuffer and check glReadPixels - what a GPU
 *              compositor does with an application's buffer;
 *     W3       the same through GL_TEXTURE_EXTERNAL_OES / samplerExternalOES, the
 *              texture target the render service uses for buffer textures;
 *              then overwrite the buffer with a poison value, so a later frame
 *              can only pass if it was really rendered again. A buffer is
 *              released only after the next one was acquired, as a compositor
 *              holding the front buffer does, so the queue cycles its buffers.
 *
 * --brief prints only the first four frames and failures in full (for long runs)
 * and compares the process's open files and memory early, every 500 frames and
 * at the end. --check-every N runs the consumer checks W1-W3 only on every Nth
 * frame (and on the first six); the other frames are only acquired, waited for
 * and released, which is all a long leak run needs.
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

#ifndef EGL_NATIVE_BUFFER_OHOS
#define EGL_NATIVE_BUFFER_OHOS 0x34E1
#endif

static const char *fs_fetch =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D tex;\n"
    "out vec4 o;\n"
    "void main() { o = texelFetch(tex, ivec2(gl_FragCoord.xy), 0); }\n";
static const char *fs_external3 =
    "#version 300 es\n"
    "#extension GL_OES_EGL_image_external_essl3 : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES tex;\n"
    "uniform vec2 size;\n"
    "out vec4 o;\n"
    "void main() { o = texture(tex, gl_FragCoord.xy / size); }\n";
static const char *vs_100 =
    "attribute vec4 pos;\n"
    "void main() { gl_Position = pos; }\n";
static const char *fs_external100 =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES tex;\n"
    "uniform vec2 size;\n"
    "void main() { gl_FragColor = texture2D(tex, gl_FragCoord.xy / size); }\n";

/* Experiment (--preclean): take the window's buffers once before EGL sees them,
 * clean the CPU cache over each and hand them back unused. */
static void preclean(OHNativeWindow *win, int count)
{
    OHNativeWindowBuffer *b[8];
    int n = 0;
    for (; n < count && n < 8; n++) {
        int fence = -1;
        if (OH_NativeWindow_NativeWindowRequestBuffer(win, &b[n], &fence) || !b[n])
            break;
        if (fence >= 0)
            close(fence);
        BufferHandle *h = OH_NativeWindow_GetBufferHandleFromNative(b[n]);
        void *m = mmap(NULL, h->size, PROT_READ | PROT_WRITE, MAP_SHARED, h->fd, 0);
        double t0 = now_ms();
        if (m != MAP_FAILED) {
            glt_cache_clean(m, h->size);
            munmap(m, h->size);
        }
        printf("preclean: buffer fd %d, %d bytes: CPU cache cleaned in %.1f ms\n", h->fd, h->size, now_ms() - t0);
    }
    for (int i = 0; i < n; i++)
        OH_NativeWindow_NativeWindowAbortBuffer(win, b[i]);
}

/* Number of dma-buf fds this process holds; with --fd-trace, printed at each
 * step of two steady-state frames to see which step keeps one. */
static int fd_trace;
static int dmabuf_fds(void)
{
    int n = 0;
    struct dirent *e;
    DIR *d = opendir("/proc/self/fd");
    while (d && (e = readdir(d))) {
        char path[64], target[64];
        snprintf(path, sizeof path, "/proc/self/fd/%s", e->d_name);
        ssize_t len = readlink(path, target, sizeof target - 1);
        if (len >= 7 && !strncmp(target, "/dmabuf", 7))
            n++;
    }
    if (d) closedir(d);
    return n;
}
#define FD_TRACE(what) do { if (fd_trace && (f == 6 || f == 7)) printf("   fd-trace frame %d, %s: %d dma-buf fds\n", f, what, dmabuf_fds()); } while (0)

/* Draw `img` 1:1 into the bound W x H framebuffer through a texture of the given
 * target and compare what glReadPixels returns with the scene. */
static long check_sampled(EGLImageKHR img, GLenum target, GLuint prog, int W, int H, uint8_t *out, const char *what)
{
    GLuint src;
    long bad = 0;
    gl.GenTextures(1, &src);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(target, src);
    gl.TexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.TexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl.TexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gl.EGLImageTargetTexture2DOES(target, (GLeglImageOES)img);
    gl.Viewport(0, 0, W, H);
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.ClearColor(0, 0, 0, 0);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    gl.UseProgram(prog);
    gl.Uniform1i(gl.GetUniformLocation(prog, "tex"), 0);
    GLint usize = gl.GetUniformLocation(prog, "size");
    if (usize >= 0)
        gl.Uniform2f(usize, (float)W, (float)H);
    const struct rect full = { 0, 0, W, H };
    scene_rect(&full, 0.0f, W, H);
    memset(out, 0x11, (size_t)W * H * 4);
    gl.ReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, out);
    bad += scene_check(out, W * 4, W, H, 0, 1, what);
    GLenum err = gl.GetError();
    if (err) { printf("   glGetError 0x%x\n", err); bad++; }
    gl.BindTexture(target, 0);
    gl.DeleteTextures(1, &src);
    return bad;
}

int main(int argc, char **argv)
{
    const char *libs = "/data/local/tmp/gpu/lib";
    int W = 1080, H = 2400, frames = 6, do_preclean = 0, brief = 0, check_every = 1;
    const char *dump_bad = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--libs") && i + 1 < argc) libs = argv[++i];
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &W, &H);
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--brief")) brief = 1;
        else if (!strcmp(argv[i], "--fd-trace")) fd_trace = 1;
        else if (!strcmp(argv[i], "--check-every") && i + 1 < argc) check_every = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--preclean") && i + 1 < argc) do_preclean = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump-bad") && i + 1 < argc) dump_bad = argv[++i];
        else { printf("usage: %s --libs DIR [--size WxH] [--frames N] [--brief] [--check-every N] [--fd-trace] "
                      "[--preclean NBUFFERS] [--dump-bad PREFIX]\n", argv[0]); return 2; }
    if (check_every < 1) check_every = 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("== window_surface: libs %s, window %dx%d, %d frames\n", libs, W, H, frames);

    OH_NativeImage *image = OH_ConsumerSurface_Create();
    if (!image) { printf("OH_ConsumerSurface_Create failed\n"); return 1; }
    OHNativeWindow *win = OH_NativeImage_AcquireNativeWindow(image);
    if (!win) { printf("OH_NativeImage_AcquireNativeWindow failed\n"); return 1; }
    /* what the render service sets on the windows it renders into with GL */
    const uint64_t usage = NATIVEBUFFER_USAGE_CPU_READ | NATIVEBUFFER_USAGE_MEM_DMA;
    int r1 = OH_NativeWindow_NativeWindowHandleOpt(win, SET_BUFFER_GEOMETRY, (int32_t)W, (int32_t)H);
    int r2 = OH_NativeWindow_NativeWindowHandleOpt(win, SET_FORMAT, (int32_t)NATIVEBUFFER_PIXEL_FMT_RGBA_8888);
    int r3 = OH_NativeWindow_NativeWindowHandleOpt(win, SET_USAGE, usage);
    printf("native window %p: set geometry %d, format RGBA_8888 %d, usage 0x%llx %d\n", (void *)win, r1, r2,
           (unsigned long long)usage, r3);

    if (do_preclean)
        preclean(win, do_preclean);

    if (glt_load(libs))
        return 1;
    struct glt_ctx c;
    if (glt_init(&c, EGL_WINDOW_BIT | EGL_PBUFFER_BIT))
        return 1;
    EGLSurface surf = egl.CreateWindowSurface(c.dpy, c.cfg, (EGLNativeWindowType)win, NULL);
    if (surf == EGL_NO_SURFACE) { printf("eglCreateWindowSurface failed: 0x%x\n", egl.GetError()); return 1; }
    if (!egl.MakeCurrent(c.dpy, surf, surf, c.ctx)) { printf("eglMakeCurrent(window) failed: 0x%x\n", egl.GetError()); return 1; }
    EGLint sw = 0, sh = 0;
    egl.QuerySurface(c.dpy, surf, EGL_WIDTH, &sw);
    egl.QuerySurface(c.dpy, surf, EGL_HEIGHT, &sh);
    printf("EGL window surface %dx%d\n", sw, sh);

    GLuint prog = glt_program(scene_vs, fs_fetch);
    GLuint prog_ext = 0;
    const char *ext_how = "";
    if (glt_has_gl_ext("GL_OES_EGL_image_external_essl3")) {
        prog_ext = glt_program(scene_vs, fs_external3);
        ext_how = "GL_OES_EGL_image_external_essl3";
    } else if (glt_has_gl_ext("GL_OES_EGL_image_external")) {
        prog_ext = glt_program(vs_100, fs_external100);
        ext_how = "GL_OES_EGL_image_external";
    }
    printf("external textures: %s\n", prog_ext ? ext_how : "NOT AVAILABLE");
    OHNativeWindowBuffer *held = NULL;      /* the previous frame's buffer, still held */
    int nfds = 0, seen_fd[16];
    GLuint dst, fbo;
    gl.GenTextures(1, &dst);
    gl.BindTexture(GL_TEXTURE_2D, dst);
    gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
    gl.GenFramebuffers(1, &fbo);
    uint8_t *out = malloc((size_t)W * H * 4);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);

    long bad = 0;
    int fences = 0, fds_base = -1, base_frame = 0, timed = 0, checked = 0;
    long anon_base = 0;
    double sum_draw = 0, sum_swap = 0, sum_wait = 0, max_swap = 0;
    for (int f = 0; f < frames; f++) {
        const int verbose = !brief || f < 4;
        glt_quiet = !verbose;
        /* ---- producer */
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        FD_TRACE("start");
        double t0 = now_ms();
        scene_draw(W, H, 0);                 /* the window config has no depth buffer */
        double t1 = now_ms();
        FD_TRACE("after the draw calls");
        if (!egl.SwapBuffers(c.dpy, surf)) {
            printf("frame %d: eglSwapBuffers failed: 0x%x\n", f, egl.GetError());
            bad++;
            break;
        }
        double t2 = now_ms();
        FD_TRACE("after eglSwapBuffers");

        /* ---- consumer */
        OHNativeWindowBuffer *nwb = NULL;
        int fence = -1;
        int ret = OH_NativeImage_AcquireNativeWindowBuffer(image, &nwb, &fence);
        if (ret || !nwb) {
            printf("frame %d: OH_NativeImage_AcquireNativeWindowBuffer -> %d\n", f, ret);
            bad++;
            break;
        }
        int pr = -2;
        double wait_ms = 0;
        if (fence >= 0) {
            struct pollfd pfd = { .fd = fence, .events = POLLIN };
            double w0 = now_ms();
            pr = poll(&pfd, 1, 5000);
            wait_ms = now_ms() - w0;
            fences++;
            if (pr != 1) { printf("frame %d: fence fd %d did not signal within 5 s\n", f, fence); bad++; }
        }
        FD_TRACE("after acquire + fence wait");
        BufferHandle *h = OH_NativeWindow_GetBufferHandleFromNative(nwb);
        if (!h) { printf("frame %d: no buffer handle\n", f); bad++; break; }
        struct stat sb = { 0 };
        fstat(h->fd, &sb);
        if (f >= 4) {                        /* steady state: every buffer has been through once */
            sum_draw += t1 - t0; sum_swap += t2 - t1; sum_wait += wait_ms; timed++;
            if (t2 - t1 > max_swap) max_swap = t2 - t1;
        }
        if (verbose)
          printf("frame %d: draw calls %.1f ms, eglSwapBuffers %.1f ms; acquired buffer %p: fd %d (dma-buf inode %llu), %dx%d, stride %d, "
               "size %d, format %d, usage 0x%llx; fence fd %d%s\n", f, t1 - t0, t2 - t1, (void *)nwb, h->fd,
               (unsigned long long)sb.st_ino, h->width, h->height, h->stride,
               h->size, h->format, (unsigned long long)h->usage, fence,
               fence < 0 ? " (none: buffer was complete at queue time)" : "");
        if (fence >= 0 && verbose)
            printf("         fence signalled %.1f ms after the wait started (poll -> %d)\n", wait_ms, pr);
        const int check = f < 6 || f % check_every == 0;
        checked += check;
        uint8_t *map = check ? mmap(NULL, h->size, PROT_READ | PROT_WRITE, MAP_SHARED, h->fd, 0) : MAP_FAILED;
        if (!check) {
            /* nothing: this frame only goes through the queue */
        } else if (map == MAP_FAILED) {
            printf("frame %d: mmap of the buffer handle fd: %s\n", f, strerror(errno));
            bad++;
        } else {
            /* window buffers are stored top row first */
            long b1 = scene_check(map, h->stride, W, H, 0, 1, "   W1 CPU mmap of the window buffer");
            bad += b1;
            if (b1 && dump_bad) {
                char name[256];
                snprintf(name, sizeof name, "%s-frame%d-fd%d.raw", dump_bad, f, h->fd);
                FILE *df = fopen(name, "wb");
                if (df) { fwrite(map, 1, (size_t)h->stride * H, df); fclose(df); printf("   dumped the buffer to %s\n", name); }
            }
        }

        /* the same buffer as a texture, the way a GPU compositor takes it */
        const EGLint ia[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
        EGLImageKHR img = !check ? EGL_NO_IMAGE_KHR :
            egl.CreateImageKHR(c.dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_OHOS, (EGLClientBuffer)nwb, ia);
        FD_TRACE("after eglCreateImageKHR");
        if (!check) {
            /* nothing */
        } else if (img == EGL_NO_IMAGE_KHR) {
            printf("frame %d: eglCreateImageKHR(EGL_NATIVE_BUFFER_OHOS) failed: 0x%x\n", f, egl.GetError());
            bad++;
        } else {
            gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
            gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
            bad += check_sampled(img, GL_TEXTURE_2D, prog, W, H, out, "   W2 sampled as GL_TEXTURE_2D from EGL_NATIVE_BUFFER_OHOS");
            FD_TRACE("after W2 (texture created, drawn, deleted)");
            if (prog_ext)
                bad += check_sampled(img, GL_TEXTURE_EXTERNAL_OES, prog_ext, W, H, out,
                                     "   W3 sampled as GL_TEXTURE_EXTERNAL_OES (samplerExternalOES)");
            else
                bad++;
            FD_TRACE("after W3 (texture created, drawn, deleted)");
            gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            egl.DestroyImageKHR(c.dpy, img);
            FD_TRACE("after eglDestroyImageKHR");
            gl.Finish();
            FD_TRACE("after glFinish");
        }
        int known = 0;
        for (int k = 0; k < nfds; k++) known |= seen_fd[k] == h->fd;
        if (!known && nfds < 16) seen_fd[nfds++] = h->fd;
        if (map != MAP_FAILED) {
            memset(map, 0x5a, (size_t)h->stride * H);
            munmap(map, h->size);
        }
        if (fence >= 0)
            close(fence);
        if (held) {
            ret = OH_NativeImage_ReleaseNativeWindowBuffer(image, held, -1);
            if (ret) { printf("frame %d: OH_NativeImage_ReleaseNativeWindowBuffer -> %d\n", f, ret); bad++; }
        }
        held = nwb;
        FD_TRACE("after releasing the previous buffer");
        if (bad && !verbose) { printf("frame %d: FAILED (see above)\n", f); break; }
        /* the comparison point for leaks: frame 5 in a short run, else a quarter into the run */
        if (brief && (f == 5 || (f && f % 500 == 0) || (frames >= 400 && f == frames / 4))) {
            char when[32];
            snprintf(when, sizeof when, "after frame %d", f);
            int nfd = glt_resources(when);
            if (f == (frames >= 400 ? frames / 4 : 5)) {
                fds_base = nfd; anon_base = glt_rss_anon_kb; base_frame = f;
            }
        }
    }
    if (brief) {
        int fds_end = glt_resources("after the last frame");
        if (timed)
            printf("frames 4..%d: draw calls %.2f ms, eglSwapBuffers %.2f ms (max %.2f ms), fence wait %.2f ms on average\n",
                   frames - 1, sum_draw / timed, sum_swap / timed, max_swap, sum_wait / timed);
        if (fds_base >= 0) {
            /* a few fds and some heap come and go with the driver's deferred frees;
             * a leak per frame is far beyond 8 fds or 64 kB + 12 bytes per frame */
            long anon_grow = glt_rss_anon_kb - anon_base;
            int leak = fds_end > fds_base + 8 || anon_grow > 64 + (long)(frames - base_frame) * 12 / 1024;
            printf("since frame %d: open fds %+d, anonymous memory %+ld kB (%.1f bytes per frame) -> %s\n", base_frame,
                   fds_end - fds_base, anon_grow, anon_grow * 1024.0 / (frames - base_frame), leak ? "FAIL" : "PASS");
            bad += leak;
        }
    }
    if (held)
        OH_NativeImage_ReleaseNativeWindowBuffer(image, held, -1);
    printf("%d of %d queued buffers carried a fence fd; %d different buffers (by fd) went through the queue; "
           "W1-W3 checked on %d frames\n", fences, frames, nfds, checked);

    egl.MakeCurrent(c.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    egl.DestroySurface(c.dpy, surf);
    egl.DestroySurface(c.dpy, c.pbuffer);
    egl.DestroyContext(c.dpy, c.ctx);
    egl.Terminate(c.dpy);
    OH_NativeImage_Destroy(&image);
    printf("== window_surface: %s\n", bad ? "FAIL" : "PASS");
    return bad ? 1 : 0;
}
