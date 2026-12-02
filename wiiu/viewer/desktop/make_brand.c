/* Renders the app's brand images from assets/brand: the Wii U Menu icon (128x128) and the start-up splash screens
 * (TV 1280x720, GamePad 854x480). Run `make brand` in this folder. The font is passed on the command line. */
#include <SDL.h>
#include <SDL_image.h>
#include <SDL_ttf.h>
#include <stdio.h>

static SDL_Surface *svg(const char *path, int size) {
    SDL_RWops *rw = SDL_RWFromFile(path, "rb");
    SDL_Surface *s = rw ? IMG_LoadSizedSVG_RW(rw, size, size) : NULL;
    if (rw) SDL_RWclose(rw);
    if (!s) fprintf(stderr, "%s: %s\n", path, IMG_GetError());
    return s;
}

static void blit_text(SDL_Surface *dst, TTF_Font *f, const char *t, SDL_Color c, int x, int y) {
    SDL_Surface *s = TTF_RenderUTF8_Blended(f, t, c);
    SDL_Rect r = {x, y, s->w, s->h};
    SDL_BlitSurface(s, NULL, dst, &r);
    SDL_FreeSurface(s);
}

static int tw(TTF_Font *f, const char *t) { int w, h; TTF_SizeUTF8(f, t, &w, &h); return w; }

/* Box-filters an RGBA surface down by an integer factor: the splash is drawn at 3x and shrunk, for soft edges. */
static SDL_Surface *shrink(SDL_Surface *src, int k) {
    SDL_Surface *d = SDL_CreateRGBSurfaceWithFormat(0, src->w / k, src->h / k, 32, SDL_PIXELFORMAT_RGBA32);
    for (int y = 0; y < d->h; y++)
        for (int x = 0; x < d->w; x++) {
            int acc[4] = {0};
            for (int j = 0; j < k; j++) {
                uint8_t *p = (uint8_t *) src->pixels + (y * k + j) * src->pitch + x * k * 4;
                for (int i = 0; i < k * 4; i++) acc[i % 4] += p[i];
            }
            uint8_t *o = (uint8_t *) d->pixels + y * d->pitch + x * 4;
            for (int c = 0; c < 4; c++) o[c] = (uint8_t) (acc[c] / (k * k));
        }
    return d;
}

static void splash(const char *out, int W1, int H1, const char *icon, const char *font) {
    const int K = 3;
    int W = W1 * K, H = H1 * K;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_RGBA32);
    SDL_FillRect(s, NULL, SDL_MapRGB(s->format, 232, 232, 232));
    int cell = H / 11, sq = cell * 7 / 8; /* the viewer's page pattern: soft squares on alternate cells */
    SDL_Surface *tile = svg("../assets/brand/tile.svg", sq);
    for (int y = 0, row = 0; y < H; y += cell, row++)
        for (int x = (row % 2) * cell; x < W; x += cell * 2) {
            SDL_Rect r = {x + (cell - sq) / 2, y + (cell - sq) / 2, sq, sq};
            SDL_BlitSurface(tile, NULL, s, &r);
        }
    int isz = H * 2 / 5;
    SDL_Surface *ic = svg(icon, isz);
    TTF_Font *big = TTF_OpenFont(font, H / 7);
    TTF_SetFontStyle(big, TTF_STYLE_BOLD);
    const char *a = "R", *b = "ii", *c = "play"; /* the "ii" in red, as TVii did */
    int wa = tw(big, a), wb = tw(big, b), total = isz + H / 20 + wa + wb + tw(big, c);
    int x0 = (W - total) / 2, y0 = (H - isz) / 2 - H / 30;
    SDL_Rect ir = {x0, y0, isz, isz};
    SDL_BlitSurface(ic, NULL, s, &ir);
    int tx = x0 + isz + H / 20, ty = y0 + isz / 2 - TTF_FontHeight(big) / 2;
    blit_text(s, big, a, (SDL_Color) {112, 112, 112, 255}, tx, ty);
    blit_text(s, big, b, (SDL_Color) {229, 53, 47, 255}, tx + wa, ty);
    blit_text(s, big, c, (SDL_Color) {112, 112, 112, 255}, tx + wa + wb, ty);
    SDL_Surface *o = shrink(s, K);
    IMG_SavePNG(o, out);
    printf("wrote %s\n", out);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: make-brand <font.ttf>\n"); return 1; }
    SDL_Init(0);
    TTF_Init();
    SDL_Surface *ic = svg("../assets/brand/icon.svg", 128);
    if (!ic) return 1;
    IMG_SavePNG(ic, "../assets/brand/icon.png");
    printf("wrote ../assets/brand/icon.png\n");
    splash("../assets/brand/splash-tv.png", 1280, 720, "../assets/brand/icon.svg", argv[1]);
    splash("../assets/brand/splash-drc.png", 854, 480, "../assets/brand/icon.svg", argv[1]);
    return 0;
}
