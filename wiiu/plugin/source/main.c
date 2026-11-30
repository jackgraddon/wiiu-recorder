/* wiiu-recorder: Aroma/WUPS diagnostic probe.
 *
 * This is NOT a recorder. It counts GX2SwapScanBuffers calls and logs lifecycle events. It copies no pixels.
 * Logging uses Aroma's WHB log (LoggingModule + UDP). Raw filesystem writes were removed after v0.0.4 hung
 * the console at boot; see docs/wiiu-hardware-testing.md.
 */
#include <wups.h>

#include <coreinit/cache.h>
#include <coreinit/debug.h>
#include <coreinit/time.h>
#include <coreinit/title.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>

#include <gx2/surface.h>
#include <gx2/swap.h>
#include <gx2/texture.h>

#include <function_patcher/function_patching.h>

#include "recorder_state.h"

WUPS_PLUGIN_NAME("wiiu-recorder");
WUPS_PLUGIN_DESCRIPTION("Diagnostic Wii U recorder probe; counts GX2 swaps, records no video");
WUPS_PLUGIN_VERSION("v0.0.14-hash");
WUPS_PLUGIN_AUTHOR("wiiu-recorder contributors");
WUPS_PLUGIN_LICENSE("MIT");

WUPS_USE_WUT_DEVOPTAB();

#define WR_TARGET_TITLE_ID 0x0005000010106100ULL /* Super Mario 3D World (JPN, ARDJ) */

static wr_state_t s_state;

/* Plugin BSS is not cleared when the backend re-enters for a new process/title. Track the process
 * and title explicitly so logging and patch state are rebuilt for each one. */
static bool     s_state_key_valid = false;
static uint32_t s_state_upid      = 0;
static uint64_t s_state_title     = 0;

static bool state_key_changed(void) {
    return !s_state_key_valid || s_state_upid != OSGetUPID() || s_state_title != OSGetTitleID();
}

static void update_state_key(void) {
    s_state_key_valid = true;
    s_state_upid      = OSGetUPID();
    s_state_title     = OSGetTitleID();
}

static bool s_whb_attempted = false;
static bool s_module_ready  = false;
static bool s_udp_ready     = false;
static bool s_whb_ready     = false;

static void probe_log(const char *fmt, ...);

static void deinit_whb_log(void) {
    if (s_udp_ready) {
        WHBLogUdpDeinit();
        s_udp_ready = false;
    }
    if (s_module_ready) {
        WHBLogModuleDeinit();
        s_module_ready = false;
    }
    s_whb_ready = false;
}

