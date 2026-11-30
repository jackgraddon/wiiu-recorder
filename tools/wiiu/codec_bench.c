/* Offline codec comparison for wiiu-recorder, run on a PC against a real .rwu recording.
 *
 *   cc -O2 -Icodec/include -o dist/codec_bench tools/wiiu/codec_bench.c codec/source/codec.c codec/source/huff.c
 *   dist/codec_bench dist/rec/rec-XXXXXXXX.rwu
 *
 * Decodes every frame of the recording (lossless RGB565, the source of truth), then runs each candidate codec
 * over the same frame sequence and reports average bytes per frame, the resulting MB/s at 15 and 30 fps, quality
 * (PSNR in dB against the source, over 8-bit-expanded RGB; "inf" = lossless) and host encode time. Lossy
 * candidates keep a decoder-side reference frame, so their deltas and PSNR are what a real decoder would see.
 *
 * Candidates:
 *   xrle          XOR-RLE vs the previous frame (what v0.0.27 records)
 *   xrle+huff     xrle, then the upstream Huffman stage (3DS "R3DH" style)
 *   q565          QOI-style per-frame codec (no temporal reference)
 *   q565+huff     q565, then Huffman
 *   cr<t>+...     lossy "conditional replenishment": a pixel keeps the reference value unless some channel
 *                 differs by more than t (in 5/6-bit units), so small changes become unchanged pixels
 *   qN+...        lossy: drop N low bits of every channel before coding
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "codec.h"
#include "huff.h"

static uint32_t be32(const uint8_t *p) { return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | p[2] << 8 | p[3]; }

static double now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

typedef enum { BASE_XRLE, BASE_Q565 } base_t;

typedef struct {
    const char *name;
    base_t base;
    int huff;
    int cr;      /* conditional-replenishment threshold, 0 = off */
    int qbits;   /* low bits dropped per channel, 0 = off */
} candidate_t;

static uint16_t quantize(uint16_t v, int q) {
    if (!q) return v;
    uint16_t r = v >> 11, g = (v >> 5) & 0x3F, b = v & 0x1F;
    r &= (uint16_t) ~((1u << q) - 1);
    g &= (uint16_t) ~((1u << q) - 1);
    b &= (uint16_t) ~((1u << q) - 1);
    return (uint16_t) (r << 11 | g << 5 | b);
}

static int close_enough(uint16_t a, uint16_t b, int t) {
    int dr = abs((a >> 11) - (b >> 11)), dg = abs(((a >> 5) & 0x3F) - ((b >> 5) & 0x3F)), db = abs((a & 0x1F) - (b & 0x1F));
    return dr <= t && dg <= 2 * t && db <= t; /* green has one more bit */
}

