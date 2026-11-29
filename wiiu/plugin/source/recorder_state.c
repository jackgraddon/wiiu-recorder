#include "recorder_state.h"

void wr_state_init(wr_state_t *state, uint32_t display_mask, uint32_t frame_limit) {
    state->recording = false;
    state->display_mask = display_mask;
    state->frame_limit = frame_limit;
    state->frames_seen = 0;
    state->frames_accepted = 0;
    state->frames_dropped = 0;
    state->last_error = WR_ERR_NONE;
}

bool wr_state_start(wr_state_t *state, uint32_t display_mask, uint32_t frame_limit) {
    if (display_mask == 0 || (display_mask & ~(WR_DISPLAY_TV | WR_DISPLAY_DRC)) != 0) {
        state->last_error = WR_ERR_NO_DISPLAY;
        return false;
    }
    if (state->recording) {
        state->last_error = WR_ERR_BUSY;
        return false;
    }
    state->display_mask = display_mask;
    state->frame_limit = frame_limit;
    state->frames_seen = 0;
    state->frames_accepted = 0;
    state->frames_dropped = 0;
    state->last_error = WR_ERR_NONE;
    state->recording = true;
    return true;
}

bool wr_state_stop(wr_state_t *state) {
    if (!state->recording) {
        return false;
    }
    state->recording = false;
    return true;
}

bool wr_state_on_frame(wr_state_t *state, uint32_t display) {
    state->frames_seen++;
    if (!state->recording || (display & state->display_mask) == 0) {
        return false;
    }
    if (state->frame_limit != 0 && state->frames_accepted >= state->frame_limit) {
        state->frames_dropped++;
        return false;
    }
    state->frames_accepted++;
    return true;
}

void wr_state_fail(wr_state_t *state, wr_error_t error) {
    state->last_error = error;
    if (error == WR_ERR_STORAGE_FULL || error == WR_ERR_WRITE_FAILED) {
        state->recording = false;
    }
}

uint32_t wr_state_drop_permille(const wr_state_t *state) {
    uint32_t total = state->frames_accepted + state->frames_dropped;
    if (total == 0) {
        return 0;
    }
    return (state->frames_dropped * 1000u) / total;
}

const char *wr_state_error_name(wr_error_t error) {
    switch (error) {
        case WR_ERR_NONE:        return "none";
        case WR_ERR_NO_DISPLAY:  return "no display selected";
        case WR_ERR_STORAGE_FULL: return "storage full";
        case WR_ERR_WRITE_FAILED: return "write failed";
        case WR_ERR_BUSY:        return "already recording";
        default:                 return "unknown";
    }
}
