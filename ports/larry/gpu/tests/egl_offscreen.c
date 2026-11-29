/* Offscreen EGL/GLES test and benchmark for one driver stack.
 *
 *   egl_offscreen --libs DIR [--size WxH] [--frames N] [--repeat N] [--no-depth]
 *                 [--dump FILE] [--no-bench]
 *
 * 1. creates an EGL display + GLES context and prints who renders;
 * 2. draws the known scene (glt.h) into a WxH RGBA8 framebuffer object with a
 *    depth buffer, reads it back and checks every pixel;
 * 3. times two compositor-like workloads at the same size, each frame ended
 *    with glFinish:
 *      blend6: 6 full-target alpha-blended textured layers (bilinear, mipmapped)
 *      blur13: one full-target pass with a 13-tap filter
 */
#include "glt.h"

static const char *bench_vs =
    "#version 300 es\n"
    "in vec4 pos;\n"
    "uniform vec2 shift;\n"
    "out vec2 uv;\n"
    "void main() { uv = pos.xy * 0.5 + 0.5 + shift; gl_Position = pos; }\n";
static const char *bench_fs_layer =
    "#version 300 es\n"
    "precision mediump float;\n"
    "uniform sampler2D tex;\n"
    "uniform float alpha;\n"
    "in vec2 uv;\n"
    "out vec4 o;\n"
    "void main() { o = vec4(texture(tex, uv * vec2(2.0, 4.0)).rgb, alpha); }\n";
static const char *bench_fs_blur =
    "#version 300 es\n"
    "precision mediump float;\n"
    "uniform sampler2D tex;\n"
    "in vec2 uv;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  vec4 s = vec4(0.0);\n"
    "  for (int i = -6; i <= 6; i++)\n"
    "    s += texture(tex, uv * vec2(2.0, 4.0) + vec2(float(i) / 512.0, 0.0));\n"
    "  o = s / 13.0;\n"
    "}\n";

static void fullscreen(void)
{
    static const GLfloat v[] = { -1, -1, 0, 1, -1, 0, -1, 1, 0, 1, 1, 0 };
    gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, v);
    gl.EnableVertexAttribArray(0);
    gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* Returns average ms per frame over `frames` frames after 3 warm-up frames. */
static double bench(int kind, int W, int H, int frames, GLuint tex, uint8_t *probe, double *probe_ms)
{
    static GLuint p_layer, p_blur;
    if (!p_layer) {
        p_layer = glt_program(bench_vs, bench_fs_layer);
        p_blur = glt_program(bench_vs, bench_fs_blur);
    }
    gl.Viewport(0, 0, W, H);
    gl.Disable(GL_DEPTH_TEST);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, tex);
    double t0 = 0;
    for (int f = -3; f < frames; f++) {
        if (f == 0)
            t0 = now_ms();
        gl.ClearColor(0.1f, 0.1f, 0.1f, 1.0f);
        gl.Clear(GL_COLOR_BUFFER_BIT);
        if (kind == 0) {
            gl.UseProgram(p_layer);
            gl.Uniform1i(gl.GetUniformLocation(p_layer, "tex"), 0);
            gl.Enable(GL_BLEND);
            gl.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            for (int l = 0; l < 6; l++) {
                gl.Uniform2f(gl.GetUniformLocation(p_layer, "shift"), 0.01f * (f + 3) + 0.13f * l, 0.07f * l);
                gl.Uniform1f(gl.GetUniformLocation(p_layer, "alpha"), 0.5f);
                fullscreen();
            }
            gl.Disable(GL_BLEND);
        } else {
            gl.UseProgram(p_blur);
            gl.Uniform1i(gl.GetUniformLocation(p_blur, "tex"), 0);
            gl.Uniform2f(gl.GetUniformLocation(p_blur, "shift"), 0.01f * (f + 3), 0.0f);
            fullscreen();
        }
        gl.Finish();
    }
    double t1 = now_ms();
    /* One pixel back, so the work cannot have been skipped. If glFinish had
     * returned before the GPU was done, the backlog would show up here. */
    gl.ReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, probe);
    *probe_ms = now_ms() - t1;
    return (t1 - t0) / frames;
}

