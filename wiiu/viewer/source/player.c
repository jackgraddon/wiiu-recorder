/* wiiu-recorder Viewer: playback.
 *
 * Plays the TV stream on the TV and the GamePad stream on the GamePad (the TV video on both when there is no
 * GamePad stream), reading the parts in order straight from the SD card. Frames are shown when their capture time
 * comes up on the playback clock; audio is queued to SDL as its records are read. GamePad frames are shown as they
 * are read, at most one TV frame interval early.
 *
 * Controls: A pause/play, L/R or Left/Right -/+5 s, ZL/ZR -/+30 s, X markers, Y TV/GamePad audio, B back.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vpad/input.h>

#include "codec.h"
#include "viewer.h"

#define MAX_PARTS 512

typedef struct {
    rec_t *rec;
    char dir[160];
    char (*parts)[32];
    uint32_t *part_t0; /* first frame time (us) of each part */
    int nparts, part;
    FILE *f;
    uint32_t tv_w, tv_h, gp_w, gp_h;
    uint16_t *frame, *gframe;
    SDL_Texture *tex, *gtex, *mirror; /* tex on the TV renderer; gtex and mirror on the GamePad's */
    uint8_t *buf;
    uint32_t buf_cap;
    SDL_AudioDeviceID audio;
    uint32_t audio_rate, audio_stream; /* 0 TV audio, 1 GamePad audio */
    int has_gp_audio;
    int have_pending;
    uint32_t pend_time, pend_flags, pend_size;
    int64_t clock_base_rec;   /* recording time (us) at clock_base_wall; -1 = set on the next frame */
    uint64_t clock_base_wall; /* SDL_GetTicks64 ms */
    int scrub; uint32_t scrub_ms; /* dragging the playhead: where it is, seek on release */
    uint32_t first_time, shown_time, seek_to; /* seek_to: skip TV frames before this time (us) */
    int paused, ended;
    uint64_t bar_until; /* show the bar until (ms) */
} player_t;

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

static int open_part(player_t *p, int k) {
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
        if (p->mirror) SDL_DestroyTexture(p->mirror), p->mirror = NULL;
        p->tv_w  = w;
        p->tv_h  = hh;
        p->frame = calloc(w * hh, 2);
        p->tex   = SDL_CreateTexture(g_rens[0], SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, w, hh);
    }
    uint32_t gw = be32(h + 24), gh = be32(h + 28); /* v3 header: GamePad size, 0 when not recorded */
    if (be32(h + 4) < 3 || gw * gh > 1280u * 720u || (gw | gh) & 1u) gw = gh = 0;
    if (gw && g_rens[1] && (!p->gframe || gw != p->gp_w || gh != p->gp_h)) {
        free(p->gframe);
        if (p->gtex) SDL_DestroyTexture(p->gtex);
        p->gp_w   = gw;
        p->gp_h   = gh;
        p->gframe = calloc(gw * gh, 2);
        p->gtex   = SDL_CreateTexture(g_rens[1], SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, gw, gh);
    }
    p->part         = k;
    p->have_pending = 0;
    return 1;
}

/* First TV frame time of each part, for seeking (reads a few headers per part). Also notes GamePad audio. */
static void index_parts(player_t *p) {
    for (int k = 0; k < p->nparts; k++) {
        char path[200];
        snprintf(path, sizeof path, "%s/%s", p->dir, p->parts[k]);
        p->part_t0[k] = k ? p->part_t0[k - 1] : 0;
        FILE *f       = fopen(path, "rb");
        if (!f) continue;
        uint8_t h[32];
        if (fread(h, 1, 32, f) == 32) {
            for (int n = 0; n < 64 && fread(h, 1, 16, f) == 16; n++) {
                if (!memcmp(h, "FRAM", 4)) {
                    uint8_t r[16];
                    if (fread(r, 1, 16, f) != 16) break;
                    if (((be32(h + 12) >> 16) & 0xFF) == 0) {
                        p->part_t0[k] = be32(h + 8);
                        break;
                    }
                    fseek(f, be32(r), SEEK_CUR);
                } else if (!memcmp(h, "AUDI", 4)) {
                    if (((be32(h + 12) >> 16) & 0xFF) == 1) p->has_gp_audio = 1;
                    fseek(f, (long) be32(h + 8) * (be32(h + 12) & 0xFFFF) * 2, SEEK_CUR);
                } else if (memcmp(h, "MARK", 4)) {
                    break;
                }
            }
        }
        fclose(f);
    }
}

