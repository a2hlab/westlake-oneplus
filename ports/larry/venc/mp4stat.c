/* mp4stat: what an MP4 file holds, in numbers.
 *
 *   mp4stat FILE...
 *
 * For every track: kind, codec, picture size, duration, number of samples and of key
 * samples, bytes, rates; for H.264 the profile and level of its configuration record, and
 * a walk through every sample that counts the NAL units by type and checks that their
 * lengths add up.  Nothing of the pictures or the sound is decoded or printed, so this
 * can be run on a recording without anyone seeing what was recorded.
 */
#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct track {
    char handler[5], codec[5];
    unsigned width, height, sample_w, sample_h;
    int turn;                   /* degrees clockwise a player is to turn the picture by; -1: another matrix */
    uint32_t timescale;
    uint64_t duration;
    uint32_t nsamples, uniform, *sizes;
    uint32_t nsync;
    int has_stss;
    uint32_t nchunks;
    uint64_t *chunks;
    uint32_t nstsc, *stsc;      /* triples: first chunk, samples per chunk, description */
    int avcc, profile, compat, level, nal_len, nsps, sps_len, npps, pps_len;
};

static int fd;
static uint64_t file_size;
static struct track tracks[8];
static int ntracks;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

static uint8_t *load(uint64_t off, uint64_t len)
{
    if (len > (1u << 28) || off > file_size || len > file_size - off) return NULL;
    uint8_t *p = malloc(len ? len : 1);
    if (p && pread(fd, p, len, (off_t)off) != (ssize_t)len) {
        free(p);
        return NULL;
    }
    return p;
}

static void stsd(struct track *t, const uint8_t *p, uint64_t n)
{
    if (n < 16) return;
    const uint8_t *e = p + 4;                   /* after the count: the first sample description */
    uint64_t left = n - 4;
    uint32_t size = be32(e);
    if (size < 16 || size > left) return;
    memcpy(t->codec, e + 4, 4);
    if (strcmp(t->handler, "vide") || size < 86) return;
    t->sample_w = (unsigned)e[32] << 8 | e[33];
    t->sample_h = (unsigned)e[34] << 8 | e[35];
    for (uint64_t o = 86; o + 8 <= size;) {     /* the boxes after the visual sample entry */
        uint32_t bs = be32(e + o);
        if (bs < 8 || bs > size - o) break;
        if (!memcmp(e + o + 4, "avcC", 4) && bs >= 8 + 7) {
            const uint8_t *c = e + o + 8, *end = e + o + bs;
            t->avcc = 1;
            t->profile = c[1];
            t->compat = c[2];
            t->level = c[3];
            t->nal_len = (c[4] & 3) + 1;
            t->nsps = c[5] & 31;
            const uint8_t *q = c + 6;
            for (int i = 0; i < t->nsps && q + 2 <= end; i++) {
                int l = q[0] << 8 | q[1];
                if (!i) t->sps_len = l;
                q += 2 + l;
            }
            if (q < end) {
                t->npps = *q++;
                if (t->npps && q + 2 <= end) t->pps_len = q[0] << 8 | q[1];
            }
        }
        o += bs;
    }
}

