/* Window-buffer path test for one driver stack.
 *
 *   dmabuf_window --libs DIR [--drm NODE] [--size WxH] [--leak N] [--no-clean]
 *
 * On this phone the OpenHarmony buffer allocator hands out DRM dumb buffers of
 * the display driver (msm_drm) as dma-buf fds, and the EGL platform imports
 * them. The GPU is a different device (KGSL), so the question is whether the
 * GPU driver can use such a buffer:
 *
 *   A. render target: dumb buffer -> PRIME fd -> EGLImage (EGL_LINUX_DMA_BUF_EXT)
 *      -> texture -> FBO; draw the known scene; glFinish; check every pixel
 *      through the CPU mmap of the dumb buffer (not through GL).
 *   B. fence: same, but instead of glFinish take an EGL_ANDROID_native_fence_sync
 *      fd at flush, wait for that fd, then check the CPU mapping. This is what a
 *      buffer consumer does with the fence queued together with a window buffer.
 *   C. texture source: fill a second dumb buffer through the CPU mapping, sample
 *      it 1:1 into an ordinary framebuffer, read back with glReadPixels.
 *
 * The test cleans the CPU cache over its new dumb buffers before using them
 * (see glt_cache_clean), which is what the kernel should have done; --no-clean
 * leaves them as the kernel hands them out, and then test A can read back
 * 64-byte runs of zeroes that the CPU cache wrote over the rendered pixels.
 *
 * --leak N replaces A-C by loops of N iterations over the per-frame operations
 * of a window surface, one more operation per loop, and reports how the
 * process's memory and open files changed over each loop.
 */
#include "glt.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

struct dumb {
    int drm_fd, dmabuf;
    uint32_t handle, pitch;
    uint64_t size;
    uint8_t *map;       /* DRM_IOCTL_MODE_MAP_DUMB mapping (or the dma-buf mapping if that failed) */
    uint8_t *map_dmabuf; /* mmap of the dma-buf fd, may be NULL */
    int W, H;
};

static int drm_open(const char *path)
{
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        printf("drm: open %s: %s\n", path, strerror(errno));
        return -1;
    }
    char name[64] = "";
    struct drm_version v = { .name = name, .name_len = sizeof name - 1 };
    if (ioctl(fd, DRM_IOCTL_VERSION, &v) == 0)
        printf("drm: %s is driver \"%s\" %d.%d.%d\n", path, name, v.version_major, v.version_minor, v.version_patchlevel);
    else
        printf("drm: %s DRM_IOCTL_VERSION: %s\n", path, strerror(errno));
    /* can this node hand out dumb buffers at all? */
    struct drm_mode_create_dumb c = { .height = 16, .width = 16, .bpp = 32 };
    if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &c)) {
        printf("drm: %s DRM_IOCTL_MODE_CREATE_DUMB: %s\n", path, strerror(errno));
        close(fd);
        return -1;
    }
    struct drm_mode_destroy_dumb d = { .handle = c.handle };
    ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &d);
    return fd;
}

static int clean_new_buffers = 1;

