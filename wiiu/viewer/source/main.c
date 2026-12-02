/* wiiu-recorder Viewer: library screen.
 *
 * Lists recordings from sd:/wiiu-recorder/ with thumbnails, metadata, sort/filter, and playback.
 * UI is inspired by Wii U system apps: light/dark theme, red accent, clean card layout.
 */
#include <coreinit/memory.h>
#include <nn/acp/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vpad/input.h>

#include "viewer.h"

/* Layout after Wii U system apps (Miiverse): a white column on the left with rounded right corners, a glossy
 * colour bar along the top, a rounded section band, then two columns of list rows with dashed dividers. */
#define HEADER_H 66
#define FOOTER_H 50
#define RAIL_W   164
#define CLOSE_H  96
#define BAND_Y   (HEADER_H + 14)
#define BAND_H   50
#define COLS     2
#define TILE_GAP 20
#define TILE_W   ((SCREEN_W - GRID_X - 24 - TILE_GAP) / 2)
#define TILE_H   118
#define GRID_X   (RAIL_W + 24)
#define GRID_Y   (BAND_Y + BAND_H + 12)
#define ROWS_VIS 4

/* The column holds places only; Sort is the header tab (+) and Select a prompt (-), like the system apps. */
enum { NAV_LIBRARY, NAV_CLIPS, NAV_FAVORITES, NAV_SETTINGS, NAV_COUNT };

typedef struct {
    int sel, top_row, select_mode, drag_y0;
    int nav_sel;      /* selected nav rail item */
    int focus_rail;   /* 1 = D-pad focus on rail, 0 = on grid */
    int settings_sel;
    uint64_t sd_free, sd_total;
    int sd_ok;
} lib_t;

static lib_t s_lib = {.drag_y0 = -1, .nav_sel = NAV_LIBRARY};

/* ---- drawing -------------------------------------------------------------------------------------------------- */
typedef struct {
    uint32_t done, total;
    int nnew;
    uint64_t started;
} scan_progress_t;

static void draw_header(int x0, const char *title, const char *tab);

/* Start-up: the glossy bar and a white panel with a title strip and a rounded progress bar. */
static void draw_progress_cb(void *c) {
    scan_progress_t *v = c;
    ui_draw_background();
    draw_header(0, "Riiplay", NULL);
    int pw = 760, ph = v->nnew ? 210 : 150, px = (SCREEN_W - pw) / 2, py = (SCREEN_H - ph) / 2 + 20;
    rr_a(px + 2, py + 5, pw, ph, 16, (SDL_Color) {0, 0, 0, 40});
    rr_a(px, py, pw, ph, 16, g_theme.card);
    rr_a(px, py, pw, 60, 16, g_theme.accent);
    fill(px, py + 44, pw, 16, g_theme.accent.r, g_theme.accent.g, g_theme.accent.b);
    vgrad(px + 16, py, pw - 32, 30, g_theme.accent_hi, g_theme.accent);
    text_shadow(g_mid, "Looking for new recordings", px + 26, py + (60 - TTF_FontHeight(g_mid)) / 2,
                g_theme.accent_text, pw - 52);
    if (!v->nnew) {
        text(g_small, "One moment...", px + 28, py + 86, g_theme.muted, pw - 56);
        return;
    }
    char sub[96];
    snprintf(sub, sizeof sub, "Processing %d new recording%s", v->nnew, v->nnew == 1 ? "" : "s");
    text_bold(g_small, sub, px + 28, py + 84, g_theme.text, pw - 56);
    int bx = px + 28, bw = pw - 56, by = py + 136;
    rr_a(bx, by, bw, 18, 9, (SDL_Color) {214, 214, 214, 255});
    if (v->total) {
        int fw = (int) ((uint64_t) bw * v->done / v->total);
        if (fw < 18) fw = 18;
        rr_a(bx, by, fw, 18, 9, g_theme.accent);
        fill_a(bx + 9, by + 2, fw - 18, 5, 255, 255, 255, 70);
    }
    uint64_t el = SDL_GetTicks64() - v->started;
    if (v->done >= 2 && el > 1500 && v->total > v->done) {
        uint32_t left_s = (uint32_t) (el * (v->total - v->done) / v->done / 1000u) + 1u;
        char eta[48];
        if (left_s >= 60) snprintf(eta, sizeof eta, "About %u min left", (left_s + 30) / 60);
        else snprintf(eta, sizeof eta, "About %u s left", left_s);
        text(g_small, eta, px + pw - 28 - text_w(g_small, eta), py + 84, g_theme.muted, 260);
    }
}

static void draw_progress(uint32_t done, uint32_t total, int nnew) {
    static scan_progress_t v;
    static uint64_t last;
    uint64_t now = SDL_GetTicks64();
    if (nnew && !v.nnew) v.started = now;
    v.done  = done;
    v.total = total;
    v.nnew  = nnew;
    if (done != total && now - last < 100) return; /* redraw ~10 times a second, not per part */
    last = now;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) ui_event(&ev);
    present_both(draw_progress_cb, &v);
}

static void filter_desc(char *out, size_t cap) {
    snprintf(out, cap, "%s", sort_name(g_view_opts.sort));
    size_t l = strlen(out);
    if (g_view_opts.kind != KIND_ALL) l += snprintf(out + l, cap - l, "  |  %s", kind_name(g_view_opts.kind));
    if (g_view_opts.favorites && l < cap) l += snprintf(out + l, cap - l, "  |  Favorites");
    if (g_view_opts.game[0] && l < cap) l += snprintf(out + l, cap - l, "  |  %s", g_view_opts.game);
    if (g_view_opts.tag[0] && l < cap) snprintf(out + l, cap - l, "  |  #%s", g_view_opts.tag);
}

static const char *nav_label(int n) {
    static const char *names[] = {"Library", "Clips", "Favorites", "Settings"};
    return n >= 0 && n < NAV_COUNT ? names[n] : "";
}

/* A vertical divider in the header bar: a dark line beside a light one. */
static void header_divider(int x) {
    fill_a(x, 0, 1, HEADER_H, 0, 0, 0, 50);
    fill_a(x + 1, 0, 1, HEADER_H, 255, 255, 255, 70);
}

/* The glossy colour bar along the top, starting at x0 (under the rail's rounded corner). Title, a divider, and an
 * optional dropdown tab (the sort, tappable on the GamePad). */