static void walk(uint64_t off, uint64_t end, int depth, struct track *t)
{
    while (off + 8 <= end) {
        uint8_t h[16];
        if (pread(fd, h, 16, (off_t)off) < 8) return;
        uint64_t size = be32(h), head = 8;
        if (size == 1) {
            size = be64(h + 8);
            head = 16;
        } else if (!size) {
            size = end - off;
        }
        if (size < head || size > end - off) return;
        char type[5] = {0};
        memcpy(type, h + 4, 4);
        uint64_t body = off + head, len = size - head;
        if (!strcmp(type, "moov") || !strcmp(type, "mdia") || !strcmp(type, "minf") || !strcmp(type, "stbl")) {
            walk(body, body + len, depth + 1, t);
        } else if (!strcmp(type, "trak")) {
            if (ntracks < 8) walk(body, body + len, depth + 1, &tracks[ntracks++]);
        } else if (t) {
            uint8_t *p = load(body, len);
            if (!p) return;
            if (!strcmp(type, "tkhd") && len >= 84) {
                int v1 = p[0] == 1;
                const uint8_t *q = p + (v1 ? 96 : 84) - 8;
                if (len >= (uint64_t)(v1 ? 96 : 84)) {
                    t->width = be32(q) >> 16;
                    t->height = be32(q + 4) >> 16;
                    /* the matrix in front of the size: a b u / c d v / x y w, a..d as 16.16 */
                    const uint8_t *m = q - 36;
                    int32_t a = (int32_t)be32(m), b = (int32_t)be32(m + 4), c = (int32_t)be32(m + 12), d = (int32_t)be32(m + 16);
                    const int32_t one = 0x10000;
                    t->turn = a == one && !b && !c && d == one ? 0 : !a && b == one && c == -one && !d ? 90 :
                              a == -one && !b && !c && d == -one ? 180 : !a && b == -one && c == one && !d ? 270 : -1;
                }
            } else if (!strcmp(type, "mdhd") && len >= 24) {
                if (p[0] == 1 && len >= 36) {
                    t->timescale = be32(p + 20);
                    t->duration = be64(p + 24);
                } else {
                    t->timescale = be32(p + 12);
                    t->duration = be32(p + 16);
                }
            } else if (!strcmp(type, "hdlr") && len >= 12) {
                memcpy(t->handler, p + 8, 4);
            } else if (!strcmp(type, "stsd")) {
                stsd(t, p + 4, len >= 4 ? len - 4 : 0);
            } else if (!strcmp(type, "stsz") && len >= 12) {
                t->uniform = be32(p + 4);
                t->nsamples = be32(p + 8);
                if (!t->uniform && (uint64_t)t->nsamples * 4 <= len - 12) {
                    t->sizes = malloc((size_t)t->nsamples * 4 + 4);
                    for (uint32_t i = 0; t->sizes && i < t->nsamples; i++) t->sizes[i] = be32(p + 12 + 4 * (size_t)i);
                }
            } else if (!strcmp(type, "stss") && len >= 8) {
                t->has_stss = 1;
                t->nsync = be32(p + 4);
            } else if (!strcmp(type, "stsc") && len >= 8) {
                t->nstsc = be32(p + 4);
                if ((uint64_t)t->nstsc * 12 <= len - 8) {
                    t->stsc = malloc((size_t)t->nstsc * 12 + 4);
                    for (uint32_t i = 0; t->stsc && i < t->nstsc * 3; i++) t->stsc[i] = be32(p + 8 + 4 * (size_t)i);
                } else {
                    t->nstsc = 0;
                }
            } else if ((!strcmp(type, "stco") || !strcmp(type, "co64")) && len >= 8) {
                int wide = type[0] == 'c';
                t->nchunks = be32(p + 4);
                if ((uint64_t)t->nchunks * (wide ? 8 : 4) <= len - 8) {
                    t->chunks = malloc((size_t)t->nchunks * 8 + 8);
                    for (uint32_t i = 0; t->chunks && i < t->nchunks; i++)
                        t->chunks[i] = wide ? be64(p + 8 + 8 * (size_t)i) : be32(p + 8 + 4 * (size_t)i);
                } else {
                    t->nchunks = 0;
                }
            }
            free(p);
        }
        off += size;
    }
}

