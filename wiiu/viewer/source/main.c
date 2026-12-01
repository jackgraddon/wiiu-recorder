/* wiiu-recorder Viewer v0.3: library screen and player (TV and GamePad videos on their own screens).
 *
 * Lists the recordings the plugin wrote to sd:/wiiu-recorder/ (newest first) with a thumbnail, the game's name,
 * date, length and a "clip" badge for Replay clips. Thumbnails and lengths are made here, not by the plugin: on
 * first sight of a folder the app decodes the first TV frame and caches it in sd:/wiiu-recorder/.viewer/thumbs/.
 * Folders still being written (.work/, or a last part without an END! record) are skipped.
 *
 * .rwu layout: see tools/wiiu/rwu2raw.c. FRAM record: "FRAM", seq, time_us, flags, size, hold, sticks, 0, then
 * `size` payload bytes. Flags bit 0 key, bits 8-15 codec (1/2 = q565), bits 16-23 stream.
 */
#include <SDL.h>
#include <SDL_ttf.h>
#include <coreinit/memory.h>
#include <dirent.h>
#ifdef __WIIU__
#include <malloc.h>
#endif
#include <nn/acp/client.h>
#include <nn/acp/title.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <vpad/input.h>

#include "codec.h"

#ifndef ROOT /* the Mac preview (desktop/) points this at a local folder */
#define ROOT       "fs:/vol/external01/wiiu-recorder"
#endif
#define THUMBDIR   ROOT "/.viewer/thumbs"
#define THUMB_W    320
#define THUMB_H    180
#define FOOTER_H   52
#define MAX_RECS   512
#define SCREEN_W   1280
#define SCREEN_H   720
#define COLS       4
#define TILE_W     296
#define TILE_H     236
#define GRID_X     24
#define GRID_Y     96

typedef struct {
    char name[96];          /* folder name: <title id>-<id>[-replayN] */
    char title[64];         /* game name, or the title ID */
    time_t mtime;
    uint32_t duration_ms;
    int clip;
    int has_thumb;
    uint16_t thumb[THUMB_W * THUMB_H];
    SDL_Texture *tex[2]; /* per screen: each renderer has its own textures */
} rec_t;

static rec_t *s_recs;
static int s_nrecs;

static uint32_t be32(const uint8_t *p) {
    return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3];
}

/* ---- recordings on the SD card ---------------------------------------------------------------------------- */

static int part_cmp(const void *a, const void *b) { return strcmp((const char *) a, (const char *) b); }

/* Part files of a folder, sorted. Returns the count (0 = not a recording). */
static int list_parts(const char *dir, char (*parts)[32], int max) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        size_t l = strlen(e->d_name);
        if (l < 31 && strncmp(e->d_name, "part-", 5) == 0 && l > 4 && strcmp(e->d_name + l - 4, ".rwu") == 0) {
            strcpy(parts[n++], e->d_name);
        }
    }
    closedir(d);
    qsort(parts, n, 32, part_cmp);
    return n;
}

/* A part is finished when it ends with the 20-byte END! record. */
static int part_finished(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t e[4] = {0};
    int ok = fseek(f, -20, SEEK_END) == 0 && fread(e, 1, 4, f) == 4 && memcmp(e, "END!", 4) == 0;
    fclose(f);
    return ok;
}

/* Walks the record headers of a part (payloads skipped). first_tv: decode the first TV frame into `thumb`.
 * Returns the first and last frame times (us) seen. */