static void draw_header(int x0, const char *title, const char *tab) {
    vgrad(x0, 0, SCREEN_W - x0, HEADER_H, g_theme.accent_hi, g_theme.accent);
    fill_a(x0, 0, SCREEN_W - x0, HEADER_H * 45 / 100, 255, 255, 255, 34); /* gloss on the upper half */
    fill(x0, HEADER_H - 2, SCREEN_W - x0, 2, g_theme.accent_lo.r, g_theme.accent_lo.g, g_theme.accent_lo.b);
    int x = x0 + (x0 ? 56 : 28); /* clear of the column's rounded corner */
    text_shadow(g_mid, title, x, (HEADER_H - TTF_FontHeight(g_mid)) / 2, g_theme.accent_text, 520);
    x += text_w(g_mid, title) + 28;
    header_divider(x);
    if (tab && tab[0]) {
        int tw = text_w(g_small, tab);
        text_shadow(g_small, tab, x + 22, (HEADER_H - TTF_FontHeight(g_small)) / 2, g_theme.accent_text, tw);
        int ax = x + 22 + tw + 12, ay = HEADER_H / 2 - 3; /* the dropdown arrow */
        fill_tri((float) ax, (float) ay, (float) ax + 12, (float) ay, (float) ax + 6, (float) ay + 8, g_theme.accent_text);
        header_divider(ax + 30);
        hit_add(x, 0, ax + 30 - x, HEADER_H, VPAD_BUTTON_PLUS);
    }
}

/* The rounded colour band that heads a list ("New Communities" in Miiverse), with a lighter checker pattern
 * fading in on the right. */
static void draw_band(int x, int w, const char *title, const char *right) {
    rr_a(x, BAND_Y, w, BAND_H, 10, g_theme.accent);
    for (int cx = x + w / 2, k = 0; cx < x + w - 14; cx += 14, k++)
        for (int cy = BAND_Y + 4, j = 0; cy < BAND_Y + BAND_H - 12; cy += 14, j++)
            if ((k + j) % 2) fill_a(cx, cy, 14, 14, 255, 255, 255, (uint8_t) (8 + 28 * (cx - x - w / 2) / (w / 2)));
    text_shadow(g_mid, title, x + 22, BAND_Y + (BAND_H - TTF_FontHeight(g_mid)) / 2, g_theme.accent_text, w / 2);
    if (right && right[0]) {
        int rw = text_w(g_tiny, right);
        text_shadow(g_tiny, right, x + w - 22 - rw, BAND_Y + (BAND_H - TTF_FontHeight(g_tiny)) / 2, g_theme.accent_text, rw);
    }
}

/* Footer: a white strip with a hairline above it, holding the button prompts. */
static void draw_footer(int x0) {
    fill_a(x0, SCREEN_H - FOOTER_H, SCREEN_W - x0, FOOTER_H, g_theme.card.r, g_theme.card.g, g_theme.card.b, 236);
    fill(x0, SCREEN_H - FOOTER_H, SCREEN_W - x0, 1, g_theme.border.r, g_theme.border.g, g_theme.border.b);
}

/* Nav icons are pre-rendered from SVG assets and tinted at draw time (see icons.c). */

#define NAV_H ((SCREEN_H - CLOSE_H) / NAV_COUNT)
static int nav_item_y(int i) { return i * NAV_H; }

/* The white column on the left: icon-over-label items split by thin lines, the current one outlined in the accent
 * colour, and the dark Close block at the bottom. Its right corners are rounded and it casts a soft shadow. */
static void draw_rail(lib_t *L) {
    /* soft shadow that follows the rounded corners: stacked rounded rects, each a little wider and fainter */
    for (int i = 8; i >= 1; i--) rr_a(-30, 0, RAIL_W + 30 + i, SCREEN_H, 28 + i, (SDL_Color) {0, 0, 0, 5});
    rr_a(-30, 0, RAIL_W + 30, SCREEN_H, 28, g_theme.card);
    for (int i = 0; i < NAV_COUNT; i++) {
        int y = nav_item_y(i), sel = L->nav_sel == i;
        int next_sel = L->nav_sel == i - 1;
        if (i && !sel && !next_sel) fill(14, y, RAIL_W - 28, 1, g_theme.border.r, g_theme.border.g, g_theme.border.b);
        if (sel) {
            /* pressed in: a recessed grey well, darker at the top with an inner shadow, lit along the bottom edge */
            int wx = 8, wy = y + (i == 0 ? 8 : 5), ww = RAIL_W - 16, wh = NAV_H - 10 - (i == 0 ? 3 : 0);
            SDL_Color pg = g_theme.page;
            /* the first well's top-right corner follows the column's rounded corner (28 px, inset 8) */
            int tr = i == 0 ? 20 : 12;
            if (L->focus_rail) /* D-pad cursor is in the column: the same red ring the list uses */
                rr4(wx - 4, wy - 4, ww + 8, wh + 9, 15, tr + 3, 15, 15, g_theme.accent);
            rr4(wx, wy + 1, ww, wh, 12, tr, 12, 12, (SDL_Color) {255, 255, 255, 200});   /* bottom highlight */
            rr4(wx, wy, ww, wh, 12, tr, 12, 12, (SDL_Color) {(uint8_t) (pg.r * 4 / 5), (uint8_t) (pg.g * 4 / 5), (uint8_t) (pg.b * 4 / 5), 255});
            rr4(wx + 1, wy + 3, ww - 2, wh - 4, 11, tr - 1, 11, 11, pg);
            for (int k = 0; k < 6; k++)                                                 /* inner shadow */
                fill_a(wx + 10, wy + 2 + k, ww - 20, 1, 0, 0, 0, (uint8_t) (30 - k * 5));
        }
        /* filled grey icons with a soft drop shadow, like the system apps' */
        SDL_Color ic = sel ? g_theme.accent : (SDL_Color) {104, 104, 104, 255};
        int isz = 58, ix = RAIL_W / 2 - isz / 2, iy = y + NAV_H / 2 - isz / 2 - 14;
        ui_icon_draw(i, ix + 1, iy + 3, isz, (SDL_Color) {0, 0, 0, 46});
        ui_icon_draw(i, ix, iy, isz, ic);
        const char *lbl = nav_label(i);
        int tw = text_w(g_tiny, lbl);
        text(g_tiny, lbl, RAIL_W / 2 - tw / 2, y + NAV_H / 2 + 16, sel ? g_theme.accent : g_theme.text, RAIL_W - 16);
    }
    /* Close: a dark block with a big grey X, rounded at the bottom right like the column */
    int cy = SCREEN_H - CLOSE_H;
    rr_a(-30, cy, RAIL_W + 30, CLOSE_H, 28, (SDL_Color) {70, 70, 70, 255});
    vgrad(0, cy, RAIL_W - 28, CLOSE_H, (SDL_Color) {96, 96, 96, 255}, (SDL_Color) {58, 58, 58, 255});
    vgrad(RAIL_W - 28, cy, 28, CLOSE_H - 28, (SDL_Color) {96, 96, 96, 255}, (SDL_Color) {66, 66, 66, 255});
    cross(RAIL_W / 2, cy + 36, 34, 12, (SDL_Color) {200, 200, 200, 255});
    int cw = text_w(g_tiny, "Close");
    text(g_tiny, "Close", RAIL_W / 2 - cw / 2, cy + 64, (SDL_Color) {255, 255, 255, 255}, RAIL_W);
}