static int dumb_create(int fd, int W, int H, struct dumb *d)
{
    memset(d, 0, sizeof *d);
    d->drm_fd = fd; d->dmabuf = -1; d->W = W; d->H = H;
    struct drm_mode_create_dumb c = { .height = H, .width = W, .bpp = 32 };
    if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &c)) {
        printf("DRM_IOCTL_MODE_CREATE_DUMB %dx%d: %s\n", W, H, strerror(errno));
        return -1;
    }
    d->handle = c.handle; d->pitch = c.pitch; d->size = c.size;
    struct drm_prime_handle p = { .handle = c.handle, .flags = DRM_CLOEXEC | DRM_RDWR };
    if (ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &p)) {
        printf("DRM_IOCTL_PRIME_HANDLE_TO_FD: %s\n", strerror(errno));
        return -1;
    }
    d->dmabuf = p.fd;
    const char *how = "DRM_IOCTL_MODE_MAP_DUMB + mmap of the DRM fd";
    struct drm_mode_map_dumb m = { .handle = c.handle };
    void *map = MAP_FAILED;
    if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &m) == 0)
        map = mmap(NULL, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, m.offset);
    void *map2 = mmap(NULL, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, d->dmabuf, 0);
    d->map_dmabuf = map2 == MAP_FAILED ? NULL : map2;
    if (map == MAP_FAILED) {
        printf("dumb mapping through the DRM fd failed (%s)\n", strerror(errno));
        how = "mmap of the dma-buf fd";
        map = map2;
    }
    if (map == MAP_FAILED) {
        printf("no CPU mapping of the dumb buffer: %s\n", strerror(errno));
        return -1;
    }
    d->map = map;
    if (clean_new_buffers)
        glt_cache_clean(d->map, d->size);
    printf("dumb buffer %dx%d: handle %u, pitch %u (%u px), size %llu, dma-buf fd %d, CPU map: %s%s; CPU cache %s\n", W, H,
           d->handle, d->pitch, d->pitch / 4, (unsigned long long)d->size, d->dmabuf, how,
           d->map_dmabuf && d->map_dmabuf != d->map ? ", plus mmap of the dma-buf fd" : "",
           clean_new_buffers ? "cleaned over the new buffer" : "NOT cleaned (--no-clean)");
    return 0;
}

static EGLImageKHR import_image(struct glt_ctx *c, const struct dumb *d, uint32_t fourcc, int linear_modifier)
{
    EGLint a[24];
    int n = 0;
    a[n++] = EGL_WIDTH; a[n++] = d->W;
    a[n++] = EGL_HEIGHT; a[n++] = d->H;
    a[n++] = EGL_LINUX_DRM_FOURCC_EXT; a[n++] = (EGLint)fourcc;
    a[n++] = EGL_DMA_BUF_PLANE0_FD_EXT; a[n++] = d->dmabuf;
    a[n++] = EGL_DMA_BUF_PLANE0_OFFSET_EXT; a[n++] = 0;
    a[n++] = EGL_DMA_BUF_PLANE0_PITCH_EXT; a[n++] = (EGLint)d->pitch;
    if (linear_modifier) {
        a[n++] = EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT; a[n++] = 0;   /* DRM_FORMAT_MOD_LINEAR */
        a[n++] = EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT; a[n++] = 0;
    }
    a[n] = EGL_NONE;
    EGLImageKHR img = egl.CreateImageKHR(c->dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, (EGLClientBuffer)NULL, a);
    if (img == EGL_NO_IMAGE_KHR)
        printf("eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT) failed: 0x%x\n", egl.GetError());
    return img;
}

/* The dumb buffer as an RGBA8 image with tight rows, whatever its channel order. */
static void to_rgba(const struct dumb *d, const uint8_t *map, uint32_t fourcc, uint8_t *out)
{
    for (int y = 0; y < d->H; y++) {
        const uint8_t *s = map + (size_t)y * d->pitch;
        uint8_t *o = out + (size_t)y * d->W * 4;
        if (fourcc == DRM_FORMAT_ABGR8888) {
            memcpy(o, s, (size_t)d->W * 4);
        } else {                                  /* ARGB8888: B, G, R, A in memory */
            for (int x = 0; x < d->W; x++) {
                o[x * 4] = s[x * 4 + 2]; o[x * 4 + 1] = s[x * 4 + 1]; o[x * 4 + 2] = s[x * 4]; o[x * 4 + 3] = s[x * 4 + 3];
            }
        }
    }
}

static const char *fourcc_name(uint32_t f)
{
    return f == DRM_FORMAT_ABGR8888 ? "ABGR8888 (R,G,B,A bytes; OHOS RGBA_8888)" :
           f == DRM_FORMAT_ARGB8888 ? "ARGB8888 (B,G,R,A bytes; OHOS BGRA_8888)" : "?";
}