static void queue_audio(player_t *p, uint32_t rate, uint32_t bytes) {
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
}

/* Reads records until a TV frame header is pending; queues audio, shows GamePad frames. 0 = end. */
static int next_frame(player_t *p) {
    while (!p->have_pending) {
        uint8_t h[16];
        if (!p->f || fread(h, 1, 16, p->f) != 16 || memcmp(h, "END!", 4) == 0) {
            if (!open_part(p, p->part + 1)) return 0;
            continue;
        }
        if (memcmp(h, "FRAM", 4) == 0) {
            uint8_t r[16];
            if (fread(r, 1, 16, p->f) != 16) return 0;
            uint32_t t = be32(h + 8), flags = be32(h + 12), size = be32(r), stream = (flags >> 16) & 0xFF;
            uint32_t codec = (flags >> 8) & 0xFF;
            int skip       = t < p->seek_to && codec != 0; /* xrle frames depend on the previous one */
            if (stream == 1 && p->gtex && !skip && ensure_buf(p, size) && fread(p->buf, 1, size, p->f) == size) {
                decode_into(p->buf, size, flags, p->gframe, p->gp_w, p->gp_h, p->gtex);
                continue;
            }
            if (stream != 0 || skip) {
                fseek(p->f, size, SEEK_CUR);
                continue;
            }
            p->pend_time    = t;
            p->pend_flags   = flags;
            p->pend_size    = size;
            p->have_pending = 1;
        } else if (memcmp(h, "AUDI", 4) == 0) {
            uint32_t t = be32(h + 4), frames = be32(h + 8), chw = be32(h + 12);
            uint32_t bytes  = frames * (chw & 0xFFFF) * 2u;
            uint32_t stream = (chw >> 16) & 0xFF, rate = (chw >> 24) * 1000u;
            if (!rate) rate = 48000u;
            uint32_t want = p->has_gp_audio ? p->audio_stream : 0u;
            if (stream != want || (chw & 0xFFFF) != 2 || t + 100000u < p->seek_to || !ensure_buf(p, bytes) ||
                fread(p->buf, 1, bytes, p->f) != bytes) {
                fseek(p->f, bytes, SEEK_CUR);
                continue;
            }
            queue_audio(p, rate, bytes);
        } else if (memcmp(h, "MARK", 4) == 0) {
            continue;
        } else {
            if (!open_part(p, p->part + 1)) return 0;
        }
    }
    return 1;
}

static void decode_pending(player_t *p) {
    p->have_pending = 0;
    if (!ensure_buf(p, p->pend_size) || fread(p->buf, 1, p->pend_size, p->f) != p->pend_size) return;
    decode_into(p->buf, p->pend_size, p->pend_flags, p->frame, p->tv_w, p->tv_h, p->tex);
    p->shown_time = p->pend_time;
}

/* Seeks to the part (5 s) starting nearest `pos_ms` from the start. Starting at a part boundary means nothing has to
 * be read and skipped: seeking into the middle of a part read up to 5 s of frames from the SD card first, which made
 * every jump (and the TV/GamePad audio switch) stutter. */
