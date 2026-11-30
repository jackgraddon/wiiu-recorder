/* Decode a wiiu-recorder .rwu file to a raw RGB565 little-endian video stream on stdout, one frame per capture
 * slot (dropped slots repeat the previous frame so the stream keeps real time). Used by rwu2mp4.py.
 *
 *   cc -O2 -Icodec/include -o dist/rwu2raw tools/wiiu/rwu2raw.c codec/source/codec.c
 *   dist/rwu2raw rec.rwu | ffmpeg -f rawvideo -pix_fmt rgb565le -s 640x360 -r 15 -i - out.mp4
 *
 * Frame flags: bit 0 keyframe, bits 8-15 codec (0 XOR-RLE vs previous frame, 1 q565, 2 q565 of a frame with
 * 1 low bit dropped per channel; 1 and 2 decode the same way). Prints "W H FPS" and a summary to stderr.
 *
 * Header v1 (probe builds): fps x1000 at +20, capture interval in source frames at +24; frame field +8 is the
 * source frame number. Header v2 (v0.1.0+): target fps at +20, source size at +24/+28; frame field +8 is the
 * capture time in microseconds since the recording started. Header v3 (v0.1.3+): TV size at +8/+12, GamePad size
 * at +24/+28 (0 = not recorded); frame flags bits 16-23 = stream (0 TV, 1 GamePad). Pass the stream to decode:
 *
 *   dist/rwu2raw rec.rwu 1 | ffmpeg ...     # GamePad
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec.h"

static uint32_t be32(const uint8_t *p) { return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | p[2] << 8 | p[3]; }

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s rec.rwu [stream: 0 TV, 1 GamePad] > out.raw\n", argv[0]);
        return 1;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc((size_t) len);
    if (fread(d, 1, (size_t) len, f) != (size_t) len) return 1;
    fclose(f);
    uint32_t version = len >= 32 ? be32(d + 4) : 0;
    if (len < 32 || memcmp(d, "RWU1", 4) != 0 || (version < 1 || version > 3) || be32(d + 16) != 8) {
        fprintf(stderr, "%s: not a v1-v3 RGB565 .rwu file\n", argv[1]);
        return 1;
    }
    uint32_t want_stream = argc > 2 ? (uint32_t) atoi(argv[2]) : 0;
    uint32_t w = be32(d + 8), h = be32(d + 12);
    if (version >= 3 && want_stream == 1) {
        w = be32(d + 24);
        h = be32(d + 28);
    }
    if (w == 0 || h == 0) {
        fprintf(stderr, "stream %u was not recorded\n", want_stream);
        return 2;
    }
    double fps = version == 1 ? be32(d + 20) / 1000.0 / be32(d + 24) : (double) be32(d + 20);
    size_t n = (size_t) w * h;
    fprintf(stderr, "%u %u %g\n", w, h, fps);

    uint16_t *frame = calloc(n, 2);
    int have = 0;
    uint32_t first = 0, decoded = 0, slots = 0, codecs[3] = {0};
    long pos = 32;
    while (pos + 32 <= len && memcmp(d + pos, "FRAM", 4) == 0) {
        uint32_t src_n = be32(d + pos + 8), flags = be32(d + pos + 12), size = be32(d + pos + 16);
        if (pos + 32 + (long) size > len) {
            fprintf(stderr, "truncated frame at offset %ld\n", pos);
            break;
        }
        const uint8_t *payload = d + pos + 32;
        pos += 32 + size;
        if (((flags >> 16) & 0xFF) != want_stream) continue;
        uint32_t codec = (flags >> 8) & 0xFF;
        int key        = flags & 1;
        int rc;
        if (codec == 0) {
            if (!have && !key) continue;
            rc = codec_xrle_decode(payload, size, frame, n, key);
        } else if (codec <= 2) {
            rc = codec_q565_decode(payload, size, frame, n);
        } else {
            fprintf(stderr, "unknown codec %u\n", codec);
            break;
        }
        if (rc != 0) {
            fprintf(stderr, "decode error at source frame %u\n", src_n);
            break;
        }
        if (!have) first = src_n;
        have = 1;
        decoded++;
        codecs[codec]++;
        uint32_t slot = version == 1 ? (uint32_t) ((src_n - first) / (be32(d + 20) / 1000.0 / fps) + 0.5)
                                     : (uint32_t) ((src_n - first) * fps / 1e6 + 0.5);
        while (slots <= slot) {
            fwrite(frame, 2, n, stdout); /* host is little-endian: rgb565le */
            slots++;
        }
    }
    int has_end = pos + 12 <= len && memcmp(d + pos, "END!", 4) == 0;
    fprintf(stderr, "decoded %u frames (xrle %u, q565 %u, q565-q1 %u) into %u slots (%.1f s); end record %s\n",
            decoded, codecs[0], codecs[1], codecs[2], slots, slots / fps,
            has_end ? "present" : "missing");
    return 0;
}