static GLuint fbo_for_image(EGLImageKHR img, int W, int H, GLuint *tex_out, GLuint *depth_out)
{
    GLuint tex, fbo, depth;
    gl.GenTextures(1, &tex);
    gl.BindTexture(GL_TEXTURE_2D, tex);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, (GLeglImageOES)img);
    gl.GenRenderbuffers(1, &depth);
    gl.BindRenderbuffer(GL_RENDERBUFFER, depth);
    gl.RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    gl.GenFramebuffers(1, &fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    GLenum st = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    GLenum err = gl.GetError();
    if (st != GL_FRAMEBUFFER_COMPLETE || err) {
        printf("framebuffer on the imported buffer: status 0x%x, glGetError 0x%x\n", st, err);
        return 0;
    }
    *tex_out = tex; *depth_out = depth;
    return fbo;
}

/* A: render into the dumb buffer, check through the CPU mapping. */
static int test_render_target(struct glt_ctx *c, struct dumb *d, uint32_t fourcc, int linear_modifier, uint8_t *tmp)
{
    char what[160];
    snprintf(what, sizeof what, "A. render target, %s, modifier %s", fourcc_name(fourcc),
             linear_modifier ? "LINEAR" : "not given");
    printf("-- %s\n", what);
    EGLImageKHR img = import_image(c, d, fourcc, linear_modifier);
    if (img == EGL_NO_IMAGE_KHR) return 1;
    GLuint tex, depth, fbo = fbo_for_image(img, d->W, d->H, &tex, &depth);
    if (!fbo) return 1;
    memset(d->map, 0x5a, d->size);              /* poison through the CPU mapping */
    double t0 = now_ms();
    scene_draw(d->W, d->H, 1);
    gl.Finish();
    double t1 = now_ms();
    to_rgba(d, d->map, fourcc, tmp);
    long bad = scene_check(tmp, d->W * 4, d->W, d->H, 1, 0, "   CPU mmap of the dumb buffer after glFinish");
    if (d->map_dmabuf && d->map_dmabuf != d->map) {
        int same = !memcmp(d->map, d->map_dmabuf, (size_t)d->pitch * d->H);
        printf("   mmap of the dma-buf fd shows %s\n", same ? "the same bytes" : "DIFFERENT bytes");
        bad += !same;
    }
    /* and what GL itself reads back from the same framebuffer */
    uint8_t *rb = malloc((size_t)d->W * d->H * 4);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl.ReadPixels(0, 0, d->W, d->H, GL_RGBA, GL_UNSIGNED_BYTE, rb);
    bad += scene_check(rb, d->W * 4, d->W, d->H, 1, 0, "   glReadPixels of the same framebuffer");
    free(rb);
    printf("   draw+finish %.1f ms, glGetError 0x%x\n", t1 - t0, gl.GetError());
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.DeleteFramebuffers(1, &fbo);
    gl.DeleteRenderbuffers(1, &depth);
    gl.DeleteTextures(1, &tex);
    egl.DestroyImageKHR(c->dpy, img);
    printf("-- %s: %s\n", what, bad ? "FAIL" : "PASS");
    return bad != 0;
}

