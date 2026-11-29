/* Shared pieces of the N30 GPU driver tests.
 *
 * The tests never link libEGL/libGLESv2: they dlopen the two libraries of the
 * stack under test by absolute path (--libs DIR), so the same binary measures
 *   - the new GPU stack            --libs /data/local/tmp/gpu/lib
 *   - the installed software stack --libs /vendor/lib64/chipsetsdk
 *     (both: Mesa's libEGL.so.1.0.0 + libGLESv2.so.2.0.0, no system wrapper)
 *   - what applications get        --libs /system/lib64/platformsdk
 *     (OpenHarmony's EGL/GLES wrapper libEGL.so + libGLESv3.so, which loads
 *     libEGL_impl.so / libGLESv*_impl.so by name from the library path)
 */
#ifndef GLT_H
#define GLT_H

#include <dirent.h>
#include <dlfcn.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#include <GLES2/gl2ext.h>

#define EGL_FUNCS(X) \
    X(EGLDisplay, GetDisplay, (EGLNativeDisplayType)) \
    X(EGLBoolean, Initialize, (EGLDisplay, EGLint *, EGLint *)) \
    X(EGLBoolean, Terminate, (EGLDisplay)) \
    X(const char *, QueryString, (EGLDisplay, EGLint)) \
    X(EGLBoolean, BindAPI, (EGLenum)) \
    X(EGLBoolean, ChooseConfig, (EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *)) \
    X(EGLBoolean, GetConfigAttrib, (EGLDisplay, EGLConfig, EGLint, EGLint *)) \
    X(EGLContext, CreateContext, (EGLDisplay, EGLConfig, EGLContext, const EGLint *)) \
    X(EGLBoolean, DestroyContext, (EGLDisplay, EGLContext)) \
    X(EGLSurface, CreatePbufferSurface, (EGLDisplay, EGLConfig, const EGLint *)) \
    X(EGLSurface, CreateWindowSurface, (EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint *)) \
    X(EGLBoolean, DestroySurface, (EGLDisplay, EGLSurface)) \
    X(EGLBoolean, QuerySurface, (EGLDisplay, EGLSurface, EGLint, EGLint *)) \
    X(EGLBoolean, MakeCurrent, (EGLDisplay, EGLSurface, EGLSurface, EGLContext)) \
    X(EGLBoolean, SwapBuffers, (EGLDisplay, EGLSurface)) \
    X(EGLBoolean, SwapInterval, (EGLDisplay, EGLint)) \
    X(EGLint, GetError, (void)) \
    X(void *, GetProcAddress, (const char *))

