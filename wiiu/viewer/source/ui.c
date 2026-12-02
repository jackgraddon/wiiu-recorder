/* wiiu-recorder Viewer: drawing on both screens, input, menus, dialogs, on-screen keyboard. */
#include <math.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vpad/input.h>
#ifdef __WIIU__
#include <whb/log.h>
#include <whb/log_udp.h>
#include <SDL_syswm.h>
#include <SDL_system.h>
#endif

#include "viewer.h"

SDL_Renderer *g_rens[2], *g_ren;
int g_scr;
TTF_Font *g_font, *g_mid, *g_small, *g_tiny;
volatile int g_quit;
char g_toast[96];
uint64_t g_toast_until;

theme_t g_theme;
SDL_Color WHITE = {240, 240, 245, 255}, GREY = {150, 155, 170, 255}, DARK = {20, 20, 28, 255},
          ACCENT = {228, 75, 75, 255}, GOLD = {240, 190, 50, 255}, RED = {235, 90, 80, 255};

static SDL_Texture *s_bg_tex[2]; /* baked background pattern per renderer */

/* ---- debug log ------------------------------------------------------------------------------------------------
 * sd:/wiiu-recorder/.viewer/viewer.log: every system event (background/foreground, window, quit), screen changes and
 * errors, flushed per line so a crash leaves the trail. The previous run is kept as viewer-prev.log. */
static int s_log_state; /* 0 not started, 1 ok, -1 failed */
static uint64_t s_log_t0;

/* Opened, appended and closed for every line: on the Wii U a file's size is only updated when it is closed, so a
 * log kept open is empty after a freeze and a hard power-off (v0.5.1). */
/* Also broadcast over UDP port 4405 (tools/wiiu/udp_log_listener.py), from the first line of main(): the file log
 * can't record a freeze during start-up. ulog() is UDP only (no SD access). */