static int scan_part(const char *path, int want_thumb, uint16_t *thumb, uint32_t *t_first, uint32_t *t_last) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    setvbuf(f, NULL, _IOFBF, 64 * 1024);
    uint8_t h[32];
    int got_thumb = 0, any = 0, tried = 0;
    if (fread(h, 1, 32, f) != 32 || memcmp(h, "RWU1", 4) != 0) {
        fclose(f);
        return 0;
    }
    uint32_t tv_w = be32(h + 8), tv_h = be32(h + 12);
    for (;;) {
        if (fread(h, 1, 16, f) != 16) break;
        if (memcmp(h, "FRAM", 4) == 0) {
            uint8_t r[16];
            if (fread(r, 1, 16, f) != 16) break;
            uint32_t t = be32(h + 8), flags = be32(h + 12), size = be32(r);
            if (!any) *t_first = t;
            *t_last = t;
            any     = 1;
            uint32_t codec = (flags >> 8) & 0xFF, stream = (flags >> 16) & 0xFF;
            if (want_thumb && !got_thumb && stream == 0 && (codec >= 1 && codec <= 3) && tv_w && tv_h &&
                tv_w * tv_h <= 1280u * 720u) {
                uint8_t *payload = malloc(size);
                uint16_t *frame  = malloc(tv_w * tv_h * 2u);
                if (payload && frame && fread(payload, 1, size, f) == size &&
                    (codec == 3 ? codec_c420_decode(payload, size, frame, tv_h, tv_w)
                                : codec_q565_decode(payload, size, frame, tv_w * tv_h)) == 0) {
                    uint32_t lum = 0;
                    for (int y = 0; y < THUMB_H; y++)
                        for (int x = 0; x < THUMB_W; x++) {
                            uint16_t v = frame[(y * tv_h / THUMB_H) * tv_w + x * tv_w / THUMB_W];
                            thumb[y * THUMB_W + x] = v;
                            lum += (v >> 11) + ((v >> 5) & 63) / 2u + (v & 31);
                        }
                    /* a black or near-black opening frame (fade-in, loading) makes a poor thumbnail: try the next
                     * ~3 s of frames for a brighter one, keeping the last tried if none is */
                    tried++;
                    got_thumb = lum / (THUMB_W * THUMB_H) >= 6u || tried >= 45;
                } else if (payload) {
                    free(payload);
                    free(frame);
                    break;
                }
                free(payload);
                free(frame);
                if (!want_thumb) continue;
                /* the thumbnail is all we need from the first part; keep walking only for times */
                continue;
            }
            if (fseek(f, size, SEEK_CUR) != 0) break;
        } else if (memcmp(h, "AUDI", 4) == 0) {
            if (fseek(f, (long) be32(h + 8) * (be32(h + 12) & 0xFFFF) * 2, SEEK_CUR) != 0) break;
        } else if (memcmp(h, "MARK", 4) == 0) {
            continue;
        } else {
            break; /* END! or unknown */
        }
    }
    fclose(f);
    return (got_thumb || tried) ? 2 : any;
}

/* Thumbnail cache (v2, 320x180): "RWV2", duration ms, then THUMB_W x THUMB_H RGB565. */
static int load_cache(rec_t *r) {
    char p[192];
    snprintf(p, sizeof p, "%s/%s.bin", THUMBDIR, r->name);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    uint8_t h[8];
    int ok = fread(h, 1, 8, f) == 8 && memcmp(h, "RWV2", 4) == 0 && fread(r->thumb, 2, THUMB_W * THUMB_H, f) ==
                                                                        THUMB_W * THUMB_H;
    fclose(f);
    if (ok) {
        r->duration_ms = be32(h + 4);
        r->has_thumb   = 1;
    }
    return ok;
}

static void save_cache(const rec_t *r) {
    mkdir(ROOT "/.viewer", 0777);
    mkdir(THUMBDIR, 0777);
    char p[192];
    snprintf(p, sizeof p, "%s/%s.bin", THUMBDIR, r->name);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    uint8_t h[8] = {'R', 'W', 'V', '2', (uint8_t) (r->duration_ms >> 24), (uint8_t) (r->duration_ms >> 16),
                    (uint8_t) (r->duration_ms >> 8), (uint8_t) r->duration_ms};
    fwrite(h, 1, 8, f);
    fwrite(r->thumb, 2, THUMB_W * THUMB_H, f);
    fclose(f);
}

/* Game name from the console's title metadata (falls back to the title ID). Cached per title. */
static void title_name(const char *tid_hex, char *out, size_t out_size) {
    static struct {
        char tid[17];
        char name[64];
    } cache[32];
    static int ncache;
    for (int i = 0; i < ncache; i++)
        if (strcmp(cache[i].tid, tid_hex) == 0) {
            snprintf(out, out_size, "%s", cache[i].name);
            return;
        }
    snprintf(out, out_size, "%s", tid_hex);
    ACPMetaXml *meta = memalign(0x40, sizeof(ACPMetaXml));
    if (meta) {
        memset(meta, 0, sizeof(ACPMetaXml));
        uint64_t tid = strtoull(tid_hex, NULL, 16);
        if (ACPGetTitleMetaXml(tid, meta) == ACP_RESULT_SUCCESS && meta->longname_en[0]) {
            snprintf(out, out_size, "%.63s", meta->longname_en);
            for (char *c = out; *c; c++)
                if (*c == '\n') *c = ' ';
        }
        free(meta);
    }
    if (ncache < 32) {
        snprintf(cache[ncache].tid, sizeof cache[ncache].tid, "%s", tid_hex);
        snprintf(cache[ncache].name, sizeof cache[ncache].name, "%s", out);
        ncache++;
    }
}