static void seek_ms(player_t *p, int64_t pos_ms) {
    if (pos_ms < 0) pos_ms = 0;
    if (pos_ms > p->rec->duration_ms) pos_ms = p->rec->duration_ms;
    uint32_t t = p->first_time + (uint32_t) pos_ms * 1000u;
    int k      = 0;
    while (k + 1 < p->nparts && p->part_t0[k + 1] <= t + 2500000u) k++;
    t = p->part_t0[k];
    if (p->audio) SDL_ClearQueuedAudio(p->audio);
    open_part(p, k);
    p->seek_to        = t;
    p->clock_base_rec = -1;
    p->ended          = 0;
    p->shown_time     = t;
    p->bar_until      = SDL_GetTicks64() + 3000;
}

static uint32_t pos_ms(const player_t *p) {
    return p->shown_time > p->first_time ? (p->shown_time - p->first_time) / 1000u : 0u;
}

/* ---- drawing -------------------------------------------------------------------------------------------------- */
#define BAR_H 108
#define BAR_X 48
static void draw_bar(player_t *p) {
    rec_t *r = p->rec;
    /* A light strip like the system apps' footers: grey track, accent fill, a white knob, dark text. */
    int bar_h = BAR_H, y = SCREEN_H - bar_h;
    fill_a(0, y, SCREEN_W, bar_h, 250, 250, 250, 238);
    fill(0, y, SCREEN_W, 1, 200, 200, 200);
    uint32_t pos = p->scrub ? p->scrub_ms : pos_ms(p), len = r->duration_ms ? r->duration_ms : 1;
    int bx = BAR_X, bw = SCREEN_W - 2 * BAR_X, by = y + 20;
    rr_a(bx, by, bw, 12, 6, (SDL_Color) {206, 206, 206, 255});
    int fillw = (int) ((uint64_t) bw * (pos > len ? len : pos) / len);
    if (fillw < 12) fillw = 12;
    rr_a(bx, by, fillw, 12, 6, g_theme.accent);
    fill_a(bx + 6, by + 1, fillw - 12, 4, 255, 255, 255, 60); /* gloss */
    for (uint32_t i = 0; i < r->nmarks; i++) {
        int mx = bx + (int) ((uint64_t) bw * (r->marks[i] > len ? len : r->marks[i]) / len);
        rr_a(mx - 3, by - 5, 6, 22, 3, g_theme.gold);
    }
    int kr = p->scrub ? 17 : 12; /* the knob grows while held */
    fill_circle(bx + fillw, by + 8, kr + 1, (SDL_Color) {0, 0, 0, 50});
    fill_circle(bx + fillw, by + 6, kr, (SDL_Color) {255, 255, 255, 255});
    fill_circle(bx + fillw, by + 6, kr * 5 / 12, g_theme.accent);
    char a[24], b[24], line[220];
    fmt_time(pos, a, sizeof a);
    fmt_time(r->duration_ms, b, sizeof b);
    snprintf(line, sizeof line, "%s%s / %s", p->ended ? "Ended  " : p->paused ? "Paused  " : "", a, b);
    text_bold(g_small, line, bx, by + 30, g_theme.text, 340);
    text(g_tiny, rec_label(r), bx, by + 60, g_theme.muted, 360);
    int hx = bx + 360, hy = by + 34;
    hx += hint(hx, hy, "A", p->ended ? "Replay" : p->paused ? "Play" : "Pause", VPAD_BUTTON_A);
    hx += hint(hx, hy, "L", "", VPAD_BUTTON_L) - 38;
    hx += hint(hx, hy, "R", "5s", VPAD_BUTTON_R);
    hx += hint(hx, hy, "ZL", "", VPAD_BUTTON_ZL) - 38;
    hx += hint(hx, hy, "ZR", "30s", VPAD_BUTTON_ZR);
    if (r->nmarks) hx += hint(hx, hy, "X", "Markers", VPAD_BUTTON_X);
    if (p->has_gp_audio) hx += hint(hx, hy, "Y", p->audio_stream ? "TV Audio" : "GP Audio", VPAD_BUTTON_Y);
    hint(hx, hy, "B", "Back", VPAD_BUTTON_B);
}

