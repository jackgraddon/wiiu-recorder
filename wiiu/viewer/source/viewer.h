/* wiiu-recorder Viewer: shared declarations.
 *
 * library.c  recordings on the SD card, their info files, sorting/filtering, delete
 * ui.c       drawing on both screens, input, menus, dialogs, on-screen keyboard
 * player.c   playback (TV and GamePad videos, audio, markers, seeking)
 * main.c     the library screen
 */
#pragma once
#include <SDL.h>
#include <SDL_ttf.h>
#include <stdint.h>
#include <time.h>

#ifndef ROOT /* the Mac preview (desktop/) points this at a local folder */
#define ROOT "fs:/vol/external01/wiiu-recorder"
#endif
#define THUMBDIR   ROOT "/.viewer/thumbs"
#define THUMB_W    320
#define THUMB_H    180
#define MAX_RECS   512
#define MAX_MARKS  32
#define SCREEN_W   1280
#define SCREEN_H   720

/* ---- library.c -------------------------------------------------------------------------------------------------
 * Each recording folder gets an info file, `info.txt` (key=value lines, UTF-8), owned by this app and read by
 * tools/wiiu/rwu2mp4.py. User fields: title, tags (comma-separated), favorite. Derived fields (recomputed when the
 * folder's part count changes): game, title_id, kind, length_ms, parts, bytes, tv, gamepad, codec, markers (ms from
 * the first frame, comma-separated). */
typedef struct {
    char name[96];      /* folder name: <title id>-<id>[-replayN] */
    char game[64];      /* game name, or the title ID */
    char title[64];     /* user title ("" = none) */
    char tags[128];     /* user tags, comma-separated */
    int favorite;
    int clip;
    time_t mtime;
    uint32_t duration_ms;
    uint32_t nparts;
    uint64_t bytes;
    uint32_t tv_w, tv_h, gp_w, gp_h;
    uint32_t codec;     /* of the first TV frame: 0 xrle, 1 q565, 2 q565 smaller, 3 c420 */
    uint32_t marks[MAX_MARKS], nmarks;
    int has_thumb;      /* a thumbnail exists (in the cache); loaded on first draw */
    int selected;       /* select mode */
    uint16_t *thumb;    /* THUMB_W x THUMB_H RGB565 once loaded (NULL before) */
    SDL_Texture *tex[2]; /* per screen: each renderer has its own textures */
    SDL_Texture *icon[2];
    int icon_state;     /* 0 unknown, 1 loaded/missing */
} rec_t;

extern rec_t *g_recs;
extern int g_nrecs;

/* progress(done, total, nnew): done/total in parts of the nnew recordings being read for the first time;
 * (0, 0, 0) first, while it looks for them. */
void library_scan(void (*progress)(uint32_t done, uint32_t total, int nnew));
int library_save_info(rec_t *r);                /* writes info.txt; 0 on failure */
int library_delete(rec_t *r);                   /* removes the folder and its thumbnail; 0 on failure */
int list_parts(const char *dir, char (*parts)[32], int max);
SDL_Texture *rec_texture(rec_t *r); /* the thumbnail on the current screen's renderer; NULL until loaded */
SDL_Texture *rec_icon(rec_t *r);     /* game iconTex per screen, lazily loaded; NULL if unavailable */
extern int g_thumb_budget;          /* thumbnails/icons that may still be loaded from the SD card this frame */
const char *codec_name(uint32_t codec);
const char *rec_label(const rec_t *r);          /* title if set, else the game */
int tags_has(const char *tags, const char *tag);
void tags_add(char *tags, size_t cap, const char *tag);
void tags_remove(char *tags, const char *tag);
int sd_space(uint64_t *free_b, uint64_t *total_b);
uint32_t be32(const uint8_t *p);

/* Views: indices into g_recs after sorting and filtering. */
enum { SORT_NEWEST, SORT_OLDEST, SORT_LONGEST, SORT_SHORTEST, SORT_GAME, SORT_TITLE, SORT_COUNT };
enum { KIND_ALL, KIND_CLIPS, KIND_RECORDINGS, KIND_COUNT };
typedef struct {
    int sort, kind, favorites;
    char game[64], tag[48]; /* "" = any */
} view_opts_t;
extern view_opts_t g_view_opts;
extern int g_view[MAX_RECS], g_nview;
void view_rebuild(void);
const char *sort_name(int s);
const char *kind_name(int k);
int distinct_games(const char **out, int max);
int distinct_tags(char (*out)[48], int max);

#define VIEWER_VERSION "v0.6.2"