static int rec_cmp(const void *a, const void *b) {
    const rec_t *x = a, *y = b;
    return x->mtime < y->mtime ? 1 : x->mtime > y->mtime ? -1 : 0;
}

/* Builds the list; `progress` is called while new thumbnails are made (they can take a moment each). */
static void scan_library(void (*progress)(int done, int total)) {
    s_nrecs = 0;
    DIR *d  = opendir(ROOT);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && s_nrecs < MAX_RECS) {
        const char *n = e->d_name;
        if (n[0] == '.' || strlen(n) < 18 || n[16] != '-' || strlen(n) >= sizeof s_recs[0].name) continue;
        rec_t *r = &s_recs[s_nrecs];
        memset(r, 0, sizeof *r);
        snprintf(r->name, sizeof r->name, "%s", n);
        char path[160];
        snprintf(path, sizeof path, "%s/%s", ROOT, n);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        r->mtime = st.st_mtime;
        r->clip  = strstr(n, "-replay") != NULL;
        s_nrecs++;
    }
    closedir(d);
    qsort(s_recs, s_nrecs, sizeof(rec_t), rec_cmp);

    static char parts[256][32];
    int keep = 0;
    for (int i = 0; i < s_nrecs; i++) {
        rec_t *r = &s_recs[i];
        if (progress) progress(i, s_nrecs);
        char dir[160], p[200], tid[17];
        snprintf(dir, sizeof dir, "%s/%s", ROOT, r->name);
        int np = list_parts(dir, parts, 256);
        if (np == 0) continue;
        snprintf(p, sizeof p, "%s/%s", dir, parts[np - 1]);
        if (!part_finished(p)) continue; /* still being written */
        if (!load_cache(r)) {
            uint32_t f0 = 0, l0 = 0, f1 = 0, l1 = 0;
            snprintf(p, sizeof p, "%s/%s", dir, parts[0]);
            r->has_thumb = scan_part(p, 1, r->thumb, &f0, &l0) == 2;
            l1           = l0;
            if (np > 1) {
                snprintf(p, sizeof p, "%s/%s", dir, parts[np - 1]);
                scan_part(p, 0, NULL, &f1, &l1);
            }
            r->duration_ms = (l1 - f0) / 1000u;
            if (r->has_thumb) save_cache(r);
        }
        memcpy(tid, r->name, 16);
        tid[16] = 0;
        title_name(tid, r->title, sizeof r->title);
        if (keep != i) s_recs[keep] = *r;
        keep++;
    }
    s_nrecs = keep;
}

/* ---- drawing ------------------------------------------------------------------------------------------------ */

/* v0.3: one window and renderer per screen (TV, GamePad), so the player can show each its own video. The library
 * draws the same page on both. s_ren is the renderer being drawn; s_scr its index. */
static SDL_Renderer *s_rens[2], *s_ren;
static int s_scr;
static void use_screen(int i) {
    s_scr = i;
    s_ren = s_rens[i];
}
static TTF_Font *s_font, *s_small;

static void text(TTF_Font *font, const char *str, int x, int y, SDL_Color c, int max_w) {
    if (!str[0]) return;
    SDL_Surface *s = TTF_RenderUTF8_Blended(font, str, c);
    if (!s) return;
    SDL_Texture *t = SDL_CreateTextureFromSurface(s_ren, s);
    int w          = s->w < max_w ? s->w : max_w;
    SDL_Rect src = {0, 0, w, s->h}, dst = {x, y, w, s->h};
    SDL_RenderCopy(s_ren, t, &src, &dst);
    SDL_DestroyTexture(t);
    SDL_FreeSurface(s);
}

static void fill(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    SDL_SetRenderDrawColor(s_ren, r, g, b, 255);
    SDL_Rect rc = {x, y, w, h};
    SDL_RenderFillRect(s_ren, &rc);
}

static const SDL_Color WHITE = {240, 240, 245, 255}, GREY = {150, 155, 170, 255}, DARK = {20, 20, 28, 255};

static void draw_progress(int done, int total) {
    for (int i = 0; i < 2; i++) {
        if (!s_rens[i]) continue;
        use_screen(i);
        SDL_SetRenderDrawColor(s_ren, 24, 26, 34, 255);
        SDL_RenderClear(s_ren);
        char msg[64];
        snprintf(msg, sizeof msg, "Reading recordings... %d / %d", done, total);
        text(s_font, msg, GRID_X, GRID_Y, WHITE, SCREEN_W);
        SDL_RenderPresent(s_ren);
    }
}

