/* wiiu-recorder Viewer: drawing on both screens, input, menus, dialogs, on-screen keyboard. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vpad/input.h>

#include "viewer.h"

SDL_Renderer *g_rens[2], *g_ren;
int g_scr;
TTF_Font *g_font, *g_small, *g_tiny;
volatile int g_quit;
char g_toast[96];
uint64_t g_toast_until;

const SDL_Color WHITE = {240, 240, 245, 255}, GREY = {150, 155, 170, 255}, DARK = {20, 20, 28, 255},
                ACCENT = {90, 160, 255, 255}, GOLD = {240, 190, 50, 255}, RED = {235, 90, 80, 255};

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

/* A five-pointed star (favorites), drawn as triangles so it doesn't depend on the font having a glyph. */
void star(int cx, int cy, int r, SDL_Color c) {
    SDL_Vertex v[11];
    for (int i = 0; i < 10; i++) {
        float a  = (float) M_PI / 2 + i * (float) M_PI / 5, rr = i & 1 ? r * 0.45f : (float) r;
        v[i + 1] = (SDL_Vertex) {{cx + rr * cosf(a), cy - rr * sinf(a)}, c, {0, 0}};
    }
    v[0]       = (SDL_Vertex) {{(float) cx, (float) cy}, c, {0, 0}};
    int idx[30];
    for (int i = 0; i < 10; i++) {
        idx[i * 3]     = 0;
        idx[i * 3 + 1] = 1 + i;
        idx[i * 3 + 2] = 1 + (i + 1) % 10;
    }
    SDL_RenderGeometry(g_ren, NULL, v, 11, idx, 30);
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

/* ---- input ---------------------------------------------------------------------------------------------------- */
#define DIRS (VPAD_BUTTON_UP | VPAD_BUTTON_DOWN | VPAD_BUTTON_LEFT | VPAD_BUTTON_RIGHT)

int input_poll(input_t *in) {
    static uint32_t prev_dirs;
    static uint64_t repeat_at;
    memset(in, 0, sizeof *in);
    SDL_Event ev;
    while (SDL_PollEvent(&ev))
        if (ev.type == SDL_QUIT) g_quit = 1;
    if (g_quit) return 0;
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
    if (vs.tpNormal.touched && vs.tpNormal.validity == 0) {
        VPADTouchData c;
        VPADGetTPCalibratedPoint(VPAD_CHAN_0, &c, &vs.tpNormal);
        in->touched = 1;
        in->tx      = c.x;
        in->ty      = c.y;
    }
    return 1;
}

void present_both(void (*draw)(void *ctx), void *ctx) {
    for (int i = 1; i >= 0; i--) { /* GamePad first: the TV's present waits for vsync */
        if (!g_rens[i]) continue;
        use_screen(i);
        draw(ctx);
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
}

static int run_menu(menu_t *m) {
    if (m->sel < 0 || m->sel >= m->n) m->sel = 0;
    for (;;) {
        input_t in;
        if (!input_poll(&in)) return -1;
        if (in.trig & VPAD_BUTTON_B) return -1;
        if (in.trig & VPAD_BUTTON_A) return m->sel;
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
    text(g_tiny, "A type   B delete   X shift   Y space   + done   - cancel   (or touch the keys)", KB_X, KB_Y + 5 * KEY_H + 6,
         GREY, 10 * KEY_W);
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

int ui_keyboard(const char *prompt, const char *hint, char *buf, size_t cap, void (*under)(void *), void *ctx) {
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