void ulog(const char *fmt, ...) {
    char line[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
#ifdef __WIIU__
    static int udp;
    if (!udp) udp = WHBLogUdpInit() ? 1 : -1;
    WHBLogPrintf("viewer: %s", line);
#else
    if (getenv("VIEWER_ULOG")) fprintf(stderr, "viewer: %s\n", line);
#endif
}

void vlog(const char *fmt, ...) {
    {
        char line[300];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(line, sizeof line, fmt, ap);
        va_end(ap);
        ulog("%s", line);
    }
    if (s_log_state < 0) return;
    if (s_log_state == 0) {
        s_log_t0 = SDL_GetTicks64();
        mkdir(ROOT "/.viewer", 0777);
        remove(ROOT "/.viewer/viewer-prev.log");
        rename(ROOT "/.viewer/viewer.log", ROOT "/.viewer/viewer-prev.log");
        s_log_state = 1;
    }
    FILE *f = fopen(ROOT "/.viewer/viewer.log", "a");
    if (!f) {
        s_log_state = -1;
        return;
    }
    fprintf(f, "%8.3f ", (SDL_GetTicks64() - s_log_t0) / 1000.0);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void vlog_close(void) {}

/* ---- background / foreground ----------------------------------------------------------------------------------
 * HOME (and the power button's menu) put the app in the background. Drawing then crashes the Wii U, so every event
 * loop goes through ui_event(), and present_both() does nothing while g_background is set. */
volatile int g_background;

static const char *event_name(uint32_t t) {
    switch (t) {
    case SDL_QUIT: return "QUIT";
    case SDL_APP_TERMINATING: return "APP_TERMINATING";
    case SDL_APP_LOWMEMORY: return "APP_LOWMEMORY";
    case SDL_APP_WILLENTERBACKGROUND: return "APP_WILLENTERBACKGROUND";
    case SDL_APP_DIDENTERBACKGROUND: return "APP_DIDENTERBACKGROUND";
    case SDL_APP_WILLENTERFOREGROUND: return "APP_WILLENTERFOREGROUND";
    case SDL_APP_DIDENTERFOREGROUND: return "APP_DIDENTERFOREGROUND";
    case SDL_WINDOWEVENT: return "WINDOWEVENT";
    case SDL_RENDER_TARGETS_RESET: return "RENDER_TARGETS_RESET";
    case SDL_RENDER_DEVICE_RESET: return "RENDER_DEVICE_RESET";
    case SDL_AUDIODEVICEADDED: return "AUDIODEVICEADDED";
    case SDL_AUDIODEVICEREMOVED: return "AUDIODEVICEREMOVED";
    case SDL_SYSWMEVENT: return "SYSWMEVENT";
    }
    return NULL;
}

void ui_event(const SDL_Event *ev) {
    const char *n = event_name(ev->type);
    if (ev->type == SDL_WINDOWEVENT)
        vlog("event WINDOWEVENT window=%u event=%u", ev->window.windowID, ev->window.event);
    else if (n)
        vlog("event %s", n);
    switch (ev->type) {
    case SDL_QUIT:
    case SDL_APP_TERMINATING: g_quit = 1; break;
    case SDL_APP_WILLENTERBACKGROUND:
    case SDL_APP_DIDENTERBACKGROUND: g_background = 1; break;
    case SDL_APP_WILLENTERFOREGROUND:
    case SDL_APP_DIDENTERFOREGROUND: g_background = 0; break;
    /* window events are only logged: one screen's window can be hidden without the app going to the background */
    }
}

void use_screen(int i) {
    g_scr = i;
    g_ren = g_rens[i];
}

/* Rendered text is cached per screen: making a texture from TTF output each frame (twice for bold or shadowed text)
 * was most of the frame time on the Wii U. Entries unused for a while are reused, least recently used first. */
#define TEXT_CACHE 256
typedef struct {
    TTF_Font *font;
    uint32_t hash, rgba;
    char str[96];
    SDL_Texture *tex;
    int w, h;
    uint64_t used;
} text_entry_t;
static text_entry_t s_text_cache[2][TEXT_CACHE];
static uint64_t s_text_frame;

static SDL_Texture *text_tex(TTF_Font *font, const char *str, SDL_Color c, int *w, int *h) {
    uint32_t hash = 2166136261u, rgba = (uint32_t) c.r << 24 | c.g << 16 | c.b << 8 | c.a;
    for (const char *p = str; *p; p++) hash = (hash ^ (uint8_t) *p) * 16777619u;
    int cacheable = strlen(str) < sizeof s_text_cache[0][0].str;
    text_entry_t *cache = s_text_cache[g_scr], *lru = &cache[0];
    if (cacheable)
        for (int i = 0; i < TEXT_CACHE; i++) {
            text_entry_t *e = &cache[i];
            if (e->tex && e->hash == hash && e->font == font && e->rgba == rgba && !strcmp(e->str, str)) {
                e->used = s_text_frame;
                *w = e->w, *h = e->h;
                return e->tex;
            }
            if (!e->tex || (lru->tex && e->used < lru->used)) lru = e;
        }
    SDL_Surface *s = TTF_RenderUTF8_Blended(font, str, c);
    if (!s) return NULL;
    SDL_Texture *t = SDL_CreateTextureFromSurface(g_ren, s);
    *w = s->w, *h = s->h;
    SDL_FreeSurface(s);
    if (!t || !cacheable) return t;
    if (lru->tex) SDL_DestroyTexture(lru->tex);
    *lru = (text_entry_t) {font, hash, rgba, "", t, *w, *h, s_text_frame};
    snprintf(lru->str, sizeof lru->str, "%s", str);
    return t;
}

/* Called once per frame (present_both), to age the text cache. */
void text_cache_tick(void) { s_text_frame++; }

void text(TTF_Font *font, const char *str, int x, int y, SDL_Color c, int max_w) {
    if (!str || !str[0] || max_w <= 0) return;
    int tw = 0, th = 0, cacheable = strlen(str) < sizeof s_text_cache[0][0].str;
    SDL_Texture *t = text_tex(font, str, c, &tw, &th);
    if (!t) return;
    int w = tw < max_w ? tw : max_w;
    SDL_Rect src = {0, 0, w, th}, dst = {x, y, w, th};
    SDL_RenderCopy(g_ren, t, &src, &dst);
    if (!cacheable) SDL_DestroyTexture(t);
}

/* The system font has one weight; system apps' titles are heavier, so draw twice, 1 px apart. */
void text_bold(TTF_Font *font, const char *str, int x, int y, SDL_Color c, int max_w) {
    text(font, str, x, y, c, max_w);
    text(font, str, x + 1, y, c, max_w);
}

/* White text on colour bars gets a soft dark shadow, as in the system apps' headers. */
void text_shadow(TTF_Font *font, const char *str, int x, int y, SDL_Color c, int max_w) {
    text(font, str, x + 1, y + 2, (SDL_Color) {0, 0, 0, 70}, max_w);
    text(font, str, x, y, c, max_w);
}

int text_w(TTF_Font *font, const char *str) {
    int w = 0, h = 0;
    if (str && str[0]) TTF_SizeUTF8(font, str, &w, &h);
    return w;
}

void fill(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b) { fill_a(x, y, w, h, r, g, b, 255); }

void fill_a(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    SDL_SetRenderDrawBlendMode(g_ren, a == 255 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g_ren, r, g, b, a);
    SDL_Rect rc = {x, y, w, h};
    SDL_RenderFillRect(g_ren, &rc);
}

/* Filled polygon by scanlines (even-odd), drawn with plain rectangles. v0.5 used SDL_RenderGeometry for the round
 * button icons and the star; the Wii U renderer hung on launch with it, so shapes are rows of rectangles now. */
static void fill_poly_c(const float *px, const float *py, int n, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    float ymin = py[0], ymax = py[0];
    for (int i = 1; i < n; i++) {
        if (py[i] < ymin) ymin = py[i];
        if (py[i] > ymax) ymax = py[i];
    }
    SDL_SetRenderDrawBlendMode(g_ren, a == 255 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g_ren, r, g, b, a);
    for (int y = (int) ymin; y <= (int) ymax; y++) {
        float yc = y + 0.5f, xs[16];
        int k = 0;
        for (int i = 0; i < n && k < 16; i++) {
            float y0 = py[i], y1 = py[(i + 1) % n], x0 = px[i], x1 = px[(i + 1) % n];
            if ((y0 <= yc && y1 > yc) || (y1 <= yc && y0 > yc)) xs[k++] = x0 + (yc - y0) * (x1 - x0) / (y1 - y0);
        }
        for (int i = 1; i < k; i++) /* sort the few crossings */
            for (int j = i; j > 0 && xs[j - 1] > xs[j]; j--) {
                float t = xs[j];
                xs[j] = xs[j - 1], xs[j - 1] = t;
            }
        for (int i = 0; i + 1 < k; i += 2) {
            SDL_Rect rrct = {(int) (xs[i] + 0.5f), y, (int) (xs[i + 1] + 0.5f) - (int) (xs[i] + 0.5f), 1};
            if (rrct.w > 0) SDL_RenderFillRect(g_ren, &rrct);
        }
    }
}

static void fill_poly(const float *px, const float *py, int n, SDL_Color c) {
    fill_poly_c(px, py, n, c.r, c.g, c.b, c.a);
}

/* A five-pointed star (favorites), drawn so it doesn't depend on the font having a glyph. */
/* A thick X (the Close button). */
void cross(int cx, int cy, int size, int thick, SDL_Color c) {
    float h = size / 2.0f, t = thick / 2.0f;
    float ax[4] = {cx - h - t, cx - h + t, cx + h + t, cx + h - t}, ay[4] = {cy - h + t, cy - h - t, cy + h - t, cy + h + t};
    float bx[4] = {cx + h - t, cx + h + t, cx - h + t, cx - h - t}, by[4] = {cy - h - t, cy - h + t, cy + h + t, cy + h - t};
    fill_poly_c(ax, ay, 4, c.r, c.g, c.b, c.a);
    fill_poly_c(bx, by, 4, c.r, c.g, c.b, c.a);
}

/* A grey pill badge with white text (counts, lengths), as under Miiverse's community names. Returns its width. */
int pill(int x, int y, const char *label, SDL_Color bg, SDL_Color fg) {
    int w = text_w(g_tiny, label) + 28, h = 28;
    rr_a(x, y, w, h, h / 2, bg);
    text(g_tiny, label, x + 14, y + (h - TTF_FontHeight(g_tiny)) / 2, fg, w);
    return w;
}

void star(int cx, int cy, int r, SDL_Color c) {
    float px[10], py[10];
    for (int i = 0; i < 10; i++) {
        float a = (float) M_PI / 2 + i * (float) M_PI / 5, rr = i & 1 ? r * 0.45f : (float) r;
        px[i]   = cx + rr * cosf(a);
        py[i]   = cy - rr * sinf(a);
    }
    fill_poly(px, py, 10, c);
}

void fmt_time(uint32_t ms, char *out, size_t cap) {
    uint32_t s = ms / 1000u;
    if (s >= 3600u) snprintf(out, cap, "%u:%02u:%02u", s / 3600u, s / 60u % 60u, s % 60u);
    else snprintf(out, cap, "%u:%02u", s / 60u, s % 60u);
}

void fmt_bytes(uint64_t b, char *out, size_t cap) {
    if (b >= (1ull << 30)) snprintf(out, cap, "%.1f GB", b / 1073741824.0);
    else snprintf(out, cap, "%.0f MB", b / 1048576.0);
}

void ui_toast(const char *msg) {
    snprintf(g_toast, sizeof g_toast, "%s", msg);
    g_toast_until = SDL_GetTicks64() + 2200;
}

/* ---- button icons and tap targets ----------------------------------------------------------------------------- */
/* Tap targets registered while drawing the GamePad screen; a tap on one acts like pressing its button. */
typedef struct {
    SDL_Rect r;
    uint32_t mask;
} hit_t;
static hit_t s_hits[32], s_hits_new[32];
static int s_nhits, s_nhits_new;

void hit_add(int x, int y, int w, int h, uint32_t mask) {
    if (g_scr == 1 && s_nhits_new < 32) s_hits_new[s_nhits_new++] = (hit_t) {{x, y, w, h}, mask};
}

static void circle_c(int cx, int cy, int r, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
    SDL_SetRenderDrawBlendMode(g_ren, ca == 255 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g_ren, cr, cg, cb, ca);
    for (int dy = -r; dy < r; dy++) { /* one rectangle per row */
        float yc = dy + 0.5f;
        int hw   = (int) (sqrtf((float) (r * r) - yc * yc) + 0.5f);
        SDL_Rect row = {cx - hw, cy + dy, 2 * hw, 1};
        SDL_RenderFillRect(g_ren, &row);
    }
}

static void circle(int cx, int cy, int r, SDL_Color c) { circle_c(cx, cy, r, c.r, c.g, c.b, c.a); }
/* One anti-aliased white disc per screen, drawn tinted for circles and for the corners of rounded rects: a single
 * texture copy instead of one fill per scanline, and smooth edges like the system apps' (they draw these from
 * images too). */
#define CIRC 256
static SDL_Texture *s_circ[2];
static void make_circle(int i) {
    if (s_circ[i] || !g_rens[i]) return;
    SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, CIRC, CIRC, 32, SDL_PIXELFORMAT_RGBA32);
    if (!sf) return;
    float r = CIRC / 2.0f;
    for (int y = 0; y < CIRC; y++) {
        uint8_t *row = (uint8_t *) sf->pixels + y * sf->pitch;
        for (int x = 0; x < CIRC; x++) {
            int n = 0; /* 4x4 supersampling */
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    float dx = x + (sx + 0.5f) / 4 - r, dy = y + (sy + 0.5f) / 4 - r;
                    n += dx * dx + dy * dy <= r * r;
                }
            row[x * 4] = row[x * 4 + 1] = row[x * 4 + 2] = 255;
            row[x * 4 + 3] = (uint8_t) (n * 255 / 16);
        }
    }
    s_circ[i] = SDL_CreateTextureFromSurface(g_rens[i], sf);
    SDL_FreeSurface(sf);
    if (s_circ[i]) SDL_SetTextureBlendMode(s_circ[i], SDL_BLENDMODE_BLEND);
}