static void draw_library(int sel, int top_row) {
    SDL_SetRenderDrawColor(s_ren, 24, 26, 34, 255);
    SDL_RenderClear(s_ren);
    text(s_font, "Recordings", GRID_X, 28, WHITE, SCREEN_W);
    char count[48];
    snprintf(count, sizeof count, "%d", s_nrecs);
    text(s_small, count, 230, 38, GREY, 200);
    if (s_nrecs == 0) text(s_font, "No recordings yet. Record with the wiiu-recorder plugin.", GRID_X, GRID_Y, GREY,
                           SCREEN_W);
    int rows_visible = (SCREEN_H - GRID_Y) / TILE_H + 1;
    SDL_Rect grid_clip = {0, GRID_Y - 10, SCREEN_W, SCREEN_H - FOOTER_H - (GRID_Y - 10)};
    SDL_RenderSetClipRect(s_ren, &grid_clip);
    for (int i = top_row * COLS; i < s_nrecs && i < (top_row + rows_visible) * COLS; i++) {
        rec_t *r = &s_recs[i];
        int x = GRID_X + (i % COLS) * (TILE_W + 16), y = GRID_Y + (i / COLS - top_row) * TILE_H;
        if (i == sel) fill(x - 5, y - 5, TILE_W + 10, 176, 90, 160, 255); /* outline around the thumbnail */
        fill(x, y, TILE_W, 166, 0, 0, 0);
        if (r->has_thumb && !r->tex[s_scr]) {
            r->tex[s_scr] = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STATIC, THUMB_W, THUMB_H);
            if (r->tex[s_scr]) SDL_UpdateTexture(r->tex[s_scr], NULL, r->thumb, THUMB_W * 2);
        }
        if (r->tex[s_scr]) {
            SDL_Rect dst = {x, y, TILE_W, 166};
            SDL_RenderCopy(s_ren, r->tex[s_scr], NULL, &dst);
        }
        if (r->clip) {
            fill(x + 8, y + 8, 56, 28, 230, 180, 40);
            text(s_small, "clip", x + 14, y + 10, DARK, 60);
        }
        char len[16];
        snprintf(len, sizeof len, "%u:%02u", (unsigned) (r->duration_ms / 60000), (unsigned) (r->duration_ms / 1000 % 60));
        fill(x + TILE_W - 76, y + 132, 70, 28, 0, 0, 0);
        text(s_small, len, x + TILE_W - 68, y + 134, WHITE, 70);
        text(s_small, r->title, x, y + 176, i == sel ? (SDL_Color){120, 185, 255, 255} : WHITE, TILE_W);
        char date[32];
        struct tm *tm = localtime(&r->mtime);
        strftime(date, sizeof date, "%Y-%m-%d %H:%M", tm);
        text(s_small, date, x, y + 202, GREY, TILE_W);
    }
    SDL_RenderSetClipRect(s_ren, NULL);
    fill(0, SCREEN_H - FOOTER_H, SCREEN_W, FOOTER_H, 16, 17, 23);
    fill(0, SCREEN_H - FOOTER_H, SCREEN_W, 1, 45, 48, 60);
    text(s_small, "A Play     + Rescan     HOME Exit", GRID_X, SCREEN_H - FOOTER_H + 13, GREY, SCREEN_W);
}

/* ---- player (v0.2; GamePad stream v0.3) -------------------------------------------------------------------------
 * Plays the TV stream of a recording on the TV and its GamePad stream on the GamePad (the TV video on both when the
 * recording has no GamePad stream), with the TV audio, reading the parts in order straight from the SD card.
 * GamePad frames are shown as they are read, at most one TV frame interval early.
 * A pause/play, L/R back/forward one part (5 s), B back to the library. Frames are shown when their capture
 * time comes up on the playback clock; audio is queued to SDL as its records are read. */
typedef struct {
    char dir[160];
    char (*parts)[32];
    int nparts, part;
    FILE *f;
    uint32_t tv_w, tv_h, codec_ok;
    uint16_t *frame;
    uint8_t *buf;
    uint32_t buf_cap;
    SDL_Texture *tex;
    uint32_t gp_w, gp_h;        /* GamePad stream (0 = none) */
    uint16_t *gframe;
    SDL_Texture *gtex;          /* on the GamePad renderer */
    SDL_Texture *mirror;        /* GamePad copy of the TV video when there is no GamePad stream */
    SDL_AudioDeviceID audio;
    uint32_t audio_rate;
    int have_pending;           /* a FRAM header read but not yet due */
    uint32_t pend_time, pend_flags, pend_size;
    int64_t clock_base_rec;     /* recording time (us) at clock_base_wall; -1 = set on the next frame */
    uint64_t clock_base_wall;   /* SDL_GetTicks64 ms */
    uint32_t first_time, shown_time;
    int paused, ended;
} player_t;

