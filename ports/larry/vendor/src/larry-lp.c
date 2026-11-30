/* larry-lp: where the logical partitions of the phone's `super` partition are.
 *
 *   larry-lp [-d DEVICE]         one line per partition: name, byte offset, bytes, extents
 *   larry-lp [-d DEVICE] NAME    "OFFSET BYTES" of that partition; exit 1 if there is none,
 *                                or if it is not one piece
 *
 * larry-mounts.sh asks it where the phone's driver partitions are, instead of carrying the
 * numbers of one phone.  It reads the table the way the first-stage init does (slot 0, the
 * primary copy) and checks every magic number and checksum; it never writes.
 * DEVICE is /dev/block/oh-super unless given (a file with a copy of the start of `super`
 * works as well).
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "metadata_format.h"

/* SHA-256 (FIPS 180-4), for the checksums of the table. */
static uint32_t rotr(uint32_t x, int n) { return x >> n | x << (32 - n); }

static void sha256_block(uint32_t h[8], const unsigned char *p)
{
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64], a[8];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ w[i - 15] >> 3;
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ w[i - 2] >> 10;
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    memcpy(a, h, sizeof(a));
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = a[7] + (rotr(a[4], 6) ^ rotr(a[4], 11) ^ rotr(a[4], 25)) + ((a[4] & a[5]) ^ (~a[4] & a[6])) + k[i] + w[i];
        uint32_t t2 = (rotr(a[0], 2) ^ rotr(a[0], 13) ^ rotr(a[0], 22)) + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
        memmove(a + 1, a, 7 * sizeof(a[0]));
        a[4] += t1;
        a[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) h[i] += a[i];
}

static void sha256(const void *data, size_t len, unsigned char out[32])
{
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const unsigned char *p = data;
    unsigned char last[128] = {0};
    size_t rest = len % 64, n;
    for (n = len / 64; n; n--, p += 64) sha256_block(h, p);
    memcpy(last, p, rest);
    last[rest] = 0x80;
    n = rest < 56 ? 64 : 128;
    for (int i = 0; i < 8; i++) last[n - 1 - i] = (unsigned char)((uint64_t)len * 8 >> (8 * i));
    sha256_block(h, last);
    if (n == 128) sha256_block(h, last + 64);
    for (int i = 0; i < 8; i++) {
        out[4 * i] = h[i] >> 24; out[4 * i + 1] = h[i] >> 16; out[4 * i + 2] = h[i] >> 8; out[4 * i + 3] = h[i];
    }
}

static void fail(const char *what)
{
    fprintf(stderr, "larry-lp: %s\n", what);
    exit(1);
}

static void read_at(int fd, void *dst, size_t size, off_t offset)
{
    if (pread(fd, dst, size, offset) != (ssize_t)size) fail("short read");
}

/* The checksum field is part of what it covers, as zeros. */
static int digest_ok(void *buf, size_t len, unsigned char *field)
{
    unsigned char saved[32], actual[32];
    memcpy(saved, field, 32);
    memset(field, 0, 32);
    sha256(buf, len, actual);
    memcpy(field, saved, 32);
    return !memcmp(saved, actual, 32);
}

static int table_ok(LpMetadataTableDescriptor t, size_t entry_size, uint32_t tables_size)
{
    return t.entry_size == entry_size && t.offset <= tables_size && t.num_entries <= (tables_size - t.offset) / entry_size;
}

int main(int argc, char **argv)
{
    const char *device = "/dev/block/oh-super", *want = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-d") && i + 1 < argc) device = argv[++i];
        else if (argv[i][0] == '-' || want) fail("usage: larry-lp [-d DEVICE] [NAME]");
        else want = argv[i];
    }
    int fd = open(device, O_RDONLY | O_CLOEXEC);
    if (fd < 0) fail("cannot open the super partition");

    LpMetadataGeometry g;
    read_at(fd, &g, sizeof(g), LP_PARTITION_RESERVED_BYTES);
    if (g.magic != LP_METADATA_GEOMETRY_MAGIC || g.struct_size != sizeof(g) || !digest_ok(&g, sizeof(g), g.checksum))
        fail("no valid geometry block");
    if (g.metadata_max_size < sizeof(LpMetadataHeader) || g.metadata_max_size > 1 << 20) fail("unexpected table size");

    static unsigned char buf[1 << 20];
    read_at(fd, buf, g.metadata_max_size, LP_PARTITION_RESERVED_BYTES + 2 * LP_METADATA_GEOMETRY_SIZE);
    LpMetadataHeader *h = (void *)buf;
    if (h->magic != LP_METADATA_HEADER_MAGIC || h->major_version != LP_METADATA_MAJOR_VERSION ||
        h->header_size < 128 || h->header_size > sizeof(*h) || h->tables_size > g.metadata_max_size - h->header_size)
        fail("no valid table header");
    if (!digest_ok(h, h->header_size, h->header_checksum)) fail("table header checksum");
    unsigned char *tables = buf + h->header_size, sum[32];
    sha256(tables, h->tables_size, sum);
    if (memcmp(sum, h->tables_checksum, 32)) fail("table checksum");
    if (!table_ok(h->partitions, sizeof(LpMetadataPartition), h->tables_size) ||
        !table_ok(h->extents, sizeof(LpMetadataExtent), h->tables_size)) fail("bad table descriptor");

    LpMetadataPartition *parts = (void *)(tables + h->partitions.offset);
    LpMetadataExtent *exts = (void *)(tables + h->extents.offset);
    int found = 0;
    for (uint32_t i = 0; i < h->partitions.num_entries; i++) {
        LpMetadataPartition *p = &parts[i];
        char name[sizeof(p->name) + 1] = {0};
        memcpy(name, p->name, sizeof(p->name));
        if (p->first_extent_index > h->extents.num_entries || p->num_extents > h->extents.num_entries - p->first_extent_index)
            fail("bad extent indices");
        uint64_t bytes = 0, start = 0;
        int linear = 1;
        for (uint32_t j = 0; j < p->num_extents; j++) {
            LpMetadataExtent e = exts[p->first_extent_index + j];
            if (e.target_type != LP_TARGET_TYPE_LINEAR || e.target_source != 0) linear = 0;
            if (!j) start = e.target_data * 512;
            bytes += e.num_sectors * 512;
        }
        if (!want) {
            printf("%s %llu %llu %u\n", name, (unsigned long long)start, (unsigned long long)bytes, p->num_extents);
        } else if (!strcmp(name, want)) {
            if (p->num_extents != 1 || !linear) fail("that partition is not one piece");
            printf("%llu %llu\n", (unsigned long long)start, (unsigned long long)bytes);
            found = 1;
        }
    }
    if (want && !found) fail("no such partition");
    return 0;
}