/* A framed picture: white rounded border and a soft shadow, like Wii U title icons. */
static void framed(SDL_Texture *tx, const SDL_Rect *src, int x, int y, int w, int h) {
    rr_a(x + 1, y + 3, w, h, 10, (SDL_Color) {0, 0, 0, 34});
    rr_a(x, y, w, h, 10, (SDL_Color) {255, 255, 255, 255});
    fill(x + 4, y + 4, w - 8, h - 8, 30, 30, 30);
    if (tx) {
        SDL_Rect d = {x + 4, y + 4, w - 8, h - 8};
        SDL_RenderCopy(g_ren, tx, src, &d);
    }
}

/* One list row: framed picture, bold title, grey subtitle, pill badges, dashed divider below. */
static void draw_tile(const rec_t *r, int x, int y, int is_sel, int select_mode) {
    if (is_sel) {
        rr_a(x - 10, y - 4, TILE_W + 20, TILE_H - 4, 10, g_theme.accent);
        rr_a(x - 6, y, TILE_W + 12, TILE_H - 12, 7, g_theme.card);
    }
    int pw = 172, ph = 98, py = y + (TILE_H - 8 - ph) / 2;
    framed(rec_texture((rec_t *) r), NULL, x, py, pw, ph);
    if (r->clip) {
        rr_a(x + 8, py + 8, 46, 22, 6, g_theme.gold);
        text(g_tiny, "Clip", x + 13, py + 9, (SDL_Color) {60, 40, 0, 255}, 40);
    }
    if (select_mode) {
        SDL_Color ring = r->selected ? g_theme.accent : (SDL_Color) {255, 255, 255, 255};
        fill_circle(x + pw - 20, py + 20, 13, (SDL_Color) {0, 0, 0, 90});
        fill_circle(x + pw - 20, py + 20, 11, ring);
        if (r->selected) fill_circle(x + pw - 20, py + 20, 5, (SDL_Color) {255, 255, 255, 255});
    }
    int tx = x + pw + 18, tw = x + TILE_W - tx;
    const char *label = rec_label(r);
    int fav = r->favorite ? 30 : 0;
    text_bold(g_mid, label, tx, y + 10, g_theme.text, tw - fav);
    if (fav) {
        int lw = text_w(g_mid, label) + 1;
        star(tx + (lw < tw - fav ? lw : tw - fav) + 16, y + 26, 11, g_theme.gold);
    }
    char line[160], date[32];
    struct tm *tm = gmtime(&r->mtime);
    strftime(date, sizeof date, "%Y-%m-%d  %H:%M", tm);
    if (r->title[0]) snprintf(line, sizeof line, "%s", r->game);
    else snprintf(line, sizeof line, "%s", date);
    text(g_tiny, line, tx, y + 48, g_theme.muted, tw);
    char len[24];
    fmt_time(r->duration_ms, len, sizeof len);
    SDL_Color pg = {178, 178, 178, 255}, pf = {255, 255, 255, 255};
    int px = tx;
    px += pill(px, y + 76, len, pg, pf) + 8;
    if (r->nmarks) {
        char m[24];
        snprintf(m, sizeof m, "%u marker%s", r->nmarks, r->nmarks == 1 ? "" : "s");
        px += pill(px, y + 76, m, pg, pf) + 8;
    }
    if (r->title[0] && px + 160 < x + TILE_W) text(g_tiny, date, px + 6, y + 79, g_theme.faint, x + TILE_W - px);
    dashed_h(x, y + TILE_H - 4, TILE_W, g_theme.faint);
}

/* Copies src into out, cut short with "..." so it fits in max_w pixels. */
static void fit_ellipsis(TTF_Font *f, const char *src, char *out, size_t cap, int max_w) {
    snprintf(out, cap, "%s", src);
    if (text_w(f, out) <= max_w) return;
    size_t n = strlen(out);
    while (n > 0) {
        do n--; while (n > 0 && (out[n] & 0xC0) == 0x80); /* step back a whole UTF-8 character */
        if (n + 4 > cap) continue;
        memcpy(out + n, "...", 4);
        if (text_w(f, out) <= max_w) return;
    }
}

static void draw_tv_info(lib_t *L);

static void draw_toast(int x0);

static void draw_settings(void *c) {
    lib_t *L = c;
    ui_draw_background();
    draw_band(GRID_X - 8, SCREEN_W - GRID_X - 16, "Settings", NULL);
    int px = GRID_X + 8, pw = SCREEN_W - px - 32, py = GRID_Y + 6;
    if (L->settings_sel == 0 && !L->focus_rail) {
        rr_a(px - 10, py - 4, pw + 20, 78, 10, g_theme.accent);
        rr_a(px - 6, py, pw + 12, 70, 7, g_theme.card);
    }
    text_bold(g_mid, "Theme", px + 8, py + 18, g_theme.text, 300);
    const char *val = g_theme.dark ? "Dark" : "Light";
    pill(px + pw - 24 - text_w(g_tiny, val) - 28, py + 22, val, (SDL_Color) {178, 178, 178, 255},
         (SDL_Color) {255, 255, 255, 255});
    dashed_h(px, py + 76, pw, g_theme.faint);
    py += 100;
    text_bold(g_mid, "Riiplay", px + 8, py, g_theme.text, 600);
    char ver[64];
    snprintf(ver, sizeof ver, "Version %s  |  browses and plays wiiu-recorder recordings", VIEWER_VERSION);
    text(g_tiny, ver, px + 8, py + 40, g_theme.muted, pw);
    dashed_h(px, py + 76, pw, g_theme.faint);

    draw_footer(0); /* runs behind the column so they join seamlessly */
    int hx = GRID_X, hy = SCREEN_H - FOOTER_H + 10;
    hx += hint(hx, hy, "A", "Change", VPAD_BUTTON_A);
    hint(hx, hy, "B", "Back", VPAD_BUTTON_B);
    draw_toast(RAIL_W);
    draw_header(RAIL_W - 28, "Settings", NULL);
    draw_rail(L);
}

static void band_text(lib_t *L, char *title, size_t tcap, char *right, size_t rcap) {
    const char *t = L->select_mode ? "Select Recordings"
                    : g_view_opts.favorites ? "Favorites"
                    : g_view_opts.kind == KIND_CLIPS ? "Replay Clips"
                    : g_view_opts.kind == KIND_RECORDINGS ? "Recordings"
                                                          : "All Recordings";
    snprintf(title, tcap, "%s", t);
    if (L->select_mode) {
        int n = 0;
        for (int i = 0; i < g_nrecs; i++) n += g_recs[i].selected;
        snprintf(right, rcap, "%d selected", n);
    } else {
        size_t l = snprintf(right, rcap, g_nview == g_nrecs ? "%d" : "%d of %d", g_nview, g_nrecs);
        if (L->sd_ok && l < rcap) {
            char fr[24];
            fmt_bytes(L->sd_free, fr, sizeof fr);
            snprintf(right + l, rcap - l, "   |   %s free", fr);
        }
    }
}

