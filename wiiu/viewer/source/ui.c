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
TTF_Font *g_font, *g_small, *g_tiny;
volatile int g_quit;
char g_toast[96];
uint64_t g_toast_until;

const SDL_Color WHITE = {240, 240, 245, 255}, GREY = {150, 155, 170, 255}, DARK = {20, 20, 28, 255},
                ACCENT = {90, 160, 255, 255}, GOLD = {240, 190, 50, 255}, RED = {235, 90, 80, 255};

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

void text(TTF_Font *font, const char *str, int x, int y, SDL_Color c, int max_w) {
    if (!str || !str[0] || max_w <= 0) return;
    SDL_Surface *s = TTF_RenderUTF8_Blended(font, str, c);
    if (!s) return;
    SDL_Texture *t = SDL_CreateTextureFromSurface(g_ren, s);
    int w          = s->w < max_w ? s->w : max_w;
    SDL_Rect src = {0, 0, w, s->h}, dst = {x, y, w, s->h};
    SDL_RenderCopy(g_ren, t, &src, &dst);
    SDL_DestroyTexture(t);
    SDL_FreeSurface(s);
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
static void fill_poly(const float *px, const float *py, int n, SDL_Color c) {
    float ymin = py[0], ymax = py[0];
    for (int i = 1; i < n; i++) {
        if (py[i] < ymin) ymin = py[i];
        if (py[i] > ymax) ymax = py[i];
    }
    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, 255);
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
            SDL_Rect r = {(int) (xs[i] + 0.5f), y, (int) (xs[i + 1] + 0.5f) - (int) (xs[i] + 0.5f), 1};
            if (r.w > 0) SDL_RenderFillRect(g_ren, &r);
        }
    }
}

/* A five-pointed star (favorites), drawn so it doesn't depend on the font having a glyph. */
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

static void circle(int cx, int cy, int r, SDL_Color c) {
    SDL_SetRenderDrawBlendMode(g_ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, 255);
    for (int dy = -r; dy < r; dy++) { /* one rectangle per row */
        float yc = dy + 0.5f;
        int hw   = (int) (sqrtf((float) (r * r) - yc * yc) + 0.5f);
        SDL_Rect row = {cx - hw, cy + dy, 2 * hw, 1};
        SDL_RenderFillRect(g_ren, &row);
    }
}

/* A GamePad button drawn as an icon: round for A/B/X/Y/+/-, a pill for L/R/ZL/ZR. Returns its width. */
int button_icon(int x, int y, int h, const char *b) {
    const SDL_Color face = {222, 224, 232, 255}, ink = {30, 32, 40, 255};
    TTF_Font *f = h >= 30 ? g_small : g_tiny;
    int round   = strlen(b) == 1, w = round ? h : text_w(f, b) + h / 2 + 8;
    if (round) {
        circle(x + h / 2, y + h / 2, h / 2, face);
    } else {
        circle(x + h / 2, y + h / 2, h / 2, face);
        circle(x + w - h / 2, y + h / 2, h / 2, face);
        fill(x + h / 2, y, w - h, h, face.r, face.g, face.b);
    }
    if (!strcmp(b, "-")) { /* drawn, so it doesn't depend on the font having a minus sign */
        fill(x + h / 4, y + h / 2 - 2, h / 2, 4, ink.r, ink.g, ink.b);
        return w;
    }
    int tw = text_w(f, b);
    text(f, b, x + (w - tw) / 2, y + (h - TTF_FontHeight(f)) / 2, ink, w);
    return w;
}

/* "[A] Play": an icon and a Title Case label; also a tap target on the GamePad. Returns the width taken. */
int hint(int x, int y, const char *b, const char *label, uint32_t mask) {
    int h = 30, w = button_icon(x, y, h, b);
    text(g_small, label, x + w + 10, y + (h - TTF_FontHeight(g_small)) / 2, GREY, 400);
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
                in->tap = 0; /* used */
                break;
            }
        }
    s_last_vpad = vs;
    s_last_vpad.tpNormal = c;
    return 1;
}