static void draw_player(void *c) {
    player_t *p = c;
    SDL_SetRenderDrawColor(g_ren, 0, 0, 0, 255);
    SDL_RenderClear(g_ren);
    if (g_scr == 1 && p->gtex) {
        SDL_RenderCopy(g_ren, p->gtex, NULL, NULL);
    } else if (g_scr == 1) { /* no GamePad stream: the TV video, mirrored */
        if (!p->mirror && p->tv_w)
            p->mirror = SDL_CreateTexture(g_ren, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, p->tv_w, p->tv_h);
        if (p->mirror && p->frame) {
            SDL_UpdateTexture(p->mirror, NULL, p->frame, p->tv_w * 2);
            SDL_RenderCopy(g_ren, p->mirror, NULL, NULL);
        }
    } else if (p->tex) {
        SDL_RenderCopy(g_ren, p->tex, NULL, NULL);
    }
    if (p->paused || p->ended || SDL_GetTicks64() < p->bar_until) draw_bar(p);
}

/* ---- the loop ------------------------------------------------------------------------------------------------- */
/* The system's loading jingle keeps playing until the app has an audio output open, so the library keeps a silent
 * one open; the player swaps it for its own while playing. */
static SDL_AudioDeviceID s_idle_audio;
void idle_audio(int on) {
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

static void set_paused(player_t *p, int paused) {
    p->paused = paused;
    if (p->audio) SDL_PauseAudioDevice(p->audio, paused);
    p->clock_base_rec = -1; /* resume from the frame on screen */
}

void play_recording(rec_t *r) {
    static char parts[MAX_PARTS][32];
    static uint32_t part_t0[MAX_PARTS];
    player_t p;
    memset(&p, 0, sizeof p);
    p.rec     = r;
    p.parts   = parts;
    p.part_t0 = part_t0;
    snprintf(p.dir, sizeof p.dir, "%s/%s", ROOT, r->name);
    p.nparts = list_parts(p.dir, parts, MAX_PARTS);
    if (p.nparts == 0) return;
    index_parts(&p);
    p.first_time     = part_t0[0];
    p.clock_base_rec = -1;
    if (!open_part(&p, 0)) {
        vlog("player: can't open %s", r->name);
        return;
    }
    vlog("player: start %s (%d parts, gamepad %ux%u, gamepad audio %d)", r->name, p.nparts, p.gp_w, p.gp_h,
         p.has_gp_audio);
    idle_audio(0);
#ifndef __WIIU__
    uint64_t started = SDL_GetTicks64();
#endif
    for (;;) {
        input_t in;
        if (!input_poll(&in)) break;
        if (g_background) { /* HOME is open: pause, draw nothing */
            if (!p.paused) set_paused(&p, 1);
            present_both(draw_player, &p);
            continue;
        }
        uint32_t t = in.trig;
        if (t & VPAD_BUTTON_B) break;
        if (t || in.tap) p.bar_until = SDL_GetTicks64() + 3000;
        int bx = BAR_X, bw = SCREEN_W - 2 * BAR_X, by = SCREEN_H - BAR_H + 20;
        if (in.tap) { /* touch the bar to grab the playhead (drag, seek on release), anywhere else to pause or play */
            if (in.ty >= by - 24 && in.ty <= by + 32 && in.tx >= bx - 20 && in.tx <= bx + bw + 20) p.scrub = 1;
            else if (in.ty < SCREEN_H - BAR_H)
                t |= VPAD_BUTTON_A;
        }
        if (p.scrub) {
            if (in.touched) {
                int x = in.tx < bx ? bx : in.tx > bx + bw ? bx + bw : in.tx;
                p.scrub_ms = (uint32_t) ((int64_t) (x - bx) * r->duration_ms / bw);
                p.bar_until = SDL_GetTicks64() + 3000;
            } else {
                p.scrub = 0;
                seek_ms(&p, p.scrub_ms);
            }
        }
        if (t & VPAD_BUTTON_A) {
            if (p.ended) {
                seek_ms(&p, 0);
                set_paused(&p, 0);
            } else {
                set_paused(&p, !p.paused);
            }
        }
        if (t & (VPAD_BUTTON_R | VPAD_BUTTON_RIGHT)) seek_ms(&p, (int64_t) pos_ms(&p) + 5000);
        if (t & (VPAD_BUTTON_L | VPAD_BUTTON_LEFT)) seek_ms(&p, (int64_t) pos_ms(&p) - 5000);
        if (t & VPAD_BUTTON_ZR) seek_ms(&p, (int64_t) pos_ms(&p) + 30000);
        if (t & VPAD_BUTTON_ZL) seek_ms(&p, (int64_t) pos_ms(&p) - 30000);
        if ((t & VPAD_BUTTON_Y) && p.has_gp_audio) {
            p.audio_stream = !p.audio_stream;
            seek_ms(&p, pos_ms(&p)); /* re-read from here with the other track */
        }
        if ((t & VPAD_BUTTON_X) && r->nmarks) {
            static char labels[MAX_MARKS][40];
            const char *items[MAX_MARKS];
            for (uint32_t i = 0; i < r->nmarks; i++) {
                char tm[16];
                fmt_time(r->marks[i], tm, sizeof tm);
                snprintf(labels[i], sizeof labels[i], "Marker %u   at %s", i + 1, tm);
                items[i] = labels[i];
            }
            int was = p.paused;
            set_paused(&p, 1);
            int k = ui_menu("Jump to marker (10 s before)", items, (int) r->nmarks, 0, draw_player, &p);
            if (g_quit) break;
            if (k >= 0) seek_ms(&p, (int64_t) r->marks[k] - 10000);
            set_paused(&p, k >= 0 ? 0 : was);
        }
        uint64_t now = SDL_GetTicks64();
        while (!p.paused && !p.ended) {
            if (!next_frame(&p)) {
                p.ended = 1;
                break;
            }
            if (p.clock_base_rec < 0) {
                p.clock_base_rec  = p.pend_time;
                p.clock_base_wall = now;
            }
            int64_t rec_now = p.clock_base_rec + (int64_t) (now - p.clock_base_wall) * 1000;
            if ((int64_t) p.pend_time > rec_now) break;
            decode_pending(&p);
        }
        present_both(draw_player, &p);
#ifndef __WIIU__
        /* Mac preview: VIEWER_SHOT=x.bmp with VIEWER_PLAY=n saves both screens 3 s into recording n. */
        const char *shot = getenv("VIEWER_SHOT");
        if (shot && getenv("VIEWER_PLAY") && SDL_GetTicks64() - started > 3500) {
            if (getenv("VIEWER_PAUSE")) set_paused(&p, 1);
            for (int sc = 0; sc < 2; sc++) {
                use_screen(sc);
                draw_player(&p);
                int lw = 0, lh = 0;
                SDL_GetRendererOutputSize(g_ren, &lw, &lh);
                SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, lw, lh, 32, SDL_PIXELFORMAT_ARGB8888);
                SDL_RenderReadPixels(g_ren, NULL, SDL_PIXELFORMAT_ARGB8888, sf->pixels, sf->pitch);
                char path[512];
                snprintf(path, sizeof path, "%s.%s.bmp", shot, sc ? "gamepad" : "tv");
                SDL_SaveBMP(sf, path);
                SDL_FreeSurface(sf);
            }
            break;
        }
#endif
    }
    vlog("player: end (quit=%d)", g_quit);
    if (p.audio) SDL_CloseAudioDevice(p.audio);
    ulog("player: audio closed");
    if (p.f) fclose(p.f);
    if (p.tex) SDL_DestroyTexture(p.tex);
    if (p.gtex) SDL_DestroyTexture(p.gtex);
    if (p.mirror) SDL_DestroyTexture(p.mirror);
    free(p.frame);
    free(p.gframe);
    free(p.buf);
    if (!g_quit && !g_background) idle_audio(1);
}