static int player_open_part(player_t *p, int k) {
    if (p->f) fclose(p->f);
    p->f = NULL;
    if (k < 0 || k >= p->nparts) return 0;
    char path[200];
    snprintf(path, sizeof path, "%s/%s", p->dir, p->parts[k]);
    p->f = fopen(path, "rb");
    if (!p->f) return 0;
    setvbuf(p->f, NULL, _IOFBF, 256 * 1024);
    uint8_t h[32];
    if (fread(h, 1, 32, p->f) != 32 || memcmp(h, "RWU1", 4) != 0) return 0;
    uint32_t w = be32(h + 8), hh = be32(h + 12);
    if (!p->frame || w != p->tv_w || hh != p->tv_h) {
        if (w * hh == 0 || w * hh > 1280u * 720u) return 0;
        free(p->frame);
        if (p->tex) SDL_DestroyTexture(p->tex);
        p->tv_w  = w;
        p->tv_h  = hh;
        p->frame = calloc(w * hh, 2);
        p->tex   = SDL_CreateTexture(s_rens[0], SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, w, hh);
    }
    uint32_t gw = be32(h + 24), gh = be32(h + 28); /* v3 header: GamePad size, 0 when not recorded */
    if (gw * gh > 1280u * 720u || (gw | gh) & 1u) gw = gh = 0;
    if (gw && s_rens[1] && (!p->gframe || gw != p->gp_w || gh != p->gp_h)) {
        free(p->gframe);
        if (p->gtex) SDL_DestroyTexture(p->gtex);
        p->gp_w   = gw;
        p->gp_h   = gh;
        p->gframe = calloc(gw * gh, 2);
        p->gtex   = SDL_CreateTexture(s_rens[1], SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, gw, gh);
    }
    p->part         = k;
    p->have_pending = 0;
    return 1;
}

/* One frame record's payload into `frame` (w x h, keeps the previous frame for XOR-RLE deltas) and its texture. */
static void decode_into(const uint8_t *in, uint32_t size, uint32_t flags, uint16_t *frame, uint32_t w, uint32_t h,
                        SDL_Texture *tex) {
    uint32_t codec = (flags >> 8) & 0xFF, key = flags & 1u, n = w * h;
    int rc = codec == 0   ? codec_xrle_decode(in, size, frame, n, (int) key)
             : codec == 3 ? codec_c420_decode(in, size, frame, h, w)
                          : codec_q565_decode(in, size, frame, n);
    if (rc == 0 && tex) SDL_UpdateTexture(tex, NULL, frame, w * 2);
}

static int ensure_buf(player_t *p, uint32_t n) {
    if (n <= p->buf_cap) return 1;
    uint8_t *b = realloc(p->buf, n);
    if (!b) return 0;
    p->buf     = b;
    p->buf_cap = n;
    return 1;
}

