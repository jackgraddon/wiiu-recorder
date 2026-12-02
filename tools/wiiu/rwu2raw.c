/* Decode a wiiu-recorder .rwu file to a raw RGB565 little-endian video stream on stdout, one frame per capture
 * slot (dropped slots repeat the previous frame so the stream keeps real time). Used by rwu2mp4.py.
 *
 *   cc -O2 -Icodec/include -o dist/rwu2raw tools/wiiu/rwu2raw.c codec/source/codec.c
 *   dist/rwu2raw rec.rwu | ffmpeg -f rawvideo -pix_fmt rgb565le -s 640x360 -r 15 -i - out.mp4
 *
 * Frame flags: bit 0 keyframe, bits 8-15 codec (0 XOR-RLE vs previous frame, 1 q565, 2 q565 of a frame with
 * 1 low bit dropped per channel; 1 and 2 decode the same way; 3 c420 4:2:0, 1 byte/pixel, v0.7.3 "Fast"). Prints "W H FPS" and a summary to stderr.
 *
 * Header v1 (probe builds): fps x1000 at +20, capture interval in source frames at +24; frame field +8 is the
 * source frame number. Header v2 (v0.1.0+): target fps at +20, source size at +24/+28; frame field +8 is the
 * capture time in microseconds since the recording started. Header v3 (v0.1.3+): TV size at +8/+12, GamePad size
 * at +24/+28 (0 = not recorded); frame flags bits 16-23 = stream (0 TV, 1 GamePad). Pass the stream to decode:
 *
 *   dist/rwu2raw -s 1 rec.rwu | ffmpeg ...           # GamePad
 *   dist/rwu2raw -b rec.rwu | ...                     # TV with a GamePad button overlay (flags bit 24)
 *   dist/rwu2raw -s 0 dir/part-0001.rwu dir/part-0002.rwu ...   # a v0.3.0+ recording folder, parts in order
 *
 * AUDI records (v0.4.2+): "AUDI", capture time (us), frames, channels (2; bits 16-23 = stream since v0.6.1:
 * 0 TV audio, 1 GamePad audio), then frames x 2 big-endian int16 at
 * the record's rate: bits 24-31 of the channels word in kHz (v0.6.7+; 0 = 48 kHz, e.g. 32 in Mario Kart 8). With -a, the tool writes the audio instead of video: raw s16be stereo PCM aligned to the first video frame
 * of the chosen stream (gaps become silence), for muxing with that stream's video.
 *
 * MARK records (v0.3.6+, 16 bytes: "MARK", time in microseconds, 0, 0) are markers added while recording; they are
 * printed to stderr as "MARK <seconds into the video>" before the summary.
 *
 * Flags bit 24 (v0.2.0+): record bytes +20..+23 hold the VPAD button mask, +24..+27 the sticks (LX LY RX RY, int8).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static uint32_t be32(const uint8_t *p) { return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | p[2] << 8 | p[3]; }

/* ---- button overlay: a small GamePad diagram in the bottom-left corner ---- */
#define RGB(r, g, b) ((uint16_t) (((r) >> 3) << 11 | ((g) >> 2) << 5 | ((b) >> 3)))
static uint16_t *ov_fb;
static uint32_t ov_w, ov_h, ov_s; /* frame size, scale (1 at 640 wide) */

static void ov_rect(int x, int y, int w, int h, uint16_t c) {
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            if (i >= 0 && j >= 0 && (uint32_t) i < ov_w && (uint32_t) j < ov_h) ov_fb[(size_t) j * ov_w + i] = c;
}

static void ov_disc(int cx, int cy, int r, uint16_t c) {
    for (int j = -r; j <= r; j++)
        for (int i = -r; i <= r; i++)
            if (i * i + j * j <= r * r) ov_rect(cx + i, cy + j, 1, 1, c);
}

