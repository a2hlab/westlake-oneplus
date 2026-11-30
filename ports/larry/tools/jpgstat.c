/*
 * jpgstat: numbers about a JPEG file, for checking photos without looking at them.
 *
 *   jpgstat FILE [N]
 *
 * Prints the picture's size, the orientation its EXIF data asks a viewer for (1 = as
 * stored), its mean brightness, and the mean brightness of an N x N grid (default 4) over
 * the centre square of the picture -- a square, so that the grid of a turned picture is
 * the turned grid.  Decodes at one eighth of the size; needs the system's libturbojpeg.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <jpeglib.h>

static unsigned rd16(const unsigned char *p, int be) { return be ? (unsigned)(p[0] << 8 | p[1]) : (unsigned)(p[1] << 8 | p[0]); }
static unsigned long rd32(const unsigned char *p, int be)
{
    return be ? ((unsigned long)p[0] << 24 | (unsigned long)p[1] << 16 | (unsigned long)p[2] << 8 | p[3])
              : ((unsigned long)p[3] << 24 | (unsigned long)p[2] << 16 | (unsigned long)p[1] << 8 | p[0]);
}

/* the EXIF orientation tag of an APP1 segment, or 0 */
static unsigned exif_orientation(const unsigned char *d, unsigned long n)
{
    if (n < 14 || memcmp(d, "Exif\0\0", 6) != 0) {
        return 0;
    }
    const unsigned char *t = d + 6;
    unsigned long len = n - 6;
    int be = t[0] == 'M';
    unsigned long ifd = rd32(t + 4, be);
    if (ifd + 2 > len) {
        return 0;
    }
    unsigned count = rd16(t + ifd, be);
    for (unsigned i = 0; i < count && ifd + 2 + (i + 1) * 12UL <= len; i++) {
        const unsigned char *e = t + ifd + 2 + i * 12UL;
        if (rd16(e, be) == 0x0112) {
            return rd16(e + 8, be);
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: jpgstat FILE [N]\n");
        return 2;
    }
    int n = argc > 2 ? atoi(argv[2]) : 4;
    if (n < 1 || n > 16) {
        n = 4;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    struct jpeg_decompress_struct c;
    struct jpeg_error_mgr err;
    c.err = jpeg_std_error(&err);          /* an error in the file ends the program with a message */
    jpeg_create_decompress(&c);
    jpeg_stdio_src(&c, f);
    jpeg_save_markers(&c, JPEG_APP0 + 1, 0xFFFF);
    jpeg_read_header(&c, TRUE);
    unsigned orientation = 0;
    for (jpeg_saved_marker_ptr m = c.marker_list; m && !orientation; m = m->next) {
        orientation = exif_orientation(m->data, m->data_length);
    }
    printf("%u x %u, EXIF orientation %u\n", c.image_width, c.image_height, orientation);
    c.out_color_space = JCS_GRAYSCALE;
    c.scale_num = 1;
    c.scale_denom = 8;
    jpeg_start_decompress(&c);
    unsigned w = c.output_width, h = c.output_height, side = w < h ? w : h;
    unsigned x0 = (w - side) / 2, y0 = (h - side) / 2;
    double sum[16][16] = {{0}}, all = 0;
    unsigned long cnt[16][16] = {{0}};
    unsigned char *row = malloc(w);
    JSAMPROW rows[1] = { row };
    while (c.output_scanline < h) {
        unsigned y = c.output_scanline;
        jpeg_read_scanlines(&c, rows, 1);
        for (unsigned x = 0; x < w; x++) {
            all += row[x];
            if (y >= y0 && y < y0 + side && x >= x0 && x < x0 + side) {
                unsigned gy = (y - y0) * (unsigned)n / side, gx = (x - x0) * (unsigned)n / side;
                sum[gy][gx] += row[x];
                cnt[gy][gx]++;
            }
        }
    }
    printf("mean brightness %.1f\n", all / ((double)w * h));
    for (int gy = 0; gy < n; gy++) {
        printf("grid row %d:", gy);
        for (int gx = 0; gx < n; gx++) {
            printf(" %6.1f", cnt[gy][gx] ? sum[gy][gx] / cnt[gy][gx] : 0.0);
        }
        printf("\n");
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    free(row);
    fclose(f);
    return 0;
}
