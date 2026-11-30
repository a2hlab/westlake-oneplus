/* avcenc-test: drive libavcenc_ohos.z.so the way OpenHarmony's codec service does, on
 * generated pictures, without the service.
 *
 *   avcenc-test LIBRARY WIDTH HEIGHT FRAMES OUT.h264 RAW.yuv [FPS [BITRATE [IPERIOD [IDR_AT]]]]
 *
 * The parameter sets are asked for first (a call without a picture), then one call per
 * frame with I420 planes whose strides are wider than the picture, times in nanoseconds,
 * a key frame request at frame IDR_AT, and the call without a picture at the end.  The
 * frame types that come back are compared with the service's own count of where the key
 * frames fall.  OUT.h264 gets the parameter sets in front of every key frame.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "AvcEnc_Typedef.h"

static void log_fn(uint32_t ch, IHW264VIDEO_ALG_LOG_LEVEL level, uint8_t *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[ch %u, level %d] ", ch, (int)level);
    vfprintf(stderr, (const char *)fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

static void draw(uint8_t *y, uint8_t *u, uint8_t *v, unsigned w, unsigned h, unsigned ys, unsigned cs, unsigned n)
{
    for (unsigned r = 0; r < h; r++)
        for (unsigned c = 0; c < w; c++)
            y[r * ys + c] = (uint8_t)(16 + ((c + 3 * n) / 2 + r / 3 + (((c + 5 * n) / 64 + r / 64) & 1) * 60) % 200);
    unsigned bx = (17 * n) % (w > 96 ? w - 96 : 1), by = (9 * n) % (h > 96 ? h - 96 : 1);
    for (unsigned r = by; r < by + 96 && r < h; r++) memset(y + r * ys + bx, 235, bx + 96 <= w ? 96 : w - bx);
    for (unsigned r = 0; r < h / 2; r++)
        for (unsigned c = 0; c < w / 2; c++) {
            u[r * cs + c] = (uint8_t)(64 + (c * 128 / (w / 2) + 2 * n) % 128);
            v[r * cs + c] = (uint8_t)(64 + (r * 128 / (h / 2) + 3 * n) % 128);
        }
}

int main(int argc, char **argv)
{
    if (argc < 7) {
        fprintf(stderr, "usage: avcenc-test LIBRARY WIDTH HEIGHT FRAMES OUT.h264 RAW.yuv [FPS [BITRATE [IPERIOD [IDR_AT]]]]\n");
        return 2;
    }
    void *lib = dlopen(argv[1], RTLD_LAZY);
    if (!lib) {
        fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
    uint32_t (*init)(AVC_ENC_HANDLE *, AVC_ENC_INIT_PARAM *) = dlsym(lib, "InitEncoder");
    uint32_t (*encode)(AVC_ENC_HANDLE, AVC_ENC_INARGS *, AVC_ENC_OUTARGS *) = dlsym(lib, "EncodeProcess");
    uint32_t (*release)(AVC_ENC_HANDLE) = dlsym(lib, "ReleaseEncoder");
    if (!init || !encode || !release) {
        fprintf(stderr, "the library lacks one of the three functions\n");
        return 1;
    }
    unsigned w = (unsigned)atoi(argv[2]), h = (unsigned)atoi(argv[3]), frames = (unsigned)atoi(argv[4]);
    unsigned fps = argc > 7 ? (unsigned)atoi(argv[7]) : 30, bitrate = argc > 8 ? (unsigned)atoi(argv[8]) : 4000000;
    unsigned iperiod = argc > 9 ? (unsigned)atoi(argv[9]) : 30, idr_at = argc > 10 ? (unsigned)atoi(argv[10]) : ~0u;
    FILE *out = fopen(argv[5], "wb"), *raw = strcmp(argv[6], "-") ? fopen(argv[6], "wb") : NULL;
    if (!out) return 1;

    AVC_ENC_INIT_PARAM ip = {.uiChannelID = 3, .logFxn = log_fn, .width = w, .height = h, .encMode = MODE_VBR,
                             .frameRate = fps, .bitrate = bitrate, .qp = 0, .qpMax = 51, .qpMin = 0, .iperiod = iperiod,
                             .colorFmt = YUV_420P, .range = 0, .primaries = 1, .transfer = 1, .matrix = 1, .level = 41,
                             .profile = PROFILE_HIGH};
    AVC_ENC_HANDLE enc = NULL;
    uint32_t r = init(&enc, &ip);
    printf("InitEncoder: %u, handle %s\n", r, enc ? "set" : "NULL");
    if (r || !enc) return 1;

    unsigned ys = w + 32, cs = w / 2 + 16;      /* strides wider than the picture, as a surface may have */
    uint8_t *y = malloc((size_t)ys * h), *u = malloc((size_t)cs * h / 2), *v = malloc((size_t)cs * h / 2);
    uint32_t room = 1474560;                    /* what the service gives */
    uint8_t *stream = malloc(room), header[1024];
    if (!y || !u || !v || !stream) return 1;
    memset(y, 0, (size_t)ys * h);
    memset(u, 0, (size_t)cs * h / 2);
    memset(v, 0, (size_t)cs * h / 2);

    AVC_ENC_INARGS in;
    AVC_ENC_OUTARGS o;
    memset(&in, 0xa5, sizeof(in));              /* what the service leaves unset is unset here too */
    memset(&o, 0, sizeof(o));
    in.colorFmt = YUV_420P;
    for (int i = 0; i < IV_MAX_RAW_COMPONENTS; i++) {
        in.inputBufs[i] = NULL;
        in.width[i] = in.height[i] = in.stride[i] = 0;
    }
    o.streamBuf = stream;
    o.size = room;
    r = encode(enc, &in, &o);
    printf("parameter sets: %u, type %u, %u bytes:", r, o.encodedFrameType, o.bytes);
    for (uint32_t i = 0; i < o.bytes && i < 40; i++) printf(" %02x", stream[i]);
    printf("\n");
    if (r || !o.bytes || o.bytes > sizeof(header) || o.encodedFrameType == 1 || o.encodedFrameType == 3) return 1;
    uint32_t header_size = o.bytes;
    memcpy(header, stream, header_size);

    unsigned gop = 0, keys = 0, wrong = 0, bad_time = 0;
    size_t total = 0;
    for (unsigned n = 0; n < frames; n++) {
        draw(y, u, v, w, h, ys, cs, n);
        if (raw) {
            for (unsigned i = 0; i < h; i++) fwrite(y + (size_t)i * ys, 1, w, raw);
            for (unsigned i = 0; i < h / 2; i++) fwrite(u + (size_t)i * cs, 1, w / 2, raw);
            for (unsigned i = 0; i < h / 2; i++) fwrite(v + (size_t)i * cs, 1, w / 2, raw);
        }
        in.inputBufs[0] = y; in.inputBufs[1] = u; in.inputBufs[2] = v;
        in.width[0] = w; in.width[1] = in.width[2] = w / 2;
        in.height[0] = h; in.height[1] = in.height[2] = h / 2;
        in.stride[0] = ys; in.stride[1] = in.stride[2] = cs;
        in.colorFmt = YUV_420P;
        in.timestamp = 777000000000ull + (uint64_t)n * 1000000000ull / fps;
        in.configArgs.bitrate = bitrate;
        in.configArgs.idrRequest = n == idr_at;
        if (!iperiod || gop == iperiod || in.configArgs.idrRequest) gop = 0;    /* the service's ResetGopFrmIdx */
        o.streamBuf = stream;
        o.size = room;
        r = encode(enc, &in, &o);
        if (r) {
            printf("frame %u: error %u\n", n, r);
            return 1;
        }
        int key = o.encodedFrameType == 3, expect = gop == 0;
        if (o.encodedFrameType != 1 && o.encodedFrameType != 3) wrong++;
        if (key != expect) wrong++;
        if (o.timestamp != in.timestamp) bad_time++;
        if (key) {
            keys++;
            fwrite(header, 1, header_size, out);
            printf("frame %u: key, %u bytes\n", n, o.bytes);
        }
        fwrite(stream, 1, o.bytes, out);
        total += o.bytes;
        gop++;
    }
    for (int i = 0; i < IV_MAX_RAW_COMPONENTS; i++) in.inputBufs[i] = NULL;
    o.streamBuf = stream;
    o.size = room;
    r = encode(enc, &in, &o);
    printf("call at the end of the stream: %u\n", r);
    uint32_t rr = release(enc);
    printf("ReleaseEncoder: %u\n", rr);
    fclose(out);
    if (raw) fclose(raw);
    printf("%u frames, %u key, %u with an unexpected type, %u with a changed time, %zu bytes = %.0f bit/s\n",
           frames, keys, wrong, bad_time, total, frames ? total * 8.0 * fps / frames : 0);
    return r || rr || wrong || bad_time;
}
