/* Mac preview stand-ins for the Wii U-only calls the viewer makes.
 * Keys: arrows = D-pad, Return = A, Escape/Backspace = B, X / Y, Q/E = L/R, Z/C = ZL/ZR, P = +, M = -.
 * Clicking in the GamePad window is a touch. */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "coreinit/memory.h"
#include "nn/acp/title.h"
#include "vpad/input.h"

int OSGetSharedData(OSSharedDataType type, uint32_t unk, void **addr, uint32_t *size) {
    (void) type; (void) unk;
    /* the Wii U system font (CafeStd, the same file the console shares), copied from the console into dist/sysdump */
    static const char *fonts[] = {"../../../dist/sysdump/fonts/CafeStd.ttf", "/System/Library/Fonts/Supplemental/Arial Rounded Bold.ttf",
                                  "/System/Library/Fonts/Supplemental/Arial.ttf", "/Library/Fonts/Arial Unicode.ttf"};
    for (unsigned i = 0; i < sizeof fonts / sizeof *fonts; i++) {
        FILE *f = fopen(fonts[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        *addr = malloc(n);
        *size = (uint32_t) fread(*addr, 1, n, f);
        fclose(f);
        return 1;
    }
    return 0;
}

int ACPGetTitleMetaXml(uint64_t tid, ACPMetaXml *meta) {
    switch (tid) {
    case 0x000500001010EC00ull: strcpy(meta->longname_en, "Mario Kart 8"); return 0;
    case 0x0005000010106100ull: strcpy(meta->longname_en, "Super Mario 3D World"); return 0;
    case 0x000500001018DC00ull: strcpy(meta->longname_en, "Super Mario Maker"); return 0;
    }
    return -1;
}

int ACPGetTitleMetaDir(uint64_t tid, char *dir, unsigned int len) {
    (void) tid;
    if (len) dir[0] = 0;
    return -1; /* desktop preview: no title icon files available */
}

int VPADRead(VPADChan chan, VPADStatus *s, uint32_t count, VPADReadError *error) {
    (void) chan; (void) count;
    static uint32_t prev;
    const Uint8 *k = SDL_GetKeyboardState(NULL);
    uint32_t hold  = 0;
    if (k[SDL_SCANCODE_RETURN]) hold |= VPAD_BUTTON_A;
    if (k[SDL_SCANCODE_ESCAPE] || k[SDL_SCANCODE_BACKSPACE]) hold |= VPAD_BUTTON_B;
    if (k[SDL_SCANCODE_LEFT]) hold |= VPAD_BUTTON_LEFT;
    if (k[SDL_SCANCODE_RIGHT]) hold |= VPAD_BUTTON_RIGHT;
    if (k[SDL_SCANCODE_UP]) hold |= VPAD_BUTTON_UP;
    if (k[SDL_SCANCODE_DOWN]) hold |= VPAD_BUTTON_DOWN;
    if (k[SDL_SCANCODE_Q]) hold |= VPAD_BUTTON_L;
    if (k[SDL_SCANCODE_E]) hold |= VPAD_BUTTON_R;
    if (k[SDL_SCANCODE_P]) hold |= VPAD_BUTTON_PLUS;
    if (k[SDL_SCANCODE_M]) hold |= VPAD_BUTTON_MINUS;
    if (k[SDL_SCANCODE_X]) hold |= VPAD_BUTTON_X;
    if (k[SDL_SCANCODE_Y]) hold |= VPAD_BUTTON_Y;
    if (k[SDL_SCANCODE_Z]) hold |= VPAD_BUTTON_ZL;
    if (k[SDL_SCANCODE_C]) hold |= VPAD_BUTTON_ZR;
    memset(s, 0, sizeof *s);
    s->hold    = hold;
    s->trigger = hold & ~prev;
    s->release = prev & ~hold;
    prev       = hold;
    int mx, my;
    SDL_Window *w = SDL_GetMouseFocus();
    if (w && (SDL_GetMouseState(&mx, &my) & SDL_BUTTON_LMASK) && SDL_GetWindowTitle(w) &&
        strstr(SDL_GetWindowTitle(w), "GamePad")) {
        int ww, wh;
        SDL_GetWindowSize(w, &ww, &wh);
        s->tpNormal.touched = 1;
        s->tpNormal.x       = (uint16_t) (mx * 1280 / ww);
        s->tpNormal.y       = (uint16_t) (my * 720 / wh);
    }
    *error     = VPAD_READ_SUCCESS;
    return 1;
}

void VPADGetTPCalibratedPoint(VPADChan chan, VPADTouchData *out, const VPADTouchData *in) {
    (void) chan;
    *out = *in; /* the stub already reports 1280x720 coordinates */
}