/* B: no glFinish. A native fence fd taken at flush tells when the buffer is ready. */
static int test_fence(struct glt_ctx *c, struct dumb *d, uint8_t *tmp)
{
    const uint32_t fourcc = DRM_FORMAT_ABGR8888;
    printf("-- B. native fence fd instead of glFinish\n");
    if (!egl.CreateSyncKHR || !egl.DupNativeFenceFDANDROID ||
        !strstr(egl.QueryString(c->dpy, EGL_EXTENSIONS), "EGL_ANDROID_native_fence_sync")) {
        printf("-- B: EGL_ANDROID_native_fence_sync not available: FAIL\n");
        return 1;
    }
    EGLImageKHR img = import_image(c, d, fourcc, 0);
    if (img == EGL_NO_IMAGE_KHR) return 1;
    GLuint tex, depth, fbo = fbo_for_image(img, d->W, d->H, &tex, &depth);
    if (!fbo) return 1;
    GLuint p_color = glt_program(scene_vs, scene_fs_color);
    long bad = 0;
    for (int round = 0; round < 3; round++) {
        memset(d->map, 0x5a, d->size);
        /* some real GPU time first: 48 blended full-target layers, then the scene on top */
        gl.Viewport(0, 0, d->W, d->H);
        gl.Disable(GL_DEPTH_TEST);
        gl.Enable(GL_BLEND);
        gl.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        gl.UseProgram(p_color);
        GLint ucolor = gl.GetUniformLocation(p_color, "color");
        const struct rect full = { 0, 0, d->W, d->H };
        for (int l = 0; l < 48; l++) {
            gl.Uniform4f(ucolor, (l & 1) * 1.0f, (l & 2) * 0.5f, (l & 4) * 0.25f, 0.5f);
            scene_rect(&full, 0.0f, d->W, d->H);
        }
        gl.Disable(GL_BLEND);
        scene_draw(d->W, d->H, 1);
        const EGLint attr[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, EGL_NO_NATIVE_FENCE_FD_ANDROID, EGL_NONE };
        EGLSyncKHR sync = egl.CreateSyncKHR(c->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, attr);
        if (sync == EGL_NO_SYNC_KHR) {
            printf("   eglCreateSyncKHR(EGL_SYNC_NATIVE_FENCE_ANDROID) failed: 0x%x\n", egl.GetError());
            bad++;
            break;
        }
        double t0 = now_ms();
        gl.Flush();
        int fd = egl.DupNativeFenceFDANDROID(c->dpy, sync);
        double t1 = now_ms();
        if (fd < 0) {
            printf("   eglDupNativeFenceFDANDROID returned %d (0x%x)\n", fd, egl.GetError());
            egl.DestroySyncKHR(c->dpy, sync);
            bad++;
            break;
        }
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int early = poll(&pfd, 1, 0);
        int r = poll(&pfd, 1, 5000);
        double t2 = now_ms();
        printf("   round %d: fence fd %d; signalled right after flush: %s; poll -> %d (revents 0x%x) %.1f ms after flush (flush+dup took %.1f ms)\n",
               round, fd, early > 0 ? "yes" : "no", r, pfd.revents, t2 - t0, t1 - t0);
        if (r != 1 || (pfd.revents & (POLLERR | POLLNVAL))) {
            printf("   fence did not signal within 5 s\n");
            bad++;
        }
        to_rgba(d, d->map, fourcc, tmp);        /* no glFinish before this */
        bad += scene_check(tmp, d->W * 4, d->W, d->H, 1, 0, "   CPU mmap of the dumb buffer after the fence");
        close(fd);
        egl.DestroySyncKHR(c->dpy, sync);
    }
    gl.Finish();
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.DeleteFramebuffers(1, &fbo);
    gl.DeleteRenderbuffers(1, &depth);
    gl.DeleteTextures(1, &tex);
    egl.DestroyImageKHR(c->dpy, img);
    printf("-- B. native fence fd: %s\n", bad ? "FAIL" : "PASS");
    return bad != 0;
}

/* --leak: which per-frame operation makes the process grow?
 *   kind 0  draw into an ordinary framebuffer object, glFlush
 *   kind 1  the same, plus a native fence fd per flush (taken and closed)
 *   kind 2  import the dumb buffer as EGLImage + texture + framebuffer, draw, glFlush, destroy them
 *   kind 3  kind 2 plus the fence fd: one frame of a window surface
 */