static void draw_toast(int x0) {
    if (SDL_GetTicks64() >= g_toast_until) return;
    int w = text_w(g_small, g_toast) + 44;
    rr_a(SCREEN_W - w - 24, SCREEN_H - FOOTER_H + 7, w, FOOTER_H - 14, (FOOTER_H - 14) / 2, g_theme.accent);
    text(g_small, g_toast, SCREEN_W - w - 2, SCREEN_H - FOOTER_H + 12, g_theme.accent_text, w);
    (void) x0;
}

static void draw_grid(void *c) {
    lib_t *L = c;
    ui_draw_background();
    char title[64], right[96];
    band_text(L, title, sizeof title, right, sizeof right);
    draw_band(GRID_X - 8, SCREEN_W - GRID_X - 16, title, right);

    if (g_nview == 0) {
        int y = GRID_Y + 60;
        text_bold(g_mid, g_nrecs ? "Nothing matches the filter" : "No recordings yet", GRID_X + 24, y, g_theme.text, 800);
        text(g_small, g_nrecs ? "Change it with Sort, or pick Library." : "Recordings from the plugin appear here.",
             GRID_X + 24, y + 44, g_theme.muted, 800);
    }

    SDL_Rect grid_clip = {RAIL_W, GRID_Y - 6, SCREEN_W - RAIL_W, SCREEN_H - FOOTER_H - (GRID_Y - 6)};
    SDL_RenderSetClipRect(g_ren, &grid_clip);
    for (int i = L->top_row * COLS; i < g_nview && i < (L->top_row + ROWS_VIS + 1) * COLS; i++) {
        int x = GRID_X + (i % COLS) * (TILE_W + TILE_GAP), y = GRID_Y + (i / COLS - L->top_row) * TILE_H;
        draw_tile(&g_recs[g_view[i]], x, y, i == L->sel && !L->focus_rail, L->select_mode);
    }
    SDL_RenderSetClipRect(g_ren, NULL);

    draw_footer(0); /* runs behind the column so they join seamlessly */
    int hx = GRID_X, hy = SCREEN_H - FOOTER_H + 10;
    if (L->select_mode) {
        hx += hint(hx, hy, "A", "Select", VPAD_BUTTON_A);
        hx += hint(hx, hy, "X", "Actions", VPAD_BUTTON_X);
        hint(hx, hy, "B", "Done", VPAD_BUTTON_B);
    } else {
        hx += hint(hx, hy, "A", "Play", VPAD_BUTTON_A);
        hx += hint(hx, hy, "X", "Options", VPAD_BUTTON_X);
        hx += hint(hx, hy, "Y", "Favorite", VPAD_BUTTON_Y);
        hint(hx, hy, "-", "Select", VPAD_BUTTON_MINUS);
    }
    draw_toast(RAIL_W);
    draw_header(RAIL_W - 28, "Riiplay", sort_name(g_view_opts.sort));
    draw_rail(L);
}

/* With both screens, the GamePad shows the grid (touch it) and the TV the selected recording in detail. */
static void draw_library(void *c) {
    lib_t *L = c;
    if (g_scr == 0 && g_rens[1]) draw_tv_info(L);
    else if (L->nav_sel == NAV_SETTINGS) draw_settings(L);
    else draw_grid(L);
}

/* TV: the selected recording in detail, same language: glossy bar, band with its title, a white panel holding the
 * framed picture and the info rows (dashed dividers), and the next few as framed pictures below. */
static void draw_tv_info(lib_t *L) {
    ui_draw_background();
    draw_header(0, "Riiplay", NULL); /* the TV has no touch: no tappable tab, no prompts */
    if (!g_nview) {
        draw_band(40, SCREEN_W - 80, g_nrecs ? "Nothing matches the filter" : "No recordings yet", NULL);
        return;
    }
    rec_t *r = &g_recs[g_view[L->sel < g_nview ? L->sel : 0]];
    char right[96], title[64];
    band_text(L, title, sizeof title, right, sizeof right);
    draw_band(40, SCREEN_W - 80, rec_label(r), right);

    /* white panel */
    int px = 40, py = BAND_Y + BAND_H + 16, pw = SCREEN_W - 80, ph = 410;
    rr_a(px + 1, py + 3, pw, ph, 14, (SDL_Color) {0, 0, 0, 26});
    rr_a(px, py, pw, ph, 14, g_theme.card);
    int bx = px + 20, by = py + 20, bw = 648, bh = 370;
    framed(rec_texture(r), NULL, bx, by, bw, bh);
    if (r->clip) {
        rr_a(bx + 14, by + 14, 58, 28, 7, g_theme.gold);
        text(g_tiny, "Clip", bx + 22, by + 17, (SDL_Color) {60, 40, 0, 255}, 50);
    }
    if (r->duration_ms) /* markers along the bottom of the picture */
        for (uint32_t i = 0; i < r->nmarks; i++)
            fill(bx + 4 + (int) ((uint64_t) (bw - 8) * r->marks[i] / r->duration_ms) - 2, by + bh - 18, 4, 14,
                 g_theme.gold.r, g_theme.gold.g, g_theme.gold.b);

    int tx = bx + bw + 28, tw = px + pw - 24 - tx, y = by + 4;
    text_bold(g_mid, r->title[0] ? r->game : (r->clip ? "Replay clip" : "Recording"), tx, y, g_theme.text,
              tw - (r->favorite ? 36 : 0));
    if (r->favorite) star(px + pw - 40, y + 16, 12, g_theme.gold);
    y += 46;
    char line[160], a[24], b[24], date[48];
    struct tm *tm = gmtime(&r->mtime);
    strftime(date, sizeof date, "%Y-%m-%d  %H:%M", tm);
    fmt_time(r->duration_ms, a, sizeof a);
    fmt_bytes(r->bytes, b, sizeof b);
#define ROW(label, ...)                                                    \
    do {                                                                   \
        snprintf(line, sizeof line, __VA_ARGS__);                          \
        dashed_h(tx, y, tw, g_theme.border);                               \
        text(g_tiny, label, tx, y + 9, g_theme.muted, 120);                \
        text(g_small, line, tx + 120, y + 6, g_theme.text, tw - 120);      \
        y += 38;                                                           \
    } while (0)
    ROW("Date", "%s", date);
    ROW("Length", "%s", a);
    ROW("Size", "%s", b);
    if (r->gp_w) ROW("Screens", "%ux%u  +  %ux%u", r->tv_w, r->tv_h, r->gp_w, r->gp_h);
    else ROW("Screens", "TV %ux%u", r->tv_w, r->tv_h);
    ROW("Quality", "%s", codec_name(r->codec));
    ROW("Markers", "%u", r->nmarks);
    ROW("Tags", "%s", r->tags[0] ? r->tags : "None");
#undef ROW

    /* up next: framed pictures */
    int sy = py + ph + 16;
    text_bold(g_tiny, "Up next", 44, sy, g_theme.muted, 200);
    for (int i = 1; i <= 4 && L->sel + i < g_nview; i++) {
        rec_t *n = &g_recs[g_view[L->sel + i]];
        int dx = 150 + (i - 1) * 250, tw = 192, th = 108; /* 16:9 picture with a one-line title under it */
        framed(rec_texture(n), NULL, dx, sy - 6, tw, th);
        char t[96];
        fit_ellipsis(g_tiny, rec_label(n), t, sizeof t, tw - 4);
        text(g_tiny, t, dx + 2, sy + th - 2, g_theme.text, tw);
    }
}