/* the disc for whichever renderer is current (bake_bg switches g_ren without g_scr) */
static SDL_Texture *circ_tex(void) { return g_ren == g_rens[1] ? s_circ[1] : g_ren == g_rens[0] ? s_circ[0] : NULL; }

static int circ_copy(const SDL_Rect *src, const SDL_Rect *dst, SDL_Color c) {
    SDL_Texture *t = circ_tex();
    if (!t) return 0;
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, c.a);
    SDL_RenderCopy(g_ren, t, src, dst);
    return 1;
}

void fill_circle(int cx, int cy, int r, SDL_Color c) {
    SDL_Rect d = {cx - r, cy - r, 2 * r, 2 * r};
    if (!circ_copy(NULL, &d, c)) circle(cx, cy, r, c);
}
void fill_tri(float x1, float y1, float x2, float y2, float x3, float y3, SDL_Color c) {
    float px[3] = {x1, x2, x3}, py[3] = {y1, y2, y3};
    fill_poly(px, py, 3, c);
}

/* ---- theme ---------------------------------------------------------------------------------------------------- */
static SDL_Color rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { return (SDL_Color) {r, g, b, a}; }

static void theme_apply(int dark) {
    g_theme.dark = dark;
    if (dark) {
        g_theme.page = rgba(24, 26, 34, 255);
        g_theme.pattern = rgba(32, 35, 45, 255);
        g_theme.card = rgba(36, 40, 52, 255);
        g_theme.card_alt = rgba(46, 50, 64, 255);
        g_theme.border = rgba(64, 70, 86, 255);
        g_theme.text = rgba(240, 240, 245, 255);
        g_theme.muted = rgba(156, 162, 178, 255);
        g_theme.faint = rgba(110, 116, 132, 255);
        g_theme.band = rgba(18, 20, 28, 255);
        g_theme.band_text = rgba(240, 240, 245, 255);
        g_theme.overlay = rgba(0, 0, 0, 160);
    } else {
        /* Wii U system apps: a pale grey page with faint lighter rounded squares, white panels, dark grey
         * (not black) text, mid grey secondary text and pills. */
        g_theme.page = rgba(232, 232, 232, 255);
        g_theme.pattern = rgba(242, 242, 242, 255);
        g_theme.card = rgba(255, 255, 255, 255);
        g_theme.card_alt = rgba(250, 250, 250, 255);
        g_theme.border = rgba(204, 204, 204, 255);
        g_theme.text = rgba(50, 50, 50, 255);
        g_theme.muted = rgba(136, 136, 136, 255);
        g_theme.faint = rgba(178, 178, 178, 255);
        g_theme.band = rgba(58, 58, 62, 255);
        g_theme.band_text = rgba(245, 245, 245, 255);
        g_theme.overlay = rgba(30, 30, 34, 110);
    }
    g_theme.accent = rgba(228, 75, 75, 255);
    g_theme.accent_hi = rgba(248, 116, 108, 255);
    g_theme.accent_lo = rgba(186, 46, 46, 255);
    g_theme.accent_text = rgba(255, 255, 255, 255);
    g_theme.danger = rgba(196, 44, 44, 255);
    g_theme.gold = rgba(240, 190, 50, 255);
    /* keep legacy names working for untouched call sites */
    WHITE = g_theme.text;
    GREY = g_theme.muted;
    DARK = dark ? rgba(20, 20, 28, 255) : rgba(34, 34, 38, 255);
    ACCENT = g_theme.accent;
    GOLD = g_theme.gold;
    RED = g_theme.danger;
}

static SDL_Texture *s_tile_tex[2];
Uint64 g_bg_ticks, g_bg_tiles; /* time and copies spent on the background shimmer (logged by the library) */
static void bake_bg(void) {
    for (int i = 0; i < 2; i++) {
        if (!g_rens[i]) continue;
        make_circle(i);
        if (s_bg_tex[i]) { SDL_DestroyTexture(s_bg_tex[i]); s_bg_tex[i] = NULL; }
        SDL_RendererInfo info;
        int can_target = SDL_GetRendererInfo(g_rens[i], &info) == 0 && (info.flags & SDL_RENDERER_TARGETTEXTURE);
        if (!can_target) continue;
        s_bg_tex[i] = SDL_CreateTexture(g_rens[i], SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, SCREEN_W, SCREEN_H);
        if (!s_bg_tex[i]) continue;
        SDL_SetTextureBlendMode(s_bg_tex[i], SDL_BLENDMODE_NONE);
        SDL_Texture *prev = SDL_GetRenderTarget(g_rens[i]);
        if (SDL_SetRenderTarget(g_rens[i], s_bg_tex[i]) != 0) { SDL_DestroyTexture(s_bg_tex[i]); s_bg_tex[i] = NULL; continue; }
        SDL_SetRenderDrawBlendMode(g_rens[i], SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(g_rens[i], g_theme.page.r, g_theme.page.g, g_theme.page.b, 255);
        SDL_RenderClear(g_rens[i]);
        /* Wii U system-app page: large, faint rounded squares on alternate cells of a 64 px grid */
        SDL_Renderer *was = g_ren;
        g_ren = g_rens[i];
        for (int y = 0, row = 0; y < SCREEN_H; y += 64, row++)
            for (int x = (row % 2) * 64; x < SCREEN_W; x += 128) rr_a(x + 4, y + 4, 56, 56, 12, g_theme.pattern);
        g_ren = was;
        SDL_SetRenderTarget(g_rens[i], prev);
        /* one white tile, drawn faintly over the pattern each frame to make the squares shimmer */
        if (s_tile_tex[i]) { SDL_DestroyTexture(s_tile_tex[i]); s_tile_tex[i] = NULL; }
        s_tile_tex[i] = SDL_CreateTexture(g_rens[i], SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_TARGET, 56, 56);
        if (s_tile_tex[i] && SDL_SetRenderTarget(g_rens[i], s_tile_tex[i]) == 0) {
            SDL_SetRenderDrawBlendMode(g_rens[i], SDL_BLENDMODE_NONE);
            SDL_SetRenderDrawColor(g_rens[i], 255, 255, 255, 0);
            SDL_RenderClear(g_rens[i]);
            g_ren = g_rens[i];
            rr_a(0, 0, 56, 56, 12, (SDL_Color) {255, 255, 255, 255});
            g_ren = was;
            SDL_SetRenderTarget(g_rens[i], prev);
            SDL_SetTextureBlendMode(s_tile_tex[i], SDL_BLENDMODE_BLEND);
        }
    }
}

void theme_set(int dark) {
    theme_apply(dark ? 1 : 0);
    bake_bg();
}

int theme_is_dark(void) { return g_theme.dark; }

void theme_load(void) {
    int dark = 0;
    FILE *f = fopen(ROOT "/.viewer/settings.txt", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            char *v = eq + 1;
            v[strcspn(v, "\r\n")] = 0;
            if (!strcmp(line, "theme")) dark = !strcmp(v, "dark");
        }
        fclose(f);
    }
    theme_set(dark);
}