static int leak_loop(struct glt_ctx *c, struct dumb *d, int kind, int n)
{
    static const char *names[] = {
        "L0 draw into an FBO + glFlush",
        "L1 L0 + native fence fd",
        "L2 import dma-buf as EGLImage/texture/FBO + draw + glFlush + destroy",
        "L3 L2 + native fence fd (= one window frame)",
    };
    static GLuint p_color, own_tex, own_fbo;
    if (!p_color) {
        p_color = glt_program(scene_vs, scene_fs_color);
        gl.GenTextures(1, &own_tex);
        gl.BindTexture(GL_TEXTURE_2D, own_tex);
        gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, d->W, d->H);
        gl.GenFramebuffers(1, &own_fbo);
        gl.BindFramebuffer(GL_FRAMEBUFFER, own_fbo);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, own_tex, 0);
    }
    const int import = kind >= 2, fence = kind & 1;
    const struct rect r = { 16, 16, 256, 256 };
    long rss0 = 0, anon0 = 0, anon_q = -1, bad = 0;
    int fds0 = 0;
    char when[96];
    double t0 = 0;
    printf("-- %s, %d iterations\n", names[kind], n);
    for (int i = -100; i < n; i++) {
        if (i == 0) {                          /* after a warm-up of 100 iterations */
            gl.Finish();
            snprintf(when, sizeof when, "before");
            fds0 = glt_resources(when);
            rss0 = glt_rss_kb;
            anon0 = glt_rss_anon_kb;
            /* with LD_PRELOAD=libleaktrace.so: remember what is allocated now */
            void (*mark)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "leaktrace_mark");
            if (mark) mark();
            t0 = now_ms();
        }
        if (i > 0 && n >= 8 && i % (n / 4) == 0) {
            snprintf(when, sizeof when, "at %5d", i);
            glt_resources(when);
            if (anon_q < 0)
                anon_q = glt_rss_anon_kb;      /* after the first quarter: caches have their size */
        }
        EGLImageKHR img = EGL_NO_IMAGE_KHR;
        GLuint tex = 0, fbo = 0;
        if (import) {
            img = import_image(c, d, DRM_FORMAT_ABGR8888, 0);
            if (img == EGL_NO_IMAGE_KHR) { bad++; break; }
            gl.GenTextures(1, &tex);
            gl.BindTexture(GL_TEXTURE_2D, tex);
            gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, (GLeglImageOES)img);
            gl.GenFramebuffers(1, &fbo);
            gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
            gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        } else {
            gl.BindFramebuffer(GL_FRAMEBUFFER, own_fbo);
        }
        gl.Viewport(0, 0, d->W, d->H);
        gl.Disable(GL_DEPTH_TEST);
        gl.Disable(GL_BLEND);
        gl.UseProgram(p_color);
        gl.Uniform4f(gl.GetUniformLocation(p_color, "color"), (i & 255) / 255.0f, 0.5f, 0.25f, 1.0f);
        scene_rect(&r, 0.0f, d->W, d->H);
        if (fence) {
            const EGLint attr[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, EGL_NO_NATIVE_FENCE_FD_ANDROID, EGL_NONE };
            EGLSyncKHR sync = egl.CreateSyncKHR(c->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, attr);
            gl.Flush();
            int fd = sync != EGL_NO_SYNC_KHR ? egl.DupNativeFenceFDANDROID(c->dpy, sync) : -1;
            if (fd < 0) { printf("   iteration %d: no fence fd (0x%x)\n", i, egl.GetError()); bad++; break; }
            /* a consumer waits for it; without that the GPU queue would only grow */
            struct pollfd pfd = { .fd = fd, .events = POLLIN };
            if (poll(&pfd, 1, 5000) != 1) { printf("   iteration %d: fence did not signal\n", i); bad++; }
            close(fd);
            egl.DestroySyncKHR(c->dpy, sync);
        } else {
            gl.Flush();
            if ((i & 15) == 15)
                gl.Finish();                   /* keep the GPU queue bounded */
        }
        if (import) {
            gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
            gl.DeleteFramebuffers(1, &fbo);
            gl.DeleteTextures(1, &tex);
            egl.DestroyImageKHR(c->dpy, img);
        }
    }
    gl.Finish();
    double ms = now_ms() - t0;
    snprintf(when, sizeof when, "after ");
    int fds1 = glt_resources(when);
    long grow = glt_rss_kb - rss0, grow_anon = glt_rss_anon_kb - anon0;
    void (*report)(const char *, int) = (void (*)(const char *, int))dlsym(RTLD_DEFAULT, "leaktrace_report");
    if (report) report(names[kind], 10);
    GLenum err = gl.GetError();
    /* The verdict is about the heap: anonymous memory over the last three
     * quarters of the loop, with 64 kB of slack for allocator noise plus 12
     * bytes per iteration. (VmRSS as a whole also counts the pages of GPU
     * buffers that the driver's upload buffers touch for the first time; that
     * is bounded by the mapped GPU memory in the KGSL figures above.) */
    long late = anon_q < 0 ? grow_anon : glt_rss_anon_kb - anon_q;
    int fail = bad || err || fds1 > fds0 + 4 || late > 64 + (long)n * 3 / 4 * 12 / 1024;
    printf("-- %s: %.2f ms per iteration; anonymous memory %+ld kB over the loop, %+ld kB over its last three quarters "
           "(%.1f bytes per iteration); VmRSS %+ld kB; open fds %+d; glGetError 0x%x: %s\n", names[kind], ms / n,
           grow_anon, late, late * 1024.0 / (n * 3 / 4), grow, fds1 - fds0, err, fail ? "FAIL" : "PASS");
    return fail;
}