/* ---- ui.c ------------------------------------------------------------------------------------------------------ */
extern SDL_Renderer *g_rens[2], *g_ren;
extern int g_scr;
extern TTF_Font *g_font, *g_mid, *g_small, *g_tiny;
extern volatile int g_quit, g_background;
void ui_event(const SDL_Event *ev); /* every event loop passes events here (quit, background) */
void vlog(const char *fmt, ...);    /* sd:/wiiu-recorder/.viewer/viewer.log, and UDP */
void ulog(const char *fmt, ...);    /* UDP port 4405 only */
void vlog_close(void);

/* Theme: light/dark system-app look inspired by Wii U system apps. Colors are mutable (theme_set swaps them); the
 * old names remain for existing call sites. */
typedef struct {
    SDL_Color page, pattern, card, card_alt, border, text, muted, faint;
    SDL_Color accent, accent_hi, accent_lo, accent_text;
    SDL_Color band, band_text, danger, gold, overlay;
    int dark;
} theme_t;
extern theme_t g_theme;
extern SDL_Color WHITE, GREY, DARK, ACCENT, GOLD, RED;
void theme_set(int dark);
void theme_load(void);
void theme_save(void);
int theme_is_dark(void);

void ui_init(void);
void ui_draw_background(void); /* full-screen themed background for the current screen */
void ui_icon_draw(int kind, int x, int y, int size, SDL_Color c);
void ui_icon_shutdown(void);
int ui_button_width(int h, const char *b); /* glossy button glyph; 0 if there is none for b */
int ui_button_draw(int x, int y, int h, const char *b);

void use_screen(int i);
void text(TTF_Font *font, const char *str, int x, int y, SDL_Color c, int max_w);
int text_w(TTF_Font *font, const char *str);
void fill(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b);
void fill_a(int x, int y, int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
void rr(int x, int y, int w, int h, int rad, SDL_Color c);
void rr_a(int x, int y, int w, int h, int rad, SDL_Color c);
void rr4(int x, int y, int w, int h, int tl, int tr, int bl, int br, SDL_Color c);
void vgrad(int x, int y, int w, int h, SDL_Color top, SDL_Color bot);
void dashed_h(int x, int y, int w, SDL_Color c);
void fill_circle(int cx, int cy, int r, SDL_Color c);
void fill_tri(float x1, float y1, float x2, float y2, float x3, float y3, SDL_Color c);
void star(int cx, int cy, int r, SDL_Color c);
void text_bold(TTF_Font *font, const char *str, int x, int y, SDL_Color c, int max_w);
void text_shadow(TTF_Font *font, const char *str, int x, int y, SDL_Color c, int max_w);
void cross(int cx, int cy, int size, int thick, SDL_Color c);
int pill(int x, int y, const char *label, SDL_Color bg, SDL_Color fg);
void fmt_time(uint32_t ms, char *out, size_t cap);
void fmt_bytes(uint64_t b, char *out, size_t cap);
int button_icon(int x, int y, int h, const char *b);
int hint(int x, int y, const char *b, const char *label, uint32_t mask); /* icon + label; a tap target */
void hit_add(int x, int y, int w, int h, uint32_t mask);

/* Buttons with D-pad/stick auto-repeat. Returns 0 when the app should quit. */
typedef struct {
    uint32_t trig, hold;
    int touched, tx, ty; /* GamePad touch, in 1280x720 */
    int tap;             /* a new touch that didn't land on a button hint */
} input_t;
int input_poll(input_t *in);

/* Draws `draw(ctx)` on both screens and presents (GamePad first; the TV's present waits for vsync). */
void present_both(void (*draw)(void *ctx), void *ctx);
/* A quick fade from white on both screens, for switching views. */
void ui_flash(void);

/* Modal widgets drawn over `under(ctx)`. They return -1 on cancel (B) or quit. */
#ifndef __WIIU__
void ui_draw_menu_preview(int kind, void (*under)(void *), void *ctx);
#endif
int ui_menu(const char *title, const char **items, int n, int sel, void (*under)(void *), void *ctx);
int ui_confirm(const char *title, const char *msg, const char *yes, void (*under)(void *), void *ctx);
int ui_keyboard(const char *prompt, const char *hint, char *buf, size_t cap, void (*under)(void *), void *ctx);
void ui_toast(const char *msg); /* shown at the bottom for ~2 s by the library screen */
extern char g_toast[96];
extern uint64_t g_toast_until;

/* ---- player.c -------------------------------------------------------------------------------------------------- */
void play_recording(rec_t *r);
void idle_audio(int on);