void theme_save(void) {
    mkdir(ROOT "/.viewer", 0777);
    char tmp[200], path[192];
    snprintf(path, sizeof path, "%s/.viewer/settings.txt", ROOT);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "theme=%s\n", g_theme.dark ? "dark" : "light");
    if (fclose(f) == 0) {
        remove(path);
        rename(tmp, path);
    }
}

void ui_init(void) { bake_bg(); }

void ui_draw_background(void) {
    if (s_bg_tex[g_scr]) {
        SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_NONE);
        SDL_RenderCopy(g_ren, s_bg_tex[g_scr], NULL, NULL);
        /* Each square slowly brightens and fades on its own cycle. Only squares above a threshold are drawn (a few
         * dozen small copies of one texture per screen), so it costs little. */
        SDL_Texture *tile = s_tile_tex[g_scr];
        Uint64 c0 = SDL_GetPerformanceCounter();
        if (tile) {
            Uint64 now = SDL_GetTicks64();
#ifndef __WIIU__
            /* Mac preview video (VIEWER_VIDEO): a steady 30 fps clock, one tick per TV frame */
            static Uint64 vframe;
            if (getenv("VIEWER_VIDEO")) now = (g_scr == 0 ? vframe++ : vframe) * 1000 / 30;
#endif
            float t = (float) (now % 600000) / 1000.0f;
            uint8_t peak = g_theme.dark ? 10 : 70;
            for (int y = 0, row = 0; y < SCREEN_H; y += 64, row++)
                for (int x = (row % 2) * 64; x < SCREEN_W; x += 128) {
                    unsigned h = (unsigned) (x * 73856093u) ^ (unsigned) (y * 19349663u);
                    float ph = (float) (h % 6283) / 1000.0f, sp = 0.35f + (float) (h >> 16 & 255) / 1024.0f;
                    float v = sinf(t * sp + ph);
                    if (v <= 0.2f) continue;
                    v = (v - 0.2f) / 0.8f;
                    SDL_SetTextureAlphaMod(tile, (uint8_t) (v * v * peak));
                    SDL_Rect d = {x + 4, y + 4, 56, 56};
                    SDL_RenderCopy(g_ren, tile, NULL, &d);
                    g_bg_tiles++;
                }
        }
        g_bg_ticks += SDL_GetPerformanceCounter() - c0;
    } else {
        SDL_SetRenderDrawColor(g_ren, g_theme.page.r, g_theme.page.g, g_theme.page.b, 255);
        SDL_RenderClear(g_ren);
    }
}

/* ---- primitives ----------------------------------------------------------------------------------------------- */
void rr(int x, int y, int w, int h, int rad, SDL_Color c) { rr_a(x, y, w, h, rad, c); }

/* Rounded rect with its own radius per corner (top-left, top-right, bottom-left, bottom-right): each quarter is
 * drawn clipped from a rect with that corner's radius. */
void rr4(int x, int y, int w, int h, int tl, int tr, int bl, int br, SDL_Color c) {
    SDL_Rect old;
    SDL_bool had = SDL_RenderIsClipEnabled(g_ren);
    SDL_RenderGetClipRect(g_ren, &old);
    int hw = w / 2, hh = h / 2, rad[4] = {tl, tr, bl, br};
    SDL_Rect q[4] = {{x, y, hw, hh}, {x + hw, y, w - hw, hh}, {x, y + hh, hw, h - hh}, {x + hw, y + hh, w - hw, h - hh}};
    for (int i = 0; i < 4; i++) {
        SDL_RenderSetClipRect(g_ren, &q[i]);
        rr_a(x, y, w, h, rad[i], c);
    }
    SDL_RenderSetClipRect(g_ren, had ? &old : NULL);
}

void rr_a(int x, int y, int w, int h, int rad, SDL_Color c) {
    if (w <= 0 || h <= 0) return;
    if (rad > w / 2) rad = w / 2;
    if (rad > h / 2) rad = h / 2;
    if (rad <= 1) {
        fill_a(x, y, w, h, c.r, c.g, c.b, c.a);
        return;
    }
    SDL_SetRenderDrawBlendMode(g_ren, c.a == 255 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, c.a);
    if (circ_tex()) { /* corners: quarters of the anti-aliased disc; the rest: three rects */
        const int H = CIRC / 2;
        SDL_Rect body[3] = {{x, y + rad, w, h - rad * 2}, {x + rad, y, w - rad * 2, rad}, {x + rad, y + h - rad, w - rad * 2, rad}};
        SDL_RenderFillRects(g_ren, body, 3);
        SDL_Rect s0 = {0, 0, H, H}, s1 = {H, 0, H, H}, s2 = {0, H, H, H}, s3 = {H, H, H, H};
        SDL_Rect d0 = {x, y, rad, rad}, d1 = {x + w - rad, y, rad, rad}, d2 = {x, y + h - rad, rad, rad},
                 d3 = {x + w - rad, y + h - rad, rad, rad};
        circ_copy(&s0, &d0, c), circ_copy(&s1, &d1, c), circ_copy(&s2, &d2, c), circ_copy(&s3, &d3, c);
        return;
    }
    SDL_Rect mid = {x, y + rad, w, h - rad * 2};
    SDL_Rect top = {x + rad, y, w - rad * 2, rad};
    SDL_Rect bot = {x + rad, y + h - rad, w - rad * 2, rad};
    SDL_RenderFillRect(g_ren, &mid);
    SDL_RenderFillRect(g_ren, &top);
    SDL_RenderFillRect(g_ren, &bot);
    /* rounded corners: scanline circle quarters */
    for (int dy = 0; dy < rad; dy++) {
        float yc = rad - dy - 0.5f;
        int hw = (int) (sqrtf((float) (rad * rad) - yc * yc) + 0.5f);
        SDL_Rect r1 = {x + rad - hw, y + dy, hw, 1};
        SDL_Rect r2 = {x + w - rad, y + dy, hw, 1};
        SDL_Rect r3 = {x + rad - hw, y + h - 1 - dy, hw, 1};
        SDL_Rect r4 = {x + w - rad, y + h - 1 - dy, hw, 1};
        SDL_RenderFillRect(g_ren, &r1);
        SDL_RenderFillRect(g_ren, &r2);
        SDL_RenderFillRect(g_ren, &r3);
        SDL_RenderFillRect(g_ren, &r4);
    }
}

