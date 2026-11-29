/* wiiu-recorder: Aroma/WUPS diagnostic probe.
 *
 * This is NOT a recorder. It counts GX2SwapScanBuffers calls and logs lifecycle events. It copies no pixels.
 * Logging deliberately uses three channels: raw coreinit FS writes to /vol/external01 (newlib fopen is ENOSYS
 * inside these plugins), Aroma's WHB log (LoggingModule + UDP), and no silent failure.
 * See docs/wiiu-hardware-testing.md.
 */
#include <wups.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>

#include "fs_write.h"
#include "recorder_state.h"

WUPS_PLUGIN_NAME("wiiu-recorder");
WUPS_PLUGIN_DESCRIPTION("Diagnostic Wii U recorder probe; counts GX2 swaps, records no video");
WUPS_PLUGIN_VERSION("v0.0.4-fs");
WUPS_PLUGIN_AUTHOR("wiiu-recorder contributors");
WUPS_PLUGIN_LICENSE("MIT");

WUPS_USE_WUT_DEVOPTAB();

static wr_state_t s_state;
static bool s_whb_ready = false;
static uint32_t s_heartbeat = 0;

static void init_whb_log(void) {
    if (s_whb_ready) {
        return;
    }
    /* Use both backends: the module writes to the console, UDP lets us capture from a PC. */
    if (WHBLogModuleInit()) {
        s_whb_ready = true;
    }
    if (WHBLogUdpInit()) {
        s_whb_ready = true;
    }
}

static void probe_log(const char *fmt, ...) {
    char line[192];
    char fileLine[224];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    snprintf(fileLine, sizeof(fileLine), "%s\n", line);

    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder] %s\n", line);
    }

    static const char *const paths[] = {"/vol/external01/wiiu-recorder-probe.log",
                                        "/vol/external02/wiiu-recorder-probe.log"};
    FSStatus errors[2]               = {FS_STATUS_OK, FS_STATUS_OK};
    for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        errors[i] = wrFsWrite(paths[i], "a", fileLine, (uint32_t) strlen(fileLine));
        if (errors[i] == FS_STATUS_OK) {
            return;
        }
    }
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder] WARNING: probe log write failed sd=%d usb=%d\n", errors[0], errors[1]);
    }
}

static void probe_touch(void) {
    static const char marker[] = "wiiu-recorder probe code executed\n";
    static const char *const paths[] = {"/vol/external01/wiiu-recorder-probe.boot",
                                        "/vol/external02/wiiu-recorder-probe.boot"};
    FSStatus errors[2]               = {FS_STATUS_OK, FS_STATUS_OK};
    for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        errors[i] = wrFsWrite(paths[i], "w", marker, sizeof(marker) - 1);
        if (errors[i] == FS_STATUS_OK) {
            return;
        }
    }
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder] WARNING: marker write failed sd=%d usb=%d\n", errors[0], errors[1]);
    }
}

static void log_state(const char *event) {
    probe_log("%s frames_seen=%u accepted=%u dropped=%u", event, s_state.frames_seen,
              s_state.frames_accepted, s_state.frames_dropped);
}

INITIALIZE_PLUGIN() {
    init_whb_log();
    wr_state_init(&s_state, WR_DISPLAY_TV, 0);
    probe_touch();
    log_state("plugin_loaded");
}

DEINITIALIZE_PLUGIN() {
    log_state("plugin_unloaded");
    wr_state_stop(&s_state);
}

ON_APPLICATION_START() {
    init_whb_log();
    wr_state_init(&s_state, WR_DISPLAY_TV, 0);
    probe_touch();
    log_state("app_started");
}

ON_RELEASE_FOREGROUND() {
    wr_state_stop(&s_state);
    log_state("foreground_released");
}

ON_ACQUIRED_FOREGROUND() {
    log_state("foreground_acquired");
}

ON_APPLICATION_REQUESTS_EXIT() {
    wr_state_stop(&s_state);
    log_state("app_requests_exit");
}

ON_APPLICATION_ENDS() {
    wr_state_stop(&s_state);
    log_state("app_ended");
}

#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
/* Probe only: count swap calls. Do not copy framebuffers here until the capture path has been measured. */
DECL_FUNCTION(void, GX2SwapScanBuffers, void) {
    real_GX2SwapScanBuffers();
    if (wr_state_on_frame(&s_state, WR_DISPLAY_TV)) {
        if (++s_heartbeat >= 600) {
            s_heartbeat = 0;
            log_state("heartbeat");
        }
    }
}
WUPS_MUST_REPLACE_FOR_PROCESS(GX2SwapScanBuffers, WUPS_LOADER_LIBRARY_GX2, GX2SwapScanBuffers,
                              WUPS_FP_TARGET_PROCESS_ALL);
#endif