int main(int argc, char **argv)
{
    const char *libs = "/data/local/tmp/gpu/lib", *dump = NULL;
    int W = 1080, H = 2400, frames = 30, do_bench = 1, with_depth = 1, repeat = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--libs") && i + 1 < argc) libs = argv[++i];
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &W, &H);
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump = argv[++i];
        else if (!strcmp(argv[i], "--no-bench")) do_bench = 0;
        else if (!strcmp(argv[i], "--no-depth")) with_depth = 0;
        else if (!strcmp(argv[i], "--repeat") && i + 1 < argc) repeat = atoi(argv[++i]);
        else { printf("usage: %s --libs DIR [--size WxH] [--frames N] [--repeat N] [--no-depth] [--dump FILE] [--no-bench]\n", argv[0]); return 2; }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("== egl_offscreen: libs %s, target %dx%d\n", libs, W, H);
    double t_start = now_ms();
    if (glt_load(libs))
        return 1;
    struct glt_ctx c;
    if (glt_init(&c, EGL_PBUFFER_BIT))
        return 1;
    printf("init time: %.0f ms\n", now_ms() - t_start);
    if (c.es_major < 3) { printf("no ES3 context\n"); return 1; }

    GLuint fbo, color, depth;
    gl.GenTextures(1, &color);
    gl.BindTexture(GL_TEXTURE_2D, color);
    gl.TexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, W, H);
    gl.GenRenderbuffers(1, &depth);
    gl.BindRenderbuffer(GL_RENDERBUFFER, depth);
    gl.RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, W, H);
    gl.GenFramebuffers(1, &fbo);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    if (with_depth)
        gl.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    GLenum st = gl.CheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) { printf("framebuffer incomplete: 0x%x\n", st); return 1; }

    uint8_t *img = malloc((size_t)W * H * 4);
    long bad = 0;
    gl.PixelStorei(GL_PACK_ALIGNMENT, 1);
    for (int r = 0; r < repeat; r++) {
        double t0 = now_ms();
        scene_draw(W, H, with_depth);
        gl.Finish();
        double t1 = now_ms();
        memset(img, 0x5a, (size_t)W * H * 4);
        gl.ReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, img);
        double t2 = now_ms();
        GLenum err = gl.GetError();
        printf("scene pass %d: draw+finish %.1f ms%s, full readback %.1f ms, glGetError 0x%x\n", r,
               t1 - t0, r ? "" : " (includes shader compiles)", t2 - t1, err);
        bad += scene_check(img, W * 4, W, H, with_depth, 0, "offscreen scene");
    }
    if (dump) {
        FILE *f = fopen(dump, "wb");
        if (f) { fwrite(img, 4, (size_t)W * H, f); fclose(f); printf("dumped RGBA (bottom row first) to %s\n", dump); }
    }

    if (do_bench) {
        /* a 512x512 mipmapped source texture */
        uint8_t *t = malloc(512 * 512 * 4);
        for (int j = 0; j < 512; j++)
            for (int i = 0; i < 512; i++) {
                uint8_t *p = t + (j * 512 + i) * 4;
                p[0] = (uint8_t)(i / 2); p[1] = (uint8_t)(j / 2); p[2] = (uint8_t)((i ^ j) & 255); p[3] = 255;
            }
        GLuint tex;
        gl.GenTextures(1, &tex);
        gl.BindTexture(GL_TEXTURE_2D, tex);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
        gl.GenerateMipmap(GL_TEXTURE_2D);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        free(t);
        uint8_t probe[4];
        double probe_ms;
        double ms = bench(0, W, H, frames, tex, probe, &probe_ms);
        printf("bench blend6 (6 blended textured layers, %dx%d): %.2f ms/frame = %.1f fps over %d frames; "
               "then 1-pixel readback %.2f ms, value %u,%u,%u,%u\n",
               W, H, ms, 1000.0 / ms, frames, probe_ms, probe[0], probe[1], probe[2], probe[3]);
        ms = bench(1, W, H, frames, tex, probe, &probe_ms);
        printf("bench blur13 (13-tap full-target pass, %dx%d): %.2f ms/frame = %.1f fps over %d frames; "
               "then 1-pixel readback %.2f ms, value %u,%u,%u,%u\n",
               W, H, ms, 1000.0 / ms, frames, probe_ms, probe[0], probe[1], probe[2], probe[3]);
        printf("glGetError after bench: 0x%x\n", gl.GetError());
    }

    egl.MakeCurrent(c.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    egl.DestroySurface(c.dpy, c.pbuffer);
    egl.DestroyContext(c.dpy, c.ctx);
    egl.Terminate(c.dpy);
    printf("== egl_offscreen: %s\n", bad ? "FAIL" : "PASS");
    return bad ? 1 : 0;
}