static void draw_buttons(uint16_t *fb, uint32_t w, uint32_t h, uint32_t hold, const int8_t *st) {
    ov_fb = fb;
    ov_w  = w;
    ov_h  = h;
    ov_s  = w >= 960 ? 2 : 1;
    const int S = (int) ov_s, x0 = 6 * S, y0 = (int) h - 62 * S;
    const uint16_t bg = RGB(24, 24, 28), off = RGB(80, 80, 90), on = RGB(255, 210, 40), stick = RGB(230, 230, 240);
#define C(mask) ((hold & (mask)) ? on : off)
    ov_rect(x0, y0, 176 * S, 56 * S, bg);
    /* shoulders */
    ov_rect(x0 + 4 * S, y0 + 3 * S, 22 * S, 5 * S, C(0x0080));    /* ZL */
    ov_rect(x0 + 28 * S, y0 + 3 * S, 22 * S, 5 * S, C(0x0020));   /* L */
    ov_rect(x0 + 126 * S, y0 + 3 * S, 22 * S, 5 * S, C(0x0010));  /* R */
    ov_rect(x0 + 150 * S, y0 + 3 * S, 22 * S, 5 * S, C(0x0040));  /* ZR */
    /* left stick */
    ov_disc(x0 + 22 * S, y0 + 30 * S, 13 * S, (hold & 0x40000) ? on : off);
    ov_disc(x0 + 22 * S + st[0] * 9 * S / 127, y0 + 30 * S - st[1] * 9 * S / 127, 5 * S, stick);
    /* d-pad */
    int dx = x0 + 52 * S, dy = y0 + 44 * S, k = 6 * S;
    ov_rect(dx, dy - k, k, k, C(0x0200));
    ov_rect(dx, dy + k, k, k, C(0x0100));
    ov_rect(dx - k, dy, k, k, C(0x0800));
    ov_rect(dx + k, dy, k, k, C(0x0400));
    /* minus / home / plus */
    ov_rect(x0 + 74 * S, y0 + 26 * S, 6 * S, 4 * S, C(0x0004));
    ov_disc(x0 + 88 * S, y0 + 28 * S, 3 * S, C(0x0002));
    ov_rect(x0 + 96 * S, y0 + 26 * S, 6 * S, 4 * S, C(0x0008));
    /* face buttons */
    int fx = x0 + 120 * S, fy = y0 + 44 * S, r = 4 * S;
    ov_disc(fx, fy - 8 * S, r, C(0x2000));       /* X */
    ov_disc(fx, fy + 8 * S, r, C(0x4000));       /* B */
    ov_disc(fx - 8 * S, fy, r, C(0x1000));       /* Y */
    ov_disc(fx + 8 * S, fy, r, C(0x8000));       /* A */
    /* right stick */
    ov_disc(x0 + 154 * S, y0 + 30 * S, 13 * S, (hold & 0x20000) ? on : off);
    ov_disc(x0 + 154 * S + st[2] * 9 * S / 127, y0 + 30 * S - st[3] * 9 * S / 127, 5 * S, stick);
#undef C
}

static uint8_t *read_file(const char *path, long *len) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        perror(path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc((size_t) *len);
    if (!d || fread(d, 1, (size_t) *len, f) != (size_t) *len) {
        fclose(f);
        free(d);
        return NULL;
    }
    fclose(f);
    return d;
}

