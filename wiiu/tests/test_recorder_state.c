/* Host tests for the portable part of wiiu-recorder. No Wii U toolchain required. */
#include <assert.h>
#include <stdio.h>

#include "recorder_state.h"

int main(void) {
    wr_state_t s;

    wr_state_init(&s, WR_DISPLAY_TV, 0);
    assert(!s.recording && s.frames_seen == 0 && s.last_error == WR_ERR_NONE);

    /* An empty or invalid display mask cannot start a recording. */
    assert(!wr_state_start(&s, 0, 0));
    assert(s.last_error == WR_ERR_NO_DISPLAY);
    assert(!wr_state_start(&s, WR_DISPLAY_TV | 0x80u, 0));
    assert(s.last_error == WR_ERR_NO_DISPLAY);

    /* Normal start/stop, including the double-stop case. */
    assert(wr_state_start(&s, WR_DISPLAY_TV | WR_DISPLAY_DRC, 3));
    assert(s.recording && s.frame_limit == 3);
    assert(!wr_state_start(&s, WR_DISPLAY_TV, 0));
    assert(s.last_error == WR_ERR_BUSY);
    assert(wr_state_stop(&s));
    assert(!wr_state_stop(&s));

    /* Frames while idle are seen but not accepted or dropped. */
    wr_state_init(&s, WR_DISPLAY_TV, 0);
    assert(!wr_state_on_frame(&s, WR_DISPLAY_TV));
    assert(s.frames_seen == 1 && s.frames_accepted == 0 && s.frames_dropped == 0);

    /* Only selected displays count; the frame limit converts later frames into drops. */
    assert(wr_state_start(&s, WR_DISPLAY_TV, 2));
    assert(!wr_state_on_frame(&s, WR_DISPLAY_DRC));
    assert(wr_state_on_frame(&s, WR_DISPLAY_TV));
    assert(wr_state_on_frame(&s, WR_DISPLAY_TV));
    assert(!wr_state_on_frame(&s, WR_DISPLAY_TV));
    assert(s.frames_seen == 4 && s.frames_accepted == 2 && s.frames_dropped == 1);
    assert(wr_state_drop_permille(&s) == 333);
    assert(wr_state_stop(&s));

    /* Storage failures end a recording; other errors are recorded but do not. */
    assert(wr_state_start(&s, WR_DISPLAY_TV, 0));
    wr_state_fail(&s, WR_ERR_WRITE_FAILED);
    assert(!s.recording && s.last_error == WR_ERR_WRITE_FAILED);
    assert(wr_state_start(&s, WR_DISPLAY_TV, 0));
    wr_state_fail(&s, WR_ERR_BUSY);
    assert(s.recording && s.last_error == WR_ERR_BUSY);
    assert(wr_state_stop(&s));

    wr_state_init(&s, WR_DISPLAY_TV, 0);
    assert(wr_state_drop_permille(&s) == 0);
    assert(wr_state_error_name(WR_ERR_NONE)[0] != '\0');
    assert(wr_state_error_name(WR_ERR_STORAGE_FULL)[0] != '\0');

    puts("recorder_state: ok");
    return 0;
}