/* Close (the column's bottom button): back to the Wii U Menu, the way HOME > Close would. */
#ifdef __WIIU__
#include <sysapp/launch.h>
#endif
static void app_close(void) {
#ifdef __WIIU__
    vlog("close button");
    SYSLaunchMenu(); /* the system then asks the app to quit (SDL_QUIT), and the normal exit runs */
#else
    g_quit = 1;
#endif
}

static void refresh_sd(void) { s_lib.sd_ok = sd_space(&s_lib.sd_free, &s_lib.sd_total); }

/* ---- details ------------------------------------------------------------------------------------------------- */
typedef struct {
    rec_t *r;
} details_t;

/* Under the Options dialog: the library itself (the TV already shows the recording's details; a second panel on the
 * GamePad only got in the dialog's way). */
static void draw_details(void *c) {
    (void) c;
    draw_library(&s_lib);
}

static void edit_title(rec_t *r, void (*under)(void *), void *ctx) {
    char buf[64];
    snprintf(buf, sizeof buf, "%s", r->title);
    if (ui_keyboard("Title", "Leave empty to show the game's name.", buf, sizeof buf, under, ctx) == 0) {
        snprintf(r->title, sizeof r->title, "%s", buf);
        ui_toast(library_save_info(r) ? "Saved" : "Couldn't save (SD card locked?)");
        view_rebuild();
    }
}

static void edit_tags(rec_t *r, void (*under)(void *), void *ctx) {
    char buf[128], known[24][48], hint[200] = "Separate tags with commas.";
    snprintf(buf, sizeof buf, "%s", r->tags);
    int n = distinct_tags(known, 24);
    if (n) {
        size_t l = snprintf(hint, sizeof hint, "Used before: ");
        for (int i = 0; i < n && l < sizeof hint; i++) l += snprintf(hint + l, sizeof hint - l, "%s%s", i ? ", " : "", known[i]);
    }
    if (ui_keyboard("Tags", hint, buf, sizeof buf, under, ctx) == 0) {
        char clean[128] = "";
        tags_add(clean, sizeof clean, ""); /* no-op; normalise below */
        char *save = NULL, *t = strtok_r(buf, ",", &save);
        for (; t; t = strtok_r(NULL, ",", &save)) {
            while (*t == ' ') t++;
            size_t l = strlen(t);
            while (l && t[l - 1] == ' ') t[--l] = 0;
            if (l) tags_add(clean, sizeof clean, t);
        }
        snprintf(r->tags, sizeof r->tags, "%s", clean);
        ui_toast(library_save_info(r) ? "Saved" : "Couldn't save (SD card locked?)");
        view_rebuild();
    }
}

static void toggle_favorite(rec_t *r) {
    r->favorite = !r->favorite;
    library_save_info(r);
    ui_toast(r->favorite ? "Added to favorites" : "Removed from favorites");
    view_rebuild();
}

static int delete_recs(rec_t **list, int n, void (*under)(void *), void *ctx) {
    char title[96], msg[160], sz[24];
    uint64_t bytes = 0;
    for (int i = 0; i < n; i++) bytes += list[i]->bytes;
    fmt_bytes(bytes, sz, sizeof sz);
    if (n == 1) snprintf(title, sizeof title, "Delete \"%s\"?", rec_label(list[0]));
    else snprintf(title, sizeof title, "Delete %d recordings?", n);
    snprintf(msg, sizeof msg, "Frees %s. This can't be undone.", sz);
    if (!ui_confirm(title, msg, "Delete", under, ctx)) return 0;
    int ok = 0;
    for (int i = 0; i < n; i++) ok += library_delete(list[i]);
    /* drop the deleted entries */
    int keep = 0;
    for (int i = 0; i < g_nrecs; i++) {
        int gone = 0;
        for (int k = 0; k < n && !gone; k++) gone = list[k] == &g_recs[i];
        if (!gone) g_recs[keep++] = g_recs[i];
    }
    g_nrecs = keep;
    view_rebuild();
    refresh_sd();
    snprintf(msg, sizeof msg, ok == n ? "Deleted" : "Deleted %d of %d", ok, n);
    ui_toast(msg);
    return 1;
}

static void details(rec_t *r) {
    details_t d = {r};
    int sel     = 0;
    for (;;) {
        const char *items[] = {"Play", "Edit title", "Edit tags", r->favorite ? "Remove from favorites" : "Add to favorites",
                               "Delete"};
        sel = ui_menu(rec_label(r), items, 5, sel, draw_details, &d);
        if (sel < 0 || g_quit) return;
        if (sel == 0) {
            play_recording(r);
            return;
        }
        if (sel == 1) edit_title(r, draw_details, &d);
        if (sel == 2) edit_tags(r, draw_details, &d);
        if (sel == 3) toggle_favorite(r);
        if (sel == 4) {
            rec_t *one = r;
            if (delete_recs(&one, 1, draw_details, &d)) return;
        }
    }
}

/* ---- sort & filter -------------------------------------------------------------------------------------------- */
static void choose_from(const char *title, const char **opts, int n, char *dst, size_t cap) {
    const char *items[65];
    items[0] = "Any";
    for (int i = 0; i < n && i < 64; i++) items[i + 1] = opts[i];
    int k = ui_menu(title, items, n + 1, 0, draw_library, &s_lib);
    if (k == 0) dst[0] = 0;
    else if (k > 0) snprintf(dst, cap, "%s", opts[k - 1]);
}