static double sq_err(const uint16_t *a, const uint16_t *b, size_t n) {
    double e = 0;
    for (size_t i = 0; i < n; i++) {
        int r1 = (a[i] >> 11) << 3, g1 = ((a[i] >> 5) & 0x3F) << 2, b1 = (a[i] & 0x1F) << 3;
        int r2 = (b[i] >> 11) << 3, g2 = ((b[i] >> 5) & 0x3F) << 2, b2 = (b[i] & 0x1F) << 3;
        e += (r1 - r2) * (r1 - r2) + (g1 - g2) * (g1 - g2) + (b1 - b2) * (b1 - b2);
    }
    return e;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s recording.rwu\n", argv[0]);
        return 1;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 1;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = malloc(len);
    fread(data, 1, len, f);
    fclose(f);
    if (memcmp(data, "RWU1", 4) != 0) return 1;
    uint32_t w = be32(data + 8), h = be32(data + 12);
    size_t n = (size_t) w * h;

    /* Decode the source frames. */
    size_t cap_frames = 1024, nf = 0;
    uint16_t **frames = malloc(cap_frames * sizeof(*frames));
    uint16_t *state   = calloc(n, 2);
    for (long pos = 32; pos + 32 <= len && memcmp(data + pos, "FRAM", 4) == 0;) {
        uint32_t flags = be32(data + pos + 12), size = be32(data + pos + 16);
        if (pos + 32 + size > (unsigned long) len) break;
        if (codec_xrle_decode(data + pos + 32, size, state, n, flags & 1) != 0) {
            fprintf(stderr, "decode failed at frame %zu\n", nf);
            return 1;
        }
        if (nf == cap_frames) frames = realloc(frames, (cap_frames *= 2) * sizeof(*frames));
        frames[nf] = malloc(n * 2);
        memcpy(frames[nf++], state, n * 2);
        pos += 32 + size;
    }
    printf("%s: %zu frames of %ux%u RGB565 (%zu bytes raw each)\n\n", argv[1], nf, w, h, n * 2);

    static const candidate_t cands[] = {
        {"xrle (v0.0.27)", BASE_XRLE, 0, 0, 0}, {"xrle+huff", BASE_XRLE, 1, 0, 0},
        {"q565", BASE_Q565, 0, 0, 0},           {"q565+huff", BASE_Q565, 1, 0, 0},
        {"cr1+xrle", BASE_XRLE, 0, 1, 0},       {"cr1+xrle+huff", BASE_XRLE, 1, 1, 0},
        {"cr2+xrle", BASE_XRLE, 0, 2, 0},       {"cr2+xrle+huff", BASE_XRLE, 1, 2, 0},
        {"cr3+xrle+huff", BASE_XRLE, 1, 3, 0},  {"q1+xrle+huff", BASE_XRLE, 1, 0, 1},
        {"q1+q565+huff", BASE_Q565, 1, 0, 1},   {"q2+q565+huff", BASE_Q565, 1, 0, 2},
        {"cr1+q1+xrle+huff", BASE_XRLE, 1, 1, 1},
    };
    size_t big = codec_xrle_max_size(n) + n * 2 + 4096;
    uint8_t *buf1 = malloc(big), *buf2 = malloc(big);
    uint16_t *ref = malloc(n * 2), *cur = malloc(n * 2), *zero = calloc(n, 2);

    printf("%-18s %9s %8s %8s %8s %9s %9s\n", "codec", "avg KB", "ratio", "MB/s@15", "MB/s@30", "PSNR dB",
           "host us");
    for (size_t c = 0; c < sizeof(cands) / sizeof(cands[0]); c++) {
        const candidate_t *cd = &cands[c];
        double bytes = 0, err = 0, us = 0;
        memset(ref, 0, n * 2);
        for (size_t i = 0; i < nf; i++) {
            int key = (i % 60) == 0;
            double t0 = now_us();
            /* Build the frame the decoder will end up with. */
            for (size_t p = 0; p < n; p++) {
                uint16_t v = quantize(frames[i][p], cd->qbits);
                if (cd->cr && !key && close_enough(v, ref[p], cd->cr)) v = ref[p];
                cur[p] = v;
            }
            size_t sz;
            if (cd->base == BASE_XRLE) {
                sz = codec_xrle_encode(key ? NULL : ref, cur, n, buf1);
            } else {
                sz = codec_q565_encode((const uint8_t *) cur, h, w, w * 2, buf1, big);
            }
            if (cd->huff) {
                size_t hz = huff_encode(buf1, sz, buf2, big);
                if (hz && hz < sz) sz = hz;
            }
            us += now_us() - t0;
            bytes += sz;
            err += sq_err(frames[i], cur, n);
            memcpy(ref, cur, n * 2);
        }
        double avg = bytes / nf, mse = err / (nf * n * 3.0);
        char psnr[16];
        if (mse == 0) snprintf(psnr, sizeof psnr, "inf");
        else snprintf(psnr, sizeof psnr, "%.1f", 10 * log10(255.0 * 255.0 / mse));
        printf("%-18s %9.0f %7.2fx %8.2f %8.2f %9s %9.0f\n", cd->name, avg / 1024, (double) n * 2 / avg,
               avg * 15 / 1e6, avg * 30 / 1e6, psnr, us / nf);
    }
    (void) zero;
    return 0;
}
