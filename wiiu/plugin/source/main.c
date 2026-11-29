/* wiiu-recorder: Aroma/WUPS plugin skeleton.
 *
 * This is deliberately NOT a recorder yet. It owns the portable recording state machine and the WUPS
 * lifecycle. The GX2 hook is behind a compile-time switch: enabling it only counts swap calls and writes a
 * small log to sd:/wiiu-recorder-probe.log. It copies no pixels, because the correct capture point
 * (scan buffer vs. color buffer, TV vs. DRC, HOME Menu behaviour) still has to be proven on hardware.
 * See docs/wiiu-capture-plan.md.
 */
#include <wups.h>

#include "recorder_state.h"

WUPS_PLUGIN_NAME("wiiu-recorder");
WUPS_PLUGIN_DESCRIPTION("Experimental Wii U recorder skeleton; capture is not implemented yet");
WUPS_PLUGIN_VERSION("v0.0.0-skeleton");
WUPS_PLUGIN_AUTHOR("wiiu-recorder contributors");
WUPS_PLUGIN_LICENSE("MIT");

#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
#include <stdio.h>
WUPS_USE_WUT_DEVOPTAB();
#endif

static wr_state_t s_state;

#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
static void log_probe(const char *event) {
    FILE *f = fopen("sd:/wiiu-recorder-probe.log", "a");
    if (!f) {
        return;
    }
    fprintf(f, "%s frames_seen=%u accepted=%u dropped=%u\n", event, s_state.frames_seen,
            s_state.frames_accepted, s_state.frames_dropped);
    fclose(f);
}
#endif

INITIALIZE_PLUGIN() {
    wr_state_init(&s_state, WR_DISPLAY_TV, 0);
#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
    log_probe("plugin_loaded");
#endif
}

DEINITIALIZE_PLUGIN() {
    wr_state_stop(&s_state);
}

ON_APPLICATION_START() {
    wr_state_init(&s_state, WR_DISPLAY_TV, 0);
}

ON_RELEASE_FOREGROUND() {
    /* A title is losing foreground (HOME Menu / system UI): end any in-flight recording. */
    wr_state_stop(&s_state);
#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
    log_probe("foreground_released");
#endif
}

ON_ACQUIRED_FOREGROUND() {
#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
    log_probe("foreground_acquired");
#endif
}

ON_APPLICATION_REQUESTS_EXIT() {
    wr_state_stop(&s_state);
}

ON_APPLICATION_ENDS() {
#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
    log_probe("app_ends");
#endif
    wr_state_stop(&s_state);
}

#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
/* Probe only: count swap calls. Do not copy framebuffers here until the capture path has been measured. */
DECL_FUNCTION(void, GX2SwapScanBuffers, void) {
    real_GX2SwapScanBuffers();
    wr_state_on_frame(&s_state, WR_DISPLAY_TV);
}
WUPS_MUST_REPLACE(GX2SwapScanBuffers, WUPS_LOADER_LIBRARY_GX2, GX2SwapScanBuffers);
#endif