static void init_whb_log(void) {
    bool changed = state_key_changed();
    if (s_whb_attempted && !changed) {
        return;
    }
    if (s_whb_attempted) {
        deinit_whb_log();
    }
    s_whb_attempted = true;

    /* Use both backends: the module writes to the console, UDP lets us capture from a PC. */
    s_module_ready = WHBLogModuleInit();
    s_udp_ready    = WHBLogUdpInit();
    s_whb_ready    = s_module_ready || s_udp_ready;
    update_state_key();
    probe_log("whb_init upid=%u title=0x%016llX module=%d udp=%d", OSGetUPID(),
              (unsigned long long) OSGetTitleID(), s_module_ready ? 1 : 0, s_udp_ready ? 1 : 0);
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
static bool s_hook_seen = false;

#define WR_META_LOG_INTERVAL 60u
#define WR_HASH_ROWS 8u

/* Read-only sample: GX2GetLastFrame describes the last presented scan buffer (linear RGBA8 on hardware, see
 * v0.0.13). Hash WR_HASH_ROWS evenly spaced rows plus the centre pixel so we can tell whether the buffer
 * contents change between samples. No copies, no writes. */
static void log_scan_sample(const char *name, GX2ScanTarget target) {
    GX2Texture tex;
    memset(&tex, 0, sizeof(tex));
    GX2GetLastFrame(target, &tex);
    const GX2Surface *sf = &tex.surface;
    if (!sf->image || sf->tileMode != GX2_TILE_MODE_LINEAR_ALIGNED || sf->height == 0 || sf->pitch == 0 ||
        (uint64_t) sf->pitch * 4u * sf->height > sf->imageSize) {
        probe_log("scanbuf %s skip image=%p tile=%d w=%u h=%u", name, sf->image, (int) sf->tileMode, sf->width,
                  sf->height);
        return;
    }

    OSTime t0       = OSGetTime();
    uint32_t stride = sf->pitch * 4u;
    uint32_t hash   = 2166136261u; /* FNV-1a */
    for (uint32_t i = 0; i < WR_HASH_ROWS; i++) {
        uint32_t y         = (sf->height - 1u) * i / (WR_HASH_ROWS - 1u);
        const uint8_t *row = (const uint8_t *) sf->image + (size_t) y * stride;
        DCInvalidateRange((void *) row, sf->width * 4u);
        for (uint32_t x = 0; x < sf->width * 4u; x++) {
            hash = (hash ^ row[x]) * 16777619u;
        }
    }
    const uint32_t *centre =
        (const uint32_t *) ((const uint8_t *) sf->image + (size_t) (sf->height / 2u) * stride) + sf->width / 2u;
    DCInvalidateRange((void *) centre, 4);
    uint32_t px = *centre;
    OSTime t1   = OSGetTime();

    probe_log("scanbuf %s image=%p %ux%u hash=%08X centre=%08X us=%u frame=%u", name, sf->image, sf->width,
              sf->height, hash, px, (unsigned) OSTicksToMicroseconds(t1 - t0), s_state.frames_seen);
}

DECL_FUNCTION(void, GX2SwapScanBuffers, void) {
    real_GX2SwapScanBuffers();
    if (!s_hook_seen) {
        s_hook_seen = true;
        probe_log("gx2_hook_first_call upid=%u title=0x%016llX", OSGetUPID(),
                  (unsigned long long) OSGetTitleID());
    }
    wr_state_on_frame(&s_state, WR_DISPLAY_TV);
    if (s_state.frames_seen % WR_META_LOG_INTERVAL == 1) {
        log_scan_sample("tv", GX2_SCAN_TARGET_TV);
        log_scan_sample("drc", GX2_SCAN_TARGET_DRC);
    }
}

/* GX2SwapScanBuffers is a system-library export, not a function in the game's RPX. The executable-by-name
 * patch type below fails to resolve it (fp_add reports patched=0), so use the library-export patch type.
 * Registration is already gated to the target title in ON_APPLICATION_START(), so no UPID filter is needed. */
static function_replacement_data_t s_gx2_patch = REPLACE_FUNCTION_FOR_PROCESS(
    GX2SwapScanBuffers, LIBRARY_GX2, GX2SwapScanBuffers, FP_TARGET_PROCESS_ALL);

static PatchedFunctionHandle s_gx2_patch_handle = 0;
static bool s_gx2_patch_added = false;

static void reset_title_patch(void) {
    /* Handles and flags survive the backend's process/title re-entry, so drop the old process's state. */
    if (s_gx2_patch_handle) {
        FunctionPatcher_RemoveFunctionPatch(s_gx2_patch_handle);
        s_gx2_patch_handle = 0;
    }
    s_gx2_patch_added = false;
    s_hook_seen       = false;
}

static void install_title_patch(void) {
    if (s_gx2_patch_added) {
        return;
    }

    FunctionPatcherStatus status = FunctionPatcher_InitLibrary();
    probe_log("fp_init status=%d", status);
    if (status != FUNCTION_PATCHER_RESULT_SUCCESS) {
        return;
    }

    bool patched = false;
    status = FunctionPatcher_AddFunctionPatch(&s_gx2_patch, &s_gx2_patch_handle, &patched);
    probe_log("fp_add status=%d patched=%d handle=%u", status, patched, s_gx2_patch_handle);
    s_gx2_patch_added = (status == FUNCTION_PATCHER_RESULT_SUCCESS);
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
    probe_log("%s upid=%u frames_seen=%u accepted=%u dropped=%u", event, OSGetUPID(),
              s_state.frames_seen, s_state.frames_accepted, s_state.frames_dropped);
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
    bool changed = state_key_changed();
    init_whb_log();
#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
    if (changed) {
        reset_title_patch();
    }
#endif
    wr_state_init(&s_state, WR_DISPLAY_TV, 0);
    uint64_t title_id = OSGetTitleID();
    uint32_t upid     = OSGetUPID();
    probe_log("app_title_id=0x%016llX upid=%u", (unsigned long long) title_id, upid);
    probe_log("target_title_id=0x%016llX", (unsigned long long) WR_TARGET_TITLE_ID);
    log_state("app_started");
#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
    /* Register in the process that actually owns the target title. FunctionPatcher state and our
     * static flags both survive backend re-entry, so the reset above is required before retrying. */
    if (title_id == WR_TARGET_TITLE_ID) {
        install_title_patch();
        log_state("patch_registered");
    }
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