#define GL_FUNCS(X) \
    X(const GLubyte *, GetString, (GLenum)) \
    X(const GLubyte *, GetStringi, (GLenum, GLuint)) \
    X(void, GetIntegerv, (GLenum, GLint *)) \
    X(GLenum, GetError, (void)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, ClearDepthf, (GLfloat)) \
    X(void, Clear, (GLbitfield)) \
    X(void, Enable, (GLenum)) \
    X(void, Disable, (GLenum)) \
    X(void, DepthFunc, (GLenum)) \
    X(void, BlendFunc, (GLenum, GLenum)) \
    X(void, Finish, (void)) \
    X(void, Flush, (void)) \
    X(void, PixelStorei, (GLenum, GLint)) \
    X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, CompileShader, (GLuint)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, DeleteShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, BindAttribLocation, (GLuint, GLuint, const GLchar *)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, GetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, UseProgram, (GLuint)) \
    X(GLint, GetUniformLocation, (GLuint, const GLchar *)) \
    X(void, Uniform1i, (GLint, GLint)) \
    X(void, Uniform1f, (GLint, GLfloat)) \
    X(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, GenTextures, (GLsizei, GLuint *)) \
    X(void, DeleteTextures, (GLsizei, const GLuint *)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, ActiveTexture, (GLenum)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, TexStorage2D, (GLenum, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, GenerateMipmap, (GLenum)) \
    X(void, GenFramebuffers, (GLsizei, GLuint *)) \
    X(void, DeleteFramebuffers, (GLsizei, const GLuint *)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(void, FramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, GenRenderbuffers, (GLsizei, GLuint *)) \
    X(void, DeleteRenderbuffers, (GLsizei, const GLuint *)) \
    X(void, BindRenderbuffer, (GLenum, GLuint)) \
    X(void, RenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei)) \
    X(void, GenBuffers, (GLsizei, GLuint *)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void, GenVertexArrays, (GLsizei, GLuint *)) \
    X(void, BindVertexArray, (GLuint))

struct egl_api {
#define X(r, n, a) r (*n) a;
    EGL_FUNCS(X)
#undef X
    /* extensions, through eglGetProcAddress; may be NULL */
    EGLImageKHR (*CreateImageKHR)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *);
    EGLBoolean (*DestroyImageKHR)(EGLDisplay, EGLImageKHR);
    EGLSyncKHR (*CreateSyncKHR)(EGLDisplay, EGLenum, const EGLint *);
    EGLBoolean (*DestroySyncKHR)(EGLDisplay, EGLSyncKHR);
    EGLint (*ClientWaitSyncKHR)(EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR);
    EGLint (*DupNativeFenceFDANDROID)(EGLDisplay, EGLSyncKHR);
};
struct gl_api {
#define X(r, n, a) r (*n) a;
    GL_FUNCS(X)
#undef X
    void (*EGLImageTargetTexture2DOES)(GLenum, GLeglImageOES);
    void (*EGLImageTargetRenderbufferStorageOES)(GLenum, GLeglImageOES);
};

static struct egl_api egl;
static struct gl_api gl;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static int glt_load(const char *libdir)
{
    char path[512];
    const char *egl_name = "libEGL.so.1.0.0", *gles_name = "libGLESv2.so.2.0.0";
    snprintf(path, sizeof path, "%s/%s", libdir, egl_name);
    FILE *probe = fopen(path, "r");
    if (probe) {
        fclose(probe);
    } else {                      /* not a Mesa directory: the system wrapper's names */
        egl_name = "libEGL.so";
        gles_name = "libGLESv3.so";
        snprintf(path, sizeof path, "%s/%s", libdir, egl_name);
    }
    void *he = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (!he) { printf("dlopen %s: %s\n", path, dlerror()); return -1; }
    snprintf(path, sizeof path, "%s/%s", libdir, gles_name);
    void *hg = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
    if (!hg) { printf("dlopen %s: %s\n", path, dlerror()); return -1; }
#define X(r, n, a) if (!(egl.n = (r (*) a)dlsym(he, "egl" #n))) { printf("missing egl" #n "\n"); return -1; }
    EGL_FUNCS(X)
#undef X
#define X(r, n, a) if (!(gl.n = (r (*) a)dlsym(hg, "gl" #n))) { printf("missing gl" #n "\n"); return -1; }
    GL_FUNCS(X)
#undef X
    egl.CreateImageKHR = egl.GetProcAddress("eglCreateImageKHR");
    egl.DestroyImageKHR = egl.GetProcAddress("eglDestroyImageKHR");
    egl.CreateSyncKHR = egl.GetProcAddress("eglCreateSyncKHR");
    egl.DestroySyncKHR = egl.GetProcAddress("eglDestroySyncKHR");
    egl.ClientWaitSyncKHR = egl.GetProcAddress("eglClientWaitSyncKHR");
    egl.DupNativeFenceFDANDROID = egl.GetProcAddress("eglDupNativeFenceFDANDROID");
    gl.EGLImageTargetTexture2DOES = egl.GetProcAddress("glEGLImageTargetTexture2DOES");
    gl.EGLImageTargetRenderbufferStorageOES = egl.GetProcAddress("glEGLImageTargetRenderbufferStorageOES");
    /* which files actually got mapped: proof of which driver stack is under test */
    FILE *maps = fopen("/proc/self/maps", "r");
    if (maps) {
        char line[512], seen[16][256];
        int nseen = 0;
        while (fgets(line, sizeof line, maps)) {
            char *p = strchr(line, '/');
            if (!p || !(strstr(p, "libEGL") || strstr(p, "libGLES") || strstr(p, "gallium") || strstr(p, "vulkan")))
                continue;
            p[strcspn(p, "\n")] = 0;
            int dup = 0;
            for (int i = 0; i < nseen; i++) dup |= !strcmp(seen[i], p);
            if (!dup && nseen < 16) { snprintf(seen[nseen++], 256, "%s", p); printf("loaded: %s\n", p); }
        }
        fclose(maps);
    }
    return 0;
}

