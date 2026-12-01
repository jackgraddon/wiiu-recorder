/* wiiu-recorder Viewer v0.4: library screen.
 *
 * Lists the recordings the plugin wrote to sd:/wiiu-recorder/ with a thumbnail, title (or game), date, length, a
 * "clip" badge and a favorite star. Each recording's info lives in its folder's info.txt (library.c).
 *
 * Library controls: A play, X details (edit, favorite, delete), Y favorite, + sort & filter, - select mode,
 * HOME exit. In select mode: A selects, X acts on the selection, B leaves.
 */
#include <coreinit/memory.h>
#include <nn/acp/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vpad/input.h>

#include "viewer.h"

#define HEADER_H 92
#define FOOTER_H 52
#define COLS     4
#define TILE_W   296
#define TILE_H   236
#define GRID_X   24
#define GRID_Y   (HEADER_H + 8)

typedef struct {
    int sel, top_row, select_mode, drag_y0;
    uint64_t sd_free, sd_total;
    int sd_ok;
} lib_t;

static lib_t s_lib = {.drag_y0 = -1};

/* ---- drawing -------------------------------------------------------------------------------------------------- */
typedef struct {
    uint32_t done, total;
    int nnew;
    uint64_t started;
} scan_progress_t;

static void draw_progress_cb(void *c) {
    scan_progress_t *v = c;
    SDL_SetRenderDrawColor(g_ren, 24, 26, 34, 255);
    SDL_RenderClear(g_ren);
    int x = 200, w = SCREEN_W - 400, y = SCREEN_H / 2 - 70;
    text(g_font, "Looking for new recordings", x, y, WHITE, w);
    if (!v->nnew) return;
    char sub[96];
    snprintf(sub, sizeof sub, "Processing %d new recording%s...", v->nnew, v->nnew == 1 ? "" : "s");
    text(g_small, sub, x, y + 54, GREY, w);
    fill(x, y + 100, w, 12, 60, 64, 80);
    if (v->total) fill(x, y + 100, (int) ((uint64_t) w * v->done / v->total), 12, ACCENT.r, ACCENT.g, ACCENT.b);
    uint64_t el = SDL_GetTicks64() - v->started;
    if (v->done >= 2 && el > 1500 && v->total > v->done) { /* estimate from the parts read so far */
        uint32_t left_s = (uint32_t) (el * (v->total - v->done) / v->done / 1000u) + 1u;
        char eta[48];
        if (left_s >= 60) snprintf(eta, sizeof eta, "About %u min left", (left_s + 30) / 60);
        else snprintf(eta, sizeof eta, "About %u s left", left_s);
        text(g_small, eta, x + w - text_w(g_small, eta), y + 54, GREY, w);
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

static void draw_tile(const rec_t *r, int x, int y, int is_sel, int select_mode) {
    if (is_sel) fill(x - 5, y - 5, TILE_W + 10, 176, ACCENT.r, ACCENT.g, ACCENT.b);
    fill(x, y, TILE_W, 166, 0, 0, 0);
    SDL_Texture *tx = rec_texture((rec_t *) r);
    if (tx) {
        SDL_Rect dst = {x, y, TILE_W, 166};
        SDL_RenderCopy(g_ren, tx, NULL, &dst);
    }
    if (r->clip) {
        fill(x + 8, y + 8, 56, 28, GOLD.r, GOLD.g, GOLD.b);
        text(g_small, "clip", x + 14, y + 10, DARK, 60);
    }
    if (r->favorite) {
        fill_a(x + TILE_W - 42, y + 6, 36, 36, 0, 0, 0, 140);
        star(x + TILE_W - 24, y + 25, 14, GOLD);
    }
    if (select_mode) {
        fill_a(x + 8, y + 128, 30, 30, 0, 0, 0, 160);
        fill(x + 11, y + 131, 24, 24, r->selected ? ACCENT.r : 200, r->selected ? ACCENT.g : 200,
             r->selected ? ACCENT.b : 210);
        if (r->selected) text(g_small, "v", x + 16, y + 129, WHITE, 24);
        if (r->selected) fill_a(x, y, TILE_W, 166, ACCENT.r, ACCENT.g, ACCENT.b, 60);
    }
    char len[16];
    fmt_time(r->duration_ms, len, sizeof len);
    int lw = text_w(g_small, len) + 16;
    fill_a(x + TILE_W - lw - 6, y + 130, lw, 30, 0, 0, 0, 200);
    text(g_small, len, x + TILE_W - lw + 2, y + 132, WHITE, lw);
    text(g_small, rec_label(r), x, y + 176, is_sel ? (SDL_Color) {120, 185, 255, 255} : WHITE, TILE_W);
    char line[160], date[32];
    struct tm *tm = gmtime(&r->mtime);
    strftime(date, sizeof date, "%Y-%m-%d %H:%M", tm);
    if (r->title[0]) snprintf(line, sizeof line, "%s  |  %s", date, r->game);
    else if (r->tags[0]) snprintf(line, sizeof line, "%s  |  %s", date, r->tags);
    else snprintf(line, sizeof line, "%s", date);
    text(g_tiny, line, x, y + 204, GREY, TILE_W);
}

static void draw_tv_info(lib_t *L);

static void draw_grid(void *c) {
    lib_t *L = c;
    SDL_SetRenderDrawColor(g_ren, 24, 26, 34, 255);
    SDL_RenderClear(g_ren);
    /* header: title, count, sort/filter, SD space */
    text(g_font, L->select_mode ? "Select" : "Recordings", GRID_X, 18, WHITE, 400);
    char count[64], desc[200];
    if (L->select_mode) {
        int n = 0;
        for (int i = 0; i < g_nrecs; i++) n += g_recs[i].selected;
        snprintf(count, sizeof count, "%d selected", n);
    } else if (g_nview == g_nrecs) {
        snprintf(count, sizeof count, "%d", g_nrecs);
    } else {
        snprintf(count, sizeof count, "%d of %d", g_nview, g_nrecs);
    }
    int tw = text_w(g_font, L->select_mode ? "Select" : "Recordings");
    text(g_small, count, GRID_X + tw + 16, 28, GREY, 300);
    filter_desc(desc, sizeof desc);
    text(g_tiny, desc, GRID_X, 62, ACCENT, 700);
    if (L->sd_ok) {
        char fr[24], tot[24], s[80];
        fmt_bytes(L->sd_free, fr, sizeof fr);
        fmt_bytes(L->sd_total, tot, sizeof tot);
        snprintf(s, sizeof s, "SD card: %s free of %s", fr, tot);
        int bw = 340, bx = SCREEN_W - GRID_X - bw, sw = text_w(g_tiny, s);
        text(g_tiny, s, SCREEN_W - GRID_X - sw, 30, GREY, sw);
        fill(bx, 58, bw, 10, 60, 64, 80);
        uint64_t used = L->sd_total - L->sd_free;
        int uw        = (int) ((double) bw * used / (double) L->sd_total);
        int low       = L->sd_free < 2ull << 30;
        fill(bx, 58, uw, 10, low ? RED.r : ACCENT.r, low ? RED.g : ACCENT.g, low ? RED.b : ACCENT.b);
    }
    if (g_nview == 0)
        text(g_font, g_nrecs ? "Nothing matches the filter (+ to change it)." : "No recordings yet.", GRID_X, GRID_Y + 40,
             GREY, SCREEN_W);
    int rows_visible  = (SCREEN_H - GRID_Y) / TILE_H + 1;
    SDL_Rect grid_clip = {0, GRID_Y - 10, SCREEN_W, SCREEN_H - FOOTER_H - (GRID_Y - 10)};
    SDL_RenderSetClipRect(g_ren, &grid_clip);
    for (int i = L->top_row * COLS; i < g_nview && i < (L->top_row + rows_visible) * COLS; i++) {
        int x = GRID_X + (i % COLS) * (TILE_W + 16), y = GRID_Y + (i / COLS - L->top_row) * TILE_H;
        draw_tile(&g_recs[g_view[i]], x, y, i == L->sel, L->select_mode);
    }
    SDL_RenderSetClipRect(g_ren, NULL);
    fill(0, SCREEN_H - FOOTER_H, SCREEN_W, FOOTER_H, 16, 17, 23);
    fill(0, SCREEN_H - FOOTER_H, SCREEN_W, 1, 45, 48, 60);
    int hx = GRID_X, hy = SCREEN_H - FOOTER_H + 11;
    if (L->select_mode) {
        hx += hint(hx, hy, "A", "Select", VPAD_BUTTON_A);
        hx += hint(hx, hy, "X", "Actions", VPAD_BUTTON_X);
        hint(hx, hy, "B", "Done", VPAD_BUTTON_B);
    } else {
        hx += hint(hx, hy, "A", "Play", VPAD_BUTTON_A);
        hx += hint(hx, hy, "X", "Details", VPAD_BUTTON_X);
        hx += hint(hx, hy, "Y", "Favorite", VPAD_BUTTON_Y);
        hx += hint(hx, hy, "+", "Sort & Filter", VPAD_BUTTON_PLUS);
        hint(hx, hy, "-", "Select", VPAD_BUTTON_MINUS);
    }
    if (SDL_GetTicks64() < g_toast_until) {
        int w = text_w(g_small, g_toast) + 40;
        fill(SCREEN_W - w - GRID_X, SCREEN_H - FOOTER_H + 8, w, FOOTER_H - 16, 50, 110, 70);
        text(g_small, g_toast, SCREEN_W - w - GRID_X + 20, SCREEN_H - FOOTER_H + 13, WHITE, w);
    }
}

/* With both screens, the GamePad shows the grid (touch it) and the TV the selected recording in detail. */
static void draw_library(void *c) {
    if (g_scr == 0 && g_rens[1]) draw_tv_info(c);
    else draw_grid(c);
}

static void draw_tv_info(lib_t *L) {
    SDL_SetRenderDrawColor(g_ren, 24, 26, 34, 255);
    SDL_RenderClear(g_ren);
    char desc[200], count[64];
    filter_desc(desc, sizeof desc);
    snprintf(count, sizeof count, g_nview == g_nrecs ? "%d recordings" : "%d of %d recordings", g_nview, g_nrecs);
    text(g_small, count, 60, 36, GREY, 500);
    text(g_tiny, desc, 60, 66, ACCENT, 700);
    if (L->sd_ok) {
        char fr[24], tot[24], s[80];
        fmt_bytes(L->sd_free, fr, sizeof fr);
        fmt_bytes(L->sd_total, tot, sizeof tot);
        snprintf(s, sizeof s, "SD card: %s free of %s", fr, tot);
        text(g_tiny, s, SCREEN_W - 60 - text_w(g_tiny, s), 42, GREY, 500);
    }
    if (!g_nview) {
        text(g_font, g_nrecs ? "Nothing matches the filter." : "No recordings yet.", 60, 300, GREY, SCREEN_W - 120);
        return;
    }
    rec_t *r = &g_recs[g_view[L->sel < g_nview ? L->sel : 0]];
    SDL_Rect big = {60, 110, 720, 405};
    fill(big.x, big.y, big.w, big.h, 0, 0, 0);
    SDL_Texture *bt = rec_texture(r);
    if (bt) SDL_RenderCopy(g_ren, bt, NULL, &big);
    if (r->clip) {
        fill(big.x + 14, big.y + 14, 70, 34, GOLD.r, GOLD.g, GOLD.b);
        text(g_small, "Clip", big.x + 24, big.y + 18, DARK, 60);
    }
    /* markers along the bottom of the picture */
    if (r->duration_ms)
        for (uint32_t i = 0; i < r->nmarks; i++)
            fill(big.x + (int) ((uint64_t) big.w * r->marks[i] / r->duration_ms) - 2, big.y + big.h - 14, 4, 14,
                 GOLD.r, GOLD.g, GOLD.b);
    int tx = 820, tw = SCREEN_W - tx - 60, y = 110;
    text(g_font, rec_label(r), tx, y, WHITE, tw - (r->favorite ? 40 : 0));
    if (r->favorite) star(tx + (text_w(g_font, rec_label(r)) < tw - 40 ? text_w(g_font, rec_label(r)) : tw - 40) + 24, y + 20, 14, GOLD);
    y += 56;
    if (r->title[0]) {
        text(g_small, r->game, tx, y, GREY, tw);
        y += 34;
    }
    char line[160], a[24], b[24], date[48];
    struct tm *tm = gmtime(&r->mtime);
    strftime(date, sizeof date, "%Y-%m-%d  %H:%M", tm);
    fmt_time(r->duration_ms, a, sizeof a);
    fmt_bytes(r->bytes, b, sizeof b);
#define ROW(label, ...)                                        \
    do {                                                       \
        snprintf(line, sizeof line, __VA_ARGS__);              \
        text(g_tiny, label, tx, y + 8, GREY, 150);             \
        text(g_small, line, tx + 120, y + 4, WHITE, tw - 120); \
        y += 38;                                               \
    } while (0)
    y += 10;
    ROW("Date", "%s", date);
    ROW("Length", "%s", a);
    ROW("Size", "%s", b);
    ROW("Type", "%s", r->clip ? "Replay clip" : "Recording");
    ROW("TV", "%ux%u", r->tv_w, r->tv_h);
    if (r->gp_w) ROW("GamePad", "%ux%u", r->gp_w, r->gp_h);
    ROW("Quality", "%s", codec_name(r->codec));
    ROW("Markers", "%u", r->nmarks);
    ROW("Tags", "%s", r->tags[0] ? r->tags : "None");
#undef ROW
    /* the next few in the list, small, under the picture */
    int sx = 60, sy = 540;
    text(g_tiny, "Up next", sx, sy, GREY, 200);
    for (int i = 1; i <= 4 && L->sel + i < g_nview; i++) {
        rec_t *n = &g_recs[g_view[L->sel + i]];
        SDL_Texture *ntx = rec_texture(n);
        SDL_Rect d = {sx + (i - 1) * 300, sy + 30, 280, 112};
        SDL_Rect src = {0, 22, THUMB_W, 136}; /* a wide crop */
        fill(d.x, d.y, d.w, d.h, 0, 0, 0);
        if (ntx) SDL_RenderCopy(g_ren, ntx, &src, &d);
        fill_a(d.x, d.y + d.h - 30, d.w, 30, 0, 0, 0, 170);
        text(g_tiny, rec_label(n), d.x + 8, d.y + d.h - 27, WHITE, d.w - 16);
    }
    if (SDL_GetTicks64() < g_toast_until) {
        int w = text_w(g_small, g_toast) + 40;
        fill(SCREEN_W - w - 60, SCREEN_H - 70, w, 44, 50, 110, 70);
        text(g_small, g_toast, SCREEN_W - w - 40, SCREEN_H - 64, WHITE, w);
    }
}

static void refresh_sd(void) { s_lib.sd_ok = sd_space(&s_lib.sd_free, &s_lib.sd_total); }

/* ---- details ------------------------------------------------------------------------------------------------- */
typedef struct {
    rec_t *r;
} details_t;

static void draw_details(void *c) {
    details_t *d = c;
    rec_t *r     = d->r;
    draw_library(&s_lib);
    fill_a(0, 0, SCREEN_W, SCREEN_H, 0, 0, 0, 150);
    int x = 80, y = 70, w = SCREEN_W - 160;
    fill(x, y, w, 300, 34, 37, 48);
    fill(x, y, w, 2, ACCENT.r, ACCENT.g, ACCENT.b);
    SDL_Texture *dtx = rec_texture(r);
    if (dtx) {
        SDL_Rect dst = {x + 24, y + 24, 400, 225};
        SDL_RenderCopy(g_ren, dtx, NULL, &dst);
    }
    int tx = x + 450;
    text(g_font, rec_label(r), tx, y + 20, WHITE, w - 480);
    if (r->favorite) star(tx + text_w(g_font, rec_label(r)) + 24, y + 40, 14, GOLD);
    char line[200], a[32], b[32], date[40];
    struct tm *tm = gmtime(&r->mtime);
    strftime(date, sizeof date, "%Y-%m-%d %H:%M", tm);
    int ly = y + 74;
#define INFO(...)                                         \
    do {                                                  \
        snprintf(line, sizeof line, __VA_ARGS__);         \
        text(g_small, line, tx, ly, GREY, w - 480);       \
        ly += 30;                                         \
    } while (0)
    INFO("%s  |  %s", r->game, r->clip ? "Replay clip" : "Recording");
    fmt_time(r->duration_ms, a, sizeof a);
    fmt_bytes(r->bytes, b, sizeof b);
    INFO("%s  |  %s  |  %s", date, a, b);
    if (r->gp_w) INFO("TV %ux%u, GamePad %ux%u  |  %s", r->tv_w, r->tv_h, r->gp_w, r->gp_h, codec_name(r->codec));
    else INFO("TV %ux%u  |  %s", r->tv_w, r->tv_h, codec_name(r->codec));
    INFO("Tags: %s", r->tags[0] ? r->tags : "none");
    INFO("Markers: %u", r->nmarks);
#undef INFO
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
    SDL_Window *win  = SDL_CreateWindow("Recorder Viewer (TV)", 0, 0, SCREEN_W, SCREEN_H, tv_flag);
    ulog("tv window %p", (void *) win);
    SDL_Window *gwin = SDL_CreateWindow("Recorder Viewer (GamePad)", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                        854, 480, gp_flag);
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
    g_small = TTF_OpenFontRW(SDL_RWFromConstMem(font_data, font_size), 1, 24);
    g_tiny  = TTF_OpenFontRW(SDL_RWFromConstMem(font_data, font_size), 1, 20);
    ulog("fonts %p %p %p (%u bytes)", (void *) g_font, (void *) g_small, (void *) g_tiny, font_size);
    ACPInitialize();
    ulog("acp ok");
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
            if (dy <= -TILE_H / 2 && (L->top_row + 2) * COLS < g_nview) L->top_row++, L->sel += COLS, L->drag_y0 = in.ty;
            if (dy >= TILE_H / 2 && L->top_row > 0) L->top_row--, L->sel -= COLS, L->drag_y0 = in.ty;
        }
        L->drag_y0 = in.touched ? (in.tap ? in.ty : L->drag_y0) : -1;
        if (t & VPAD_BUTTON_RIGHT) L->sel++;
        if (t & VPAD_BUTTON_LEFT) L->sel--;
        if (t & VPAD_BUTTON_DOWN) L->sel += COLS;
        if (t & VPAD_BUTTON_UP) L->sel -= COLS;
        if (L->sel >= g_nview) L->sel = g_nview - 1;
        if (L->sel < 0) L->sel = 0;
        if (in.tap && in.ty >= GRID_Y - 10 && in.ty < SCREEN_H - FOOTER_H) { /* tap a tile: select, tap again: open */
            int col = (in.tx - GRID_X) / (TILE_W + 16), row = (in.ty - GRID_Y) / TILE_H;
            int idx = (L->top_row + row) * COLS + col;
            if (col >= 0 && col < COLS && in.tx >= GRID_X && idx >= 0 && idx < g_nview) {
                if (idx == L->sel) t |= VPAD_BUTTON_A;
                else L->sel = idx;
            }
        }
        rec_t *cur = g_nview ? &g_recs[g_view[L->sel]] : NULL;
        if (L->select_mode) {
            if ((t & VPAD_BUTTON_A) && cur) cur->selected = !cur->selected;
            if (t & VPAD_BUTTON_X) selection_actions();
            if (t & (VPAD_BUTTON_B | VPAD_BUTTON_MINUS)) {
                L->select_mode = 0;
                clear_selection();
            }
        } else {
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
        if (row > L->top_row + 1) L->top_row = row - 1;
#ifndef __WIIU__
        /* Mac preview: VIEWER_SHOT=file.bmp saves the library screen and exits (VIEWER_DETAILS=1: details panel). */
        const char *shot = getenv("VIEWER_SHOT");
        if (shot && ++frames == 10) { /* saves <shot>.tv.bmp and <shot>.gamepad.bmp */
            for (int sc = 0; sc < 2; sc++) {
                use_screen(sc);
                if (getenv("VIEWER_DETAILS") && cur) {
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
                snprintf(path, sizeof path, "%s.%s.bmp", shot, sc ? "gamepad" : "tv");
                SDL_SaveBMP(sf, path);
                SDL_FreeSurface(sf);
            }
            break;
        }
#endif
        present_both(draw_library, L);
        static int drawn;
        if (++drawn == 1 || drawn == 120) vlog("library frame %d drawn", drawn);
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
    TTF_CloseFont(g_tiny);
    TTF_CloseFont(g_small);
    TTF_CloseFont(g_font);
    ACPFinalize();
    TTF_Quit();
    vlog("teardown done");
    vlog_close();
    SDL_Quit();
    ulog("exit: SDL_Quit returned");
    return 0;
}
