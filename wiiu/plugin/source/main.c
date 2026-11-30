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
WUPS_PLUGIN_VERSION("v0.0.15-copyhook");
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

/* v0.0.15: GX2GetLastFrame turned out to be a frozen HOME-Menu snapshot (v0.0.14), so observe the per-frame
 * copy from the game's color buffer to each scan buffer instead. Metadata only; no pixel reads. */
static uint32_t s_copy_calls[2];

DECL_FUNCTION(void, GX2CopyColorBufferToScanBuffer, const GX2ColorBuffer *buffer, GX2ScanTarget target) {
    real_GX2CopyColorBufferToScanBuffer(buffer, target);
    uint32_t idx = (target == GX2_SCAN_TARGET_DRC) ? 1u : 0u;
    uint32_t n   = ++s_copy_calls[idx];
    if (n % WR_META_LOG_INTERVAL == 1 && buffer) {
        const GX2Surface *sf = &buffer->surface;
        probe_log("copy %s n=%u frame=%u buf=%p image=%p size=%u %ux%u pitch=%u fmt=0x%X tile=%d aa=%d "
                  "swizzle=0x%X slices=%u",
                  idx ? "drc" : "tv", n, s_state.frames_seen, (const void *) buffer, sf->image, sf->imageSize,
                  sf->width, sf->height, sf->pitch, (unsigned) sf->format, (int) sf->tileMode, (int) sf->aa,
                  (unsigned) sf->swizzle, (unsigned) buffer->viewNumSlices);
    }
}

DECL_FUNCTION(void, GX2SwapScanBuffers, void) {
    real_GX2SwapScanBuffers();
    if (!s_hook_seen) {
        s_hook_seen = true;
        probe_log("gx2_hook_first_call upid=%u title=0x%016llX", OSGetUPID(),
                  (unsigned long long) OSGetTitleID());
    }
    wr_state_on_frame(&s_state, WR_DISPLAY_TV);
}

/* Both are system-library exports, so use the library-export patch type (executable-by-name fails to resolve).
 * Registration is already gated to the target title in ON_APPLICATION_START(), so no UPID filter is needed. */
static function_replacement_data_t s_gx2_patches[] = {
    REPLACE_FUNCTION_FOR_PROCESS(GX2SwapScanBuffers, LIBRARY_GX2, GX2SwapScanBuffers, FP_TARGET_PROCESS_ALL),
    REPLACE_FUNCTION_FOR_PROCESS(GX2CopyColorBufferToScanBuffer, LIBRARY_GX2, GX2CopyColorBufferToScanBuffer,
                                 FP_TARGET_PROCESS_ALL),
};
#define WR_PATCH_COUNT (sizeof(s_gx2_patches) / sizeof(s_gx2_patches[0]))

static PatchedFunctionHandle s_gx2_patch_handles[WR_PATCH_COUNT];
static bool s_gx2_patch_added = false;

static void reset_title_patch(void) {
    /* Handles and flags survive the backend's process/title re-entry, so drop the old process's state. */
    for (size_t i = 0; i < WR_PATCH_COUNT; i++) {
        if (s_gx2_patch_handles[i]) {
            FunctionPatcher_RemoveFunctionPatch(s_gx2_patch_handles[i]);
            s_gx2_patch_handles[i] = 0;
        }
    }
    s_gx2_patch_added = false;
    s_hook_seen       = false;
    s_copy_calls[0]   = 0;
    s_copy_calls[1]   = 0;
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

    bool all_ok = true;
    for (size_t i = 0; i < WR_PATCH_COUNT; i++) {
        bool patched = false;
        status = FunctionPatcher_AddFunctionPatch(&s_gx2_patches[i], &s_gx2_patch_handles[i], &patched);
        probe_log("fp_add[%u] status=%d patched=%d handle=%u", (unsigned) i, status, patched,
                  s_gx2_patch_handles[i]);
        all_ok = all_ok && (status == FUNCTION_PATCHER_RESULT_SUCCESS);
    }
    s_gx2_patch_added = all_ok;
}

static void log_patch_state(void) {
    for (size_t i = 0; i < WR_PATCH_COUNT; i++) {
        if (!s_gx2_patch_handles[i]) {
            continue;
        }
        bool patched = false;
        FunctionPatcherStatus status = FunctionPatcher_IsFunctionPatched(s_gx2_patch_handles[i], &patched);
        probe_log("fp_is_patched[%u] status=%d patched=%d copies_tv=%u copies_drc=%u", (unsigned) i, status,
                  patched, s_copy_calls[0], s_copy_calls[1]);
    }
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