static void sort_filter_menu(void) {
    int sel = 0;
    for (;;) {
        char l0[64], l1[64], l2[64], l3[96], l4[80];
        snprintf(l0, sizeof l0, "Sort: %s", sort_name(g_view_opts.sort));
        snprintf(l1, sizeof l1, "Show: %s", kind_name(g_view_opts.kind));
        snprintf(l2, sizeof l2, "Favorites only: %s", g_view_opts.favorites ? "On" : "Off");
        snprintf(l3, sizeof l3, "Game: %s", g_view_opts.game[0] ? g_view_opts.game : "Any");
        snprintf(l4, sizeof l4, "Tag: %s", g_view_opts.tag[0] ? g_view_opts.tag : "Any");
        const char *items[] = {l0, l1, l2, l3, l4, "Clear filters", "Done"};
        sel = ui_menu("Sort & filter", items, 7, sel, draw_library, &s_lib);
        if (sel < 0 || sel == 6 || g_quit) break;
        if (sel == 0) g_view_opts.sort = (g_view_opts.sort + 1) % SORT_COUNT;
        if (sel == 1) g_view_opts.kind = (g_view_opts.kind + 1) % KIND_COUNT;
        if (sel == 2) g_view_opts.favorites = !g_view_opts.favorites;
        if (sel == 3) {
            const char *games[64];
            int n = distinct_games(games, 64);
            choose_from("Game", games, n, g_view_opts.game, sizeof g_view_opts.game);
        }
        if (sel == 4) {
            static char tags[64][48];
            const char *opts[64];
            int n = distinct_tags(tags, 64);
            for (int i = 0; i < n; i++) opts[i] = tags[i];
            if (!n) ui_toast("No tags yet (X on a recording to add some)");
            else choose_from("Tag", opts, n, g_view_opts.tag, sizeof g_view_opts.tag);
        }
        if (sel == 5) {
            int sort = g_view_opts.sort;
            memset(&g_view_opts, 0, sizeof g_view_opts);
            g_view_opts.sort = sort;
        }
        view_rebuild();
    }
    s_lib.sel = s_lib.top_row = 0;
}

/* ---- select mode ---------------------------------------------------------------------------------------------- */
static int selected_list(rec_t **out) {
    int n = 0;
    for (int i = 0; i < g_nrecs; i++)
        if (g_recs[i].selected) out[n++] = &g_recs[i];
    return n;
}

static void clear_selection(void) {
    for (int i = 0; i < g_nrecs; i++) g_recs[i].selected = 0;
}

static void selection_actions(void) {
    static rec_t *list[MAX_RECS];
    int n = selected_list(list);
    const char *items[] = {"Select all shown", "Clear selection", "Add a tag", "Remove a tag", "Add to favorites",
                           "Remove from favorites", "Delete"};
    int k = ui_menu("Selection", items, 7, n ? 2 : 0, draw_library, &s_lib);
    if (k < 0) return;
    if (k == 0) {
        for (int i = 0; i < g_nview; i++) g_recs[g_view[i]].selected = 1;
        return;
    }
    if (k == 1) {
        clear_selection();
        return;
    }
    if (!n) {
        ui_toast("Nothing selected (A selects)");
        return;
    }
    if (k == 2 || k == 3) {
        char tag[48] = "";
        if (ui_keyboard(k == 2 ? "Add tag to selection" : "Remove tag from selection", NULL, tag, sizeof tag,
                        draw_library, &s_lib) != 0 || !tag[0])
            return;
        for (int i = 0; i < n; i++) {
            if (k == 2) tags_add(list[i]->tags, sizeof list[i]->tags, tag);
            else tags_remove(list[i]->tags, tag);
            library_save_info(list[i]);
        }
        ui_toast(k == 2 ? "Tag added" : "Tag removed");
    }
    if (k == 4 || k == 5) {
        for (int i = 0; i < n; i++) {
            list[i]->favorite = k == 4;
            library_save_info(list[i]);
        }
        ui_toast(k == 4 ? "Added to favorites" : "Removed from favorites");
    }
    if (k == 6 && delete_recs(list, n, draw_library, &s_lib)) {
        clear_selection();
        s_lib.select_mode = 0;
    }
    view_rebuild();
}

/* ---- main ------------------------------------------------------------------------------------------------------ */
int main(int argc, char **argv) {
    (void) argc;
    (void) argv;
    ulog("%s: main", VIEWER_VERSION);
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0 || TTF_Init() != 0) {
        ulog("SDL_Init/TTF_Init failed: %s", SDL_GetError());
        return 1;
    }
    ulog("SDL ok");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1"); /* smooth scaling for thumbnails and video */
#ifdef __WIIU__
    const Uint32 tv_flag = SDL_WINDOW_WIIU_TV_ONLY, gp_flag = SDL_WINDOW_WIIU_GAMEPAD_ONLY;
#else
    const Uint32 tv_flag = 0, gp_flag = 0; /* Mac preview: two desktop windows */
#endif
    SDL_Window *win  = SDL_CreateWindow("Riiplay (TV)", 0, 0, SCREEN_W, SCREEN_H, tv_flag);
    ulog("tv window %p", (void *) win);
#ifdef __WIIU__
    int gp_w = 854, gp_h = 480;
#else /* Mac preview captures (VIEWER_SHOT) render the GamePad unscaled: the software renderer drops 1 px rows */
    int gp_w = getenv("VIEWER_SHOT") ? SCREEN_W : 854, gp_h = getenv("VIEWER_SHOT") ? SCREEN_H : 480;
#endif
    SDL_Window *gwin = SDL_CreateWindow("Riiplay (GamePad)", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                        gp_w, gp_h, gp_flag);
    ulog("gamepad window %p", (void *) gwin);
    g_rens[0] = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    g_rens[1] = gwin ? SDL_CreateRenderer(gwin, -1, SDL_RENDERER_ACCELERATED) : NULL; /* one vsync wait per loop */
    ulog("renderers %p %p (%s)", (void *) g_rens[0], (void *) g_rens[1], SDL_GetError());
    if (g_rens[1]) SDL_RenderSetLogicalSize(g_rens[1], SCREEN_W, SCREEN_H); /* same 1280x720 layout, scaled */
    use_screen(0);
    void *font_data    = NULL;
    uint32_t font_size = 0;
    OSGetSharedData(OS_SHAREDDATATYPE_FONT_STANDARD, 0, &font_data, &font_size);
    g_font  = TTF_OpenFontRW(SDL_RWFromConstMem(font_data, font_size), 1, 34);
    g_mid   = TTF_OpenFontRW(SDL_RWFromConstMem(font_data, font_size), 1, 28);
    g_small = TTF_OpenFontRW(SDL_RWFromConstMem(font_data, font_size), 1, 24);
    g_tiny  = TTF_OpenFontRW(SDL_RWFromConstMem(font_data, font_size), 1, 20);
    ulog("fonts %p %p %p (%u bytes)", (void *) g_font, (void *) g_small, (void *) g_tiny, font_size);
    ACPInitialize();
    ulog("acp ok");
    theme_load();
    ui_init();
    draw_progress(0, 0, 0); /* something on screen before anything slow */
    vlog("viewer %s start; renderers tv=%p gamepad=%p fonts %p %p %p", VIEWER_VERSION, (void *) g_rens[0],
         (void *) g_rens[1], (void *) g_font, (void *) g_small, (void *) g_tiny);
    uint64_t t_start = SDL_GetTicks64();
    g_recs = calloc(MAX_RECS, sizeof(rec_t));
    ulog("alloc: %u ms", (unsigned) (SDL_GetTicks64() - t_start));
    if (g_recs) library_scan(draw_progress);
    vlog("library: %d recordings; scan done at %u ms", g_nrecs, (unsigned) (SDL_GetTicks64() - t_start));
    /* The silent output that stops the loading jingle, opened only once the library is on screen: opening audio is
     * where launches stalled (after an earlier exit hung). */
    idle_audio(1);
    ulog("audio open at %u ms", (unsigned) (SDL_GetTicks64() - t_start));
    refresh_sd();