struct glt_ctx {
    EGLDisplay dpy;
    EGLConfig cfg;
    EGLContext ctx;
    EGLSurface pbuffer;
    int es_major;
};

/* Display, an RGBA8888 config, an ES3 context (ES2 if refused) and a small
 * pbuffer made current. surface_bits: EGL_PBUFFER_BIT and/or EGL_WINDOW_BIT. */
static int glt_init(struct glt_ctx *c, EGLint surface_bits)
{
    c->dpy = egl.GetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    if (!egl.Initialize(c->dpy, &maj, &min)) { printf("eglInitialize failed: 0x%x\n", egl.GetError()); return -1; }
    printf("EGL %d.%d  vendor: %s  version: %s\n", maj, min, egl.QueryString(c->dpy, EGL_VENDOR),
           egl.QueryString(c->dpy, EGL_VERSION));
    printf("EGL extensions: %s\n", egl.QueryString(c->dpy, EGL_EXTENSIONS));
    egl.BindAPI(EGL_OPENGL_ES_API);
    const EGLint cfg_attr[] = {
        EGL_SURFACE_TYPE, surface_bits, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_SAMPLES, 0, EGL_NONE };
    EGLint n = 0;
    if (!egl.ChooseConfig(c->dpy, cfg_attr, &c->cfg, 1, &n) || n < 1) {
        printf("eglChooseConfig: no RGBA8888 ES3 config (0x%x)\n", egl.GetError());
        return -1;
    }
    EGLint id = 0, vis = 0;
    egl.GetConfigAttrib(c->dpy, c->cfg, EGL_CONFIG_ID, &id);
    egl.GetConfigAttrib(c->dpy, c->cfg, EGL_NATIVE_VISUAL_ID, &vis);
    printf("config id %d native visual %d\n", id, vis);
    const EGLint ctx3[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    const EGLint ctx2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    c->es_major = 3;
    c->ctx = egl.CreateContext(c->dpy, c->cfg, EGL_NO_CONTEXT, ctx3);
    if (c->ctx == EGL_NO_CONTEXT) {
        c->es_major = 2;
        c->ctx = egl.CreateContext(c->dpy, c->cfg, EGL_NO_CONTEXT, ctx2);
    }
    if (c->ctx == EGL_NO_CONTEXT) { printf("eglCreateContext failed: 0x%x\n", egl.GetError()); return -1; }
    const EGLint pb[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
    c->pbuffer = egl.CreatePbufferSurface(c->dpy, c->cfg, pb);
    if (c->pbuffer == EGL_NO_SURFACE) { printf("eglCreatePbufferSurface failed: 0x%x\n", egl.GetError()); return -1; }
    if (!egl.MakeCurrent(c->dpy, c->pbuffer, c->pbuffer, c->ctx)) {
        printf("eglMakeCurrent failed: 0x%x\n", egl.GetError());
        return -1;
    }
    printf("GL_VENDOR:   %s\n", gl.GetString(GL_VENDOR));
    printf("GL_RENDERER: %s\n", gl.GetString(GL_RENDERER));
    printf("GL_VERSION:  %s\n", gl.GetString(GL_VERSION));
    printf("GLSL:        %s\n", gl.GetString(GL_SHADING_LANGUAGE_VERSION));
    GLint next = 0, maxtex = 0;
    gl.GetIntegerv(GL_NUM_EXTENSIONS, &next);
    gl.GetIntegerv(GL_MAX_TEXTURE_SIZE, &maxtex);
    printf("GL extensions: %d, GL_MAX_TEXTURE_SIZE %d\n", next, maxtex);
    printf("GL extension list:");
    for (GLint i = 0; i < next; i++)
        printf(" %s", (const char *)gl.GetStringi(GL_EXTENSIONS, i));
    printf("\n");
    return 0;
}

static int glt_has_gl_ext(const char *name)
{
    GLint n = 0;
    gl.GetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++)
        if (!strcmp((const char *)gl.GetStringi(GL_EXTENSIONS, i), name))
            return 1;
    return 0;
}

static GLuint glt_program(const char *vs_src, const char *fs_src)
{
    GLuint sh[2] = { gl.CreateShader(GL_VERTEX_SHADER), gl.CreateShader(GL_FRAGMENT_SHADER) };
    const char *src[2] = { vs_src, fs_src };
    GLuint prog = gl.CreateProgram();
    for (int i = 0; i < 2; i++) {
        GLint ok = 0;
        gl.ShaderSource(sh[i], 1, &src[i], NULL);
        gl.CompileShader(sh[i]);
        gl.GetShaderiv(sh[i], GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[1024];
            gl.GetShaderInfoLog(sh[i], sizeof log, NULL, log);
            printf("shader %d compile failed: %s\n", i, log);
            exit(1);
        }
        gl.AttachShader(prog, sh[i]);
    }
    gl.BindAttribLocation(prog, 0, "pos");
    gl.LinkProgram(prog);
    GLint ok = 0;
    gl.GetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        gl.GetProgramInfoLog(prog, sizeof log, NULL, log);
        printf("program link failed: %s\n", log);
        exit(1);
    }
    return prog;
}