/* usage: rwu2raw [-s stream] [-b] file.rwu [more parts...]   (parts of one recording, in order) */
int main(int argc, char **argv) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY); /* raw frames: no \n -> \r\n */
#endif
    uint32_t want_stream = 0;
    int buttons = 0, first_file = 1, audio_mode = 0;
    while (first_file < argc && argv[first_file][0] == '-') {
        if (strcmp(argv[first_file], "-s") == 0 && first_file + 1 < argc) want_stream = (uint32_t) atoi(argv[++first_file]);
        else if (strcmp(argv[first_file], "-b") == 0) buttons = 1;
        else if (strcmp(argv[first_file], "-a") == 0) audio_mode = 1;
        first_file++;
    }
    /* legacy form: rwu2raw file [stream] [buttons] */
    if (first_file == 1 && argc >= 3 && argv[2][0] >= '0' && argv[2][0] <= '9' && argv[2][1] == 0) {
        want_stream = (uint32_t) atoi(argv[2]);
        buttons     = argc > 3 && strcmp(argv[3], "buttons") == 0;
        argc        = 2;
    }
    if (first_file >= argc) {
        fprintf(stderr, "usage: %s [-s 0|1] [-b] rec.rwu [part2.rwu ...] > out.raw\n", argv[0]);
        return 1;
    }

    uint32_t w = 0, h = 0, version = 0;
    double fps = 0;
    size_t n = 0;
    uint16_t *frame = NULL, *out = NULL;
    uint32_t pad_hold = 0, pad_frames = 0;
    int8_t pad_sticks[4] = {0};
    int have = 0, has_end = 0;
    uint32_t first = 0, decoded = 0, slots = 0, codecs[4] = {0};
    uint32_t v1_interval = 1;
    uint32_t marks[256], mark_count = 0;
    uint64_t audio_out = 0, audio_frames_in = 0;
    uint32_t audio_rate = 0; /* output rate: the first matching AUDI record's */
    uint32_t audio_stream = want_stream; /* GamePad video: its own audio if the file has any, else the TV audio */
    static const uint8_t silence[4 * 1024] = {0};

    if (audio_mode) { /* the time base is the first video frame of the stream, wherever the audio starts */
        int has_stream_audio = 0;
        for (int fi = first_file; fi < argc && !has_stream_audio; fi++) {
            long len;
            uint8_t *d = read_file(argv[fi], &len);
            for (long pos = 32; d && pos + 16 <= len;) {
                if (memcmp(d + pos, "FRAM", 4) == 0) {
                    pos += 32 + be32(d + pos + 16);
                } else if (memcmp(d + pos, "AUDI", 4) == 0) {
                    if (((be32(d + pos + 12) >> 16) & 0xFF) == want_stream) has_stream_audio = 1;
                    pos += 16 + (long) be32(d + pos + 8) * (be32(d + pos + 12) & 0xFFFF) * 2;
                } else if (memcmp(d + pos, "MARK", 4) == 0) {
                    pos += 16;
                } else {
                    break;
                }
            }
            free(d);
        }
        if (!has_stream_audio) audio_stream = 0;
        for (int fi = first_file; fi < argc && !have; fi++) {
            long len;
            uint8_t *d = read_file(argv[fi], &len);
            for (long pos = 32; d && pos + 16 <= len && !have;) {
                if (memcmp(d + pos, "FRAM", 4) == 0 && pos + 32 <= len) {
                    if (((be32(d + pos + 12) >> 16) & 0xFF) == want_stream) {
                        first = be32(d + pos + 8);
                        have  = 1;
                    }
                    pos += 32 + be32(d + pos + 16);
                } else if (memcmp(d + pos, "AUDI", 4) == 0) {
                    pos += 16 + (long) be32(d + pos + 8) * (be32(d + pos + 12) & 0xFFFF) * 2;
                } else if (memcmp(d + pos, "MARK", 4) == 0) {
                    pos += 16;
                } else {
                    break;
                }
            }
            free(d);
        }
    }
    for (int fi = first_file; fi < argc; fi++) {
        long len;
        uint8_t *d = read_file(argv[fi], &len);
        if (!d) return 1;
        uint32_t ver = len >= 32 ? be32(d + 4) : 0;
        if (len < 32 || memcmp(d, "RWU1", 4) != 0 || ver < 1 || ver > 3 || be32(d + 16) != 8) {
            fprintf(stderr, "%s: not a v1-v3 RGB565 .rwu file\n", argv[fi]);
            return 1;
        }
        if (!frame) {
            version = ver;
            w = be32(d + 8);
            h = be32(d + 12);
            if (version >= 3 && want_stream == 1) {
                w = be32(d + 24);
                h = be32(d + 28);
            }
            if (w == 0 || h == 0) {
                fprintf(stderr, "stream %u was not recorded\n", want_stream);
                return 2;
            }
            fps = version == 1 ? be32(d + 20) / 1000.0 / be32(d + 24) : (double) be32(d + 20);
            if (version == 1) v1_interval = be32(d + 24);
            n = (size_t) w * h;
            fprintf(stderr, "%u %u %g\n", w, h, fps);
            frame = calloc(n, 2);
            out   = calloc(n, 2);
        }
        long pos = 32;
        for (;;) {
            if (pos + 16 <= len && memcmp(d + pos, "AUDI", 4) == 0) {
                uint32_t t = be32(d + pos + 4), frames = be32(d + pos + 8), ch = be32(d + pos + 12) & 0xFFFF;
                uint32_t astream = (be32(d + pos + 12) >> 16) & 0xFF;
                uint32_t arate   = (be32(d + pos + 12) >> 24) * 1000u;
                if (!arate) arate = 48000u;
                if (astream == audio_stream && !audio_rate) audio_rate = arate;
                long bytes = (long) frames * ch * 2;
                if (pos + 16 + bytes > len) break;
                if (audio_mode && have && ch == 2 && astream == audio_stream && t >= first) {
                    uint64_t at = (uint64_t) ((t - first) * (double) audio_rate / 1e6 + 0.5);
                    while (audio_out < at) { /* gap before this chunk: silence */
                        uint64_t n = at - audio_out > 1024 ? 1024 : at - audio_out;
                        fwrite(silence, 4, (size_t) n, stdout);
                        audio_out += n;
                    }
                    uint64_t skip = audio_out > at ? audio_out - at : 0; /* overlap with what was written */
                    if (skip < frames) {
                        fwrite(d + pos + 16 + skip * 4, 4, (size_t) (frames - skip), stdout);
                        audio_out += frames - skip;
                    }
                }
                audio_frames_in += frames;
                pos += 16 + bytes;
                continue;
            }
            if (pos + 16 <= len && memcmp(d + pos, "MARK", 4) == 0) {
                if (mark_count < 256) marks[mark_count++] = be32(d + pos + 4);
                pos += 16;
                continue;
            }
            if (!(pos + 32 <= len && memcmp(d + pos, "FRAM", 4) == 0)) break;
            uint32_t src_n = be32(d + pos + 8), flags = be32(d + pos + 12), size = be32(d + pos + 16);
            if (pos + 32 + (long) size > len) {
                fprintf(stderr, "%s: truncated frame at offset %ld\n", argv[fi], pos);
                break;
            }
            const uint8_t *payload = d + pos + 32;
            const uint8_t *rec     = d + pos;
            pos += 32 + size;
            if (((flags >> 16) & 0xFF) != want_stream) continue;
            if (audio_mode) { /* audio only: just establish the video's time base */
                if (!have) first = src_n;
                have = 1;
                decoded++;
                continue;
            }
            uint32_t codec = (flags >> 8) & 0xFF;
            int key        = flags & 1;
            int rc;
            if (codec == 0) {
                if (!have && !key) continue;
                rc = codec_xrle_decode(payload, size, frame, n, key);
            } else if (codec <= 2) {
                rc = codec_q565_decode(payload, size, frame, n);
            } else if (codec == 3) { /* c420 (v0.7.3 "Fast"): image rows are the codec's columns */
                rc = codec_c420_decode(payload, size, frame, h, w);
            } else {
                fprintf(stderr, "unknown codec %u\n", codec);
                break;
            }
            if (rc != 0) {
                fprintf(stderr, "decode error at source frame %u\n", src_n);
                break;
            }
            if (flags & (1u << 24)) {
                pad_hold = be32(rec + 20);
                memcpy(pad_sticks, rec + 24, 4);
                pad_frames++;
            }
            if (!have) first = src_n;
            have = 1;
            decoded++;
            codecs[codec]++;
            uint32_t slot = version == 1 ? (src_n - first) / v1_interval
                                         : (uint32_t) ((src_n - first) * fps / 1e6 + 0.5);
            const uint16_t *emit = frame;
            if (buttons) {
                memcpy(out, frame, n * 2); /* never draw into `frame`: XOR-RLE deltas need the clean frame */
                draw_buttons(out, w, h, pad_hold, pad_sticks);
                emit = out;
            }
            while (slots <= slot) {
                fwrite(emit, 2, n, stdout); /* host is little-endian: rgb565le */
                slots++;
            }
        }
        has_end = pos + 12 <= len && memcmp(d + pos, "END!", 4) == 0;
        free(d);
    }
    if (audio_mode) {
        fprintf(stderr, "AUDIO_RATE %u\n", audio_rate ? audio_rate : 48000u);
        fprintf(stderr, "audio: %llu frames in records, %llu written (%.1f s)\n", (unsigned long long) audio_frames_in,
                (unsigned long long) audio_out, audio_out / (double) (audio_rate ? audio_rate : 48000u));
        return 0;
    }
    for (uint32_t i = 0; i < mark_count; i++) {
        fprintf(stderr, "MARK %.2f\n", have && marks[i] > first ? (marks[i] - first) / 1e6 : 0.0);
    }
    fprintf(stderr, "decoded %u frames from %d file(s) (xrle %u, q565 %u, q565-q1 %u, c420 %u, %u with buttons) into %u "
            "slots (%.1f s); end record %s\n",
            decoded, argc - first_file, codecs[0], codecs[1], codecs[2], codecs[3], pad_frames, slots, fps ? slots / fps : 0.0,
            has_end ? "present" : "missing");
    return 0;
}