void vgrad(int x, int y, int w, int h, SDL_Color top, SDL_Color bot) {
    if (h <= 0) return;
    for (int i = 0; i < h; i++) {
        uint8_t r = (uint8_t) (top.r + (bot.r - top.r) * i / h);
        uint8_t g = (uint8_t) (top.g + (bot.g - top.g) * i / h);
        uint8_t b = (uint8_t) (top.b + (bot.b - top.b) * i / h);
        fill(x, y + i, w, 1, r, g, b);
    }
}

void dashed_h(int x, int y, int w, SDL_Color c) {
    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, 255);
    for (int i = 0; i < w; i += 12) {
        int seg = w - i < 7 ? w - i : 7;
        SDL_Rect r = {x + i, y, seg, 2};
        SDL_RenderFillRect(g_ren, &r);
    }
}

/* A GamePad button drawn as an icon: round for A/B/X/Y/+/-, a pill for L/R/ZL/ZR. Returns its width. */
int button_icon(int x, int y, int h, const char *b) {
    int gw = ui_button_draw(x, y, h, b);
    if (gw) return gw;
    /* Wii U on-screen prompts: a dark grey disc (or pill) with a white letter */
    SDL_Color face = rgba(80, 80, 80, 255), ink = rgba(255, 255, 255, 255), border = rgba(60, 60, 60, 255);
    if (g_theme.dark) { face = rgba(222, 224, 232, 255); ink = rgba(40, 40, 46, 255); border = rgba(200, 202, 210, 255); }
    TTF_Font *f = h >= 30 ? g_small : g_tiny;
    int round   = strlen(b) == 1, w = round ? h : text_w(f, b) + h / 2 + 8;
    int r = h / 2;
    if (round) {
        circle(x + r, y + r, r, border);
        circle(x + r, y + r, r > 2 ? r - 2 : r, face);
    } else {
        rr_a(x, y, w, h, r, border);
        rr_a(x + 2, y + 2, w - 4, h - 4, r > 2 ? r - 2 : 1, face);
    }
    if (!strcmp(b, "-")) {
        fill(x + h / 4, y + h / 2 - 2, h / 2, 4, ink.r, ink.g, ink.b);
        return w;
    }
    int tw = text_w(f, b);
    text(f, b, x + (w - tw) / 2, y + (h - TTF_FontHeight(f)) / 2, ink, w);
    return w;
}

/* "[A] Play": an icon and a Title Case label; also a tap target on the GamePad. Returns the width taken. */
static uint32_t s_press_mask;
static uint64_t s_press_at;
int hint(int x, int y, const char *b, const char *label, uint32_t mask) {
    if (g_scr != 1) return 0; /* button prompts are GamePad-only: the TV shows no touch or button indicators */
    int h = 30;
    /* pressed in for a moment after it's tapped, like the Friend List's footer buttons */
    if (mask && mask == s_press_mask && SDL_GetTicks64() - s_press_at < 220) {
        int iw = ui_button_width(h, b);
        if (!iw) iw = strlen(b) == 1 ? h : text_w(h >= 30 ? g_small : g_tiny, b) + h / 2 + 8;
        int tw = iw + 10 + text_w(g_small, label);
        SDL_Color pg = g_theme.page;
        rr_a(x - 12, y - 7, tw + 24, h + 14, (h + 14) / 2, (SDL_Color) {(uint8_t) (pg.r * 4 / 5), (uint8_t) (pg.g * 4 / 5), (uint8_t) (pg.b * 4 / 5), 255});
        rr_a(x - 11, y - 5, tw + 22, h + 11, (h + 11) / 2, pg);
        y += 1;
    }
    int w = button_icon(x, y, h, b);
    text(g_small, label, x + w + 10, y + (h - TTF_FontHeight(g_small)) / 2, g_theme.text, 400);
    int total = w + 10 + text_w(g_small, label);
    if (mask) hit_add(x - 8, y - 10, total + 16, h + 20, mask);
    return total + 34;
}

/* ---- input ---------------------------------------------------------------------------------------------------- */
#define DIRS (VPAD_BUTTON_UP | VPAD_BUTTON_DOWN | VPAD_BUTTON_LEFT | VPAD_BUTTON_RIGHT)

static VPADStatus s_last_vpad; /* for the system keyboard */

int input_poll(input_t *in) {
    static uint32_t prev_dirs;
    static uint64_t repeat_at;
    memset(in, 0, sizeof *in);
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) ui_event(&ev);
    if (g_quit) return 0;
    if (g_background) return 1; /* no input while HOME is open */
    VPADStatus vs;
    VPADReadError err;
    if (VPADRead(VPAD_CHAN_0, &vs, 1, &err) != 1 || err != VPAD_READ_SUCCESS) return 1;
    uint32_t hold = vs.hold, trig = vs.trigger;
    /* the left stick acts as the D-pad */
    if (hold & VPAD_STICK_L_EMULATION_UP) hold |= VPAD_BUTTON_UP;
    if (hold & VPAD_STICK_L_EMULATION_DOWN) hold |= VPAD_BUTTON_DOWN;
    if (hold & VPAD_STICK_L_EMULATION_LEFT) hold |= VPAD_BUTTON_LEFT;
    if (hold & VPAD_STICK_L_EMULATION_RIGHT) hold |= VPAD_BUTTON_RIGHT;
    uint32_t dirs = hold & DIRS;
    uint64_t now  = SDL_GetTicks64();
    trig |= dirs & ~prev_dirs;
    if (dirs && dirs == prev_dirs && now >= repeat_at) { /* held: repeat after 400 ms, then every 90 ms */
        trig |= dirs;
        repeat_at = now + 90;
    } else if (dirs != prev_dirs) {
        repeat_at = now + 400;
    }
    prev_dirs = dirs;
    in->trig  = trig;
    in->hold  = hold;
    static int was_touched;
    VPADTouchData c = vs.tpNormal;
    if (vs.tpNormal.touched && vs.tpNormal.validity == 0) {
        VPADGetTPCalibratedPoint(VPAD_CHAN_0, &c, &vs.tpNormal);
        in->touched = 1;
        in->tx      = c.x;
        in->ty      = c.y;
    }
    in->tap     = in->touched && !was_touched;
    was_touched = in->touched;
    if (in->tap) /* a tap on a button hint presses that button */
        for (int i = 0; i < s_nhits; i++) {
            SDL_Rect *h = &s_hits[i].r;
            if (in->tx >= h->x && in->tx < h->x + h->w && in->ty >= h->y && in->ty < h->y + h->h) {
                in->trig |= s_hits[i].mask;
                s_press_mask = s_hits[i].mask, s_press_at = SDL_GetTicks64();
                in->tap = 0; /* used */
                break;
            }
        }
    s_last_vpad = vs;
    s_last_vpad.tpNormal = c;
    return 1;
}

