/* Portable part of the wiiu-recorder plugin: recording state and counters.
 * No Wii U / WUPS / GX2 calls here so it can be tested on a host. */
#ifndef WIIU_RECORDER_STATE_H
#define WIIU_RECORDER_STATE_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    WR_DISPLAY_TV  = 1u << 0,
    WR_DISPLAY_DRC = 1u << 1,
} wr_display_t;

typedef enum {
    WR_ERR_NONE = 0,
    WR_ERR_NO_DISPLAY,
    WR_ERR_STORAGE_FULL,
    WR_ERR_WRITE_FAILED,
    WR_ERR_BUSY,
} wr_error_t;

typedef struct {
    bool recording;
    uint32_t display_mask;  /* WR_DISPLAY_* bits selected for this recording */
    uint32_t frame_limit;   /* 0 = no limit; otherwise frames accepted before dropping */
    uint32_t frames_seen;   /* hook calls, including while idle (useful for capture probes) */
    uint32_t frames_accepted;
    uint32_t frames_dropped;
    wr_error_t last_error;
} wr_state_t;

void wr_state_init(wr_state_t *state, uint32_t display_mask, uint32_t frame_limit);
bool wr_state_start(wr_state_t *state, uint32_t display_mask, uint32_t frame_limit);
bool wr_state_stop(wr_state_t *state);
bool wr_state_on_frame(wr_state_t *state, uint32_t display);
void wr_state_fail(wr_state_t *state, wr_error_t error);
uint32_t wr_state_drop_permille(const wr_state_t *state);
const char *wr_state_error_name(wr_error_t error);

#endif