#ifndef __WIIU__
    if (getenv("VIEWER_PLAY") && g_nview) { /* Mac preview: play one recording and exit */
        int k = atoi(getenv("VIEWER_PLAY"));
        play_recording(&g_recs[g_view[k < g_nview ? k : 0]]);
        g_quit = 1;
    }
    int frames = 0;
#endif
    while (!g_quit) {
        input_t in;
        if (!input_poll(&in)) break;
        uint32_t t = in.trig;
        lib_t *L   = &s_lib;
        if (in.touched && !in.tap && L->drag_y0 >= 0) { /* drag to scroll a row at a time */
            int dy = in.ty - L->drag_y0;
            if (dy <= -TILE_H / 2 && (L->top_row + ROWS_VIS) * COLS < g_nview) L->top_row++, L->sel += COLS, L->drag_y0 = in.ty;
            if (dy >= TILE_H / 2 && L->top_row > 0) L->top_row--, L->sel -= COLS, L->drag_y0 = in.ty;
        }
        L->drag_y0 = in.touched ? (in.tap ? in.ty : L->drag_y0) : -1;
        /* --- nav rail touch (GamePad) --- */
        if (in.tap && in.tx < RAIL_W && in.ty >= SCREEN_H - CLOSE_H) { /* Close */
            app_close();
        } else if (in.tap && in.tx < RAIL_W) {
            int nav = in.ty / NAV_H;
            if (nav >= NAV_COUNT) nav = -1;
            if (nav == NAV_LIBRARY) { L->nav_sel = NAV_LIBRARY; L->focus_rail = 0; g_view_opts.kind = KIND_ALL; g_view_opts.favorites = 0; view_rebuild(); L->sel = L->top_row = 0; ui_flash(); }
            else if (nav == NAV_CLIPS) { L->nav_sel = NAV_CLIPS; L->focus_rail = 0; g_view_opts.kind = KIND_CLIPS; g_view_opts.favorites = 0; view_rebuild(); L->sel = L->top_row = 0; ui_flash(); }
            else if (nav == NAV_FAVORITES) { L->nav_sel = NAV_FAVORITES; L->focus_rail = 0; g_view_opts.kind = KIND_ALL; g_view_opts.favorites = 1; view_rebuild(); L->sel = L->top_row = 0; ui_flash(); }
            else if (nav == NAV_SETTINGS) { L->nav_sel = NAV_SETTINGS; L->focus_rail = 0; ui_flash(); }
        }

        if (L->nav_sel == NAV_SETTINGS) {
            if (L->focus_rail) {
                if (t & VPAD_BUTTON_DOWN) L->nav_sel = (L->nav_sel + 1) % NAV_COUNT;
                if (t & VPAD_BUTTON_UP) L->nav_sel = (L->nav_sel + NAV_COUNT - 1) % NAV_COUNT;
                if (t & VPAD_BUTTON_RIGHT) L->focus_rail = 0;
                if (t & VPAD_BUTTON_A) { /* activate nav */
                    if (L->nav_sel != NAV_SETTINGS) { L->focus_rail = 0; }
                }
            } else {
                if ((t & VPAD_BUTTON_A) || (t & VPAD_BUTTON_LEFT) || (t & VPAD_BUTTON_RIGHT)) {
                    if (t & VPAD_BUTTON_LEFT) { L->focus_rail = 1; }
                    else { theme_set(!g_theme.dark); theme_save(); ui_toast(g_theme.dark ? "Dark theme" : "Light theme"); }
                }
                if (t & VPAD_BUTTON_B) { L->nav_sel = NAV_LIBRARY; L->focus_rail = 0; }
            }
            if (g_quit) break;
            present_both(draw_library, L);
            continue;
        }

        /* focus movement between rail and grid */
        if (L->focus_rail) {
            if (t & VPAD_BUTTON_DOWN) L->nav_sel = (L->nav_sel + 1) % NAV_COUNT;
            if (t & VPAD_BUTTON_UP) L->nav_sel = (L->nav_sel + NAV_COUNT - 1) % NAV_COUNT;
            if (t & (VPAD_BUTTON_RIGHT | VPAD_BUTTON_A)) {
                if (t & VPAD_BUTTON_A) {
                    if (L->nav_sel == NAV_LIBRARY) { g_view_opts.kind = KIND_ALL; g_view_opts.favorites = 0; view_rebuild(); L->sel = L->top_row = 0; ui_flash(); L->focus_rail = 0; }
                    else if (L->nav_sel == NAV_CLIPS) { g_view_opts.kind = KIND_CLIPS; g_view_opts.favorites = 0; view_rebuild(); L->sel = L->top_row = 0; ui_flash(); L->focus_rail = 0; }
                    else if (L->nav_sel == NAV_FAVORITES) { g_view_opts.kind = KIND_ALL; g_view_opts.favorites = 1; view_rebuild(); L->sel = L->top_row = 0; ui_flash(); L->focus_rail = 0; }
                    else if (L->nav_sel == NAV_SETTINGS) { L->focus_rail = 0; ui_flash(); }
                } else { L->focus_rail = 0; }
            }
            if (t & VPAD_BUTTON_B) { L->focus_rail = 0; }
        } else {
            if ((t & VPAD_BUTTON_LEFT) && (L->sel % COLS == 0)) { L->focus_rail = 1; t &= ~VPAD_BUTTON_LEFT; }
            if (t & VPAD_BUTTON_RIGHT) L->sel++;
            if (t & VPAD_BUTTON_LEFT) L->sel--;
            if (t & VPAD_BUTTON_DOWN) L->sel += COLS;
            if (t & VPAD_BUTTON_UP) L->sel -= COLS;
        }
        if (L->sel >= g_nview) L->sel = g_nview - 1;
        if (L->sel < 0) L->sel = 0;
        if (in.tap && in.tx >= GRID_X && in.ty >= GRID_Y - 10 && in.ty < SCREEN_H - FOOTER_H) { /* tap a tile */
            int col = (in.tx - GRID_X) / (TILE_W + TILE_GAP), row = (in.ty - GRID_Y) / TILE_H;
            int idx = (L->top_row + row) * COLS + col;
            if (col >= 0 && col < COLS && idx >= 0 && idx < g_nview) {
                L->focus_rail = 0;
                if (idx == L->sel) t |= VPAD_BUTTON_A;
                else L->sel = idx;
            }
        }
        rec_t *cur = g_nview ? &g_recs[g_view[L->sel]] : NULL;
        if (L->select_mode) {
            if ((t & VPAD_BUTTON_A) && cur && !L->focus_rail) cur->selected = !cur->selected;
            if (t & VPAD_BUTTON_X) selection_actions();
            if (t & (VPAD_BUTTON_B | VPAD_BUTTON_MINUS)) { L->select_mode = 0; clear_selection(); }
        } else if (!L->focus_rail) {
            if ((t & VPAD_BUTTON_A) && cur) play_recording(cur);
            if ((t & VPAD_BUTTON_X) && cur) details(cur);
            if ((t & VPAD_BUTTON_Y) && cur) toggle_favorite(cur);
            if (t & VPAD_BUTTON_PLUS) sort_filter_menu();
            if ((t & VPAD_BUTTON_MINUS) && g_nview) L->select_mode = 1;
        }
        if (g_quit) break; /* drawing after the system has asked us to quit crashes on the Wii U */
        if (L->sel >= g_nview) L->sel = g_nview ? g_nview - 1 : 0;
        int row = L->sel / COLS;
        if (row < L->top_row) L->top_row = row;
        if (row > L->top_row + ROWS_VIS - 1) L->top_row = row - ROWS_VIS + 1;
#ifndef __WIIU__
        /* Mac preview: VIEWER_SHOT=file.bmp saves the library screen and exits (VIEWER_DETAILS=1: details panel). */
        const char *shot = getenv("VIEWER_SHOT");
        int video = getenv("VIEWER_VIDEO") ? atoi(getenv("VIEWER_VIDEO")) : 0; /* frames to save as a sequence */
        if (shot && getenv("VIEWER_RAIL")) L->focus_rail = 1, L->nav_sel = atoi(getenv("VIEWER_RAIL"));
        if (shot && ++frames >= 10) { /* saves <shot>.tv.bmp and <shot>.gamepad.bmp */
            for (int sc = 0; sc < 2; sc++) {
                use_screen(sc);
                if (getenv("VIEWER_LOADING")) {
                    scan_progress_t v = {40, 100, 3, SDL_GetTicks64() - 6000};
                    draw_progress_cb(&v);
                } else if (getenv("VIEWER_MENU")) {
                    ui_draw_menu_preview(atoi(getenv("VIEWER_MENU")), draw_library, L);
                } else if (getenv("VIEWER_DETAILS") && cur) {
                    details_t d = {cur};
                    draw_details(&d);
                } else {
                    draw_library(L);
                }
                int lw = 0, lh = 0;
                SDL_GetRendererOutputSize(g_ren, &lw, &lh);
                SDL_Surface *sf = SDL_CreateRGBSurfaceWithFormat(0, lw, lh, 32, SDL_PIXELFORMAT_ARGB8888);
                SDL_RenderReadPixels(g_ren, NULL, SDL_PIXELFORMAT_ARGB8888, sf->pixels, sf->pitch);
                char path[512];
                if (video) snprintf(path, sizeof path, "%s.%s.%04d.bmp", shot, sc ? "gamepad" : "tv", frames - 10);
                else snprintf(path, sizeof path, "%s.%s.bmp", shot, sc ? "gamepad" : "tv");
                SDL_SaveBMP(sf, path);
                SDL_FreeSurface(sf);
            }
            if (frames - 10 + 1 >= video) break;
        }
#endif
        present_both(draw_library, L);
        static int drawn;
        if (++drawn == 1 || drawn == 120) vlog("library frame %d drawn", drawn);
        /* frame rate and where the time goes, over the first 300 frames after the first */
        extern Uint64 g_bg_ticks, g_bg_tiles, g_draw_ticks[2], g_present_ticks[2];
        static Uint64 t0;
        if (drawn == 1) t0 = SDL_GetTicks64(), g_bg_ticks = g_bg_tiles = 0, g_draw_ticks[0] = g_draw_ticks[1] = g_present_ticks[0] = g_present_ticks[1] = 0;
        else if (drawn == 301) { /* once per launch */
            Uint64 ms = SDL_GetTicks64() - t0;
            vlog("library: 300 frames in %llu ms (%.1f fps); shimmer %llu ms, %llu tiles", (unsigned long long) ms,
                 300000.0 / (double) (ms ? ms : 1), (unsigned long long) (g_bg_ticks * 1000 / SDL_GetPerformanceFrequency()),
                 (unsigned long long) g_bg_tiles);
            Uint64 f = SDL_GetPerformanceFrequency() / 1000;
            vlog("library: draw gp %llu tv %llu ms, present gp %llu tv %llu ms", (unsigned long long) (g_draw_ticks[1] / f),
                 (unsigned long long) (g_draw_ticks[0] / f), (unsigned long long) (g_present_ticks[1] / f),
                 (unsigned long long) (g_present_ticks[0] / f));
            t0 = SDL_GetTicks64(), g_bg_ticks = g_bg_tiles = 0;
            g_draw_ticks[0] = g_draw_ticks[1] = g_present_ticks[0] = g_present_ticks[1] = 0;
        }
    }

    vlog("exit (quit=%d background=%d)", g_quit, g_background);
    /* Audio first (an exit that hung left the next launch stuck opening audio), then textures, renderers, windows,
     * fonts, SDL. Every step is logged, to find the one that hangs. */
    idle_audio(0);
    ulog("exit: audio closed");
    for (int i = 0; i < g_nrecs; i++)
        for (int k = 0; k < 2; k++)
            if (g_recs[i].tex[k]) SDL_DestroyTexture(g_recs[i].tex[k]);
    ulog("exit: textures destroyed");
    for (int k = 1; k >= 0; k--)
        if (g_rens[k]) SDL_DestroyRenderer(g_rens[k]);
    ulog("exit: renderers destroyed");
    if (gwin) SDL_DestroyWindow(gwin);
    if (win) SDL_DestroyWindow(win);
    ulog("exit: windows destroyed");
    ui_icon_shutdown();
    TTF_CloseFont(g_tiny);
    TTF_CloseFont(g_small);
    TTF_CloseFont(g_mid);
    TTF_CloseFont(g_font);
    ACPFinalize();
    TTF_Quit();
    vlog("teardown done");
    vlog_close();
    SDL_Quit();
    ulog("exit: SDL_Quit returned");
    return 0;
}