/* Reads records until a TV frame header is pending; queues audio and skips other records on the way. 0 = end. */
static int player_next_frame(player_t *p) {
    while (!p->have_pending) {
        uint8_t h[16];
        if (!p->f || fread(h, 1, 16, p->f) != 16 || memcmp(h, "END!", 4) == 0) {
            if (!player_open_part(p, p->part + 1)) return 0;
            continue;
        }
        if (memcmp(h, "FRAM", 4) == 0) {
            uint8_t r[16];
            if (fread(r, 1, 16, p->f) != 16) return 0;
            uint32_t flags = be32(h + 12), size = be32(r), stream = (flags >> 16) & 0xFF;
            if (stream == 1 && p->gtex && ensure_buf(p, size) && fread(p->buf, 1, size, p->f) == size) {
                decode_into(p->buf, size, flags, p->gframe, p->gp_w, p->gp_h, p->gtex);
                continue;
            }
            if (stream != 0) {
                fseek(p->f, size, SEEK_CUR);
                continue;
            }
            p->pend_time    = be32(h + 8);
            p->pend_flags   = flags;
            p->pend_size    = size;
            p->have_pending = 1;
        } else if (memcmp(h, "AUDI", 4) == 0) {
            uint32_t frames = be32(h + 8), chw = be32(h + 12);
            uint32_t bytes  = frames * (chw & 0xFFFF) * 2u;
            uint32_t stream = (chw >> 16) & 0xFF, rate = (chw >> 24) * 1000u;
            if (!rate) rate = 48000u;
            if (stream != 0 || (chw & 0xFFFF) != 2 || !ensure_buf(p, bytes) || fread(p->buf, 1, bytes, p->f) != bytes) {
                fseek(p->f, bytes, SEEK_CUR);
                continue;
            }
            if (!p->audio || rate != p->audio_rate) {
                if (p->audio) SDL_CloseAudioDevice(p->audio);
                SDL_AudioSpec want = {0};
                want.freq          = (int) rate;
                want.format        = AUDIO_S16MSB; /* the records are big-endian, like the Wii U */
                want.channels      = 2;
                want.samples       = 1024;
                p->audio           = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
                p->audio_rate      = rate;
                if (p->audio) SDL_PauseAudioDevice(p->audio, p->paused);
            }
            if (p->audio) SDL_QueueAudio(p->audio, p->buf, bytes);
        } else if (memcmp(h, "MARK", 4) == 0) {
            continue;
        } else {
            if (!player_open_part(p, p->part + 1)) return 0;
        }
    }
    return 1;
}

static void player_decode_pending(player_t *p) {
    p->have_pending = 0;
    if (!ensure_buf(p, p->pend_size) || fread(p->buf, 1, p->pend_size, p->f) != p->pend_size) return;
    decode_into(p->buf, p->pend_size, p->pend_flags, p->frame, p->tv_w, p->tv_h, p->tex);
    p->shown_time = p->pend_time;
}

static void player_seek_part(player_t *p, int k) {
    if (k < 0) k = 0;
    if (k >= p->nparts) k = p->nparts - 1;
    if (p->audio) SDL_ClearQueuedAudio(p->audio);
    player_open_part(p, k);
    p->clock_base_rec = -1;
    p->ended          = 0;
}

/* The system's loading jingle keeps playing until the app has an audio output open, so the library keeps a
 * silent one open; the player swaps it for its own while playing. */
static SDL_AudioDeviceID s_idle_audio;
static void idle_audio(int on) {
    if (on && !s_idle_audio) {
        SDL_AudioSpec want = {0};
        want.freq          = 48000;
        want.format        = AUDIO_S16MSB;
        want.channels      = 2;
        want.samples       = 1024;
        s_idle_audio       = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
        if (s_idle_audio) SDL_PauseAudioDevice(s_idle_audio, 0); /* nothing queued: plays silence */
    } else if (!on && s_idle_audio) {
        SDL_CloseAudioDevice(s_idle_audio);
        s_idle_audio = 0;
    }
}

static volatile int s_quit; /* SDL_QUIT seen (HOME -> Close): stop drawing at once and exit */

