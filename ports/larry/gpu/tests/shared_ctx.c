/* Two GLES contexts of one share group on two threads.
 *
 *   shared_ctx --libs DIR [--size WxH] [--rounds N] [--fence]
 *
 * The render service draws parts of a frame on helper threads with contexts that
 * share objects with the main one, and composes the results on its render thread.
 * Here a worker thread (context B) draws the known scene (glt.h) into one of two
 * shared textures; at the same time the main thread (context A) samples the other
 * texture, which the worker drew in the round before, reads it back and checks
 * every pixel. After checking, the main thread overwrites that texture with a
 * poison colour, so a round only passes if the worker really drew it again.
 *
 * The worker ends its drawing with glFinish, or with --fence the way a GPU
 * compositor does it: EGL fence sync + glFlush + eglClientWaitSyncKHR.
 */
#include "glt.h"

#include <pthread.h>
#include <semaphore.h>

static const char *fs_fetch =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D tex;\n"
    "out vec4 o;\n"
    "void main() { o = texelFetch(tex, ivec2(gl_FragCoord.xy), 0); }\n";

static struct glt_ctx c;
static EGLContext ctx_b;
static EGLSurface pb_b;
static int W = 1080, H = 2400, use_fence;
static GLuint tex[2];
static sem_t go, done;
static volatile int worker_round;
static volatile long worker_bad;
static double worker_ms;

static void *worker(void *arg)
{
    (void)arg;
    if (!egl.MakeCurrent(c.dpy, pb_b, pb_b, ctx_b)) {
        printf("worker: eglMakeCurrent failed: 0x%x\n", egl.GetError());
        worker_bad++;
        sem_post(&done);
        return NULL;
    }
    GLuint fbo;
    gl.GenFramebuffers(1, &fbo);
    for (;;) {
        sem_wait(&go);
        const int r = worker_round;
        if (r < 0)
            break;
        double t0 = now_ms();
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[r & 1], 0);
        if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            printf("worker: round %d: framebuffer incomplete\n", r);
            worker_bad++;
        }
        scene_draw(W, H, 0);
        if (use_fence && egl.CreateSyncKHR) {
            EGLSyncKHR s = egl.CreateSyncKHR(c.dpy, EGL_SYNC_FENCE_KHR, NULL);
            gl.Flush();
            if (s == EGL_NO_SYNC_KHR ||
                egl.ClientWaitSyncKHR(c.dpy, s, 0, 5000000000ull) != EGL_CONDITION_SATISFIED_KHR) {
                printf("worker: round %d: fence sync failed (0x%x)\n", r, egl.GetError());
                worker_bad++;
            }
            if (s != EGL_NO_SYNC_KHR)
                egl.DestroySyncKHR(c.dpy, s);
        } else {
            gl.Finish();
        }
        gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        if (gl.GetError()) {
            printf("worker: round %d: GL error\n", r);
            worker_bad++;
        }
        worker_ms += now_ms() - t0;
        sem_post(&done);
    }
    egl.MakeCurrent(c.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    return NULL;
}

/* Main thread: sample texture t into the bound framebuffer, read back, check, poison t. */
static long check_and_poison(GLuint fbo, GLuint dst, GLuint t, GLuint prog, uint8_t *out, int round)
{
    char what[64];
    long bad = 0;
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
    gl.Viewport(0, 0, W, H);
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.ClearColor(0, 0, 0, 0);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, t);
    gl.UseProgram(prog);
    gl.Uniform1i(gl.GetUniformLocation(prog, "tex"), 0);
    const struct rect full = { 0, 0, W, H };
    scene_rect(&full, 0.0f, W, H);
    memset(out, 0x11, (size_t)W * H * 4);
    gl.ReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, out);
    snprintf(what, sizeof what, "   round %d, worker's texture sampled on the main thread", round);
    bad += scene_check(out, W * 4, W, H, 0, 0, what);
    /* poison the worker's texture and make sure that is done before it is drawn again */
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    gl.ClearColor(1.0f, 0.0f, 1.0f, 1.0f);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst, 0);
    gl.Finish();
    if (gl.GetError()) { printf("   round %d: GL error on the main thread\n", round); bad++; }
    return bad;
}

