/* Mac preview stand-in: the keyboard acts as the GamePad (see stubs.c for the keys). */
#pragma once
#include <stdint.h>
enum {
    VPAD_BUTTON_A = 0x8000, VPAD_BUTTON_B = 0x4000, VPAD_BUTTON_LEFT = 0x0800, VPAD_BUTTON_RIGHT = 0x0400,
    VPAD_BUTTON_UP = 0x0200, VPAD_BUTTON_DOWN = 0x0100, VPAD_BUTTON_L = 0x0020, VPAD_BUTTON_R = 0x0010,
    VPAD_BUTTON_PLUS = 0x0008, VPAD_BUTTON_MINUS = 0x0004, VPAD_BUTTON_X = 0x2000, VPAD_BUTTON_Y = 0x1000,
    VPAD_BUTTON_ZL = 0x0080, VPAD_BUTTON_ZR = 0x0040,
    VPAD_STICK_L_EMULATION_LEFT = 0x40000000, VPAD_STICK_L_EMULATION_RIGHT = 0x20000000,
    VPAD_STICK_L_EMULATION_UP = 0x10000000, VPAD_STICK_L_EMULATION_DOWN = 0x08000000,
};
typedef enum { VPAD_CHAN_0 = 0 } VPADChan;
typedef enum { VPAD_READ_SUCCESS = 0 } VPADReadError;
typedef struct { uint16_t x, y, touched, validity; } VPADTouchData;
typedef struct { uint32_t hold, trigger, release; VPADTouchData tpNormal; } VPADStatus;
void VPADGetTPCalibratedPoint(VPADChan chan, VPADTouchData *out, const VPADTouchData *in);
int VPADRead(VPADChan chan, VPADStatus *buffers, uint32_t count, VPADReadError *error);