static void play_recording(const rec_t *r) {
    static char parts[256][32];
    player_t p;
    memset(&p, 0, sizeof p);
    p.parts = parts;
    snprintf(p.dir, sizeof p.dir, "%s/%s", ROOT, r->name);
    p.nparts         = list_parts(p.dir, parts, 256);
    p.clock_base_rec = -1;
    if (p.nparts == 0 || !player_open_part(&p, 0)) return;
    idle_audio(0);
    int first = 1;
    for (;;) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev))
            if (ev.type == SDL_QUIT) {
                s_quit = 1;
                goto out;
            }
        VPADStatus vs;
        VPADReadError err;
        if (VPADRead(VPAD_CHAN_0, &vs, 1, &err) == 1 && err == VPAD_READ_SUCCESS) {
            uint32_t t = vs.trigger;
            if (t & VPAD_BUTTON_B) break;
            if (t & VPAD_BUTTON_A) {
                p.paused = !p.paused;
                if (p.audio) SDL_PauseAudioDevice(p.audio, p.paused);
                p.clock_base_rec = -1; /* resume from the frame on screen */
                if (p.ended) {
                    player_seek_part(&p, 0);
                    p.paused = 0;
                }
            }
            if (t & (VPAD_BUTTON_R | VPAD_BUTTON_RIGHT)) player_seek_part(&p, p.part + 1);
            if (t & (VPAD_BUTTON_L | VPAD_BUTTON_LEFT)) player_seek_part(&p, p.part - (p.shown_time > 0 ? 1 : 0));
        }
        uint64_t now = SDL_GetTicks64();
        while (!p.paused && !p.ended) {
            if (!player_next_frame(&p)) {
                p.ended = 1;
                break;
            }
            if (first) {
                p.first_time = p.pend_time;
                first        = 0;
            }
            if (p.clock_base_rec < 0) {
                p.clock_base_rec  = p.pend_time;
                p.clock_base_wall = now;
            }
            int64_t rec_now = p.clock_base_rec + (int64_t) (now - p.clock_base_wall) * 1000;
            if ((int64_t) p.pend_time > rec_now) break;
            player_decode_pending(&p);
        }
        for (int sc = 0; sc < 2; sc++) {
            if (!s_rens[sc]) continue;
            use_screen(sc);
            SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 255);
            SDL_RenderClear(s_ren);
            if (sc == 1 && p.gtex) {
                SDL_RenderCopy(s_ren, p.gtex, NULL, NULL);
            } else if (sc == 1) { /* no GamePad stream: the TV video, mirrored from the TV's copy */
                if (!p.mirror && p.tv_w) {
                    p.mirror = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, p.tv_w,
                                                 p.tv_h);
                }
                if (p.mirror && p.frame) {
                    SDL_UpdateTexture(p.mirror, NULL, p.frame, p.tv_w * 2);
                    SDL_RenderCopy(s_ren, p.mirror, NULL, NULL);
                }
            } else if (p.tex) {
                SDL_RenderCopy(s_ren, p.tex, NULL, NULL);
            }
            if (p.paused || p.ended) {
                uint32_t el = (p.shown_time - p.first_time) / 1000u;
                char bar[96];
                snprintf(bar, sizeof bar, "%s  %u:%02u / %u:%02u    A %s   L/R -/+5 s   B Back",
                         p.ended ? "Ended" : "Paused", el / 60000, el / 1000 % 60, r->duration_ms / 60000,
                         r->duration_ms / 1000 % 60, p.ended ? "Replay" : "Play");
                fill(0, SCREEN_H - 56, SCREEN_W, 56, 0, 0, 0);
                text(s_small, bar, GRID_X, SCREEN_H - 44, WHITE, SCREEN_W);
            }
#ifndef __WIIU__
            /* Mac preview: VIEWER_SHOT=x.bmp with VIEWER_PLAY=n saves both screens 3 s into recording n. */
            const char *shot = getenv("VIEWER_SHOT");
            static int taking;
            if (sc == 0) taking = shot && getenv("VIEWER_PLAY") && p.clock_base_rec >= 0 &&
                                  SDL_GetTicks64() - p.clock_base_wall > 3000;
            if (taking) {
                int lw = 0, lh = 0;
                SDL_GetRendererOutputSize(s_ren, &lw, &lh);
                SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, lw, lh, 32, SDL_PIXELFORMAT_ARGB8888);
                SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, sf->pixels, sf->pitch);
                char path[512];
                snprintf(path, sizeof path, "%s.%s.bmp", shot, sc ? "gamepad" : "tv");
                SDL_SaveBMP(sf, path);
                SDL_FreeSurface(sf);
                if (sc == 1) goto out;
            }
#endif
            SDL_RenderPresent(s_ren);
        }
    }
out:
    if (p.audio) SDL_CloseAudioDevice(p.audio);
    if (p.f) fclose(p.f);
    if (p.tex) SDL_DestroyTexture(p.tex);
    if (p.gtex) SDL_DestroyTexture(p.gtex);
    if (p.mirror) SDL_DestroyTexture(p.mirror);
    free(p.frame);
    free(p.gframe);
    free(p.buf);
    idle_audio(1);
}

int main(int argc, char **argv) {
    (void) argc;
    (void) argv;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0 || TTF_Init() != 0) return 1;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1"); /* smooth scaling for thumbnails and video */
#ifdef __WIIU__
    const Uint32 tv_flag = SDL_WINDOW_WIIU_TV_ONLY, gp_flag = SDL_WINDOW_WIIU_GAMEPAD_ONLY;
#else
    const Uint32 tv_flag = 0, gp_flag = 0; /* Mac preview: two desktop windows */