/* ---- the known scene -------------------------------------------------------
 * Drawn into whatever framebuffer is bound, W x H, RGBA8, and mirrored on the
 * CPU by scene_expected() so every pixel can be checked:
 *   1. clear to (51,102,153,255)
 *   2. every pixel = (x & 255, y & 255, (x ^ y) & 255, 255) from gl_FragCoord
 *   3. four solid rectangles at exact pixel edges
 *   4. depth test: a near red rectangle must hide the far green one drawn later
 *   5. a 256x256 texture drawn 1:1 with nearest filtering
 *   6. a white rectangle blended at alpha 128/255 (checked to +-1)
 * Pixel coordinates are GL's: origin bottom left.
 */
static const char *scene_vs =
    "#version 300 es\n"
    "in vec4 pos;\n"
    "void main() { gl_Position = pos; }\n";
static const char *scene_fs_pattern =
    "#version 300 es\n"
    "precision highp float;\n"
    "out vec4 o;\n"
    "void main() {\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  o = vec4(float(p.x & 255), float(p.y & 255), float((p.x ^ p.y) & 255), 255.0) / 255.0;\n"
    "}\n";
static const char *scene_fs_color =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform vec4 color;\n"
    "out vec4 o;\n"
    "void main() { o = color; }\n";
static const char *scene_fs_tex =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D tex;\n"
    "uniform vec2 origin;\n"
    "out vec4 o;\n"
    "void main() { o = texelFetch(tex, ivec2(gl_FragCoord.xy - origin), 0); }\n";

struct rect { int x0, y0, x1, y1; };  /* [x0,x1) x [y0,y1) in pixels */

static void scene_rect(const struct rect *r, float z, int W, int H)
{
    float x0 = 2.0f * r->x0 / W - 1.0f, x1 = 2.0f * r->x1 / W - 1.0f;
    float y0 = 2.0f * r->y0 / H - 1.0f, y1 = 2.0f * r->y1 / H - 1.0f;
    const GLfloat v[] = { x0, y0, z, x1, y0, z, x0, y1, z, x1, y1, z };
    gl.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, v);
    gl.EnableVertexAttribArray(0);
    gl.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

struct scene_geom {
    struct rect solid[4], dnear, dfar, tex, blend;
};
static const uint8_t scene_solid_rgba[4][4] = {
    { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 }, { 255, 255, 0, 255 } };