static void src_pixel(int x, int y, uint8_t *p)
{
    p[0] = (uint8_t)(x * 3 + y); p[1] = (uint8_t)(y * 5 + (x >> 2)); p[2] = (uint8_t)(x ^ y); p[3] = (uint8_t)(255 - (x & 63));
}

/* C: the dumb buffer, filled by the CPU, as a texture. */
static int test_texture_source(struct glt_ctx *c, struct dumb *d, uint32_t fourcc)
{
    static const char *fs =
        "#version 300 es\n"
        "precision highp float;\n"
        "uniform sampler2D tex;\n"
        "out vec4 o;\n"
        "void main() { o = texelFetch(tex, ivec2(gl_FragCoord.xy), 0); }\n";
    printf("-- C. texture source, %s\n", fourcc_name(fourcc));
    const int rb = fourcc == DRM_FORMAT_ARGB8888;    /* red and blue swapped in memory */
    for (int y = 0; y < d->H; y++) {
        uint8_t *row = d->map + (size_t)y * d->pitch;
        memset(row, 0xa5, d->pitch);
        for (int x = 0; x < d->W; x++) {
            uint8_t p[4];
            src_pixel(x, y, p);
            row[x * 4] = p[rb ? 2 : 0]; row[x * 4 + 1] = p[1]; row[x * 4 + 2] = p[rb ? 0 : 2]; row[x * 4 + 3] = p[3];
        }
    }
    EGLImageKHR img = import_image(c, d, fourcc, 0);
    if (img == EGL_NO_IMAGE_KHR) return 1;
    GLuint src, dst, fbo;
    gl.GenTextures(1, &src);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, src);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, (GLeglImageOES)img);
    gl.GenTextures(1, &dst);
    gl.BindTexture(GL_TEXTURE_2D, dst);
    gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, d->W, d->H);
    gl.GenFramebuffers(1, &fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
    GLenum st = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    GLuint prog = glt_program(scene_vs, fs);
    gl.Viewport(0, 0, d->W, d->H);
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.ClearColor(0, 0, 0, 0);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    gl.UseProgram(prog);
    gl.BindTexture(GL_TEXTURE_2D, src);
    gl.Uniform1i(gl.GetUniformLocation(prog, "tex"), 0);
    const struct rect full = { 0, 0, d->W, d->H };
    scene_rect(&full, 0.0f, d->W, d->H);
    uint8_t *out = malloc((size_t)d->W * d->H * 4);
    memset(out, 0x11, (size_t)d->W * d->H * 4);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl.ReadPixels(0, 0, d->W, d->H, GL_RGBA, GL_UNSIGNED_BYTE, out);
    long bad = 0;
    int shown = 0;
    for (int y = 0; y < d->H; y++)
        for (int x = 0; x < d->W; x++) {
            uint8_t e[4];
            const uint8_t *g = out + ((size_t)y * d->W + x) * 4;
            src_pixel(x, y, e);
            if (memcmp(g, e, 4)) {
                if (shown++ < 5)
                    printf("   wrong pixel (%d,%d): got %u,%u,%u,%u expected %u,%u,%u,%u\n", x, y, g[0], g[1], g[2], g[3],
                           e[0], e[1], e[2], e[3]);
                bad++;
            }
        }
    printf("   %dx%d = %ld pixels sampled from the CPU-filled dumb buffer, %ld wrong, framebuffer status 0x%x, glGetError 0x%x\n",
           d->W, d->H, (long)d->W * d->H, bad, st, gl.GetError());
    free(out);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl.DeleteFramebuffers(1, &fbo);
    gl.DeleteTextures(1, &src);
    gl.DeleteTextures(1, &dst);
    egl.DestroyImageKHR(c->dpy, img);
    printf("-- C. texture source, %s: %s\n", fourcc_name(fourcc), bad ? "FAIL" : "PASS");
    return bad != 0;
}