static uint64_t s_flash_at;
void ui_flash(void) { s_flash_at = SDL_GetTicks64(); }
Uint64 g_draw_ticks[2], g_present_ticks[2]; /* per screen, for the library's fps log */
void present_both(void (*draw)(void *ctx), void *ctx) {
    if (g_background || g_quit) { /* nothing may be drawn now; don't spin either */
        SDL_Delay(16);
        return;
    }
    text_cache_tick();
    float flash = (float) (SDL_GetTicks64() - s_flash_at) / 220.0f;
    for (int i = 1; i >= 0; i--) { /* GamePad first: the TV's present waits for vsync */
        if (!g_rens[i]) continue;
        use_screen(i);
        if (i == 1) s_nhits_new = 0;
        g_thumb_budget = 3; /* load at most a few thumbnails per frame from the SD card */
        static int first[2] = {1, 1};
        if (first[i]) vlog("present: first draw on %s", i ? "GamePad" : "TV");
        Uint64 c0 = SDL_GetPerformanceCounter();
        draw(ctx);
        g_draw_ticks[i] += SDL_GetPerformanceCounter() - c0;
        if (first[i]) vlog("present: first draw on %s done", i ? "GamePad" : "TV"), first[i] = 0;
        if (i == 1) { /* this frame's tap targets */
            memcpy(s_hits, s_hits_new, sizeof s_hits);
            s_nhits = s_nhits_new;
        }
        if (flash < 1) /* screen change: a quick fade from white, like the Friend List */
            fill_a(0, 0, SCREEN_W, SCREEN_H, 255, 255, 255, (uint8_t) (200 * (1 - flash)));
        c0 = SDL_GetPerformanceCounter();
        SDL_RenderPresent(g_ren);
        g_present_ticks[i] += SDL_GetPerformanceCounter() - c0;
    }
}

/* ---- modal widgets -------------------------------------------------------------------------------------------- */
typedef struct {
    void (*under)(void *);
    void *ctx;
    const char *title, *msg;
    const char **items;
    int n, sel, top;
} menu_t;

#define MENU_W   640
#define ROW_H    50
#define MAX_ROWS 9

/* Dialogs in the system-app style: the screen dims, a white rounded panel with a soft shadow, a glossy colour title
 * strip, list rows split by dashed lines (the chosen one outlined), or, for a yes/no question, two wide buttons
 * side by side. */
#define TITLE_H 60
#define BTN_H   64

static float menu_open(void);
static void panel(int x, int y, int w, int h, const char *title) {
    fill_a(0, 0, SCREEN_W, SCREEN_H, g_theme.overlay.r, g_theme.overlay.g, g_theme.overlay.b, (uint8_t) (g_theme.overlay.a * menu_open()));
    rr_a(x + 2, y + 5, w, h, 16, (SDL_Color) {0, 0, 0, 60});
    rr_a(x, y, w, h, 16, g_theme.card);
    if (title) {
        rr_a(x, y, w, TITLE_H, 16, g_theme.accent);
        fill(x, y + TITLE_H - 16, w, 16, g_theme.accent.r, g_theme.accent.g, g_theme.accent.b); /* square bottom */
        vgrad(x + 16, y, w - 32, TITLE_H / 2, g_theme.accent_hi, g_theme.accent);
        fill(x, y + TITLE_H - 2, w, 2, g_theme.accent_lo.r, g_theme.accent_lo.g, g_theme.accent_lo.b);
        text_shadow(g_mid, title, x + 26, y + (TITLE_H - TTF_FontHeight(g_mid)) / 2, g_theme.accent_text, w - 52);
    }
}

static int is_question(const menu_t *m) { return m->msg && m->n == 2; }

static int menu_height(const menu_t *m) {
    int rows = m->n < MAX_ROWS ? m->n : MAX_ROWS;
    if (is_question(m)) return TITLE_H + 120 + BTN_H + 24;
    return TITLE_H + 12 + (m->msg ? 64 : 0) + rows * ROW_H + 12 + (g_scr == 1 ? 52 : 0); /* + the prompts strip (GamePad) */
}

/* Dialogs rise into place and the dim fades in over ~180 ms (ease-out). 0..1 */
static uint64_t s_menu_t0;
static float menu_open(void) {
    float t = (float) (SDL_GetTicks64() - s_menu_t0) / 180.0f;
    if (t >= 1) return 1;
    return 1 - (1 - t) * (1 - t) * (1 - t);
}

static void menu_geom(const menu_t *m, int *x, int *y, int *msg_h) {
    *msg_h = m->msg ? 64 : 0;
    *x     = (SCREEN_W - MENU_W) / 2;
    *y     = (SCREEN_H - menu_height(m)) / 2 + (int) (36 * (1 - menu_open()));
}

/* The rectangle of choice i (on screen), for drawing and for taps. */
static int item_rect(const menu_t *m, int i, SDL_Rect *r) {
    int x, y, msg_h;
    menu_geom(m, &x, &y, &msg_h);
    if (is_question(m)) {
        int bw = (MENU_W - 24 * 3) / 2;
        *r = (SDL_Rect) {x + 24 + i * (bw + 24), y + menu_height(m) - 24 - BTN_H, bw, BTN_H};
        return 1;
    }
    int k = i - m->top, rows = m->n < MAX_ROWS ? m->n : MAX_ROWS;
    if (k < 0 || k >= rows) return 0;
    *r = (SDL_Rect) {x + 16, y + TITLE_H + 12 + msg_h + k * ROW_H, MENU_W - 32, ROW_H};
    return 1;
}

static void draw_menu(void *c) {
    menu_t *m = c;
    if (m->under) m->under(m->ctx);
    int x, y, msg_h, h = menu_height(m);
    menu_geom(m, &x, &y, &msg_h);
    panel(x, y, MENU_W, h, m->title);
    if (is_question(m)) {
        int mw = text_w(g_small, m->msg);
        text(g_small, m->msg, x + (MENU_W - (mw < MENU_W - 48 ? mw : MENU_W - 48)) / 2, y + TITLE_H + 44, g_theme.text,
             MENU_W - 48);
        for (int i = 0; i < 2; i++) {
            SDL_Rect r;
            item_rect(m, i, &r);
            int sel = i == m->sel;
            if (sel) rr_a(r.x - 4, r.y - 4, r.w + 8, r.h + 8, 14, g_theme.accent);
            rr_a(r.x, r.y + 2, r.w, r.h, 11, (SDL_Color) {0, 0, 0, 40});
            vgrad(r.x + 11, r.y, r.w - 22, r.h, (SDL_Color) {255, 255, 255, 255}, (SDL_Color) {226, 226, 226, 255});
            rr_a(r.x, r.y, 12, r.h, 11, (SDL_Color) {244, 244, 244, 255});
            rr_a(r.x + r.w - 12, r.y, 12, r.h, 11, (SDL_Color) {238, 238, 238, 255});
            int tw = text_w(g_mid, m->items[i]);
            text_bold(g_mid, m->items[i], r.x + (r.w - tw) / 2, r.y + (r.h - TTF_FontHeight(g_mid)) / 2,
                      i == 1 ? g_theme.accent : g_theme.text, r.w);
        }
        return;
    }
    if (m->msg) text(g_small, m->msg, x + 28, y + TITLE_H + 22, g_theme.muted, MENU_W - 56);
    int rows = m->n < MAX_ROWS ? m->n : MAX_ROWS;
    for (int i = 0; i < rows; i++) {
        int k = m->top + i;
        SDL_Rect r;
        item_rect(m, k, &r);
        if (k == m->sel) {
            rr_a(r.x, r.y + 2, r.w, r.h - 4, 9, g_theme.accent);
            rr_a(r.x + 4, r.y + 6, r.w - 8, r.h - 12, 6, g_theme.card);
        }
        text(g_small, m->items[k], r.x + 18, r.y + (r.h - TTF_FontHeight(g_small)) / 2, g_theme.text, r.w - 36);
        if (i + 1 < rows && k != m->sel && k + 1 != m->sel) dashed_h(r.x + 8, r.y + r.h - 1, r.w - 16, g_theme.border);
    }
    if (m->top > 0) fill_tri(x + MENU_W / 2 - 10, y + TITLE_H + 10, x + MENU_W / 2 + 10, y + TITLE_H + 10,
                             x + MENU_W / 2, y + TITLE_H + 2, g_theme.faint);
    if (m->top + rows < m->n) fill_tri(x + MENU_W / 2 - 10, y + h - 64, x + MENU_W / 2 + 10, y + h - 64,
                                       x + MENU_W / 2, y + h - 56, g_theme.faint);
    fill(x + 16, y + h - 54, MENU_W - 32, 1, g_theme.border.r, g_theme.border.g, g_theme.border.b);
    int hx = x + 26;
    hx += hint(hx, y + h - 42, "A", "Choose", VPAD_BUTTON_A);
    hint(hx, y + h - 42, "B", "Back", VPAD_BUTTON_B);
}