static void scene_layout(struct scene_geom *g, int W, int H)
{
    int w = W / 8, h = H / 16;
    for (int i = 0; i < 4; i++)
        g->solid[i] = (struct rect){ w * (1 + (i % 2) * 4), h * (1 + (i / 2) * 2), w * (3 + (i % 2) * 4), h * (2 + (i / 2) * 2) };
    g->dnear = (struct rect){ W / 4, H / 2, W / 2, H / 2 + H / 8 };
    g->dfar = (struct rect){ W / 4 + W / 8, H / 2 + H / 16, W / 2 + W / 8, H / 2 + H / 8 + H / 16 };
    g->tex = (struct rect){ W / 2 + 13, H / 4 + 7, W / 2 + 13 + 256, H / 4 + 7 + 256 };
    g->blend = (struct rect){ W / 16, H - H / 4, W - W / 16, H - H / 8 };
}

static void scene_tex_pixel(int i, int j, uint8_t *p)
{
    p[0] = (uint8_t)(i * 3 + 1); p[1] = (uint8_t)(j * 5 + 2); p[2] = (uint8_t)(i ^ (j * 7)); p[3] = 255;
}

static void scene_draw(int W, int H, int with_depth)
{
    static GLuint p_pattern, p_color, p_tex, tex;
    struct scene_geom g;
    scene_layout(&g, W, H);
    if (!p_pattern) {
        p_pattern = glt_program(scene_vs, scene_fs_pattern);
        p_color = glt_program(scene_vs, scene_fs_color);
        p_tex = glt_program(scene_vs, scene_fs_tex);
        uint8_t *t = malloc(256 * 256 * 4);
        for (int j = 0; j < 256; j++)
            for (int i = 0; i < 256; i++)
                scene_tex_pixel(i, j, t + (j * 256 + i) * 4);
        gl.GenTextures(1, &tex);
        gl.BindTexture(GL_TEXTURE_2D, tex);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        gl.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
        free(t);
    }
    gl.Viewport(0, 0, W, H);
    gl.Disable(GL_SCISSOR_TEST);
    gl.Disable(GL_BLEND);
    gl.Disable(GL_DEPTH_TEST);
    gl.ClearColor(0.2f, 0.4f, 0.6f, 1.0f);
    gl.ClearDepthf(1.0f);
    gl.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    const struct rect full = { 0, 0, W, H };
    gl.UseProgram(p_pattern);
    scene_rect(&full, 0.0f, W, H);

    gl.UseProgram(p_color);
    GLint ucolor = gl.GetUniformLocation(p_color, "color");
    for (int i = 0; i < 4; i++) {
        const uint8_t *c = scene_solid_rgba[i];
        gl.Uniform4f(ucolor, c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f, c[3] / 255.0f);
        scene_rect(&g.solid[i], 0.0f, W, H);
    }

    if (with_depth) {
        gl.Enable(GL_DEPTH_TEST);
        gl.DepthFunc(GL_LESS);
    }
    gl.Uniform4f(ucolor, 1.0f, 0.0f, 0.0f, 1.0f);
    scene_rect(&g.dnear, 0.0f, W, H);    /* window z 0.5 */
    gl.Uniform4f(ucolor, 0.0f, 1.0f, 0.0f, 1.0f);
    scene_rect(&g.dfar, 0.6f, W, H);     /* window z 0.8: behind */
    gl.Disable(GL_DEPTH_TEST);

    gl.UseProgram(p_tex);
    gl.ActiveTexture(GL_TEXTURE0);
    gl.BindTexture(GL_TEXTURE_2D, tex);
    gl.Uniform1i(gl.GetUniformLocation(p_tex, "tex"), 0);
    gl.Uniform2f(gl.GetUniformLocation(p_tex, "origin"), (float)g.tex.x0, (float)g.tex.y0);
    scene_rect(&g.tex, 0.0f, W, H);

    gl.UseProgram(p_color);
    gl.Enable(GL_BLEND);
    gl.BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    gl.Uniform4f(ucolor, 1.0f, 1.0f, 1.0f, 128.0f / 255.0f);
    scene_rect(&g.blend, 0.0f, W, H);
    gl.Disable(GL_BLEND);
}

