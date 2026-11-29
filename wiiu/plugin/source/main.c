/* wiiu-recorder: Aroma/WUPS diagnostic probe.
 *
 * This is NOT a recorder. It counts GX2SwapScanBuffers calls and logs lifecycle events. It copies no pixels.
 * Logging uses Aroma's WHB log (LoggingModule + UDP). Raw filesystem writes were removed after v0.0.4 hung
 * the console at boot; see docs/wiiu-hardware-testing.md.
 */
#include <wups.h>

#include <coreinit/title.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>

#include <function_patcher/function_patching.h>

#include "recorder_state.h"

WUPS_PLUGIN_NAME("wiiu-recorder");
WUPS_PLUGIN_DESCRIPTION("Diagnostic Wii U recorder probe; counts GX2 swaps, records no video");
WUPS_PLUGIN_VERSION("v0.0.9-title");
WUPS_PLUGIN_AUTHOR("wiiu-recorder contributors");
WUPS_PLUGIN_LICENSE("MIT");

WUPS_USE_WUT_DEVOPTAB();

#define WR_TARGET_TITLE_ID 0x0005000010106100ULL /* Super Mario 3D World (JPN, ARDJ) */

static wr_state_t s_state;
static bool s_whb_ready = false;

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
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);

    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder] %s\n", line);
    }
}

#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
/* Probe only: count swap calls. Do not copy framebuffers here until the capture path has been measured. */
DECL_FUNCTION(void, GX2SwapScanBuffers, void) {
    real_GX2SwapScanBuffers();
    wr_state_on_frame(&s_state, WR_DISPLAY_TV);
}

static const uint64_t s_target_title_ids[] = {WR_TARGET_TITLE_ID};

static function_replacement_data_t s_gx2_patch = REPLACE_FUNCTION_OF_EXECUTABLE_BY_FUNCTION_NAME(
    GX2SwapScanBuffers, s_target_title_ids, 1, "gx2.rpl", "GX2SwapScanBuffers");

static PatchedFunctionHandle s_gx2_patch_handle = 0;
static bool s_gx2_patch_added = false;

static void install_title_patch(void) {
    if (s_gx2_patch_added) {
        return;
    }
    s_gx2_patch_added = true;

    FunctionPatcherStatus status = FunctionPatcher_InitLibrary();
    probe_log("fp_init status=%d", status);
    if (status != FUNCTION_PATCHER_RESULT_SUCCESS) {
        return;
    }

    bool patched = false;
    status = FunctionPatcher_AddFunctionPatch(&s_gx2_patch, &s_gx2_patch_handle, &patched);
    probe_log("fp_add status=%d patched=%d handle=%u", status, patched, s_gx2_patch_handle);
}

static void log_patch_state(void) {
    if (!s_gx2_patch_handle) {
        return;
    }
    bool patched = false;
    FunctionPatcherStatus status = FunctionPatcher_IsFunctionPatched(s_gx2_patch_handle, &patched);
    probe_log("fp_is_patched status=%d patched=%d", status, patched);
}
#endif

static void log_state(const char *event) {
    probe_log("%s frames_seen=%u accepted=%u dropped=%u", event, s_state.frames_seen,
              s_state.frames_accepted, s_state.frames_dropped);
#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
    log_patch_state();
#endif
}

INITIALIZE_PLUGIN() {
    init_whb_log();
    wr_state_init(&s_state, WR_DISPLAY_TV, 0);
    probe_log("boot_title_id=0x%016llX", (unsigned long long) OSGetTitleID());
    log_state("plugin_loaded");
}

DEINITIALIZE_PLUGIN() {
    log_state("plugin_unloaded");
    wr_state_stop(&s_state);
}

ON_APPLICATION_START() {
    init_whb_log();
    wr_state_init(&s_state, WR_DISPLAY_TV, 0);
    uint64_t title_id = OSGetTitleID();
    probe_log("app_title_id=0x%016llX", (unsigned long long) title_id);
    probe_log("target_title_id=0x%016llX", (unsigned long long) WR_TARGET_TITLE_ID);
    log_state("app_started");
#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
    /* Lifecycle callbacks run in the menu/backend process, not in the game. Register the patch here anyway:
     * FunctionPatcherModule keeps it across title switches and applies it when the target title loads. */
    install_title_patch();
    log_state("patch_registered");
#endif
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