static int run_menu(menu_t *m) {
    if (m->sel < 0 || m->sel >= m->n) m->sel = 0;
    s_menu_t0 = SDL_GetTicks64();
    for (;;) {
        input_t in;
        if (!input_poll(&in)) return -1;
        if (in.trig & VPAD_BUTTON_B) return -1;
        if (in.trig & VPAD_BUTTON_A) return m->sel;
        if (in.tap) { /* tap a choice to pick it; tap outside the panel to cancel */
            for (int i = 0; i < m->n; i++) {
                SDL_Rect r;
                if (item_rect(m, i, &r) && in.tx >= r.x && in.tx < r.x + r.w && in.ty >= r.y && in.ty < r.y + r.h)
                    return i;
            }
            int x, y, msg_h;
            menu_geom(m, &x, &y, &msg_h);
            if (in.tx < x || in.tx >= x + MENU_W || in.ty < y || in.ty > y + menu_height(m)) return -1;
        }
        uint32_t prev = is_question(m) ? VPAD_BUTTON_LEFT : VPAD_BUTTON_UP, next = is_question(m) ? VPAD_BUTTON_RIGHT : VPAD_BUTTON_DOWN;
        if (in.trig & prev) m->sel = (m->sel + m->n - 1) % m->n;
        if (in.trig & next) m->sel = (m->sel + 1) % m->n;
        if (m->sel < m->top) m->top = m->sel;
        if (m->sel >= m->top + MAX_ROWS) m->top = m->sel - MAX_ROWS + 1;
        present_both(draw_menu, m);
    }
}

#ifndef __WIIU__
/* Mac preview captures (VIEWER_MENU=1 list, =2 question): draw a sample dialog once. */
void ui_draw_menu_preview(int kind, void (*under)(void *), void *ctx) {
    static const char *items[] = {"Play", "Edit title", "Edit tags", "Add to favorites", "Delete"};
    static const char *yn[]    = {"Cancel", "Delete"};
    menu_t m = {under, ctx, kind == 2 ? "Delete \"Cloud boost on CCB\"?" : "Cloud boost on CCB",
                kind == 2 ? "Frees 25 MB. This can't be undone." : NULL, kind == 2 ? yn : items, kind == 2 ? 2 : 5, 1, 0};
    draw_menu(&m);
}
#endif

int ui_menu(const char *title, const char **items, int n, int sel, void (*under)(void *), void *ctx) {
    if (n <= 0) return -1;
    menu_t m = {under, ctx, title, NULL, items, n, sel, 0};
    return run_menu(&m);
}

int ui_confirm(const char *title, const char *msg, const char *yes, void (*under)(void *), void *ctx) {
    const char *items[] = {"Cancel", yes};
    menu_t m            = {under, ctx, title, msg, items, 2, 0, 0};
    return run_menu(&m) == 1;
}

/* On-screen keyboard: D-pad + A, or touch on the GamePad. B deletes, X shift, Y space, + done, - cancel. */
static const char *s_rows[2][4] = {{"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.-"},
                                   {"!?#&()+:;_", "QWERTYUIOP", "ASDFGHJKL\"", "ZXCVBNM,.-"}};
enum { K_SHIFT = 0, K_SPACE, K_BACK, K_DONE, K_SPECIAL };
static const char *s_special[K_SPECIAL] = {"Shift", "Space", "Delete", "Done"};

typedef struct {
    void (*under)(void *);
    void *ctx;
    const char *prompt, *hint;
    char *buf;
    size_t cap;
    int row, col, shift;
} kb_t;

#define KEY_W  92
#define KEY_H  64
#define KB_X   ((SCREEN_W - 10 * KEY_W) / 2)
#define KB_Y   300

static void key_rect(int row, int col, SDL_Rect *rc) {
    if (row < 4) {
        *rc = (SDL_Rect) {KB_X + col * KEY_W, KB_Y + row * KEY_H, KEY_W - 6, KEY_H - 6};
    } else { /* special row: four wide keys */
        int w = 10 * KEY_W / K_SPECIAL;
        *rc   = (SDL_Rect) {KB_X + col * w, KB_Y + 4 * KEY_H, w - 6, KEY_H - 6};
    }
}

static void draw_kb(void *c) {
    kb_t *k = c;
    if (k->under) k->under(k->ctx);
    panel(KB_X - 40, 110, 10 * KEY_W + 80, 560, NULL);
    text(g_font, k->prompt, KB_X, 130, g_theme.text, 10 * KEY_W);
    rr_a(KB_X, 186, 10 * KEY_W - 6, 56, 8, g_theme.card_alt);
    rr_a(KB_X, 186, 10 * KEY_W - 6, 56, 8, (SDL_Color) {g_theme.border.r, g_theme.border.g, g_theme.border.b, 80});
    fill(KB_X + 2, 188, 10 * KEY_W - 10, 52, g_theme.card_alt.r, g_theme.card_alt.g, g_theme.card_alt.b);
    char shown[300];
    snprintf(shown, sizeof shown, "%s_", k->buf);
    int w = text_w(g_font, shown), max = 10 * KEY_W - 30;
    text(g_font, shown, KB_X + 12 + (w > max ? max - w : 0), 192, g_theme.text, w > max ? max : w);
    if (k->hint) text(g_tiny, k->hint, KB_X, 250, g_theme.muted, 10 * KEY_W);
    for (int r = 0; r < 5; r++) {
        int ncol = r < 4 ? 10 : K_SPECIAL;
        for (int cidx = 0; cidx < ncol; cidx++) {
            SDL_Rect rc;
            key_rect(r, cidx, &rc);
            int on = r == k->row && cidx == k->col;
            SDL_Color kc = on ? g_theme.accent : g_theme.card_alt;
            SDL_Color tc = on ? g_theme.accent_text : g_theme.text;
            rr_a(rc.x, rc.y, rc.w, rc.h, 8, kc);
            if (!on) rr_a(rc.x, rc.y, rc.w, rc.h, 8, (SDL_Color) {g_theme.border.r, g_theme.border.g, g_theme.border.b, 90});
            if (!on) fill(rc.x + 1, rc.y + 1, rc.w - 2, rc.h - 2, kc.r, kc.g, kc.b);
            char lab[8];
            if (r < 4) snprintf(lab, sizeof lab, "%c", s_rows[k->shift][r][cidx]);
            else snprintf(lab, sizeof lab, "%s", s_special[cidx]);
            if (r == 4 && cidx == K_SHIFT && k->shift) fill(rc.x + 6, rc.y + rc.h - 5, rc.w - 12, 3, GOLD.r, GOLD.g, GOLD.b);
            text(r < 4 ? g_font : g_small, lab, rc.x + (rc.w - text_w(r < 4 ? g_font : g_small, lab)) / 2,
                 rc.y + (r < 4 ? 10 : 16), tc, rc.w);
        }
    }
    int hx = KB_X, hy = KB_Y + 5 * KEY_H + 4;
    hx += hint(hx, hy, "A", "Type", 0);
    hx += hint(hx, hy, "B", "Delete", VPAD_BUTTON_B);
    hx += hint(hx, hy, "X", "Shift", VPAD_BUTTON_X);
    hx += hint(hx, hy, "Y", "Space", VPAD_BUTTON_Y);
    hx += hint(hx, hy, "+", "Done", VPAD_BUTTON_PLUS);
    hint(hx, hy, "-", "Cancel", VPAD_BUTTON_MINUS);
}