static int in_rect(const struct rect *r, int x, int y)
{
    return x >= r->x0 && x < r->x1 && y >= r->y0 && y < r->y1;
}

/* Expected RGBA at GL pixel (x, y); *tol is the allowed per-channel error.
 * with_depth 0 = the framebuffer has no depth buffer, so the far rectangle,
 * drawn last, wins. */
static void scene_expected(const struct scene_geom *g, int x, int y, int with_depth, uint8_t *p, int *tol)
{
    *tol = 0;
    p[0] = x & 255; p[1] = y & 255; p[2] = (x ^ y) & 255; p[3] = 255;
    for (int i = 0; i < 4; i++)
        if (in_rect(&g->solid[i], x, y))
            memcpy(p, scene_solid_rgba[i], 4);
    int n = in_rect(&g->dnear, x, y), f = in_rect(&g->dfar, x, y);
    if (f && (!n || !with_depth)) { p[0] = 0; p[1] = 255; p[2] = 0; p[3] = 255; }
    else if (n) { p[0] = 255; p[1] = 0; p[2] = 0; p[3] = 255; }
    if (in_rect(&g->tex, x, y))
        scene_tex_pixel(x - g->tex.x0, y - g->tex.y0, p);
    if (in_rect(&g->blend, x, y)) {
        /* src (255,255,255,128) with SRC_ALPHA, ONE_MINUS_SRC_ALPHA */
        static const double src[4] = { 255.0, 255.0, 255.0, 128.0 };
        for (int c = 0; c < 4; c++)
            p[c] = (uint8_t)((src[c] * 128.0 + p[c] * 127.0) / 255.0 + 0.5);
        *tol = 1;
    }
}

/* Compare a W x H RGBA8 image, rows `stride` bytes apart, against the scene.
 * flip_y: row 0 of the image is the top row (a window/scanout buffer) rather
 * than GL's bottom row. Returns the number of wrong pixels. */
/* Clean the CPU data cache for [p, p+n): any dirty line is written to memory now.
 * Needed on this phone for freshly allocated display (msm_drm) buffers: the
 * kernel leaves the zeroes it cleared their pages with in the CPU cache, and
 * they reach memory at some later time - also after a GPU has rendered there. */
static void glt_cache_clean(void *p, size_t n)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = 4u << ((ctr >> 16) & 0xf);
    uintptr_t a = (uintptr_t)p & ~(line - 1), e = (uintptr_t)p + n;
    for (; a < e; a += line)
        __asm__ volatile("dc cvac, %0" : : "r"(a) : "memory");
    __asm__ volatile("dsb ish" : : : "memory");
}

/* What a per-frame leak would show up in: open fds, resident memory, and the
 * kernel GPU driver's own per-process accounting. Returns the number of open
 * fds and leaves the resident set size in glt_rss_kb. */