void present_both(void (*draw)(void *ctx), void *ctx) {
    if (g_background || g_quit) { /* nothing may be drawn now; don't spin either */
        SDL_Delay(16);
        return;
    }
    for (int i = 1; i >= 0; i--) { /* GamePad first: the TV's present waits for vsync */
        if (!g_rens[i]) continue;
        use_screen(i);
        if (i == 1) s_nhits_new = 0;
        g_thumb_budget = 3; /* load at most a few thumbnails per frame from the SD card */
        static int first[2] = {1, 1};
        if (first[i]) vlog("present: first draw on %s", i ? "GamePad" : "TV");
        draw(ctx);
        if (first[i]) vlog("present: first draw on %s done", i ? "GamePad" : "TV"), first[i] = 0;
        if (i == 1) { /* this frame's tap targets */
            memcpy(s_hits, s_hits_new, sizeof s_hits);
            s_nhits = s_nhits_new;
        }
        SDL_RenderPresent(g_ren);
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

static void panel(int x, int y, int w, int h) {
    fill_a(0, 0, SCREEN_W, SCREEN_H, 0, 0, 0, 150);
    fill(x, y, w, h, 34, 37, 48);
    fill(x, y, w, 2, ACCENT.r, ACCENT.g, ACCENT.b);
}

static void draw_menu(void *c) {
    menu_t *m = c;
    if (m->under) m->under(m->ctx);
    int rows = m->n < MAX_ROWS ? m->n : MAX_ROWS, msg_h = m->msg ? 70 : 0;
    int h = 80 + msg_h + rows * ROW_H + 20, x = (SCREEN_W - MENU_W) / 2, y = (SCREEN_H - h) / 2;
    panel(x, y, MENU_W, h);
    text(g_font, m->title, x + 28, y + 20, WHITE, MENU_W - 56);
    if (m->msg) text(g_small, m->msg, x + 28, y + 78, GREY, MENU_W - 56);
    for (int i = 0; i < rows; i++) {
        int k = m->top + i, ry = y + 80 + msg_h + i * ROW_H;
        if (k == m->sel) fill(x + 12, ry, MENU_W - 24, ROW_H - 6, 60, 100, 170);
        text(g_small, m->items[k], x + 28, ry + 10, WHITE, MENU_W - 56);
    }
    if (m->top > 0) text(g_small, "...", x + MENU_W - 60, y + 80 + msg_h - 28, GREY, 40);
    if (m->top + rows < m->n) text(g_small, "...", x + MENU_W - 60, y + h - 34, GREY, 40);
    int hx = x + 28;
    hx += hint(hx, y + h + 14, "A", "Choose", VPAD_BUTTON_A);
    hint(hx, y + h + 14, "B", "Back", VPAD_BUTTON_B);
}

static void menu_geom(const menu_t *m, int *x, int *y, int *msg_h) {
    int rows = m->n < MAX_ROWS ? m->n : MAX_ROWS;
    *msg_h   = m->msg ? 70 : 0;
    int h    = 80 + *msg_h + rows * ROW_H + 20;
    *x       = (SCREEN_W - MENU_W) / 2;
    *y       = (SCREEN_H - h) / 2;
}

static int run_menu(menu_t *m) {
    if (m->sel < 0 || m->sel >= m->n) m->sel = 0;
    for (;;) {
        input_t in;
        if (!input_poll(&in)) return -1;
        if (in.trig & VPAD_BUTTON_B) return -1;
        if (in.trig & VPAD_BUTTON_A) return m->sel;
        if (in.tap) { /* tap a row to choose it */
            int x, y, msg_h, rows = m->n < MAX_ROWS ? m->n : MAX_ROWS;
            menu_geom(m, &x, &y, &msg_h);
            int k = (in.ty - (y + 80 + msg_h)) / ROW_H;
            if (in.tx >= x && in.tx < x + MENU_W && in.ty >= y + 80 + msg_h && k >= 0 && k < rows) return m->top + k;
            if (in.tx < x || in.tx >= x + MENU_W || in.ty < y || in.ty > y + 80 + msg_h + rows * ROW_H + 20) return -1;
        }
        if (in.trig & VPAD_BUTTON_UP) m->sel = (m->sel + m->n - 1) % m->n;
        if (in.trig & VPAD_BUTTON_DOWN) m->sel = (m->sel + 1) % m->n;
        if (m->sel < m->top) m->top = m->sel;
        if (m->sel >= m->top + MAX_ROWS) m->top = m->sel - MAX_ROWS + 1;
        present_both(draw_menu, m);
    }
}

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
    panel(KB_X - 40, 110, 10 * KEY_W + 80, 560);
    text(g_font, k->prompt, KB_X, 130, WHITE, 10 * KEY_W);
    fill(KB_X, 186, 10 * KEY_W - 6, 56, 18, 20, 28);
    char shown[300];
    snprintf(shown, sizeof shown, "%s_", k->buf);
    int w = text_w(g_font, shown), max = 10 * KEY_W - 30;
    text(g_font, shown, KB_X + 12 + (w > max ? max - w : 0), 192, WHITE, w > max ? max : w); /* keep the end visible */
    if (k->hint) text(g_tiny, k->hint, KB_X, 250, GREY, 10 * KEY_W);
    for (int r = 0; r < 5; r++) {
        int ncol = r < 4 ? 10 : K_SPECIAL;
        for (int cidx = 0; cidx < ncol; cidx++) {
            SDL_Rect rc;
            key_rect(r, cidx, &rc);
            int on = r == k->row && cidx == k->col;
            fill(rc.x, rc.y, rc.w, rc.h, on ? 60 : 48, on ? 100 : 52, on ? 170 : 66);
            char lab[8];
            if (r < 4) snprintf(lab, sizeof lab, "%c", s_rows[k->shift][r][cidx]);
            else snprintf(lab, sizeof lab, "%s", s_special[cidx]);
            if (r == 4 && cidx == K_SHIFT && k->shift) fill(rc.x, rc.y + rc.h - 4, rc.w, 4, GOLD.r, GOLD.g, GOLD.b);
            text(r < 4 ? g_font : g_small, lab, rc.x + (rc.w - text_w(r < 4 ? g_font : g_small, lab)) / 2,
                 rc.y + (r < 4 ? 10 : 16), WHITE, rc.w);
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