int main(int argc, char **argv)
{
    const char *libs = "/data/local/tmp/gpu/lib", *node = NULL;
    int W = 1080, H = 2400, leak = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--libs") && i + 1 < argc) libs = argv[++i];
        else if (!strcmp(argv[i], "--drm") && i + 1 < argc) node = argv[++i];
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &W, &H);
        else if (!strcmp(argv[i], "--leak") && i + 1 < argc) leak = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--no-clean")) clean_new_buffers = 0;
        else { printf("usage: %s --libs DIR [--drm NODE] [--size WxH] [--leak N] [--no-clean]\n", argv[0]); return 2; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("== dmabuf_window: libs %s, buffers %dx%d\n", libs, W, H);

    int drm = -1;
    if (node) {
        drm = drm_open(node);
    } else {
        static const char *nodes[] = { "/dev/dri/renderD128", "/dev/dri/card0" };
        for (int i = 0; i < 2 && drm < 0; i++)
            drm = drm_open(node = nodes[i]);
    }
    if (drm < 0) { printf("no DRM node gives dumb buffers\n"); return 1; }
    printf("drm: dumb buffers come from %s\n", node);
    struct dumb target, source;
    if (dumb_create(drm, W, H, &target) || dumb_create(drm, W, H, &source))
        return 1;

    if (glt_load(libs))
        return 1;
    struct glt_ctx c;
    if (glt_init(&c, EGL_PBUFFER_BIT))
        return 1;
    if (!egl.CreateImageKHR || !gl.EGLImageTargetTexture2DOES ||
        !strstr(egl.QueryString(c.dpy, EGL_EXTENSIONS), "EGL_EXT_image_dma_buf_import") ||
        !glt_has_gl_ext("GL_OES_EGL_image")) {
        printf("EGL_EXT_image_dma_buf_import / GL_OES_EGL_image not available\n");
        return 1;
    }

    if (leak) {
        int lfails = 0;
        for (int kind = 0; kind < 4; kind++)
            lfails += leak_loop(&c, &target, kind, leak);
        printf("== dmabuf_window --leak: %d of 4 loops failed -> %s\n", lfails, lfails ? "FAIL" : "PASS");
        return lfails ? 1 : 0;
    }

    uint8_t *tmp = malloc((size_t)W * H * 4);
    int fails = 0;
    fails += test_render_target(&c, &target, DRM_FORMAT_ABGR8888, 0, tmp);
    fails += test_render_target(&c, &target, DRM_FORMAT_ABGR8888, 1, tmp);
    fails += test_render_target(&c, &target, DRM_FORMAT_ARGB8888, 0, tmp);
    fails += test_fence(&c, &target, tmp);
    fails += test_texture_source(&c, &source, DRM_FORMAT_ABGR8888);
    fails += test_texture_source(&c, &source, DRM_FORMAT_ARGB8888);

    egl.MakeCurrent(c.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    egl.DestroySurface(c.dpy, c.pbuffer);
    egl.DestroyContext(c.dpy, c.ctx);
    egl.Terminate(c.dpy);
    printf("== dmabuf_window: %d of 6 tests failed -> %s\n", fails, fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
