/* Nav icons: pre-rendered from SVG assets (see assets/icons SVGs). */
#include <SDL_image.h>
#include <string.h>
#include "viewer.h"
#include "icon_assets.h"

typedef struct { const char *name; SDL_Texture *tex[2]; } icon_cache_t;
static icon_cache_t s_icons[16];
static int s_nicons;

static const char *icon_name(int kind) {
    switch (kind) {
    case 0: return "library";    /* NAV_LIBRARY */
    case 1: return "clips";      /* NAV_CLIPS */
    case 2: return "favorites";  /* NAV_FAVORITES */
    case 3: return "settings";   /* NAV_SETTINGS */
    default: return NULL;
    }
}

static const icon_asset_t *find_asset(const char *name) {
    for (unsigned i = 0; i < ICON_ASSET_COUNT; i++)
        if (!strcmp(ICON_ASSETS[i].name, name)) return &ICON_ASSETS[i];
    return NULL;
}

void ui_icon_draw(int kind, int x, int y, int size, SDL_Color c) {
    const char *name = icon_name(kind);
    if (!name) return;
    icon_cache_t *ic = NULL;
    for (int i = 0; i < s_nicons; i++) if (!strcmp(s_icons[i].name, name)) { ic = &s_icons[i]; break; }
    if (!ic && s_nicons < (int)(sizeof s_icons / sizeof s_icons[0])) {
        ic = &s_icons[s_nicons++];
        memset(ic, 0, sizeof *ic);
        ic->name = name;
    }
    if (!ic) return;
    int k = g_scr;
    if (!ic->tex[k]) {
        const icon_asset_t *a = find_asset(name);
        if (!a) return;
        SDL_RWops *rw = SDL_RWFromConstMem(a->data, (int) a->len);
        if (!rw) return;
        SDL_Surface *s = IMG_Load_RW(rw, 1);
        if (!s) return;
        ic->tex[k] = SDL_CreateTextureFromSurface(g_ren, s);
        SDL_FreeSurface(s);
        if (!ic->tex[k]) return;
        SDL_SetTextureBlendMode(ic->tex[k], SDL_BLENDMODE_BLEND);
    }
    SDL_SetTextureColorMod(ic->tex[k], c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(ic->tex[k], c.a);
    SDL_Rect dst = {x, y, size, size};
    SDL_RenderCopy(g_ren, ic->tex[k], NULL, &dst);
}

/* A button glyph ("A", "ZL", "+", "-" ...) drawn h tall; returns its width, or 0 when there's no image for it. */
static SDL_Texture *s_btn[2][10];
static const char *const BTN_KEYS[10] = {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "+", "-"};
static const char *const BTN_NAMES[10] = {"btn_a", "btn_b", "btn_x", "btn_y", "btn_l", "btn_r", "btn_zl", "btn_zr", "btn_plus", "btn_minus"};

static int btn_index(const char *b) {
    for (int i = 0; i < 10; i++) if (!strcmp(b, BTN_KEYS[i])) return i;
    return -1;
}

static SDL_Texture *btn_tex(int i) {
    int k = g_scr;
    if (!s_btn[k][i]) {
        const icon_asset_t *a = find_asset(BTN_NAMES[i]);
        if (!a) return NULL;
        SDL_RWops *rw = SDL_RWFromConstMem(a->data, (int) a->len);
        SDL_Surface *s = rw ? IMG_Load_RW(rw, 1) : NULL;
        if (!s) return NULL;
        s_btn[k][i] = SDL_CreateTextureFromSurface(g_ren, s);
        SDL_FreeSurface(s);
        if (!s_btn[k][i]) return NULL;
        SDL_SetTextureBlendMode(s_btn[k][i], SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(s_btn[k][i], SDL_ScaleModeLinear);
    }
    return s_btn[k][i];
}

int ui_button_width(int h, const char *b) {
    int i = btn_index(b);
    SDL_Texture *t = i < 0 ? NULL : btn_tex(i);
    if (!t) return 0;
    int tw, th;
    SDL_QueryTexture(t, NULL, NULL, &tw, &th);
    return h * tw / th;
}

int ui_button_draw(int x, int y, int h, const char *b) {
    int w = ui_button_width(h, b);
    if (!w) return 0;
    SDL_Rect dst = {x, y, w, h};
    SDL_RenderCopy(g_ren, btn_tex(btn_index(b)), NULL, &dst);
    return w;
}

void ui_icon_shutdown(void) {
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < 10; i++)
            if (s_btn[k][i]) { SDL_DestroyTexture(s_btn[k][i]); s_btn[k][i] = NULL; }
    for (int i = 0; i < s_nicons; i++)
        for (int k = 0; k < 2; k++)
            if (s_icons[i].tex[k]) { SDL_DestroyTexture(s_icons[i].tex[k]); s_icons[i].tex[k] = NULL; }
    s_nicons = 0;
}