int main(int argc, char **argv)
{
    const char *libs = "/data/local/tmp/gpu/lib";
    int rounds = 60;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--libs") && i + 1 < argc) libs = argv[++i];
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &W, &H);
        else if (!strcmp(argv[i], "--rounds") && i + 1 < argc) rounds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--fence")) use_fence = 1;
        else { printf("usage: %s --libs DIR [--size WxH] [--rounds N] [--fence]\n", argv[0]); return 2; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("== shared_ctx: libs %s, textures %dx%d, %d rounds, worker ends with %s\n", libs, W, H, rounds,
           use_fence ? "an EGL fence sync" : "glFinish");
    if (glt_load(libs))
        return 1;
    if (glt_init(&c, EGL_PBUFFER_BIT))
        return 1;
    if (use_fence && !egl.CreateSyncKHR) { printf("no eglCreateSyncKHR in this stack\n"); return 1; }
    const EGLint ctx3[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    const EGLint pb[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    ctx_b = egl.CreateContext(c.dpy, c.cfg, c.ctx, ctx3);
    pb_b = egl.CreatePbufferSurface(c.dpy, c.cfg, pb);
    if (ctx_b == EGL_NO_CONTEXT || pb_b == EGL_NO_SURFACE) {
        printf("second context in the share group: failed (0x%x)\n", egl.GetError());
        return 1;
    }
    printf("second context in the share group: created\n");

    GLuint dst, fbo;
    gl.GenTextures(2, tex);
    for (int i = 0; i < 2; i++) {
        gl.BindTexture(GL_TEXTURE_2D, tex[i]);
        gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    gl.GenTextures(1, &dst);
    gl.BindTexture(GL_TEXTURE_2D, dst);
    gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
    gl.GenFramebuffers(1, &fbo);
    GLuint prog = glt_program(scene_vs, fs_fetch);
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl.Finish();                 /* the textures exist before the worker uses them */
    uint8_t *out = malloc((size_t)W * H * 4);

    sem_init(&go, 0, 0);
    sem_init(&done, 0, 0);
    pthread_t th;
    if (pthread_create(&th, NULL, worker, NULL)) { printf("pthread_create failed\n"); return 1; }

    long bad = 0;
    int checked = 0;
    glt_quiet = 1;
    double t0 = now_ms();
    for (int r = 0; r < rounds && !bad && !worker_bad; r++) {
        worker_round = r;
        sem_post(&go);                               /* worker draws into tex[r & 1] ... */
        if (r > 0) {                                 /* ... while this thread uses the other one */
            bad += check_and_poison(fbo, dst, tex[(r - 1) & 1], prog, out, r - 1);
            checked++;
        }
        sem_wait(&done);
        if (r == rounds - 1 && !bad && !worker_bad) {
            bad += check_and_poison(fbo, dst, tex[r & 1], prog, out, r);
            checked++;
        }
    }
    double total = now_ms() - t0;
    worker_round = -1;
    sem_post(&go);
    pthread_join(th, NULL);
    bad += worker_bad;
    printf("%d rounds checked on the main thread (all %ld pixels each), worker errors %ld; "
           "%.1f ms per round, of which %.1f ms on the worker\n", checked, (long)W * H, (long)worker_bad,
           checked ? total / checked : 0.0, checked ? worker_ms / checked : 0.0);

    egl.MakeCurrent(c.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    egl.DestroySurface(c.dpy, pb_b);
    egl.DestroyContext(c.dpy, ctx_b);
    egl.DestroySurface(c.dpy, c.pbuffer);
    egl.DestroyContext(c.dpy, c.ctx);
    egl.Terminate(c.dpy);
    printf("== shared_ctx: %s\n", bad ? "FAIL" : "PASS");
    return bad ? 1 : 0;
}