static long glt_rss_kb, glt_rss_anon_kb;
static int glt_resources(const char *when)
{
    int nfd = 0;
    long rss = 0, rss_file = 0, rss_shmem = 0;
    char line[256], path[300];
    struct { char name[64]; int n; } kind[24];
    int nkind = 0;
    struct dirent *e;
    DIR *d = opendir("/proc/self/fd");
    while (d && (e = readdir(d))) {
        char target[256];
        if (e->d_name[0] == '.' || atoi(e->d_name) == dirfd(d))
            continue;
        snprintf(path, sizeof path, "/proc/self/fd/%s", e->d_name);
        ssize_t len = readlink(path, target, sizeof target - 1);
        if (len < 0)
            continue;
        target[len] = 0;
        nfd++;
        /* "socket:[123]" -> "socket", "/dmabuf:name" -> "/dmabuf" */
        target[strcspn(target, "[")] = 0;
        if (!strncmp(target, "/dmabuf", 7)) target[7] = 0;
        size_t tl = strlen(target);
        if (tl && target[tl - 1] == ':') target[tl - 1] = 0;
        target[63] = 0;
        int k = 0;
        while (k < nkind && strcmp(kind[k].name, target)) k++;
        if (k == nkind && nkind < 24) { strcpy(kind[k].name, target); kind[k].n = 0; nkind++; }
        if (k < nkind) kind[k].n++;
    }
    if (d) closedir(d);
    FILE *f = fopen("/proc/self/status", "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "VmRSS:", 6)) rss = atol(line + 6);
            if (!strncmp(line, "RssAnon:", 8)) glt_rss_anon_kb = atol(line + 8);
            if (!strncmp(line, "RssFile:", 8)) rss_file = atol(line + 8);
            if (!strncmp(line, "RssShmem:", 9)) rss_shmem = atol(line + 9);
        }
        fclose(f);
    }
    printf("resources %s: %d open fds (", when, nfd);
    for (int k = 0; k < nkind; k++)
        printf("%s%d %s", k ? ", " : "", kind[k].n, kind[k].name);
    glt_rss_kb = rss;
    printf("), VmRSS %ld kB (anon %ld, file %ld, shmem %ld); KGSL:", rss, glt_rss_anon_kb, rss_file, rss_shmem);
    snprintf(path, sizeof path, "/sys/class/kgsl/kgsl/proc/%d", (int)getpid());
    d = opendir(path);
    int any = 0;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        snprintf(path, sizeof path, "/sys/class/kgsl/kgsl/proc/%d/%s", (int)getpid(), e->d_name);
        f = fopen(path, "r");
        if (!f)
            continue;
        if (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\n")] = 0;
            printf(" %s=%s", e->d_name, line);
            any = 1;
        }
        fclose(f);
    }
    if (d) closedir(d);
    printf("%s\n", any ? "" : " (this process has no KGSL context)");
    return nfd;
}

static int glt_quiet;      /* scene_check reports only failures */

static long scene_check(const uint8_t *img, int stride, int W, int H, int with_depth, int flip_y, const char *what)
{
    struct scene_geom g;
    scene_layout(&g, W, H);
    long bad = 0, inexact = 0;
    int maxdiff = 0, shown = 0;
    int bx0 = W, by0 = H, bx1 = -1, by1 = -1;   /* bounding box of the wrong pixels, image rows */
    uint32_t sum = 2166136261u;
    for (int row = 0; row < H; row++) {
        int y = flip_y ? H - 1 - row : row;
        const uint8_t *line = img + (size_t)row * stride;
        for (int x = 0; x < W; x++) {
            uint8_t e[4];
            int tol, d = 0;
            scene_expected(&g, x, y, with_depth, e, &tol);
            for (int c = 0; c < 4; c++) {
                int dc = abs((int)line[x * 4 + c] - (int)e[c]);
                if (dc > d) d = dc;
                sum = (sum ^ line[x * 4 + c]) * 16777619u;
            }
            if (d > maxdiff) maxdiff = d;
            if (d) inexact++;
            if (d > tol) {
                if (shown++ < 5)
                    printf("  wrong pixel (%d,%d): got %u,%u,%u,%u expected %u,%u,%u,%u\n", x, y,
                           line[x * 4], line[x * 4 + 1], line[x * 4 + 2], line[x * 4 + 3], e[0], e[1], e[2], e[3]);
                bad++;
                if (x < bx0) bx0 = x;
                if (x > bx1) bx1 = x;
                if (row < by0) by0 = row;
                if (row > by1) by1 = row;
            }
        }
    }
    if (bad)
        printf("  wrong pixels lie in image columns %d..%d, image rows %d..%d (row 0 = %s)\n", bx0, bx1, by0, by1,
               flip_y ? "top" : "bottom");
    if (bad || !glt_quiet)
        printf("%s: %dx%d = %ld pixels checked, %ld wrong, %ld off by one in the blended area, max channel error %d, fnv1a %08x -> %s\n",
               what, W, H, (long)W * H, bad, inexact - bad, maxdiff, sum, bad ? "FAIL" : "PASS");
    return bad;
}

#endif