/* Every sample of an H.264 track: NAL units by type, and whether their lengths add up. */
static void nal_walk(struct track *t)
{
    unsigned long count[32] = {0}, broken = 0, samples = 0, first_type_key = 0, biggest = 0, smallest = ~0ul;
    uint32_t s = 0, entry = 0;
    for (uint32_t c = 0; c < t->nchunks && s < t->nsamples; c++) {
        while (entry + 1 < t->nstsc && t->stsc[3 * (entry + 1)] <= c + 1) entry++;
        uint32_t per = t->nstsc ? t->stsc[3 * entry + 1] : 1;
        uint64_t off = t->chunks[c];
        for (uint32_t i = 0; i < per && s < t->nsamples; i++, s++) {
            uint32_t size = t->uniform ? t->uniform : t->sizes ? t->sizes[s] : 0;
            uint8_t *p = load(off, size);
            off += size;
            if (!p) {
                broken++;
                continue;
            }
            samples++;
            if (size > biggest) biggest = size;
            if (size < smallest) smallest = size;
            uint32_t o = 0;
            int first = 1;
            while (o + (uint32_t)t->nal_len <= size) {
                uint32_t l = 0;
                for (int k = 0; k < t->nal_len; k++) l = l << 8 | p[o + k];
                o += (uint32_t)t->nal_len;
                if (!l || l > size - o) {
                    broken++;
                    o = size + 1;
                    break;
                }
                unsigned type = p[o] & 31;
                count[type]++;
                if (first && type == 5) first_type_key++;
                if (type == 1 || type == 5) first = 0;
                o += l;
            }
            if (o != size) broken++;
            free(p);
        }
    }
    printf("    samples read: %lu, from %lu to %lu bytes; NAL units: %lu IDR slices, %lu other slices, %lu SPS, %lu PPS, %lu SEI, %lu delimiters;"
           " samples whose first slice is IDR: %lu; samples that do not parse: %lu\n",
           samples, samples ? smallest : 0, biggest, count[5], count[1], count[7], count[8], count[6], count[9], first_type_key, broken);
}

int main(int argc, char **argv)
{
    int bad = 0;
    for (int a = 1; a < argc; a++) {
        struct stat st;
        fd = open(argv[a], O_RDONLY);
        if (fd < 0 || fstat(fd, &st)) {
            perror(argv[a]);
            bad = 1;
            continue;
        }
        file_size = (uint64_t)st.st_size;
        memset(tracks, 0, sizeof(tracks));
        ntracks = 0;
        walk(0, file_size, 0, NULL);
        const char *name = strrchr(argv[a], '/');
        printf("%s: %llu bytes, %d tracks\n", name ? name + 1 : argv[a], (unsigned long long)file_size, ntracks);
        for (int i = 0; i < ntracks; i++) {
            struct track *t = &tracks[i];
            double secs = t->timescale ? (double)t->duration / t->timescale : 0;
            uint64_t bytes = 0;
            for (uint32_t k = 0; k < t->nsamples; k++) bytes += t->uniform ? t->uniform : t->sizes ? t->sizes[k] : 0;
            printf("  track %d: %s, codec %s, %.2f s, %u samples", i + 1, t->handler[0] ? t->handler : "?", t->codec[0] ? t->codec : "?", secs, t->nsamples);
            if (!strcmp(t->handler, "vide")) {
                printf(" (%u key), %u x %u (track header %u x %u", t->has_stss ? t->nsync : t->nsamples,
                       t->sample_w, t->sample_h, t->width, t->height);
                if (t->turn >= 0) printf(", to be shown turned %d degrees clockwise", t->turn);
                else printf(", with a matrix that is no quarter turn");
                printf("), %.2f samples/s", secs > 0 ? t->nsamples / secs : 0);
            }
            printf(", %llu bytes, %.0f bit/s\n", (unsigned long long)bytes, secs > 0 ? bytes * 8.0 / secs : 0);
            if (t->avcc) {
                printf("    H.264 configuration: profile %d, constraint flags %#x, level %d.%d, %d-byte NAL lengths, %d SPS (%d bytes), %d PPS (%d bytes)\n",
                       t->profile, t->compat, t->level / 10, t->level % 10, t->nal_len, t->nsps, t->sps_len, t->npps, t->pps_len);
                if (t->chunks && (t->sizes || t->uniform)) nal_walk(t);
            }
        }
        close(fd);
    }
    return bad;
}