#endif
    SDL_Window *win = SDL_CreateWindow("Recorder Viewer (TV)", 0, 0, SCREEN_W, SCREEN_H, tv_flag);
    SDL_Window *gwin = SDL_CreateWindow("Recorder Viewer (GamePad)", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                        854, 480, gp_flag);
    s_rens[0] = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    s_rens[1] = gwin ? SDL_CreateRenderer(gwin, -1, SDL_RENDERER_ACCELERATED) : NULL; /* one vsync wait per loop */
    if (s_rens[1]) SDL_RenderSetLogicalSize(s_rens[1], SCREEN_W, SCREEN_H); /* same 1280x720 layout, scaled */
    use_screen(0);
    void *font_data = NULL;
    uint32_t font_size = 0;
    OSGetSharedData(OS_SHAREDDATATYPE_FONT_STANDARD, 0, &font_data, &font_size);
    s_font  = TTF_OpenFontRW(SDL_RWFromConstMem(font_data, font_size), 1, 34);
    s_small = TTF_OpenFontRW(SDL_RWFromConstMem(font_data, font_size), 1, 22);
    ACPInitialize();
    idle_audio(1);

    s_recs = calloc(MAX_RECS, sizeof(rec_t));
    if (s_recs) scan_library(draw_progress);

    int sel = 0, top_row = 0, running = 1;
#ifndef __WIIU__
    if (getenv("VIEWER_PLAY") && s_nrecs) { /* Mac preview: play one recording and exit */
        int k = atoi(getenv("VIEWER_PLAY"));
        play_recording(&s_recs[k < s_nrecs ? k : 0]);
        running = 0;
    }
#endif
    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev))
            if (ev.type == SDL_QUIT) s_quit = 1;
        if (s_quit) break; /* drawing after the system has asked us to quit crashes on the Wii U */
        VPADStatus vs;
        VPADReadError err;
        if (VPADRead(VPAD_CHAN_0, &vs, 1, &err) == 1 && err == VPAD_READ_SUCCESS) {
            uint32_t t = vs.trigger;
            if (t & (VPAD_BUTTON_RIGHT | VPAD_STICK_L_EMULATION_RIGHT)) sel++;
            if (t & (VPAD_BUTTON_LEFT | VPAD_STICK_L_EMULATION_LEFT)) sel--;
            if (t & (VPAD_BUTTON_DOWN | VPAD_STICK_L_EMULATION_DOWN)) sel += COLS;
            if (t & (VPAD_BUTTON_UP | VPAD_STICK_L_EMULATION_UP)) sel -= COLS;
            if ((t & VPAD_BUTTON_A) && sel < s_nrecs) {
                play_recording(&s_recs[sel]);
                if (s_quit) break;
            }
            if (t & VPAD_BUTTON_PLUS) {
                for (int i = 0; i < s_nrecs; i++)
                    for (int k = 0; k < 2; k++)
                        if (s_recs[i].tex[k]) SDL_DestroyTexture(s_recs[i].tex[k]);
                scan_library(draw_progress);
                sel = top_row = 0;
            }
        }
        if (sel >= s_nrecs) sel = s_nrecs - 1;
        if (sel < 0) sel = 0;
        int row = sel / COLS;
        if (row < top_row) top_row = row;
        if (row > top_row + 1) top_row = row - 1;
        if (s_rens[1]) { /* GamePad first: the TV's present waits for vsync */
            use_screen(1);
            draw_library(sel, top_row);
            SDL_RenderPresent(s_ren);
        }
        use_screen(0);
        draw_library(sel, top_row);
#ifdef __WIIU__
        SDL_RenderPresent(s_ren);
#else
        /* Mac preview: VIEWER_SHOT=file.bmp saves the library screen and exits (for screenshots/reviews). */
        static int frames;
        const char *shot = getenv("VIEWER_SHOT");
        if (shot && ++frames == 10) {
            SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, SCREEN_W, SCREEN_H, 32, SDL_PIXELFORMAT_ARGB8888);
            SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, sf->pixels, sf->pitch);
            SDL_SaveBMP(sf, shot);
            running = 0;
        }
        SDL_RenderPresent(s_ren);
#endif
    }

    /* Tear down in reverse: textures, renderers, windows, audio, fonts, then SDL. */
    for (int i = 0; i < s_nrecs; i++)
        for (int k = 0; k < 2; k++)
            if (s_recs[i].tex[k]) SDL_DestroyTexture(s_recs[i].tex[k]);
    for (int k = 1; k >= 0; k--)
        if (s_rens[k]) SDL_DestroyRenderer(s_rens[k]);
    if (gwin) SDL_DestroyWindow(gwin);
    if (win) SDL_DestroyWindow(win);
    idle_audio(0);
    TTF_CloseFont(s_small);
    TTF_CloseFont(s_font);
    ACPFinalize();
    TTF_Quit();
    SDL_Quit();
    return 0;
}