static void kb_press(kb_t *k, int row, int col, int *done) {
    size_t l = strlen(k->buf);
    if (row < 4) {
        if (l + 1 < k->cap) {
            k->buf[l]     = s_rows[k->shift][row][col];
            k->buf[l + 1] = 0;
        }
        if (k->shift == 1 && l == 0) k->shift = 0; /* capitalised the first letter */
    } else if (col == K_SHIFT) {
        k->shift = !k->shift;
    } else if (col == K_SPACE) {
        if (l + 1 < k->cap) strcat(k->buf, " ");
    } else if (col == K_BACK) {
        if (l) k->buf[l - 1] = 0;
    } else {
        *done = 1;
    }
}

#ifdef __WIIU__
/* The Wii U's own keyboard (swkbd), through the SDL2 port: SDL_StartTextInput() shows it; on OK the text arrives as
 * SDL_TEXTINPUT events between two SDL_SYSWMEVENTs. We read the GamePad ourselves, so we pass it on every frame. */
static int system_keyboard(const char *prompt, const char *hint_text, char *buf, size_t cap, void (*under)(void *),
                           void *ctx) {
    (void) prompt;
    SDL_EventState(SDL_SYSWMEVENT, SDL_ENABLE);
    SDL_WiiUSetSWKBDInitialText(buf);
    SDL_WiiUSetSWKBDHighlightInitialText(SDL_TRUE);
    SDL_WiiUSetSWKBDHintText(hint_text ? hint_text : prompt);
    SDL_WiiUSetSWKBDOKLabel("Save");
    SDL_WiiUSetSWKBDShowWordSuggestions(SDL_FALSE);
    vlog("keyboard: open (%s)", prompt);
    SDL_StartTextInput();
    char out[256] = "";
    int result    = 1; /* 1 still open, 0 OK, -1 cancel */
    while (result == 1) {
        VPADStatus vs;
        VPADReadError err;
        if (VPADRead(VPAD_CHAN_0, &vs, 1, &err) == 1 && err == VPAD_READ_SUCCESS) {
            if (vs.tpNormal.touched && vs.tpNormal.validity == 0) {
                VPADTouchData c;
                VPADGetTPCalibratedPoint(VPAD_CHAN_0, &c, &vs.tpNormal);
                vs.tpNormal = c;
            }
            SDL_WiiUSetSWKBDVPAD(&vs);
        }
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            ui_event(&ev);
            if (g_quit) {
                result = -1;
            } else if (ev.type == SDL_TEXTINPUT) {
                strncat(out, ev.text.text, sizeof out - strlen(out) - 1);
            } else if (ev.type == SDL_SYSWMEVENT && ev.syswm.msg && ev.syswm.msg->subsystem == SDL_SYSWM_WIIU) {
                unsigned e = ev.syswm.msg->msg.wiiu.event;
                if (e == SDL_WIIU_SYSWM_SWKBD_OK_START_EVENT) out[0] = 0;
                else if (e == SDL_WIIU_SYSWM_SWKBD_OK_FINISH_EVENT) result = 0;
                else if (e == SDL_WIIU_SYSWM_SWKBD_CANCEL_EVENT) result = -1;
            }
        }
        if (g_quit) break;
        present_both(under, ctx); /* the keyboard draws itself over this */
    }
    SDL_StopTextInput();
    vlog("keyboard: closed result=%d", result);
    if (result == 0) snprintf(buf, cap, "%s", out);
    return result;
}
#endif

int ui_keyboard(const char *prompt, const char *hint, char *buf, size_t cap, void (*under)(void *), void *ctx) {
#ifdef __WIIU__
    if (!getenv("VIEWER_OWN_KEYBOARD")) {
        int r = system_keyboard(prompt, hint, buf, cap, under, ctx);
        if (r == 0) { /* trim spaces */
            size_t l = strlen(buf);
            while (l && buf[l - 1] == ' ') buf[--l] = 0;
            size_t s = 0;
            while (buf[s] == ' ') s++;
            memmove(buf, buf + s, strlen(buf + s) + 1);
        }
        return r;
    }
#endif
    char orig[256];
    snprintf(orig, sizeof orig, "%s", buf);
    kb_t k        = {under, ctx, prompt, hint, buf, cap, 1, 0, buf[0] == 0};
    int was_touch = 0;
    for (;;) {
        input_t in;
        if (!input_poll(&in)) {
            snprintf(buf, cap, "%s", orig);
            return -1;
        }
        int done = 0;
        if (in.trig & VPAD_BUTTON_UP) k.row = (k.row + 4) % 5;
        if (in.trig & VPAD_BUTTON_DOWN) k.row = (k.row + 1) % 5;
        int ncol = k.row < 4 ? 10 : K_SPECIAL;
        if (k.col >= ncol) k.col = ncol - 1;
        if (in.trig & VPAD_BUTTON_LEFT) k.col = (k.col + ncol - 1) % ncol;
        if (in.trig & VPAD_BUTTON_RIGHT) k.col = (k.col + 1) % ncol;
        if (in.trig & VPAD_BUTTON_A) kb_press(&k, k.row, k.col, &done);
        if (in.trig & VPAD_BUTTON_B) {
            size_t l = strlen(buf);
            if (l) buf[l - 1] = 0;
        }
        if (in.trig & VPAD_BUTTON_X) k.shift = !k.shift;
        if (in.trig & VPAD_BUTTON_Y) kb_press(&k, 4, K_SPACE, &done);
        if (in.trig & VPAD_BUTTON_PLUS) done = 1;
        if (in.trig & VPAD_BUTTON_MINUS) { /* cancel: put the text back */
            snprintf(buf, cap, "%s", orig);
            return -1;
        }
        if (in.touched && !was_touch) { /* a new touch: press the key under it */
            for (int r = 0; r < 5; r++)
                for (int cidx = 0; cidx < (r < 4 ? 10 : K_SPECIAL); cidx++) {
                    SDL_Rect rc;
                    key_rect(r, cidx, &rc);
                    if (in.tx >= rc.x && in.tx < rc.x + rc.w && in.ty >= rc.y && in.ty < rc.y + rc.h) {
                        k.row = r;
                        k.col = cidx;
                        kb_press(&k, r, cidx, &done);
                    }
                }
        }
        was_touch = in.touched;
        if (done) {
            /* trim spaces */
            size_t l = strlen(buf);
            while (l && buf[l - 1] == ' ') buf[--l] = 0;
            size_t s = 0;
            while (buf[s] == ' ') s++;
            memmove(buf, buf + s, strlen(buf + s) + 1);
            return 0;
        }
        present_both(draw_kb, &k);
    }
}
