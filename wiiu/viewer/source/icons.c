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

void ui_icon_shutdown(void) {
    for (int i = 0; i < s_nicons; i++)
        for (int k = 0; k < 2; k++)
            if (s_icons[i].tex[k]) { SDL_DestroyTexture(s_icons[i].tex[k]); s_icons[i].tex[k] = NULL; }
    s_nicons = 0;
}
