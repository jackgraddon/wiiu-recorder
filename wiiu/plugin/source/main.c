/* wiiu-recorder: on-console TV recorder for Aroma (WUPS plugin).
 *
 * Press the record combo (default MINUS + right stick click) in any game to start or stop a recording. Frames are
 * copied off the GPU, downscaled, compressed and written to sd:/wiiu-recorder/ (.rwu files); convert them to MP4 on a PC
 * with tools/wiiu/rwu2mp4.py. An on-screen notification (Aroma NotificationModule) confirms each start, stop and
 * error, backed up by GamePad rumble: one buzz on start, two on stop, one long buzz on an error. Settings live in the WUPS config menu (L + DPAD-DOWN + MINUS).
 *
 * Hardware history and the reasons behind each choice below: docs/wiiu-hardware-testing.md.
 */
#include <wups.h>
#include <wups/button_combo/api.h>
#include <wups/config/WUPSConfigItemBoolean.h>
#include <wups/config/WUPSConfigItemButtonCombo.h>
#include <wups/config/WUPSConfigItemMultipleValues.h>
#include <wups/config_api.h>
#include <wups/storage.h>

#include <coreinit/cache.h>
#include <coreinit/core.h>
#include <coreinit/debug.h>
#include <coreinit/dynload.h>
#include <coreinit/exception.h>
#include <coreinit/context.h>
#include <coreinit/filesystem.h>
#include <coreinit/memdefaultheap.h>
#include <coreinit/memexpheap.h>
#include <coreinit/mutex.h>
#include <coreinit/memheap.h>
#include <coreinit/memorymap.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <coreinit/title.h>
#include <sysapp/switch.h>
#include <gx2/context.h>
#include <gx2/texture.h>
#include <gx2/draw.h>
#include <gx2/registers.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/utils.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sndcore2/core.h>
#include <sndcore2/device.h>
#include <padscore/wpad.h>
#include <vpad/input.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>

#include <function_patcher/function_patching.h>
#include <notifications/notifications.h>

#include "codec.h"

#define WR_VERSION "v0.9.2"

WUPS_PLUGIN_NAME("Capture Plugin");
WUPS_PLUGIN_DESCRIPTION("Record the TV image of games to the SD card (.rwu, convert on a PC)");
WUPS_PLUGIN_VERSION(WR_VERSION);
WUPS_PLUGIN_AUTHOR("jackgraddon");
WUPS_PLUGIN_LICENSE("MIT");

WUPS_USE_WUT_DEVOPTAB();
WUPS_USE_STORAGE("wiiu-recorder");

/* ============================================================================================================
 * Logging (Aroma LoggingModule + UDP 4405). Plugin BSS survives the backend's process/title re-entry, so the
 * logger is re-initialised whenever (UPID, title) changes.
 * ========================================================================================================== */
static bool s_key_valid = false;
static uint32_t s_key_upid = 0;
static uint64_t s_key_title = 0;
static bool s_module_ready = false, s_udp_ready = false;

static bool process_changed(void) {
    return !s_key_valid || s_key_upid != OSGetUPID() || s_key_title != OSGetTitleID();
}

static void log_init_for_process(void) {
    if (s_udp_ready) WHBLogUdpDeinit();
    if (s_module_ready) WHBLogModuleDeinit();
    s_module_ready = WHBLogModuleInit();
    s_udp_ready    = WHBLogUdpInit();
    s_key_valid    = true;
    s_key_upid     = OSGetUPID();
    s_key_title    = OSGetTitleID();
}

/* Every log line also goes into a ring in plugin memory that the writer appends to sd:/wiiu-recorder/wiiu-recorder.log
 * (v0.5.8: a whole session's UDP log lines were lost, and UDP was the only record). It is filled from any thread and
 * any process, so the HOME Menu can log too. */
#define WR_LOGBUF 32768u
static char s_logbuf[WR_LOGBUF];
static volatile uint32_t s_log_w = 0, s_log_r = 0;

static void logbuf_put(const char *line) {
    char stamp[24];
    uint64_t ms = OSTicksToMilliseconds(OSGetTime());
    int n       = snprintf(stamp, sizeof(stamp), "%llu.%03u ", (unsigned long long) (ms / 1000u), (unsigned) (ms % 1000u));
    size_t len  = strlen(line);
    uint32_t need = (uint32_t) n + (uint32_t) len + 1u;
    uint32_t at   = __atomic_fetch_add(&s_log_w, need, __ATOMIC_ACQ_REL);
    for (uint32_t i = 0; i < (uint32_t) n; i++) s_logbuf[(at + i) % WR_LOGBUF] = stamp[i];
    for (uint32_t i = 0; i < len; i++) s_logbuf[(at + (uint32_t) n + i) % WR_LOGBUF] = line[i];
    s_logbuf[(at + need - 1u) % WR_LOGBUF] = '\n';
}

static void wr_log(const char *fmt, ...) {
    char line[224];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    logbuf_put(line);
    /* WHB logging was set up for one process; from another (the HOME Menu) only the SD log ring is used. */
    if ((s_module_ready || s_udp_ready) && OSGetUPID() == s_key_upid) WHBLogPrintf("[wiiu-recorder] %s\n", line);
}

/* ============================================================================================================
 * Settings (WUPS storage + config menu)
 * ========================================================================================================== */
/* v0.5.3 defaults: MINUS opens a menu in many games, so the GamePad / Pro Controller combos use R or L + right stick
 * click; Wii Remotes have no stick to click and get hold-to-trigger combos with 1 + 2. */
#define DEFAULT_COMBO      (WUPS_BUTTON_COMBO_BUTTON_R | WUPS_BUTTON_COMBO_BUTTON_STICK_R)
#define DEFAULT_SAVE_COMBO (WUPS_BUTTON_COMBO_BUTTON_L | WUPS_BUTTON_COMBO_BUTTON_STICK_R)
#define DEFAULT_WM_COMBO      (WUPS_BUTTON_COMBO_BUTTON_1 | WUPS_BUTTON_COMBO_BUTTON_2 | WUPS_BUTTON_COMBO_BUTTON_DOWN)
#define DEFAULT_WM_SAVE_COMBO (WUPS_BUTTON_COMBO_BUTTON_1 | WUPS_BUTTON_COMBO_BUTTON_2)
#define WM_HOLD_MS            1000u
/* v0.5.3's Wii Remote combos never fired: a non-observer combo is inactive when it overlaps another one, and "1+2"
 * overlaps "1+2+Down" (one contains the other). They are now observers (no conflict check), and a Wii Remote clip
 * request is held back briefly so that holding 1+2+Down only toggles recording instead of also saving a clip. */
#define WM_SAVE_DELAY_MS      300u

static bool s_cfg_enabled      = true;
/* v0.9.0: the Wii U Menu's TVii icon is shown and opens the viewer (Riiplay). Off by default; only tested on
 * firmware 5.5.2 USA, applies when the Wii U Menu next starts. */
static bool s_cfg_tvii         = false;
static uint32_t s_cfg_fps      = 15;  /* 10, 15, 20 */
static uint32_t s_cfg_res      = 0;   /* v0.8.0: 0 standard (640x360 TV, 426x240 GamePad), 1 high (960x540, 640x360) */
static uint32_t s_cfg_quality  = 2;   /* 0 lossless (q565), 1 smaller (q565, 1 low bit/channel dropped), 2 fast (c420; default since v0.7.6) */
static uint32_t s_cfg_max_min  = 10;  /* auto-stop after this many minutes */
static uint32_t s_cfg_combo    = DEFAULT_COMBO;
static uint32_t s_cfg_save_combo = DEFAULT_SAVE_COMBO;
static uint32_t s_cfg_wm_combo = DEFAULT_WM_COMBO, s_cfg_wm_save_combo = DEFAULT_WM_SAVE_COMBO;
static uint32_t s_cfg_replay_s = 0;   /* Replay length in seconds; 0 = off */
static uint32_t s_cfg_clip_fresh = 0; /* 0: clips may overlap earlier clips; 1: a clip starts after the previous one */
/* v0.6.10 diagnostic, not saved (off after a reboot): 0 normal, 1 GPU copy only (no downscale, no compression,
 * nothing written), 2 copy + downscale only. Separates the GPU copy's cost from the CPU's in busy games. */
static uint32_t s_dbg_stage = 0;
static ConfigItemMultipleValuesPair s_dbg_values[] = {
    {0, "Off"}, {1, "Copy only"}, {2, "Copy + scale"}, {3, "Old copy"}, {4, "Ctx switch"}, {5, "No texture"}, {6, "8-bit"}};
static void on_dbg_changed(ConfigItemMultipleValues *item, uint32_t value) {
    (void) item;
    s_dbg_stage = value;
}
static bool s_cfg_sdlog = false;    /* write the debug log to sd:/wiiu-recorder/wiiu-recorder.log */
static bool s_cfg_home = true;       /* keep recording through the HOME Menu (always on since v0.5.7) */
static uint32_t s_cfg_rec_save = 2;   /* save combo during a recording: 0 clip, 1 marker, 2 clip + marker */
static volatile uint32_t s_replay_window_us = 0; /* active Replay window for the writer; 0 = keep no history */
static uint32_t s_cfg_screens  = 2;   /* 0 TV, 1 GamePad, 2 both */
static bool s_cfg_prewarm    = false; /* warm the SD up ~15 s after a game starts */
static bool s_cfg_buttons    = true;  /* store GamePad buttons/sticks with each frame */
static uint32_t s_cfg_gp_div   = 2;   /* GamePad frame rate = TV frame rate / this; half is the default (v0.1.6) */

static WUPSButtonCombo_ComboHandle s_combo_handle = {0}, s_save_combo_handle = {0};
static WUPSButtonCombo_ComboHandle s_wm_combo_handle = {0}, s_wm_save_combo_handle = {0};
static volatile int s_fb_wpad = -1; /* Wii Remote channel that pressed the last combo, or -1 for the GamePad */
static volatile bool s_toggle_request = false, s_save_request = false;

static ConfigItemMultipleValuesPair s_fps_values[] = {{10, "10 fps"}, {15, "15 fps"}, {20, "20 fps"}};
static ConfigItemMultipleValuesPair s_res_values[] = {{0, "Standard (TV 640x360)"}, {1, "High (TV 960x540)"}};
static ConfigItemMultipleValuesPair s_quality_values[] = {
    {0, "Lossless"}, {1, "Smaller (slightly lossy)"}, {2, "Fast (lossy, for busy games)"}};
static ConfigItemMultipleValuesPair s_screen_values[] = {{0, "TV"}, {1, "GamePad"}, {2, "TV + GamePad"}};
static ConfigItemMultipleValuesPair s_gp_values[] = {{1, "Same as TV"}, {2, "Half (less SD use)"}};
static ConfigItemMultipleValuesPair s_replay_values[] = {{0, "Off"}, {15, "15 s"}, {30, "30 s"}, {60, "1 min"}, {120, "2 min"}};
static ConfigItemMultipleValuesPair s_fresh_values[] = {{0, "Allow (full length)"}, {1, "Start after last clip"}};
static ConfigItemMultipleValuesPair s_recsave_values[] = {{0, "Save a clip"}, {1, "Add a marker"}, {2, "Clip + marker"}};
static ConfigItemMultipleValuesPair s_length_values[] = {{5, "5 min"}, {10, "10 min"}, {15, "15 min"}};

static void storage_get_u32(const char *key, uint32_t *value) {
    uint32_t v;
    if (WUPSStorageAPI_GetItem(NULL, key, WUPS_STORAGE_ITEM_U32, &v, sizeof(v), NULL) == WUPS_STORAGE_ERROR_SUCCESS) {
        *value = v;
    } else {
        WUPSStorageAPI_StoreItem(NULL, key, WUPS_STORAGE_ITEM_U32, value, sizeof(*value));
    }
}

static void storage_get_bool(const char *key, bool *value) {
    bool v;
    if (WUPSStorageAPI_GetItem(NULL, key, WUPS_STORAGE_ITEM_BOOL, &v, sizeof(v), NULL) == WUPS_STORAGE_ERROR_SUCCESS) {
        *value = v;
    } else {
        WUPSStorageAPI_StoreItem(NULL, key, WUPS_STORAGE_ITEM_BOOL, value, sizeof(*value));
    }
}

static int index_of(const ConfigItemMultipleValuesPair *pairs, int count, uint32_t value) {
    for (int i = 0; i < count; i++) {
        if (pairs[i].value == value) return i;
    }
    return 0;
}

static void on_enabled_changed(ConfigItemBoolean *item, bool value) {
    if (strcmp(item->identifier, "prewarm") == 0) s_cfg_prewarm = value;
    else if (strcmp(item->identifier, "sdlog") == 0) s_cfg_sdlog = value;
    else if (strcmp(item->identifier, "home") == 0) s_cfg_home = value;
    else if (strcmp(item->identifier, "buttons") == 0) s_cfg_buttons = value;
    else if (strcmp(item->identifier, "tvii_redirect") == 0) s_cfg_tvii = value;
    else s_cfg_enabled = value;
    WUPSStorageAPI_StoreItem(NULL, item->identifier, WUPS_STORAGE_ITEM_BOOL, &value, sizeof(value));
}

static void on_multi_changed(ConfigItemMultipleValues *item, uint32_t value) {
    if (strcmp(item->identifier, "fps") == 0) s_cfg_fps = value;
    else if (strcmp(item->identifier, "res") == 0) s_cfg_res = value;
    else if (strcmp(item->identifier, "quality") == 0) s_cfg_quality = value;
    else if (strcmp(item->identifier, "max_minutes") == 0) s_cfg_max_min = value;
    else if (strcmp(item->identifier, "screens") == 0) s_cfg_screens = value;
    else if (strcmp(item->identifier, "gamepad_rate") == 0) s_cfg_gp_div = value;
    else if (strcmp(item->identifier, "replay") == 0) s_cfg_replay_s = value;
    else if (strcmp(item->identifier, "clip_fresh") == 0) s_cfg_clip_fresh = value;
    else if (strcmp(item->identifier, "rec_save") == 0) s_cfg_rec_save = value;
    WUPSStorageAPI_StoreItem(NULL, item->identifier, WUPS_STORAGE_ITEM_U32, &value, sizeof(value));
}

static bool s_reset_requested = false;
static volatile bool s_bench_requested = false; /* SD speed test before the next recording; not saved */

static void on_reset_changed(ConfigItemBoolean *item, bool value) {
    (void) item;
    s_reset_requested = value; /* applied when the menu closes */
}

static void on_bench_changed(ConfigItemBoolean *item, bool value) {
    (void) item;
    s_bench_requested = value;
}

static void on_combo_changed(ConfigItemButtonCombo *item, uint32_t combo) {
    if (strcmp(item->identifier, "save_combo") == 0) s_cfg_save_combo = combo;
    else if (strcmp(item->identifier, "wm_combo") == 0) s_cfg_wm_combo = combo;
    else if (strcmp(item->identifier, "wm_save_combo") == 0) s_cfg_wm_save_combo = combo;
    else s_cfg_combo = combo;
    WUPSStorageAPI_StoreItem(NULL, item->identifier, WUPS_STORAGE_ITEM_U32, &combo, sizeof(combo));
}

static WUPSConfigAPICallbackStatus config_opened(WUPSConfigCategoryHandle root) {
    if (WUPSConfigItemBoolean_AddToCategory(root, "enabled", "Enabled", true, s_cfg_enabled,
                                            on_enabled_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemButtonCombo_AddToCategory(root, "combo", "Record", DEFAULT_COMBO,
                                                s_combo_handle, on_combo_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "replay", "Replay buffer", 0,
                                                   index_of(s_replay_values, 5, s_cfg_replay_s), s_replay_values, 5,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemButtonCombo_AddToCategory(root, "save_combo", "Save clip", DEFAULT_SAVE_COMBO,
                                                s_save_combo_handle, on_combo_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemButtonCombo_AddToCategory(root, "wm_combo", "Wiimote record (hold)",
                                                DEFAULT_WM_COMBO, s_wm_combo_handle,
                                                on_combo_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemButtonCombo_AddToCategory(root, "wm_save_combo", "Wiimote save clip (hold)",
                                                DEFAULT_WM_SAVE_COMBO, s_wm_save_combo_handle,
                                                on_combo_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "clip_fresh", "Clip overlap", 0,
                                                   index_of(s_fresh_values, 2, s_cfg_clip_fresh), s_fresh_values, 2,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "rec_save", "Save while recording", 2,
                                                   index_of(s_recsave_values, 3, s_cfg_rec_save), s_recsave_values, 3,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "screens", "Screens", 2,
                                                   index_of(s_screen_values, 3, s_cfg_screens), s_screen_values, 3,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "gamepad_rate", "GamePad fps", 1,
                                                   index_of(s_gp_values, 2, s_cfg_gp_div), s_gp_values, 2,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "fps", "Frame rate", 1, index_of(s_fps_values, 3, s_cfg_fps),
                                                   s_fps_values, 3, on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "res", "Resolution (on game restart)", 0,
                                                   index_of(s_res_values, 2, s_cfg_res), s_res_values, 2,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "quality", "Quality", 2,
                                                   index_of(s_quality_values, 3, s_cfg_quality), s_quality_values, 3,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "max_minutes", "Max length", 1,
                                                   index_of(s_length_values, 3, s_cfg_max_min), s_length_values, 3,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemBoolean_AddToCategory(root, "buttons", "Record inputs", true, s_cfg_buttons,
                                            on_enabled_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemBoolean_AddToCategory(root, "prewarm", "Pre-warm SD", false,
                                            s_cfg_prewarm, on_enabled_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemBoolean_AddToCategory(root, "sdlog", "Debug log", false, s_cfg_sdlog,
                                            on_enabled_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemBoolean_AddToCategory(root, "tvii_redirect", "TVii icon opens Riiplay (5.5.2 tested, at own risk)",
                                            false, s_cfg_tvii, on_enabled_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "dbg_stage", "Speed test", 0,
                                                   index_of(s_dbg_values, 7, s_dbg_stage), s_dbg_values, 7,
                                                   on_dbg_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemBoolean_AddToCategory(root, "sd_bench", "SD speed test",
                                            false, s_bench_requested, on_bench_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemBoolean_AddToCategory(root, "reset", "Reset settings", false,
                                            false, on_reset_changed) != WUPSCONFIG_API_RESULT_SUCCESS) {
        return WUPSCONFIG_API_CALLBACK_RESULT_ERROR;
    }
    return WUPSCONFIG_API_CALLBACK_RESULT_SUCCESS;
}

static void config_closed(void) {
    if (s_reset_requested) {
        s_reset_requested = false;
        s_cfg_enabled     = true;
        s_cfg_fps         = 15;
        s_cfg_res         = 0;
        s_cfg_quality     = 2;
        s_cfg_max_min     = 10;
        s_cfg_combo       = DEFAULT_COMBO;
        s_cfg_screens     = 2;
        s_cfg_gp_div      = 2;
        s_cfg_prewarm     = false;
        s_cfg_replay_s    = 0;
        s_cfg_clip_fresh  = 0;
        s_cfg_rec_save    = 2;
        WUPSStorageAPI_StoreItem(NULL, "clip_fresh", WUPS_STORAGE_ITEM_U32, &s_cfg_clip_fresh, sizeof(s_cfg_clip_fresh));
        WUPSStorageAPI_StoreItem(NULL, "rec_save", WUPS_STORAGE_ITEM_U32, &s_cfg_rec_save, sizeof(s_cfg_rec_save));
        s_cfg_save_combo  = DEFAULT_SAVE_COMBO;
        s_cfg_wm_combo      = DEFAULT_WM_COMBO;
        s_cfg_wm_save_combo = DEFAULT_WM_SAVE_COMBO;
        WUPSStorageAPI_StoreItem(NULL, "wm_combo", WUPS_STORAGE_ITEM_U32, &s_cfg_wm_combo, sizeof(s_cfg_wm_combo));
        WUPSStorageAPI_StoreItem(NULL, "wm_save_combo", WUPS_STORAGE_ITEM_U32, &s_cfg_wm_save_combo,
                                 sizeof(s_cfg_wm_save_combo));
        WUPSStorageAPI_StoreItem(NULL, "replay", WUPS_STORAGE_ITEM_U32, &s_cfg_replay_s, sizeof(s_cfg_replay_s));
        WUPSStorageAPI_StoreItem(NULL, "save_combo", WUPS_STORAGE_ITEM_U32, &s_cfg_save_combo, sizeof(s_cfg_save_combo));
        WUPSButtonCombo_ComboStatus save_status;
        WUPSButtonComboAPI_UpdateButtonCombo(s_save_combo_handle, (WUPSButtonCombo_Buttons) s_cfg_save_combo,
                                             &save_status);
        WUPSButtonComboAPI_UpdateButtonCombo(s_wm_combo_handle, (WUPSButtonCombo_Buttons) s_cfg_wm_combo, &save_status);
        WUPSButtonComboAPI_UpdateButtonCombo(s_wm_save_combo_handle, (WUPSButtonCombo_Buttons) s_cfg_wm_save_combo,
                                             &save_status);
        s_cfg_buttons     = true;
        s_cfg_sdlog       = false;
        s_cfg_tvii        = false;
        WUPSStorageAPI_StoreItem(NULL, "tvii_redirect", WUPS_STORAGE_ITEM_BOOL, &s_cfg_tvii, sizeof(s_cfg_tvii));
        WUPSStorageAPI_StoreItem(NULL, "sdlog", WUPS_STORAGE_ITEM_BOOL, &s_cfg_sdlog, sizeof(s_cfg_sdlog));

        WUPSStorageAPI_StoreItem(NULL, "prewarm", WUPS_STORAGE_ITEM_BOOL, &s_cfg_prewarm, sizeof(s_cfg_prewarm));
        WUPSStorageAPI_StoreItem(NULL, "buttons", WUPS_STORAGE_ITEM_BOOL, &s_cfg_buttons, sizeof(s_cfg_buttons));
        WUPSStorageAPI_StoreItem(NULL, "gamepad_rate", WUPS_STORAGE_ITEM_U32, &s_cfg_gp_div, sizeof(s_cfg_gp_div));
        WUPSStorageAPI_StoreItem(NULL, "screens", WUPS_STORAGE_ITEM_U32, &s_cfg_screens, sizeof(s_cfg_screens));
        WUPSStorageAPI_StoreItem(NULL, "enabled", WUPS_STORAGE_ITEM_BOOL, &s_cfg_enabled, sizeof(s_cfg_enabled));
        WUPSStorageAPI_StoreItem(NULL, "fps", WUPS_STORAGE_ITEM_U32, &s_cfg_fps, sizeof(s_cfg_fps));
        WUPSStorageAPI_StoreItem(NULL, "res", WUPS_STORAGE_ITEM_U32, &s_cfg_res, sizeof(s_cfg_res));
        WUPSStorageAPI_StoreItem(NULL, "quality", WUPS_STORAGE_ITEM_U32, &s_cfg_quality, sizeof(s_cfg_quality));
        WUPSStorageAPI_StoreItem(NULL, "max_minutes", WUPS_STORAGE_ITEM_U32, &s_cfg_max_min, sizeof(s_cfg_max_min));
        WUPSStorageAPI_StoreItem(NULL, "combo", WUPS_STORAGE_ITEM_U32, &s_cfg_combo, sizeof(s_cfg_combo));
        WUPSButtonCombo_ComboStatus status;
        WUPSButtonComboAPI_UpdateButtonCombo(s_combo_handle, (WUPSButtonCombo_Buttons) s_cfg_combo, &status);
        wr_log("settings reset to defaults (combo status %d)", status);
    }
    s_replay_window_us = s_cfg_replay_s * 1000000u; /* takes effect for a running session too */
    WUPSStorageAPI_SaveStorage(false);
}

static void note_controller(WUPSButtonCombo_ControllerTypes by) {
    s_fb_wpad = -1;
    for (int c = 0; c < 7; c++) {
        if (by & (WUPS_BUTTON_COMBO_CONTROLLER_WPAD_0 << c)) s_fb_wpad = c;
    }
}

static void on_record_combo(WUPSButtonCombo_ControllerTypes by, WUPSButtonCombo_ComboHandle handle, void *ctx) {
    note_controller(by);
    (void) handle;
    (void) ctx;
    s_toggle_request = true; /* acted on by the game thread in the GX2 hook */
}

static bool s_sess_is_on(void);
static void process_save_press_home(void);
static volatile OSTime s_wm_save_at = 0; /* pending Wii Remote clip request (see WM_SAVE_DELAY_MS) */

static void on_save_combo(WUPSButtonCombo_ControllerTypes by, WUPSButtonCombo_ComboHandle handle, void *ctx) {
    note_controller(by);
    if (OSGetUPID() == 5u && s_sess_is_on()) { /* HOME Menu open: handle it right here (see process_save_press) */
        process_save_press_home();
        return;
    }
    if (s_fb_wpad >= 0) {
        s_wm_save_at = OSGetTime() + OSMillisecondsToTicks(WM_SAVE_DELAY_MS);
        (void) handle;
        (void) ctx;
        return;
    }
    (void) handle;
    (void) ctx;
    s_save_request = true;
}

/* ============================================================================================================
 * Recorder pipeline. Proven on hardware (see docs/wiiu-hardware-testing.md, v0.0.15 - v0.0.31):
 *   - GX2CopyColorBufferToScanBuffer hands us the game's TV color buffer once per frame.
 *   - GX2CopySurface into our own linear surface detiles it on the GPU. All GPU-visible memory comes from the
 *     game's MEM2 heap: MEMAllocFromDefaultHeapEx inside a plugin returns Aroma memory the GPU cannot write.
 *   - The game thread only queues the copy; the swap hook records the GPU timestamp; a later frame hands the
 *     buffer on once GX2GetRetiredTimeStamp() passes it. Two copy buffers overlap copy and encode.
 *   - Encoder thread (core 0): point-sample downscale to RGB565, q565 (upstream 3DS codec) into a ring slot.
 *   - Writer thread (core 2): drains the ring to SD with coreinit FS. The SD starts slowly (~0.6 MB/s for the
 *     first few MB), so the first recording in a process writes and deletes a 4 MB warm-up file first.
 *
 * TV and GamePad (DRC) are separate streams with their own copy buffers and capture schedule; they share the
 * encoder, the ring and one .rwu file.
 *
 * .rwu v3 (integers big-endian):
 *   header 32 B  "RWU1", version 3, TV width, TV height, pixel format (8 = RGB565), target fps, GamePad width,
 *                GamePad height (a stream that is not recorded has width/height 0; sizes are the downscaled ones)
 *   frame        "FRAM", sequence, time since recording start in microseconds, flags (bit 0 keyframe,
 *                bits 8-15 codec: 1 q565, 2 q565 of a frame with 1 low bit dropped per channel, bits 16-23 stream:
 *                0 TV, 1 GamePad), payload bytes, 12 reserved bytes, payload
 *   end          "END!", frames written, frames dropped, 0, 0   (missing if the game was killed mid-recording)
 * ========================================================================================================== */
#define WR_MAX_W          640u
#define WR_MAX_PIXELS     (960u * 540u)  /* v0.8.0 High; the per-process buffers are sized by s_max_pixels */
#define WR_RING_SLOTS     10u /* absorbs SD dips; v0.1.3 dropped 4% with 8 slots and two screens */
/* Ring slot payload: q565 frames averaged ~240 KB at 640x360 (larger ones are dropped); High needs 518 KB for c420. */
#define WR_RING_CAP_STD   (400u * 1024u)
#define WR_RING_CAP_HIGH  (640u * 1024u)
static uint32_t s_ring_cap = WR_RING_CAP_STD, s_max_pixels = 640u * 360u, s_res_active = 0; /* fixed per process */
#define WR_RING_CAP       s_ring_cap
#define WR_THREAD_STACK   (64u * 1024u)
#define WR_THREAD_PRIO    31
#define WR_IO_CHUNK       (512u * 1024u)
/* v0.1.5 SD test on the user's card: sync 128 KB writes 4.2 MB/s, 512 KB 16.0 MB/s, 2 MB 11.3 MB/s. Frame records
 * (~100-250 KB) written one by one ran at ~5 MB/s, so the writer batches them into WR_IO_CHUNK-sized writes. */
#define WR_STAGE_CAP      (1024u * 1024u)
#define WR_RING_RESERVE   3u /* GamePad captures are skipped when fewer free slots remain, to protect the TV */
/* The SD ramps up over the first ~20 MB written in a session (v0.1.7: 0.6 MB/s for the first 4 MB, 5.6 MB/s for the
 * next 16 MB, then 12-17 MB/s); v0.1.8 still lost frames in the first 10 s after a 4 MB warm-up. */
#define WR_WARMUP_BYTES   (20u * 1024u * 1024u)
#define WR_MAX_FILE_BYTES (3900u * 1024u * 1024u) /* FAT32 limit is 4 GiB */
#define WR_COPY_TIMEOUT   120u
#define WR_SD_DIR         "/vol/external01/wiiu-recorder"

typedef enum { BUF_FREE, BUF_QUEUED, BUF_GPU, BUF_READY, BUF_ENC, BUF_UNUSED } buf_state_t;
typedef struct {
    GX2Surface surf;
    GX2ColorBuffer cb; /* v0.7.0: the same memory as a render target for the GPU downscale */
    buf_state_t state;
    OSTime ts;
    uint32_t wait;
    OSTime captured_at;
    uint32_t pad_hold;
    int8_t pad_sticks[4]; /* left x, left y, right x, right y; -127..127 */
} copy_buf_t;

typedef struct {
    volatile uint32_t state; /* 0 free, 1 filled */
    uint32_t seq, time_us, flags, size;
    uint32_t pad_hold;
    int8_t pad_sticks[4];
    uint8_t *data; /* first 32 bytes reserved for the record header */
} ring_slot_t;


static bool s_patched_game = false;
#define WR_PATCHES 4u
static PatchedFunctionHandle s_patch_handles[WR_PATCHES];
static volatile uint32_t s_pad_hold = 0;
static volatile int8_t s_pad_sticks[4];
static OSTime s_app_start = 0;
static bool s_prewarm_started = false;
static volatile bool s_warm_req = false;

typedef struct {
    copy_buf_t bufs[2];
    bool ready, failed, wanted;
    uint32_t nbufs; /* GPU copy buffers: 2 (copy overlaps encode) or 1 in low-memory mode */
    uint32_t src_w, src_h, src_fmt, step, out_w, out_h;
    bool gpu; /* v0.7.0: buffers hold the GPU-downscaled frame (out_w x out_h) instead of a full-size copy */
    bool bgr; /* v0.7.5 (Fast): the GPU writes 8-bit sRGB with red and blue swapped, for c420's 8-bit reader */
    OSTime next_capture;
    uint32_t slots, drop_busy;
} stream_t;
static stream_t s_streams[2]; /* 0 TV, 1 GamePad */
static const char *const s_stream_name[2] = {"TV", "GamePad"};
static bool s_shared_ready = false, s_shared_failed = false;
static uint16_t *s_frame[2] = {NULL, NULL}; /* per-encoder downscale scratch */
static uint8_t *s_stage  = NULL; /* writer batching buffer */
static uint32_t s_stage_len = 0;
static ring_slot_t s_ring[WR_RING_SLOTS];
static uint32_t s_enc_slot = 0, s_wr_slot = 0;

/* One encoder thread per screen (v0.1.8): v0.1.7 showed the SD keeping up (~16 MB/s while writing) but a single
 * encoder at ~24 ms per picture could not serve both screens at 15 fps, so frames were skipped for busy buffers. */
static volatile bool s_enc_busy[2] = {false, false};
static uint32_t s_enc_buf[2], s_enc_codec[2] = {1, 1};
static OSTime s_enc_time[2];
static OSMutex s_ring_mutex;

static volatile bool s_stop_threads = false;
static volatile bool s_open_req = false, s_close_req = false;
static volatile bool s_file_open = false, s_file_failed = false;
static bool s_warmed_up = false;
static OSThread *s_encoder[2] = {NULL, NULL}, *s_writer = NULL;

static OSTime s_rec_start = 0;
static uint32_t s_interval_us = 66666;
static uint32_t s_rec_codec = 1;

/* stats, per recording */
static volatile uint32_t s_drop_ring, s_too_big, s_encoded, s_enc_us_sum, s_written;
static volatile uint64_t s_wr_bytes;
static volatile uint64_t s_fs_bytes, s_fs_us; /* bytes and time inside FSWriteFile, for SD capacity */
static OSTime s_last_stats = 0;

/* Audio capture state (defined with the audio code further down; tentative definitions here for the writer). */
/* Audio rings (v0.6.7). Each audio source keeps a ring of 16-bit stereo frames plus a small table of
 * (frame position, capture time) for every callback block, so blocks of any size and any sample rate work: SM3DW
 * delivers 144 samples per 3 ms callback (48 kHz), Mario Kart 8 96 (32 kHz). Rate = samples per block / 3 ms. */
#define WR_AUD_BLOCK  144u                 /* the largest block we expect (48 kHz) */
#define WR_AUD_FLUSH  4608u                /* frames per AUDI record (~96 ms at 48 kHz) */
#define WR_AUD_TIMES  2048u                /* callback timestamps kept (~6.8 s at 333 callbacks/s) */
typedef struct {
    int16_t *ring;
    uint32_t frames;                       /* ring size in stereo frames */
    volatile uint32_t w, r;                /* frames written / read */
    uint32_t stream;                       /* 0 TV audio, 1 GamePad audio */
    volatile uint32_t rate;                /* sample rate of the source (0 until the first block) */
    uint32_t tpos[WR_AUD_TIMES];
    OSTime ttime[WR_AUD_TIMES];
    volatile uint32_t tn;
} aring_t;
static aring_t s_ar_tv  = {.frames = 288000u, .stream = 0}; /* game TV mix, 6 s at 48 kHz (plugin heap) */
static aring_t s_ar_drc = {.frames = 144000u, .stream = 1}; /* game GamePad mix, 3 s (plugin heap) */
static volatile bool s_aud_on;
static bool s_ax_installed;

static FSClient *s_fs_client = NULL;
static FSCmdBlock *s_fs_block = NULL;
static FSFileHandle s_fs_file = 0;
static uint8_t *s_fs_small = NULL;

/* VPADControlMotor plays up to 120 bits; each set bit is one short motor tick. v0.1.0's pattern was too faint, so
 * use long solid runs with a clear gap between pulses. */
/* Wii Remote rumble is on/off only: a small schedule of pulses, advanced from the game thread (wiimote_rumble_tick). */
static OSTime s_wm_pulse[4];
static int s_wm_pulses = 0, s_wm_chan = -1;

static void wiimote_rumble_tick(OSTime now) {
    if (s_wm_chan < 0 || s_wm_pulses == 0) return;
    bool on = false, pending = false;
    for (int i = 0; i < s_wm_pulses; i += 2) {
        if (now >= s_wm_pulse[i] && now < s_wm_pulse[i + 1]) on = true;
        if (now < s_wm_pulse[i + 1]) pending = true;
    }
    WPADControlMotor((WPADChan) s_wm_chan, on);
    if (!pending) {
        WPADControlMotor((WPADChan) s_wm_chan, FALSE);
        s_wm_pulses = 0;
    }
}

/* Feedback goes to the controller that pressed the combo: a Wii Remote, or the GamePad. VPADControlMotor plays up to
 * 120 bits; each set bit is one short motor tick (v0.1.0's pattern was too faint, so long solid runs are used). */
static void rumble(int pulses, bool long_pulse) {
    if (s_fb_wpad >= 0) {
        OSTime t        = OSGetTime();
        OSTime on_len   = OSMillisecondsToTicks(long_pulse ? 600 : 150), gap = OSMillisecondsToTicks(150);
        s_wm_chan       = s_fb_wpad;
        s_wm_pulses     = 0;
        for (int p = 0; p < pulses && p < 2; p++) {
            s_wm_pulse[s_wm_pulses++] = t;
            s_wm_pulse[s_wm_pulses++] = t + on_len;
            t += on_len + gap;
        }
        return;
    }
    static uint8_t pattern[15];
    uint32_t len = 0;
    uint32_t on  = long_pulse ? 14u : 5u; /* bytes of 0xFF per pulse */
    for (int p = 0; p < pulses && len + on <= sizeof(pattern); p++) {
        for (uint32_t i = 0; i < on; i++) pattern[len++] = 0xFF;
        for (uint32_t i = 0; i < 4u && len < sizeof(pattern) && p + 1 < pulses; i++) pattern[len++] = 0x00;
    }
    VPADControlMotor(VPAD_CHAN_0, pattern, len * 8u);
}

static bool s_notify_ready = false;

static void notify(const char *fmt, ...) {
    char text[128];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    wr_log("notify: %s", text);
    if (s_notify_ready) NotificationModule_AddInfoNotification(text);
}

static void *mem2_alloc(uint32_t size, uint32_t align) {
    MEMHeapHandle mem2 = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2);
    void *p            = mem2 ? MEMAllocFromExpHeapEx(mem2, size, (int) align) : NULL;
    uintptr_t a        = (uintptr_t) p;
    if (p && (a < 0x10000000u || a + size > 0x50000000u)) {
        wr_log("mem2_alloc outside MEM2 %p", p); /* never hand a non-MEM2 pointer to the GPU */
        MEMFreeToExpHeap(mem2, p);
        return NULL;
    }
    return p;
}

/* CPU-only buffers (frame scratch, the compressed-frame queue, audio rings) don't need to be GPU-visible, so they
 * come from the plugin's own heap (Aroma memory, which MEMAllocFromDefaultHeapEx returns inside a plugin) instead of
 * the game's heap (v0.6.6: Mario Kart 8 only had ~19 MB free). Falls back to the game heap if that fails. */
static uint32_t s_cpu_heap_bytes = 0, s_cpu_fallback_bytes = 0;
/* Unlike the game heap (gone when the game closes), the plugin heap persists: remember what we took so it can be
 * returned when the next process starts. */
static void *s_cpu_allocs[32];
static uint32_t s_cpu_alloc_count = 0;

static void *cpu_alloc(uint32_t size) {
    void *p = s_cpu_alloc_count < 32u ? MEMAllocFromDefaultHeapEx(size, 64) : NULL;
    if (p) {
        s_cpu_allocs[s_cpu_alloc_count++] = p;
        s_cpu_heap_bytes += size;
        return p;
    }
    s_cpu_fallback_bytes += size;
    return mem2_alloc(size, 64);
}

static void cpu_free_all(void) {
    for (uint32_t i = 0; i < s_cpu_alloc_count; i++) MEMFreeToDefaultHeap(s_cpu_allocs[i]);
    s_cpu_alloc_count = 0;
    s_cpu_heap_bytes = s_cpu_fallback_bytes = 0;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t) (v >> 24);
    p[1] = (uint8_t) (v >> 16);
    p[2] = (uint8_t) (v >> 8);
    p[3] = (uint8_t) v;
}

static uint32_t ring_used(void) {
    uint32_t used = 0;
    for (uint32_t i = 0; i < WR_RING_SLOTS; i++) used += s_ring[i].state ? 1u : 0u;
    return used;
}

static bool format_supported(uint32_t fmt) {
    return fmt == GX2_SURFACE_FORMAT_UNORM_R10_G10_B10_A2 || fmt == GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8 ||
           fmt == GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8;
}

/* Frame scratch + ring: allocated once per process, on the first recording (~3.7 MB). */
static bool ensure_shared(void) {
    if (s_shared_ready) return true;
    if (s_shared_failed) return false;
    s_shared_failed = true;
    /* The resolution is fixed for the process at its first recording: the buffers below are sized for it. */
    s_res_active = s_cfg_res == 1u ? 1u : 0u;
    s_max_pixels = s_res_active ? 960u * 540u : 640u * 360u;
    s_ring_cap   = s_res_active ? WR_RING_CAP_HIGH : WR_RING_CAP_STD;
    s_frame[0]   = cpu_alloc(s_max_pixels * 2u);
    s_frame[1]   = cpu_alloc(s_max_pixels * 2u);
    s_stage    = mem2_alloc(WR_STAGE_CAP, 64);
    s_ar_tv.ring  = cpu_alloc(s_ar_tv.frames * 4u);
    s_ar_drc.ring = cpu_alloc(s_ar_drc.frames * 4u);
    if (!s_frame[0] || !s_frame[1] || !s_stage) return false;
    OSInitMutex(&s_ring_mutex);
    for (uint32_t i = 0; i < WR_RING_SLOTS; i++) {
        s_ring[i].state = 0;
        s_ring[i].data  = cpu_alloc(32u + WR_RING_CAP);
        if (!s_ring[i].data) {
            wr_log("ring alloc failed at slot %u", i);
            return false;
        }
    }
    wr_log("memory: CPU buffers %u KB from the plugin heap, %u KB fell back to the game heap", s_cpu_heap_bytes >> 10,
           s_cpu_fallback_bytes >> 10);
    s_shared_failed = false;
    s_shared_ready  = true;
    return true;
}

/* A stream's two GPU copy buffers, sized from the first buffer of that screen (720p TV: 2 x 3.7 MB, 854x480
 * GamePad: 2 x 1.6 MB). Fails (and stays failed for the process) for unsupported formats or out of memory. */
/* ---------------------------------------------------------------------------------------------------------------
 * GPU downscale (v0.7.0). Instead of GX2CopySurface-ing the full 1280x720 frame (the recorder's main GPU cost in busy
 * games: MK8 200cc 59 -> ~53 fps with copies alone), draw one textured quad that samples the game's color buffer
 * with bilinear filtering into an out_w x out_h linear buffer: ~4x less GPU memory traffic, and the CPU no longer
 * has to downscale. The shaders are hand-assembled Latte microcode (layout from decaf-emu's latte headers):
 *
 *   vertex:  00 CALL_FS                      (fetch shader puts attribute 0 (pos) in R1, 1 (uv) in R2)
 *            01 EXP_DONE POS0, R1.xyzw
 *            02 EXP_DONE PARAM0, R2.xyzw  END_OF_PROGRAM
 *   pixel:   00 TEX ADDR(16) CNT(1)          (TEX clauses are 128-byte aligned)
 *            01 EXP_DONE PIX0, R0.xyzw    END_OF_PROGRAM
 *            @128: SAMPLE R0.xyzw, R0.xyxy, t0, s0
 *
 * Our draw runs on our own GX2ContextState; the game's state (tracked by a GX2SetContextState hook) is put back
 * afterwards. Without a known game state the stream falls back to the plain copy.
 * ------------------------------------------------------------------------------------------------------------- */
static const uint32_t s_gs_vs_code[] = {0x00000000, 0x09800000, 0x0000A03C, 0x94000688, 0x00014000, 0x14200688};
static const uint32_t s_gs_ps_code[] = {
    0x00000010, 0x80800000, 0x00000000, 0x94200688, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0,          0,          0,          0,          0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x00000010, 0xF00D1000, 0x68800000, 0x00000000};

/* Debug (v0.7.1): pixel shader without the texture fetch, exporting the interpolated UV as the color. */
static const uint32_t s_gs_ps_notex_code[] = {0x00000000, 0x94200688};

static GX2ContextState *volatile s_game_ctx; /* the game's current context state (hook) */
static volatile bool s_gs_own_ctx;           /* our own GX2SetContextState calls are not the game's */
static struct {
    bool ready, failed;
    GX2ContextState *ctx;
    GX2VertexShader vs;
    GX2PixelShader ps, ps_notex;
    GX2FetchShader fs;
    GX2Sampler sampler;
    float *verts;
    uint32_t draws;
} s_gs;

static void swap_words(void *dst, const uint32_t *src, uint32_t bytes) {
    uint32_t *d = dst;
    for (uint32_t i = 0; i < bytes / 4u; i++) d[i] = __builtin_bswap32(src[i]);
}

static bool gs_init(void) {
    if (s_gs.ready) return true;
    if (s_gs.failed) return false;
    s_gs.failed = true;
    void *vsp = mem2_alloc(sizeof(s_gs_vs_code), GX2_SHADER_PROGRAM_ALIGNMENT);
    void *psp = mem2_alloc(sizeof(s_gs_ps_code), GX2_SHADER_PROGRAM_ALIGNMENT);
    void *psn = mem2_alloc(sizeof(s_gs_ps_notex_code), GX2_SHADER_PROGRAM_ALIGNMENT);
    uint32_t fs_size = GX2CalcFetchShaderSizeEx(2, GX2_FETCH_SHADER_TESSELLATION_NONE, GX2_TESSELLATION_MODE_DISCRETE);
    void *fsp   = mem2_alloc(fs_size, GX2_SHADER_PROGRAM_ALIGNMENT);
    s_gs.verts  = mem2_alloc(16 * sizeof(float), GX2_VERTEX_BUFFER_ALIGNMENT);
    s_gs.ctx    = mem2_alloc(sizeof(GX2ContextState), GX2_CONTEXT_STATE_ALIGNMENT);
    if (!vsp || !psp || !psn || !fsp || !s_gs.verts || !s_gs.ctx) {
        wr_log("gpu downscale: alloc failed");
        return false;
    }
    /* Shader programs are stored little-endian (each 32-bit word byte-swapped), like compiled .gsh programs:
     * libgui's Texture2DShader starts with 0x00008009, our CALL_FS 0x09800000 swapped. v0.7.0 stored them
     * as-is, so the GPU ran garbage and hung for ~2 s per draw. */
    swap_words(vsp, s_gs_vs_code, sizeof(s_gs_vs_code));
    swap_words(psp, s_gs_ps_code, sizeof(s_gs_ps_code));
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, vsp, sizeof(s_gs_vs_code));
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, psp, sizeof(s_gs_ps_code));
    swap_words(psn, s_gs_ps_notex_code, sizeof(s_gs_ps_notex_code));
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, psn, sizeof(s_gs_ps_notex_code));

    memset(&s_gs.vs, 0, sizeof(s_gs.vs));
    s_gs.vs.regs.sq_pgm_resources_vs = 3u | (1u << 8); /* 3 GPRs, stack 1 */
    s_gs.vs.regs.spi_vs_out_config   = 0;              /* one parameter export */
    s_gs.vs.regs.num_spi_vs_out_id   = 1;
    for (int i = 0; i < 10; i++) s_gs.vs.regs.spi_vs_out_id[i] = 0xFFFFFFFFu;
    s_gs.vs.regs.spi_vs_out_id[0]      = 0xFFFFFF00u; /* PARAM0 = semantic 0 */
    s_gs.vs.regs.sq_vtx_semantic_clear = 0xFFFFFFFCu;
    s_gs.vs.regs.num_sq_vtx_semantic   = 2;
    for (int i = 0; i < 32; i++) s_gs.vs.regs.sq_vtx_semantic[i] = 0xFFu;
    s_gs.vs.regs.sq_vtx_semantic[0]          = 0;
    s_gs.vs.regs.sq_vtx_semantic[1]          = 1;
    s_gs.vs.regs.vgt_vertex_reuse_block_cntl = 14;
    s_gs.vs.regs.vgt_hos_reuse_depth         = 16;
    s_gs.vs.size                             = sizeof(s_gs_vs_code);
    s_gs.vs.program                          = vsp;
    s_gs.vs.mode                             = GX2_SHADER_MODE_UNIFORM_REGISTER;

    memset(&s_gs.ps, 0, sizeof(s_gs.ps));
    s_gs.ps.regs.sq_pgm_resources_ps   = 1u;           /* 1 GPR */
    s_gs.ps.regs.sq_pgm_exports_ps     = 2u;           /* one color export */
    s_gs.ps.regs.spi_ps_in_control_0   = 1u | (1u << 28); /* 1 interpolant, perspective gradients */
    s_gs.ps.regs.num_spi_ps_input_cntl = 1;
    s_gs.ps.regs.spi_ps_input_cntls[0] = 0x100u;       /* semantic 0, default (0,0,0,1) */
    s_gs.ps.regs.cb_shader_mask        = 0xFu;         /* RT0 RGBA */
    s_gs.ps.regs.cb_shader_control     = 1u;           /* RT0 enabled */
    s_gs.ps.regs.db_shader_control     = 0x10u;        /* early Z then late Z (no depth buffer anyway) */
    s_gs.ps.size                       = sizeof(s_gs_ps_code);
    s_gs.ps.program                    = psp;
    s_gs.ps.mode                       = GX2_SHADER_MODE_UNIFORM_REGISTER;
    s_gs.ps_notex                      = s_gs.ps;
    s_gs.ps_notex.size                 = sizeof(s_gs_ps_notex_code);
    s_gs.ps_notex.program              = psn;

    GX2AttribStream attribs[2];
    memset(attribs, 0, sizeof(attribs));
    for (uint32_t i = 0; i < 2; i++) {
        attribs[i].location   = i;
        attribs[i].buffer     = 0;
        attribs[i].offset     = i * 8u;
        attribs[i].format     = GX2_ATTRIB_FORMAT_FLOAT_32_32;
        attribs[i].type       = GX2_ATTRIB_INDEX_PER_VERTEX;
        attribs[i].mask       = GX2_SEL_MASK(GX2_SQ_SEL_X, GX2_SQ_SEL_Y, GX2_SQ_SEL_0, GX2_SQ_SEL_1);
        attribs[i].endianSwap = GX2_ENDIAN_SWAP_DEFAULT;
    }
    GX2InitFetchShaderEx(&s_gs.fs, fsp, 2, attribs, GX2_FETCH_SHADER_TESSELLATION_NONE,
                         GX2_TESSELLATION_MODE_DISCRETE);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_SHADER, fsp, fs_size);

    /* Full-screen quad: x, y (clip space), u, v. Top-left first; v = 0 is the top of the image. */
    static const float quad[16] = {-1, 1, 0, 0, 1, 1, 1, 0, 1, -1, 1, 1, -1, -1, 0, 1};
    memcpy(s_gs.verts, quad, sizeof(quad));
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU_ATTRIBUTE_BUFFER, s_gs.verts, sizeof(quad));

    GX2InitSampler(&s_gs.sampler, GX2_TEX_CLAMP_MODE_CLAMP, GX2_TEX_XY_FILTER_MODE_LINEAR);

    s_gs_own_ctx = true;
    GX2SetupContextStateEx(s_gs.ctx, TRUE); /* also makes it current: hand the GPU back to the game's state */
    if (s_game_ctx) GX2SetContextState(s_game_ctx);
    s_gs_own_ctx = false;
    s_gs.failed  = false;
    s_gs.ready   = true;
    wr_log("gpu downscale: ready (fetch shader %u B)", fs_size);
    return true;
}

/* Draws `src` scaled into `dst` (a buffer set up by ensure_stream with st->gpu). Returns false to fall back. */
static bool gs_draw(const GX2ColorBuffer *src, copy_buf_t *dst, bool bgr) {
    GX2ContextState *game = s_game_ctx;
    if (!s_gs.ready || !game) return false;
    GX2Texture tex;
    memset(&tex, 0, sizeof(tex));
    tex.surface           = src->surface;
    tex.surface.use       = GX2_SURFACE_USE_TEXTURE;
    tex.viewFirstMip      = src->viewMip;
    tex.viewNumMips       = 1;
    tex.viewFirstSlice    = src->viewFirstSlice;
    tex.viewNumSlices     = 1;
    tex.compMap           = bgr ? GX2_COMP_MAP(GX2_SQ_SEL_B, GX2_SQ_SEL_G, GX2_SQ_SEL_R, GX2_SQ_SEL_A)
                                : GX2_COMP_MAP(GX2_SQ_SEL_R, GX2_SQ_SEL_G, GX2_SQ_SEL_B, GX2_SQ_SEL_A);
    GX2InitTextureRegs(&tex);
    GX2Invalidate(GX2_INVALIDATE_MODE_TEXTURE, src->surface.image, src->surface.imageSize);

    uint32_t test = s_dbg_stage;
    s_gs_own_ctx  = true;
    GX2SetContextState(s_gs.ctx);
    if (test == 4u) { /* state switch only */
        GX2SetContextState(game);
        s_gs_own_ctx = false;
        return true;
    }
    GX2SetColorBuffer(&dst->cb, GX2_RENDER_TARGET_0);
    GX2SetViewport(0, 0, (float) dst->surf.width, (float) dst->surf.height, 0.0f, 1.0f);
    GX2SetScissor(0, 0, dst->surf.width, dst->surf.height);
    GX2SetDepthOnlyControl(FALSE, FALSE, GX2_COMPARE_FUNC_ALWAYS);
    GX2SetColorControl(GX2_LOGIC_OP_COPY, 0, FALSE, TRUE);
    GX2SetTargetChannelMasks(GX2_CHANNEL_MASK_RGBA, 0, 0, 0, 0, 0, 0, 0);
    GX2SetCullOnlyControl(GX2_FRONT_FACE_CCW, FALSE, FALSE);
    GX2SetShaderMode(GX2_SHADER_MODE_UNIFORM_REGISTER);
    GX2SetFetchShader(&s_gs.fs);
    GX2SetVertexShader(&s_gs.vs);
    GX2SetPixelShader(test == 5u ? &s_gs.ps_notex : &s_gs.ps);
    GX2SetPixelTexture(&tex, 0);
    GX2SetPixelSampler(&s_gs.sampler, 0);
    GX2SetAttribBuffer(0, 16 * sizeof(float), 4 * sizeof(float), s_gs.verts);
    GX2DrawEx(GX2_PRIMITIVE_MODE_QUADS, 4, 0, 1);
    GX2Invalidate(GX2_INVALIDATE_MODE_COLOR_BUFFER, dst->surf.image, dst->surf.imageSize); /* flush to memory */
    GX2SetContextState(game);
    s_gs_own_ctx = false;
    s_gs.draws++;
    if (s_gs.draws <= 3u) wr_log("gpu downscale: draw %u test=%u %ux%u fmt=0x%X", s_gs.draws, test, dst->surf.width,
                                 dst->surf.height, (unsigned) dst->surf.format);
    return true;
}

static bool ensure_stream(uint32_t idx, const GX2Surface *src) {
    stream_t *st = &s_streams[idx];
    if (st->ready) return src->width == st->src_w && src->height == st->src_h && src->format == st->src_fmt;
    if (st->failed) return false;
    st->failed = true;
    if (!format_supported(src->format) || src->aa != GX2_AA_MODE1X || src->width < 64 || src->height < 64) {
        wr_log("%s unsupported fmt=0x%X aa=%d %ux%u", s_stream_name[idx], (unsigned) src->format, (int) src->aa,
               src->width, src->height);
        return false;
    }
    st->src_w   = src->width;
    st->src_h   = src->height;
    st->src_fmt = src->format;
    st->step    = (st->src_w + WR_MAX_W - 1u) / WR_MAX_W;
    st->out_w   = st->src_w / st->step;
    st->out_h   = st->src_h / st->step;
    while (st->out_w * st->out_h > 640u * 360u) {
        st->step++;
        st->out_w = st->src_w / st->step;
        st->out_h = st->src_h / st->step;
    }
    if (s_res_active) { /* v0.8.0 High: TV up to 960 wide, GamePad up to 640, same aspect (any scale factor) */
        uint32_t cap = idx == 0 ? 960u : 640u;
        st->out_w    = st->src_w < cap ? st->src_w : cap;
        st->out_h    = st->src_h * st->out_w / st->src_w;
        while (st->out_w * st->out_h > s_max_pixels) {
            st->out_w -= 16u;
            st->out_h = st->src_h * st->out_w / st->src_w;
        }
    }
    st->out_w &= ~1u; /* H.264 4:2:0 needs even sizes (854x480 GamePad / 2 = 427) */
    st->out_h &= ~1u;
    uint32_t total = 0;
    uint32_t nbufs = st->nbufs ? st->nbufs : 2u;
    st->gpu        = s_dbg_stage != 3u && s_game_ctx && gs_init();
    st->bgr        = st->gpu && s_cfg_quality == 2u && s_dbg_stage != 6u;
    for (uint32_t k = 0; k < 2; k++) {
        GX2Surface *l = &st->bufs[k].surf;
        memset(&st->bufs[k], 0, sizeof(st->bufs[k]));
        if (k >= nbufs) {
            st->bufs[k].state = BUF_UNUSED;
            continue;
        }
        l->dim       = GX2_SURFACE_DIM_TEXTURE_2D;
        l->width     = st->gpu ? st->out_w : src->width;
        l->height    = st->gpu ? st->out_h : src->height;
        l->depth     = 1;
        l->mipLevels = 1;
        l->format    = st->gpu && s_dbg_stage == 6u ? GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8 : src->format;
        if (st->bgr) /* linear 10-bit and sRGB sources: the target's sRGB encode does the gamma on the GPU */
            l->format = src->format == GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8 ? GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8
                                                                         : GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8;
        l->aa        = GX2_AA_MODE1X;
        l->use       = st->gpu ? (GX2SurfaceUse) (GX2_SURFACE_USE_TEXTURE | GX2_SURFACE_USE_COLOR_BUFFER)
                               : GX2_SURFACE_USE_TEXTURE;
        l->tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
        GX2CalcSurfaceSizeAndAlignment(l);
        l->image = mem2_alloc(l->imageSize, l->alignment);
        if (st->gpu && l->image) {
            GX2ColorBuffer *cb = &st->bufs[k].cb;
            memset(cb, 0, sizeof(*cb));
            cb->surface       = *l;
            cb->viewNumSlices = 1;
            GX2InitColorBufferRegs(cb);
        }
        total += l->imageSize;
        if (!l->image) {
            wr_log("%s copy buffer alloc failed (%u B)", s_stream_name[idx], l->imageSize);
            return false;
        }
    }
    wr_log("%s ready src=%ux%u fmt=0x%X out=%ux%u step=%u bytes=%u gpu_downscale=%d fast_8bit=%d", s_stream_name[idx],
           st->src_w, st->src_h, st->src_fmt, st->out_w, st->out_h, st->step, total, st->gpu, st->bgr);
    st->failed = false;
    st->ready  = true;
    return true;
}

/* v0.6.8: 10-bit scan buffers (R10G10B10A2: Mario Kart 8, SM3DW) hold linear light; the console's video output
 * gamma-encodes them. Linear 10-bit -> sRGB 8-bit, so recordings match the TV (captures were dim before). */
static const uint8_t s_lin2srgb[1024] = {
    0, 3, 6, 10, 13, 15, 18, 20, 22, 23, 25, 27, 28, 30, 31, 32, 34, 35, 36, 37, 38, 39, 40, 41,
    42, 43, 44, 45, 46, 47, 48, 49, 49, 50, 51, 52, 53, 53, 54, 55, 56, 56, 57, 58, 58, 59, 60, 61,
    61, 62, 62, 63, 64, 64, 65, 66, 66, 67, 67, 68, 68, 69, 70, 70, 71, 71, 72, 72, 73, 73, 74, 74,
    75, 76, 76, 77, 77, 78, 78, 79, 79, 79, 80, 80, 81, 81, 82, 82, 83, 83, 84, 84, 85, 85, 85, 86,
    86, 87, 87, 88, 88, 88, 89, 89, 90, 90, 91, 91, 91, 92, 92, 93, 93, 93, 94, 94, 95, 95, 95, 96,
    96, 97, 97, 97, 98, 98, 98, 99, 99, 99, 100, 100, 101, 101, 101, 102, 102, 102, 103, 103, 103, 104, 104, 104,
    105, 105, 106, 106, 106, 107, 107, 107, 108, 108, 108, 109, 109, 109, 110, 110, 110, 110, 111, 111, 111, 112, 112, 112,
    113, 113, 113, 114, 114, 114, 115, 115, 115, 115, 116, 116, 116, 117, 117, 117, 118, 118, 118, 118, 119, 119, 119, 120,
    120, 120, 121, 121, 121, 121, 122, 122, 122, 123, 123, 123, 123, 124, 124, 124, 125, 125, 125, 125, 126, 126, 126, 126,
    127, 127, 127, 128, 128, 128, 128, 129, 129, 129, 129, 130, 130, 130, 130, 131, 131, 131, 131, 132, 132, 132, 133, 133,
    133, 133, 134, 134, 134, 134, 135, 135, 135, 135, 136, 136, 136, 136, 137, 137, 137, 137, 138, 138, 138, 138, 138, 139,
    139, 139, 139, 140, 140, 140, 140, 141, 141, 141, 141, 142, 142, 142, 142, 143, 143, 143, 143, 143, 144, 144, 144, 144,
    145, 145, 145, 145, 146, 146, 146, 146, 146, 147, 147, 147, 147, 148, 148, 148, 148, 148, 149, 149, 149, 149, 150, 150,
    150, 150, 150, 151, 151, 151, 151, 152, 152, 152, 152, 152, 153, 153, 153, 153, 153, 154, 154, 154, 154, 155, 155, 155,
    155, 155, 156, 156, 156, 156, 156, 157, 157, 157, 157, 157, 158, 158, 158, 158, 158, 159, 159, 159, 159, 159, 160, 160,
    160, 160, 160, 161, 161, 161, 161, 161, 162, 162, 162, 162, 162, 163, 163, 163, 163, 163, 164, 164, 164, 164, 164, 165,
    165, 165, 165, 165, 166, 166, 166, 166, 166, 167, 167, 167, 167, 167, 168, 168, 168, 168, 168, 168, 169, 169, 169, 169,
    169, 170, 170, 170, 170, 170, 171, 171, 171, 171, 171, 171, 172, 172, 172, 172, 172, 173, 173, 173, 173, 173, 173, 174,
    174, 174, 174, 174, 175, 175, 175, 175, 175, 175, 176, 176, 176, 176, 176, 177, 177, 177, 177, 177, 177, 178, 178, 178,
    178, 178, 178, 179, 179, 179, 179, 179, 179, 180, 180, 180, 180, 180, 181, 181, 181, 181, 181, 181, 182, 182, 182, 182,
    182, 182, 183, 183, 183, 183, 183, 183, 184, 184, 184, 184, 184, 184, 185, 185, 185, 185, 185, 185, 186, 186, 186, 186,
    186, 186, 187, 187, 187, 187, 187, 187, 188, 188, 188, 188, 188, 188, 189, 189, 189, 189, 189, 189, 190, 190, 190, 190,
    190, 190, 191, 191, 191, 191, 191, 191, 191, 192, 192, 192, 192, 192, 192, 193, 193, 193, 193, 193, 193, 194, 194, 194,
    194, 194, 194, 194, 195, 195, 195, 195, 195, 195, 196, 196, 196, 196, 196, 196, 197, 197, 197, 197, 197, 197, 197, 198,
    198, 198, 198, 198, 198, 199, 199, 199, 199, 199, 199, 199, 200, 200, 200, 200, 200, 200, 200, 201, 201, 201, 201, 201,
    201, 202, 202, 202, 202, 202, 202, 202, 203, 203, 203, 203, 203, 203, 203, 204, 204, 204, 204, 204, 204, 204, 205, 205,
    205, 205, 205, 205, 206, 206, 206, 206, 206, 206, 206, 207, 207, 207, 207, 207, 207, 207, 208, 208, 208, 208, 208, 208,
    208, 209, 209, 209, 209, 209, 209, 209, 210, 210, 210, 210, 210, 210, 210, 211, 211, 211, 211, 211, 211, 211, 212, 212,
    212, 212, 212, 212, 212, 212, 213, 213, 213, 213, 213, 213, 213, 214, 214, 214, 214, 214, 214, 214, 215, 215, 215, 215,
    215, 215, 215, 216, 216, 216, 216, 216, 216, 216, 216, 217, 217, 217, 217, 217, 217, 217, 218, 218, 218, 218, 218, 218,
    218, 219, 219, 219, 219, 219, 219, 219, 219, 220, 220, 220, 220, 220, 220, 220, 221, 221, 221, 221, 221, 221, 221, 221,
    222, 222, 222, 222, 222, 222, 222, 222, 223, 223, 223, 223, 223, 223, 223, 224, 224, 224, 224, 224, 224, 224, 224, 225,
    225, 225, 225, 225, 225, 225, 225, 226, 226, 226, 226, 226, 226, 226, 227, 227, 227, 227, 227, 227, 227, 227, 228, 228,
    228, 228, 228, 228, 228, 228, 229, 229, 229, 229, 229, 229, 229, 229, 230, 230, 230, 230, 230, 230, 230, 230, 231, 231,
    231, 231, 231, 231, 231, 231, 232, 232, 232, 232, 232, 232, 232, 232, 233, 233, 233, 233, 233, 233, 233, 233, 234, 234,
    234, 234, 234, 234, 234, 234, 235, 235, 235, 235, 235, 235, 235, 235, 236, 236, 236, 236, 236, 236, 236, 236, 236, 237,
    237, 237, 237, 237, 237, 237, 237, 238, 238, 238, 238, 238, 238, 238, 238, 239, 239, 239, 239, 239, 239, 239, 239, 239,
    240, 240, 240, 240, 240, 240, 240, 240, 241, 241, 241, 241, 241, 241, 241, 241, 241, 242, 242, 242, 242, 242, 242, 242,
    242, 243, 243, 243, 243, 243, 243, 243, 243, 243, 244, 244, 244, 244, 244, 244, 244, 244, 245, 245, 245, 245, 245, 245,
    245, 245, 245, 246, 246, 246, 246, 246, 246, 246, 246, 246, 247, 247, 247, 247, 247, 247, 247, 247, 248, 248, 248, 248,
    248, 248, 248, 248, 248, 249, 249, 249, 249, 249, 249, 249, 249, 249, 250, 250, 250, 250, 250, 250, 250, 250, 250, 251,
    251, 251, 251, 251, 251, 251, 251, 251, 252, 252, 252, 252, 252, 252, 252, 252, 252, 253, 253, 253, 253, 253, 253, 253,
    253, 253, 254, 254, 254, 254, 254, 254, 254, 254, 254, 255, 255, 255, 255, 255};

/* Encoder: point-sample by s_step, convert to RGB565. GPU surfaces are little-endian in memory. */
static void downscale(const stream_t *st, const GX2Surface *lin, uint16_t *dst, uint16_t mask) {
    const uint32_t *src = (const uint32_t *) lin->image;
    /* v0.8.0: any scale factor (High is 1280 -> 960): source x = x * width / out_w, in 16.16 fixed point. GPU
     * buffers are already out_w wide (1:1); HOME's full-size copies and the CPU fallback are scaled here. */
    uint32_t fx         = (lin->width << 16) / st->out_w, fy = (lin->height << 16) / st->out_h;
    uint32_t step       = fx == 0x10000u ? 1u : 2u; /* only used to recognize the GPU's own buffers below */
    bool ten_bit        = lin->format == GX2_SURFACE_FORMAT_UNORM_R10_G10_B10_A2;
    bool bgr            = st->bgr && step == 1u && lin->width == st->out_w; /* not HOME's full-size copies */
    for (uint32_t y = 0; y < st->out_h; y++) {
        const uint32_t *row = src + (size_t) ((y * fy) >> 16) * lin->pitch;
        DCInvalidateRange((void *) row, lin->width * 4u); /* only the rows we sample */
        for (uint32_t x = 0; x < st->out_w; x++) {
            uint32_t v = __builtin_bswap32(row[(x * fx) >> 16]);
            uint32_t r5, g6, b5;
            if (ten_bit) { /* R bits 0-9, G 10-19, B 20-29 */
                r5 = s_lin2srgb[v & 0x3FFu] >> 3;
                g6 = s_lin2srgb[(v >> 10) & 0x3FFu] >> 2;
                b5 = s_lin2srgb[(v >> 20) & 0x3FFu] >> 3;
            } else { /* RGBA8: R bits 0-7, G 8-15, B 16-23 */
                r5 = ((bgr ? v >> 16 : v) & 0xFFu) >> 3;
                g6 = ((v >> 8) & 0xFFu) >> 2;
                b5 = ((bgr ? v : v >> 16) & 0xFFu) >> 3;
            }
            *dst++ = mask & (uint16_t) (r5 << 11 | g6 << 5 | b5);
        }
    }
}

/* ---------------------------------------------------------------------------------------------------------------
 * HOME Menu frames (v0.5.1). While HOME is open the game is in the background, but its encoder and writer threads
 * keep running, and plugin memory is shared between processes (v0.5.0 probe). The HOME Menu process (UPID 5) runs our
 * GX2 hooks: it GPU-copies its own TV/GamePad image into buffers from its own heap, downscales on its CPU into an
 * xframe here, and the game's encoders pick that up as a normal frame of the same recording.
 * ------------------------------------------------------------------------------------------------------------- */
typedef struct {
    volatile uint32_t state; /* 0 free, 1 filled by HOME, waiting for the encoder */
    uint32_t w, h;
    OSTime captured_at;
    uint16_t pix[WR_MAX_PIXELS];
} xframe_t;
static xframe_t s_xf[2]; /* one per screen, ~450 KB each, in plugin memory (visible from both processes) */
static volatile uint32_t s_xf_done[2], s_xf_dropped[2];

static void encode_xframe(uint32_t idx, xframe_t *xf) {
    const stream_t *st = &s_streams[idx];
    OSLockMutex(&s_ring_mutex);
    ring_slot_t *slot = &s_ring[s_enc_slot];
    bool claimed      = slot->state == 0 && xf->w == st->out_w && xf->h == st->out_h;
    if (claimed) {
        slot->state = 2;
        s_enc_slot  = (s_enc_slot + 1u) % WR_RING_SLOTS;
    }
    OSUnlockMutex(&s_ring_mutex);
    if (!claimed) {
        s_xf_dropped[idx]++;
        __atomic_store_n(&xf->state, 0u, __ATOMIC_RELEASE);
        return;
    }
    size_t n = codec_q565_encode((const uint8_t *) xf->pix, xf->h, xf->w, xf->w * 2u, slot->data + 32, WR_RING_CAP);
    slot->seq      = __atomic_add_fetch(&s_encoded, 1u, __ATOMIC_RELAXED);
    slot->time_us  = (uint32_t) OSTicksToMicroseconds(xf->captured_at - s_rec_start);
    slot->flags    = 1u | (1u << 8) | (idx << 16);
    slot->size     = (uint32_t) n;
    slot->pad_hold = 0;
    __atomic_store_n(&slot->state, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&xf->state, 0u, __ATOMIC_RELEASE);
    s_xf_done[idx]++;
}

/* Per-screen encoder timing (wall clock, us): downscale/convert vs compress, and frames taken by the other core. */
static volatile uint32_t s_enc_claim[2];
static uint32_t s_ds_us[2], s_cx_us[2], s_enc_n[2], s_enc_stolen[2];

static int encoder_main(int argc, void *argv) {
    (void) argv;
    uint32_t own = (uint32_t) argc; /* 0 TV (core 0), 1 GamePad (core 2) */
    while (!s_stop_threads) {
        /* HOME Menu frames: either encoder takes either screen's frame (v0.5.1: the TV encoder on core 0 encoded one
         * HOME frame and then stalled while the game was in the background; the core-2 encoder kept going). */
        bool did = false;
        for (uint32_t k = 0; k < 2 && !did; k++) {
            uint32_t one = 1u;
            if (__atomic_compare_exchange_n(&s_xf[k].state, &one, 3u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                encode_xframe(k, &s_xf[k]);
                did = true;
            }
        }
        if (did) continue;
        /* v0.7.4: either encoder takes either screen's frame, its own first. In busy games the game keeps core 0
         * so busy that the TV encoder there fell behind (MK8 200cc: ~1/3 of TV frames skipped) while the core-2
         * encoder sat idle. */
        uint32_t idx = 2u;
        for (uint32_t k = 0; k < 2 && idx == 2u; k++) {
            uint32_t j = k == 0 ? own : own ^ 1u, zero = 0u;
            if (__atomic_load_n(&s_enc_busy[j], __ATOMIC_ACQUIRE) &&
                __atomic_compare_exchange_n(&s_enc_claim[j], &zero, 1u, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                idx = j;
            }
        }
        if (idx == 2u) {
            OSSleepTicks(OSMillisecondsToTicks(2));
            continue;
        }
        if (idx != own) s_enc_stolen[idx]++;
        /* Claim the next ring slot (state 2 = being filled) so the writer keeps file order. */
        OSLockMutex(&s_ring_mutex);
        ring_slot_t *slot = &s_ring[s_enc_slot];
        bool claimed      = slot->state == 0;
        if (claimed) {
            slot->state = 2;
            s_enc_slot  = (s_enc_slot + 1u) % WR_RING_SLOTS;
        }
        OSUnlockMutex(&s_ring_mutex);
        if (!claimed) {
            __atomic_add_fetch(&s_drop_ring, 1u, __ATOMIC_RELAXED);
        } else {
            OSTime t0          = OSGetTime();
            uint32_t codec     = s_enc_codec[idx];
            const stream_t *st = &s_streams[idx];
            uint32_t stage = s_dbg_stage == 1u || s_dbg_stage == 2u ? s_dbg_stage : 0u; /* speed tests only */
            const GX2Surface *gsurf = &st->bufs[s_enc_buf[idx]].surf;
            bool direct = codec == 3u && st->bgr && !stage && gsurf->width == st->out_w;
            if (stage != 1u && !direct) {
                downscale(st, gsurf, s_frame[idx], codec == 2u ? (uint16_t) 0xF7DEu : (uint16_t) 0xFFFFu);
            }
            OSTime t1 = OSGetTime();
            size_t n = 0;
            if (stage) {
            } else if (direct) {
                /* v0.7.5: c420 straight from the GPU's 8-bit output, no conversion pass. Its 8-bit reader takes
                 * bytes B, G, R from offsets 1-3 of each pixel; our buffer holds B, G, R, A at 0-3 (red/blue swapped
                 * by the draw), so start one byte early. It only ever reads offsets >= 1 from that pointer. */
                DCInvalidateRange(gsurf->image, gsurf->imageSize);
                if (st->out_w * st->out_h <= s_ring_cap)
                n = codec_c420_encode_888((const uint8_t *) gsurf->image - 1, st->out_h, st->out_w,
                                          gsurf->pitch * 4u, 4u, slot->data + 32);
                uint32_t *o = (uint32_t *) (slot->data + 32);
                for (uint32_t i = 0; i < n / 4u; i++) o[i] = __builtin_bswap32(o[i]);
            } else if (codec == 3u) {
                /* v0.7.3 "Fast": c420 (the 3DS project's 4:2:0 codec, ~8x faster than q565, 1 byte/pixel, ~30 dB).
                 * It reads pixel pairs as little-endian 32-bit words and writes little-endian words: swap each
                 * pair's halves going in (big-endian CPU) and byte-swap the words coming out. Image rows play the
                 * role of the 3DS's columns. */
                uint32_t *w32 = (uint32_t *) s_frame[idx];
                uint32_t pairs = st->out_w * st->out_h / 2u;
                for (uint32_t i = 0; i < pairs; i++) w32[i] = (w32[i] << 16) | (w32[i] >> 16);
                if (st->out_w * st->out_h <= s_ring_cap) {
                    n = codec_c420_encode((const uint8_t *) s_frame[idx], st->out_h, st->out_w, st->out_w * 2u,
                                          slot->data + 32);
                    uint32_t *o = (uint32_t *) (slot->data + 32);
                    for (uint32_t i = 0; i < n / 4u; i++) o[i] = __builtin_bswap32(o[i]);
                }
            } else {
                n = codec_q565_encode((const uint8_t *) s_frame[idx], st->out_h, st->out_w, st->out_w * 2u,
                                      slot->data + 32, WR_RING_CAP);
            }
            /* A too-big frame still occupies its slot (size 0) so the writer's order stays intact; it is skipped. */
            if (n == 0 && !stage) __atomic_add_fetch(&s_too_big, 1u, __ATOMIC_RELAXED);
            slot->seq     = __atomic_add_fetch(&s_encoded, 1u, __ATOMIC_RELAXED);
            slot->time_us = (uint32_t) OSTicksToMicroseconds(s_enc_time[idx] - s_rec_start);
            const copy_buf_t *src_buf = &st->bufs[s_enc_buf[idx]];
            slot->flags    = 1u | (codec << 8) | (idx << 16) | (s_cfg_buttons ? 1u << 24 : 0u);
            slot->pad_hold = src_buf->pad_hold;
            memcpy(slot->pad_sticks, src_buf->pad_sticks, 4);
            slot->size    = (uint32_t) n;
            OSTime t2 = OSGetTime();
            __atomic_add_fetch(&s_enc_us_sum, (uint32_t) OSTicksToMicroseconds(t2 - t0), __ATOMIC_RELAXED);
            s_ds_us[idx] += (uint32_t) OSTicksToMicroseconds(t1 - t0);
            s_cx_us[idx] += (uint32_t) OSTicksToMicroseconds(t2 - t1);
            s_enc_n[idx]++;
            __atomic_store_n(&slot->state, 1u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&s_enc_busy[idx], false, __ATOMIC_RELEASE);
        __atomic_store_n(&s_enc_claim[idx], 0u, __ATOMIC_RELEASE); /* after busy: never re-encode a finished frame */
    }
    return 0;
}

static bool fs_write(const uint8_t *p, uint32_t len) {
    while (len > 0) {
        uint32_t n  = len > WR_IO_CHUNK ? WR_IO_CHUNK : len;
        OSTime t0   = OSGetTime();
        int32_t got = FSWriteFile(s_fs_client, s_fs_block, (uint8_t *) p, 1, n, s_fs_file, 0, FS_ERROR_FLAG_ALL);
        s_fs_us += OSTicksToMicroseconds(OSGetTime() - t0);
        s_fs_bytes += n;
        if (got != (int32_t) n) {
            wr_log("write error %d", got);
            return false;
        }
        p += n;
        len -= n;
    }
    return true;
}

/* Append to the batching buffer; write out every full WR_IO_CHUNK. `final` also writes the remainder. */
static bool stage_write(const uint8_t *p, uint32_t len, bool final) {
    bool ok = true;
    while (len > 0) {
        uint32_t n = WR_STAGE_CAP - s_stage_len;
        if (n > len) n = len;
        memcpy(s_stage + s_stage_len, p, n);
        s_stage_len += n;
        p += n;
        len -= n;
        uint32_t full = (s_stage_len / WR_IO_CHUNK) * WR_IO_CHUNK;
        if (full) {
            ok = fs_write(s_stage, full) && ok;
            memmove(s_stage, s_stage + full, s_stage_len - full);
            s_stage_len -= full;
        }
    }
    if (final && s_stage_len) {
        ok = fs_write(s_stage, s_stage_len) && ok;
        s_stage_len = 0;
    }
    return ok;
}

static bool fs_ready(void) {
    if (s_fs_client) return true;
    FSClient *client  = mem2_alloc(sizeof(FSClient), 64);
    FSCmdBlock *block = mem2_alloc(sizeof(FSCmdBlock), 64);
    s_fs_small        = mem2_alloc(64, 64);
    if (!client || !block || !s_fs_small) return false;
    memset(client, 0, sizeof(FSClient));
    if (FSAddClient(client, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) return false;
    FSInitCmdBlock(block);
    FSMakeDir(client, block, WR_SD_DIR, FS_ERROR_FLAG_ALL);
    s_fs_client = client;
    s_fs_block  = block;
    return true;
}

/* Sustained write test (v0.1.7): v0.1.5's 8 MB runs reported 16 MB/s for 512 KB writes, but real recordings still
 * topped out near 5 MB/s, so measure long runs in 16 MB segments to see whether the card slows down over time. */
static uint32_t bench_sustained(uint8_t *buf, uint32_t chunk, uint32_t total) {
    FSFileHandle fh = 0;
    if (FSOpenFile(s_fs_client, s_fs_block, WR_SD_DIR "/bench.tmp", "w", &fh, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) {
        return 0;
    }
    const uint32_t seg = 16u * 1024u * 1024u;
    OSTime t0 = OSGetTime(), ts = t0;
    uint32_t written = 0, min_kbs = 0xFFFFFFFFu;
    bool ok = true;
    while (ok && written < total) {
        ok = FSWriteFile(s_fs_client, s_fs_block, buf, 1, chunk, fh, 0, FS_ERROR_FLAG_ALL) == (int32_t) chunk;
        written += chunk;
        if (written % seg == 0) {
            OSTime now  = OSGetTime();
            uint32_t ms = (uint32_t) (OSTicksToMicroseconds(now - ts) / 1000u);
            uint32_t kbs = ms ? seg / ms : 0u;
            if (kbs < min_kbs) min_kbs = kbs;
            wr_log("sd bench chunk=%uK segment_end=%uMB kbps=%u", chunk >> 10, written >> 20, kbs);
            ts = now;
        }
    }
    FSCloseFile(s_fs_client, s_fs_block, fh, FS_ERROR_FLAG_ALL);
    FSRemove(s_fs_client, s_fs_block, WR_SD_DIR "/bench.tmp", FS_ERROR_FLAG_ALL);
    uint32_t ms  = (uint32_t) (OSTicksToMicroseconds(OSGetTime() - t0) / 1000u);
    uint32_t avg = ms ? (uint32_t) ((uint64_t) written / ms) : 0u;
    wr_log("sd bench chunk=%uK total=%uMB ok=%d avg_kbps=%u min_segment_kbps=%u", chunk >> 10, written >> 20,
           ok ? 1 : 0, avg, min_kbs);
    return ok ? avg : 0;
}

static void run_sd_bench(void) {
    uint8_t *buf = mem2_alloc(512u * 1024u, 256);
    if (!buf) {
        notify("wiiu-recorder: SD test needs more memory than this game has free");
        return;
    }
    memset(buf, 0xA5, 512u * 1024u);
    uint32_t big   = bench_sustained(buf, 512u * 1024u, 128u * 1024u * 1024u);
    uint32_t small = bench_sustained(buf, 128u * 1024u, 64u * 1024u * 1024u);
    MEMFreeToExpHeap(MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2), buf);
    notify("wiiu-recorder: SD sustained %u.%u MB/s (512K), %u.%u MB/s (128K)", big / 1024u,
           (big % 1024u) * 10u / 1024u, small / 1024u, (small % 1024u) * 10u / 1024u);
}

/* Write and delete WR_WARMUP_BYTES so the card is past its slow start (see WR_WARMUP_BYTES). Once per process. */
static void sd_warmup(void) {
    if (s_warmed_up || !fs_ready()) return;
    uint8_t *buf = mem2_alloc(WR_IO_CHUNK, 64);
    if (!buf) return;
    OSTime w0       = OSGetTime();
    FSFileHandle wf = 0;
    if (FSOpenFile(s_fs_client, s_fs_block, WR_SD_DIR "/warmup.tmp", "w", &wf, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
        for (uint32_t done = 0; done < WR_WARMUP_BYTES; done += WR_IO_CHUNK) {
            FSWriteFile(s_fs_client, s_fs_block, buf, 1, WR_IO_CHUNK, wf, 0, FS_ERROR_FLAG_ALL);
        }
        FSCloseFile(s_fs_client, s_fs_block, wf, FS_ERROR_FLAG_ALL);
        FSRemove(s_fs_client, s_fs_block, WR_SD_DIR "/warmup.tmp", FS_ERROR_FLAG_ALL);
    }
    MEMFreeToExpHeap(MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2), buf);
    s_warmed_up = true;
    wr_log("sd warmup ms=%u", (unsigned) (OSTicksToMicroseconds(OSGetTime() - w0) / 1000u));
}

/* ---------------------------------------------------------------------------------------------------------------
 * Writer (v0.3.0): everything is written as rolling 5 s segment files in WR_WORK_DIR. A "session" is a period of
 * continuous capture (a manual recording, Replay, or both). Segments are moved (FSRename: no copying, no extra SD
 * writes) into a folder when they are kept:
 *   - manual recording: every segment from the start to the stop -> <title>-<time>/part-NNNN.rwu
 *   - Replay save:      the newest segments covering the Replay length -> <title>-<time>-replay/part-NNNN.rwu
 * Segments nobody keeps are deleted once they are older than the Replay length.
 * Each segment is a complete .rwu (header, frames, END!); frame times are relative to the session start, so the
 * converter joins a folder's parts in order.
 * ------------------------------------------------------------------------------------------------------------- */
#define WR_WORK_DIR  WR_SD_DIR "/.work"
#define WR_SEG_US    5000000u
#define WR_MAX_SEGS  64u

typedef struct {
    uint32_t id, start_us, end_us;
    bool keep;
} seg_t;

static seg_t s_segs[WR_MAX_SEGS]; /* closed segments still in WR_WORK_DIR, oldest first */
static uint32_t s_seg_count = 0, s_seg_next_id = 1, s_seg_id = 0;
static bool s_seg_open = false, s_seg_keep = false;
static uint32_t s_seg_start_us = 0, s_seg_end_us = 0, s_seg_frames = 0;
static bool s_seg_has_frame = false;

/* writer requests (game thread sets, writer clears) and results */
static volatile bool s_keep_req = false, s_unkeep_req = false;
/* v0.3.6 kept recording until clip copies that read the recording finished (a 21 s recording came out 30 s). Now the
 * recording ends at the press; only moving its parts into the folder waits for those copies. */
static bool s_finish_pending = false;
static volatile bool s_keeping = false;         /* writer: segments are being kept for a manual recording */
static volatile bool s_keep_at_open = false;    /* the session starts with a manual recording */
static volatile uint32_t s_last_saved_us = 0;   /* length of the last kept clip / recording */
static volatile uint32_t s_last_saved_mb = 0;
static volatile int s_saved_event = 0;          /* 1 manual recording saved, 2 replay saved, -1 save failed */

static void seg_path(char *out, size_t n, uint32_t id) {
    snprintf(out, n, WR_WORK_DIR "/seg-%06u.rwu", id);
}

static bool seg_open(void) {
    char path[96];
    s_seg_id = s_seg_next_id++;
    seg_path(path, sizeof(path), s_seg_id);
    if (FSOpenFile(s_fs_client, s_fs_block, path, "w", &s_fs_file, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) {
        wr_log("open failed %s", path);
        return false;
    }
    uint8_t *h = s_fs_small;
    memset(h, 0, 64);
    memcpy(h, "RWU1", 4);
    put_be32(h + 4, 3);
    put_be32(h + 8, s_streams[0].wanted ? s_streams[0].out_w : 0);
    put_be32(h + 12, s_streams[0].wanted ? s_streams[0].out_h : 0);
    put_be32(h + 16, GX2_SURFACE_FORMAT_UNORM_R5_G6_B5);
    put_be32(h + 20, s_cfg_fps);
    put_be32(h + 24, s_streams[1].wanted ? s_streams[1].out_w : 0);
    put_be32(h + 28, s_streams[1].wanted ? s_streams[1].out_h : 0);
    s_stage_len = 0;
    s_seg_open       = true;
    s_seg_keep       = s_keeping;
    s_seg_has_frame  = false;
    s_seg_frames     = 0;
    return stage_write(h, 32, false);
}

static bool audio_flush_all(bool all);

static void seg_close(void) {
    if (!s_seg_open) return;
    while (audio_flush_all(true)) { /* audio up to now belongs to this part */
    }
    uint8_t *e = s_fs_small;
    memset(e, 0, 64);
    memcpy(e, "END!", 4);
    put_be32(e + 4, s_seg_frames);
    stage_write(e, 20, true);
    FSCloseFile(s_fs_client, s_fs_block, s_fs_file, FS_ERROR_FLAG_ALL);
    s_seg_open = false;
    char path[96];
    seg_path(path, sizeof(path), s_seg_id);
    if (!s_seg_has_frame) { /* nothing in it */
        FSRemove(s_fs_client, s_fs_block, path, FS_ERROR_FLAG_ALL);
        return;
    }
    if (s_seg_count == WR_MAX_SEGS) { /* should not happen; drop the oldest to stay bounded */
        seg_path(path, sizeof(path), s_segs[0].id);
        FSRemove(s_fs_client, s_fs_block, path, FS_ERROR_FLAG_ALL);
        memmove(s_segs, s_segs + 1, sizeof(seg_t) * (WR_MAX_SEGS - 1));
        s_seg_count--;
    }
    s_segs[s_seg_count++] = (seg_t) {s_seg_id, s_seg_start_us, s_seg_end_us, s_seg_keep};
}

/* Parts that already left WR_WORK_DIR (into a clip or recording folder) but may still be needed by a later
 * Replay save. v0.3.1 lost that history: a clip saved soon after another, or during a recording, came out short
 * (0:14 instead of 0:30). Such parts are now copied from where they went. */
typedef struct {
    uint32_t start_us, end_us;
    char path[144];
} moved_t;
#define WR_MAX_MOVED 48u
static moved_t s_moved[WR_MAX_MOVED];
static uint32_t s_moved_count = 0;

static void remember_moved(uint32_t start_us, uint32_t end_us, const char *path) {
    if (s_moved_count == WR_MAX_MOVED) {
        memmove(s_moved, s_moved + 1, sizeof(moved_t) * (WR_MAX_MOVED - 1));
        s_moved_count--;
    }
    moved_t *m  = &s_moved[s_moved_count++];
    m->start_us = start_us;
    m->end_us   = end_us;
    snprintf(m->path, sizeof(m->path), "%s", path);
}

/* Background copier (v0.3.3). v0.3.2 copied on the writer thread: a 140 MB copy took ~20 s and the writer could
 * not drain the ring meanwhile, so ~20 s of the running recording and Replay were lost. Copies now run on their
 * own thread with their own FS command block and buffer, and back off whenever the ring starts to fill. */
typedef struct {
    char from[144], to[144];
} copy_job_t;
#define WR_MAX_COPIES 64u
static copy_job_t s_copies[WR_MAX_COPIES];
static volatile uint32_t s_copy_head = 0, s_copy_tail = 0; /* writer appends at tail, copier takes from head */
static volatile uint32_t s_copy_bytes = 0;
/* Clip saves (v0.3.5): every save-combo press is a clip (presses within WR_CLIP_DEBOUNCE are one press). The game
 * thread queues requests with the press time; the writer saves them in order and posts results, which become
 * "ready" once that clip's background copies are done. No locks or timeouts: a clip that can't be completed says so,
 * and the next press always works. */
#define WR_CLIP_Q 8u
typedef struct {
    uint32_t press_us; /* session time of the press: the clip ends here */
    uint32_t note;     /* NotificationModuleHandle, 0 if none */
} clip_req_t;
typedef struct {
    uint32_t note, us, mb, copy_tail;
    int status; /* 2 saved, 3 saved partly, -1 nothing to save */
} clip_res_t;
static clip_req_t s_clip_req[WR_CLIP_Q];
static clip_res_t s_clip_res[WR_CLIP_Q];
static volatile uint32_t s_clip_req_head = 0, s_clip_req_tail = 0; /* game thread -> writer */
static volatile uint32_t s_clip_res_head = 0, s_clip_res_tail = 0; /* writer -> game thread */
static uint32_t s_clip_counter = 0;
static uint32_t s_last_clip_us = 0; /* writer: press time of the previous clip ("start after previous clip") */
/* Markers (v0.3.6): the save combo during a recording can add a MARK record (time of the press) to the recording;
 * the converter lists them and can cut clips around them later, with no extra SD writes on the console. */
static volatile uint32_t s_mark_q[8];
static volatile uint32_t s_mark_head = 0, s_mark_tail = 0;
static OSThread *s_copier = NULL;
static FSCmdBlock *s_copy_block = NULL;
static uint8_t *s_copy_buf = NULL;

static bool copies_pending(void) {
    return s_copy_head != s_copy_tail;
}

static bool queue_copy(const char *from, const char *to) {
    if (s_copy_tail - s_copy_head >= WR_MAX_COPIES) return false; /* full: skip (clip will be shorter) */
    copy_job_t *j = &s_copies[s_copy_tail % WR_MAX_COPIES];
    snprintf(j->from, sizeof(j->from), "%s", from);
    snprintf(j->to, sizeof(j->to), "%s", to);
    __atomic_add_fetch(&s_copy_tail, 1u, __ATOMIC_RELEASE);
    return true;
}

static void copy_one(const copy_job_t *j) {
    FSFileHandle in = 0, out = 0;
    if (FSOpenFile(s_fs_client, s_copy_block, j->from, "r", &in, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) return;
    if (FSOpenFile(s_fs_client, s_copy_block, j->to, "w", &out, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) {
        FSCloseFile(s_fs_client, s_copy_block, in, FS_ERROR_FLAG_ALL);
        return;
    }
    for (;;) {
        while (ring_used() > 3 && !s_stop_threads) OSSleepTicks(OSMillisecondsToTicks(5)); /* recording first */
        int32_t n = FSReadFile(s_fs_client, s_copy_block, s_copy_buf, 1, WR_IO_CHUNK, in, 0, FS_ERROR_FLAG_ALL);
        if (n <= 0) break;
        if (FSWriteFile(s_fs_client, s_copy_block, s_copy_buf, 1, (uint32_t) n, out, 0, FS_ERROR_FLAG_ALL) != n) break;
        s_copy_bytes += (uint32_t) n;
    }
    FSCloseFile(s_fs_client, s_copy_block, out, FS_ERROR_FLAG_ALL);
    FSCloseFile(s_fs_client, s_copy_block, in, FS_ERROR_FLAG_ALL);
}

static int copier_main(int argc, void *argv) {
    (void) argc;
    (void) argv;
    while (!s_stop_threads) {
        if (s_copy_head == s_copy_tail) {
            OSSleepTicks(OSMillisecondsToTicks(10));
            continue;
        }
        copy_one(&s_copies[s_copy_head % WR_MAX_COPIES]);
        __atomic_add_fetch(&s_copy_head, 1u, __ATOMIC_RELEASE);
    }
    return 0;
}

static void make_clip_dir(char *dir, size_t n, const char *suffix) {
    snprintf(dir, n, WR_SD_DIR "/%016llX-%08X%s", (unsigned long long) OSGetTitleID(),
             (unsigned) (OSTicksToSeconds(OSGetTime()) & 0xFFFFFFFFu), suffix);
    FSMakeDir(s_fs_client, s_fs_block, dir, FS_ERROR_FLAG_ALL);
}

/* Manual recording: move every kept segment into a new folder. Returns the covered length in microseconds. */
static uint32_t move_kept_segments(uint32_t *out_mb) {
    char dir[112], from[96], to[144];
    make_clip_dir(dir, sizeof(dir), "");
    uint32_t part = 0, first_us = 0, last_us = 0;
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < s_seg_count;) {
        seg_t *sg = &s_segs[i];
        if (!sg->keep) {
            i++;
            continue;
        }
        seg_path(from, sizeof(from), sg->id);
        snprintf(to, sizeof(to), "%s/part-%04u.rwu", dir, ++part);
        FSStat st;
        if (FSGetStat(s_fs_client, s_fs_block, from, &st, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) bytes += st.size;
        if (FSRename(s_fs_client, s_fs_block, from, to, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
            remember_moved(sg->start_us, sg->end_us, to);
        }
        if (part == 1) first_us = sg->start_us;
        last_us = sg->end_us;
        memmove(sg, sg + 1, sizeof(seg_t) * (s_seg_count - i - 1));
        s_seg_count--;
    }
    *out_mb = (uint32_t) (bytes >> 20);
    wr_log("recording: moved %u parts to %s", part, dir);
    return part ? last_us - first_us : 0;
}

/* Replay save: every part ending after `from_us`, in time order. Unkept parts in WR_WORK_DIR are moved (free);
 * parts held by a running recording, or already moved into an earlier clip/recording, are copied. */
static uint32_t save_replay_clip(uint32_t from_us, uint32_t to_us, uint32_t *out_mb, bool *partial,
                                 uint32_t *out_first_us) {
    char dir[112], from[144], to[144], suffix[24];
    snprintf(suffix, sizeof(suffix), "-replay%u", ++s_clip_counter); /* unique even for two clips in one second */
    make_clip_dir(dir, sizeof(dir), suffix);
    *partial = false;
    uint32_t part = 0, first_us = 0, last_us = 0, moved = 0, copied = 0;
    uint64_t bytes = 0, copied_bytes = 0;
    uint32_t cursor = from_us; /* parts are picked in start-time order across both lists */
    for (;;) {
        int pick_seg = -1, pick_moved = -1;
        uint32_t best = 0xFFFFFFFFu;
        for (uint32_t i = 0; i < s_seg_count; i++) {
            if (s_segs[i].end_us > cursor && s_segs[i].start_us < to_us && s_segs[i].start_us < best) {
                best     = s_segs[i].start_us;
                pick_seg = (int) i;
            }
        }
        for (uint32_t i = 0; i < s_moved_count; i++) {
            if (s_moved[i].end_us > cursor && s_moved[i].start_us < to_us && s_moved[i].start_us < best &&
                !(s_cfg_clip_fresh && s_moved[i].start_us < from_us)) {
                best       = s_moved[i].start_us;
                pick_moved = (int) i;
                pick_seg   = -1;
            }
        }
        if (pick_seg < 0 && pick_moved < 0) break;
        snprintf(to, sizeof(to), "%s/part-%04u.rwu", dir, ++part);
        uint32_t st_us, en_us;
        if (pick_seg >= 0) {
            seg_t *sg = &s_segs[pick_seg];
            st_us = sg->start_us;
            en_us = sg->end_us;
            seg_path(from, sizeof(from), sg->id);
            if (sg->keep) { /* belongs to the running recording */
                FSStat fst;
                if (FSGetStat(s_fs_client, s_fs_block, from, &fst, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
                    copied_bytes += fst.size, bytes += fst.size;
                }
                if (!queue_copy(from, to)) *partial = true;
                copied++;
            } else {
                FSStat fst;
                if (FSGetStat(s_fs_client, s_fs_block, from, &fst, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) bytes += fst.size;
                if (FSRename(s_fs_client, s_fs_block, from, to, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
                    moved++;
                    remember_moved(st_us, en_us, to);
                }
                memmove(sg, sg + 1, sizeof(seg_t) * (s_seg_count - (uint32_t) pick_seg - 1));
                s_seg_count--;
            }
        } else {
            moved_t m = s_moved[pick_moved];
            st_us     = m.start_us;
            en_us     = m.end_us;
            FSStat fst;
            if (FSGetStat(s_fs_client, s_fs_block, m.path, &fst, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
                copied_bytes += fst.size, bytes += fst.size;
            }
            if (!queue_copy(m.path, to)) *partial = true;
            copied++;
        }
        if (part == 1) first_us = st_us;
        last_us = en_us;
        cursor  = en_us;
    }
    *out_mb       = (uint32_t) (bytes >> 20);
    *out_first_us = first_us;
    wr_log("replay: %u parts to %s (moved %u, copying %u = %u MB in the background)", part, dir, moved, copied,
           (unsigned) (copied_bytes >> 20));
    return part ? last_us - first_us : 0;
}

/* Delete segments that nobody keeps once they are older than the Replay window. */
static void prune_segments(void) {
    char path[96];
    uint32_t newest = s_seg_count ? s_segs[s_seg_count - 1].end_us : 0;
    for (uint32_t i = 0; i < s_moved_count; i++) {
        if ((int32_t) (s_moved[i].end_us - newest) > 0) newest = s_moved[i].end_us;
    }
    for (uint32_t i = 0; i < s_moved_count;) { /* forget moved parts too old to matter for any Replay save */
        if ((int32_t) (newest - s_moved[i].end_us) > (int32_t) (s_replay_window_us + WR_SEG_US)) {
            memmove(&s_moved[i], &s_moved[i + 1], sizeof(moved_t) * (s_moved_count - i - 1));
            s_moved_count--;
        } else {
            i++;
        }
    }
    for (uint32_t i = 0; i < s_seg_count;) {
        seg_t *sg = &s_segs[i];
        if (!sg->keep && (s_replay_window_us == 0 || (int32_t) (newest - sg->end_us) > (int32_t) s_replay_window_us)) {
            seg_path(path, sizeof(path), sg->id);
            FSRemove(s_fs_client, s_fs_block, path, FS_ERROR_FLAG_ALL);
            memmove(sg, sg + 1, sizeof(seg_t) * (s_seg_count - i - 1));
            s_seg_count--;
        } else {
            i++;
        }
    }
}

/* Remove leftovers from a previous session that ended abruptly (console power-off, crash). */
static void clean_work_dir(void) {
    FSMakeDir(s_fs_client, s_fs_block, WR_WORK_DIR, FS_ERROR_FLAG_ALL);
    FSDirectoryHandle dh;
    if (FSOpenDir(s_fs_client, s_fs_block, WR_WORK_DIR, &dh, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) return;
    FSDirectoryEntry *ent = (FSDirectoryEntry *) s_stage; /* stage is idle here; FSDirectoryEntry is 356 bytes */
    char path[320];
    uint32_t removed = 0;
    while (FSReadDir(s_fs_client, s_fs_block, dh, ent, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
        snprintf(path, sizeof(path), WR_WORK_DIR "/%s", ent->name);
        if (FSRemove(s_fs_client, s_fs_block, path, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) removed++;
    }
    FSCloseDir(s_fs_client, s_fs_block, dh, FS_ERROR_FLAG_ALL);
    if (removed) wr_log("removed %u leftover segments", removed);
}

static void session_open(void) {
    if (!fs_ready()) {
        s_file_failed = true;
        return;
    }
    sd_warmup();
    if (s_bench_requested) {
        s_bench_requested = false;
        notify("wiiu-recorder: testing SD speed (~1 min, 192 MB)...");
        run_sd_bench();
    }
    s_fs_bytes = s_fs_us = 0;
    clean_work_dir();
    s_seg_count    = 0;
    s_moved_count  = 0;
    s_last_clip_us = 0;
    s_keeping   = s_keep_at_open;
    if (!seg_open()) {
        s_file_failed = true;
        return;
    }
    s_wr_bytes = 32;
    __atomic_store_n(&s_file_open, true, __ATOMIC_RELEASE);
    wr_log("session open keep=%d replay_s=%u", s_keeping, s_replay_window_us / 1000000u);
}

static void finish_manual(void) {
    uint32_t mb = 0;
    s_last_saved_us = move_kept_segments(&mb);
    s_last_saved_mb = mb;
    s_keeping       = false;
    s_saved_event   = 1;
}

static void log_flush(bool force);

static void session_close(void) {
    for (int i = 0; i < 400 && copies_pending(); i++) OSSleepTicks(OSMillisecondsToTicks(10)); /* <= 4 s */
    seg_close();
    if (s_keeping || s_finish_pending) finish_manual();
    s_finish_pending   = false;
    s_replay_window_us = 0;
    prune_segments(); /* window 0: removes every unkept segment */
    s_close_req = false;
    __atomic_store_n(&s_file_open, false, __ATOMIC_RELEASE);
    wr_log("session closed frames=%u bytes=%llu", s_written, (unsigned long long) s_wr_bytes);
    log_flush(true);
}

static void write_slot(ring_slot_t *slot) {
    /* Signed: TV and GamePad frames arrive slightly out of time order, and an unsigned difference wrapped around
     * (v0.3.0 made a tiny extra segment whenever a GamePad frame was a few ms older than the segment start). */
    if (s_seg_open && s_seg_has_frame && (int32_t) (slot->time_us - s_seg_start_us) >= (int32_t) WR_SEG_US) {
        seg_close();
        prune_segments();
        if (!seg_open()) s_file_failed = true;
    }
    uint8_t *r = slot->data;
    memcpy(r, "FRAM", 4);
    put_be32(r + 4, slot->seq);
    put_be32(r + 8, slot->time_us);
    put_be32(r + 12, slot->flags);
    put_be32(r + 16, slot->size);
    memset(r + 20, 0, 12);
    if (slot->flags & (1u << 24)) { /* bit 24: +20 GamePad buttons (VPAD hold), +24 sticks LX LY RX RY */
        put_be32(r + 20, slot->pad_hold);
        memcpy(r + 24, slot->pad_sticks, 4);
    }
    if (s_seg_open && slot->size && stage_write(r, 32u + slot->size, false)) {
        if (!s_seg_has_frame) s_seg_start_us = s_seg_end_us = slot->time_us;
        s_seg_has_frame = true;
        if ((int32_t) (slot->time_us - s_seg_end_us) > 0) s_seg_end_us = slot->time_us;
        s_seg_frames++;
        s_written++;
        s_wr_bytes += 32u + slot->size;
    }
}

static bool pipeline_idle(void) {
    return ring_used() == 0 && !s_enc_busy[0] && !s_enc_busy[1];
}

/* Append pending log text to sd:/wiiu-recorder/wiiu-recorder.log (writer thread only). Starts a new file when it
 * passes 1 MB. */
static OSTime s_log_flushed = 0;

static void log_flush(bool force) {
    OSTime now = OSGetTime();
    uint32_t w = __atomic_load_n(&s_log_w, __ATOMIC_ACQUIRE), r = s_log_r;
    if (!s_cfg_sdlog) {
        s_log_r = w; /* setting off: discard */
        return;
    }
    if (w == r || !s_fs_client || (!force && OSTicksToSeconds(now - s_log_flushed) < 5)) return;
    s_log_flushed = now;
    if (w - r > WR_LOGBUF) r = w - WR_LOGBUF; /* overwritten: keep the newest */
    FSFileHandle fh = 0;
    FSStat st;
    const char *mode = "a";
    if (FSGetStat(s_fs_client, s_fs_block, WR_SD_DIR "/wiiu-recorder.log", &st, FS_ERROR_FLAG_ALL) == FS_STATUS_OK &&
        st.size > 1024u * 1024u) {
        mode = "w";
    }
    if (FSOpenFile(s_fs_client, s_fs_block, WR_SD_DIR "/wiiu-recorder.log", mode, &fh, FS_ERROR_FLAG_ALL) !=
        FS_STATUS_OK) {
        return;
    }
    static char chunk[4096] __attribute__((aligned(64)));
    while (r != w) {
        uint32_t n = w - r > sizeof(chunk) ? (uint32_t) sizeof(chunk) : w - r;
        for (uint32_t i = 0; i < n; i++) chunk[i] = s_logbuf[(r + i) % WR_LOGBUF];
        FSWriteFile(s_fs_client, s_fs_block, (uint8_t *) chunk, 1, n, fh, 0, FS_ERROR_FLAG_ALL);
        r += n;
    }
    FSCloseFile(s_fs_client, s_fs_block, fh, FS_ERROR_FLAG_ALL);
    s_log_r = r;
}

static int writer_main(int argc, void *argv) {
    (void) argc;
    (void) argv;
    while (!s_stop_threads) {
        log_flush(false);
        if (s_open_req && !s_file_open) {
            s_open_req = false;
            session_open();
            continue;
        }
        if (s_warm_req) {
            s_warm_req = false;
            if (fs_ready()) sd_warmup();
            continue;
        }
        if (s_file_open && s_seg_open && s_mark_head != s_mark_tail) {
            uint8_t *m = s_fs_small;
            memset(m, 0, 64);
            memcpy(m, "MARK", 4);
            put_be32(m + 4, s_mark_q[s_mark_head % 8u]); /* time of the press, like frame times */
            stage_write(m, 16, false);
            __atomic_add_fetch(&s_mark_head, 1u, __ATOMIC_RELEASE);
            continue;
        }
        if (s_file_open && s_seg_open &&
            audio_flush_all(false)) {
            continue;
        }
        ring_slot_t *slot = &s_ring[s_wr_slot];
        if (s_file_open && __atomic_load_n(&slot->state, __ATOMIC_ACQUIRE) == 1u) {
            write_slot(slot);
            __atomic_store_n(&slot->state, 0u, __ATOMIC_RELEASE);
            s_wr_slot = (s_wr_slot + 1u) % WR_RING_SLOTS;
            continue;
        }
        if (s_file_open && s_keep_req && !s_finish_pending) { /* manual recording starts during Replay: keep from a fresh segment */
            s_keep_req = false;
            seg_close();
            prune_segments();
            s_keeping = true;
            if (!seg_open()) s_file_failed = true;
            continue;
        }
        /* Kept parts may be the source of a running copy, so they are only moved once copying has finished. */
        if (s_file_open && s_unkeep_req) { /* manual recording stops now; Replay continues in fresh parts */
            s_unkeep_req = false;
            seg_close();
            s_keeping        = false;
            s_finish_pending = true;
            if (!seg_open()) s_file_failed = true;
            continue;
        }
        if (s_finish_pending && !copies_pending()) { /* kept parts are no longer being read: move them */
            s_finish_pending = false;
            finish_manual();
            continue;
        }
        if (s_file_open && s_clip_req_head != s_clip_req_tail &&
            s_clip_res_tail - s_clip_res_head < WR_CLIP_Q) { /* save the next queued clip */
            clip_req_t rq = s_clip_req[s_clip_req_head % WR_CLIP_Q];
            __atomic_add_fetch(&s_clip_req_head, 1u, __ATOMIC_RELEASE);
            seg_close();
            uint32_t from  = rq.press_us > s_replay_window_us ? rq.press_us - s_replay_window_us : 0;
            if (s_cfg_clip_fresh && s_last_clip_us > from) from = s_last_clip_us; /* no overlap: no copies */
            s_last_clip_us = rq.press_us;
            uint32_t mb    = 0;
            bool partial   = false;
            uint32_t first_us = 0;
            uint32_t us       = save_replay_clip(from, rq.press_us + 1000000u, &mb, &partial, &first_us);
            /* v0.6.3 reported part-boundary spans ("last 0:02" for ~4.5 s of footage). Report what the viewer gets:
             * from the clip's first frame (or the Replay window start) up to the press. */
            if (us) {
                uint32_t start = first_us > from ? first_us : from;
                us             = rq.press_us > start ? rq.press_us - start : 1u;
                if (first_us > from + 1000000u) partial = true; /* Replay had less history than its full length */
            }
            clip_res_t *rs = &s_clip_res[s_clip_res_tail % WR_CLIP_Q];
            rs->note       = rq.note;
            rs->us         = us;
            rs->mb         = mb;
            rs->copy_tail  = s_copy_tail; /* ready once the copier has passed this point */
            rs->status     = !us ? -1 : (partial ? 3 : 2);
            __atomic_add_fetch(&s_clip_res_tail, 1u, __ATOMIC_RELEASE);
            if (!seg_open()) s_file_failed = true;
            continue;
        }
        if (s_close_req && s_file_open && pipeline_idle()) {
            session_close();
            continue;
        }
        OSSleepTicks(OSMillisecondsToTicks(2));
    }
    return 0;
}

/* The thread functions take (int, void *); newer wut declares OSThreadEntryPointFn's second argument differently,
 * so cast here (the ABI is the same: both are a pointer in r4). */
static OSThread *start_thread(const char *name, int (*fn)(int, void *), int arg, OSThreadAttributes core) {
    OSThread *thread = mem2_alloc(sizeof(OSThread), 16);
    uint8_t *stack   = mem2_alloc(WR_THREAD_STACK, 16);
    if (!thread || !stack) return NULL;
    memset(thread, 0, sizeof(OSThread));
    if (!OSCreateThread(thread, (OSThreadEntryPointFn) (void *) fn, arg, NULL, stack + WR_THREAD_STACK, WR_THREAD_STACK, WR_THREAD_PRIO, core)) {
        return NULL;
    }
    OSSetThreadName(thread, name);
    OSDetachThread(thread);
    OSResumeThread(thread);
    return thread;
}

static void log_stats(const char *tag) {
    static uint64_t last_bytes = 0;
    static OSTime last_t       = 0;
    OSTime now                 = OSGetTime();
    uint32_t ms  = last_t ? (uint32_t) (OSTicksToMicroseconds(now - last_t) / 1000u) : 0u;
    uint32_t kbs = ms && s_wr_bytes > last_bytes ? (uint32_t) ((s_wr_bytes - last_bytes) / ms) : 0u;
    last_bytes   = s_wr_bytes;
    last_t       = now;
    uint32_t enc = s_encoded;
    uint32_t cap = s_fs_us ? (uint32_t) (s_fs_bytes * 1000u / s_fs_us) : 0u; /* KB/s while actually writing */
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t n = s_enc_n[i] ? s_enc_n[i] : 1u;
        wr_log("  %s encode: frames=%u downscale_ms=%u.%u compress_ms=%u.%u by_other_core=%u", i ? "gp" : "tv",
               s_enc_n[i], s_ds_us[i] / n / 1000u, s_ds_us[i] / n / 100u % 10u, s_cx_us[i] / n / 1000u,
               s_cx_us[i] / n / 100u % 10u, s_enc_stolen[i]);
        s_ds_us[i] = s_cx_us[i] = s_enc_n[i] = s_enc_stolen[i] = 0;
    }
    wr_log("%s tv=%u/%u gp=%u/%u (slots/skipped) written=%u drop_ring=%u too_big=%u enc_ms=%u mb=%u need_kbps=%u "
           "sd_kbps=%u ring=%u",
           tag, s_streams[0].slots, s_streams[0].drop_busy, s_streams[1].slots, s_streams[1].drop_busy, s_written,
           s_drop_ring, s_too_big, enc ? s_enc_us_sum / enc / 1000u : 0u, (unsigned) (s_wr_bytes >> 20), kbs, cap,
           ring_used());
}

/* Last color buffer seen per screen (metadata copy only), so a recording can size both streams up front. */
static GX2Surface s_last_src[2];
static bool s_seen_src[2] = {false, false};

static bool ensure_writer(void) {
    if (s_writer) return true;
    s_stop_threads = false;
    s_copy_block   = mem2_alloc(sizeof(FSCmdBlock), 64);
    s_copy_buf     = mem2_alloc(WR_IO_CHUNK, 64);
    if (!s_copy_block || !s_copy_buf) return false;
    FSInitCmdBlock(s_copy_block);
    s_writer = start_thread("wiiu-recorder writer", writer_main, 0, OS_THREAD_ATTRIB_AFFINITY_CPU2);
    s_copier = start_thread("wiiu-recorder copier", copier_main, 0, OS_THREAD_ATTRIB_AFFINITY_CPU0);
    return s_writer != NULL && s_copier != NULL;
}

/* Retire GPU copies, free buffers each encoder finished, and hand each screen's oldest ready frame to its encoder. */
static void advance_pipeline(void) {
    OSTime retired = GX2GetRetiredTimeStamp();
    for (uint32_t i = 0; i < 2; i++) {
        bool busy           = __atomic_load_n(&s_enc_busy[i], __ATOMIC_ACQUIRE);
        copy_buf_t *oldest  = NULL;
        uint32_t oldest_buf = 0;
        for (uint32_t k = 0; k < 2; k++) {
            copy_buf_t *b = &s_streams[i].bufs[k];
            if (b->state == BUF_GPU) {
                if (retired >= b->ts) b->state = BUF_READY;
                else if (++b->wait > WR_COPY_TIMEOUT) b->state = BUF_FREE;
            }
            if (b->state == BUF_ENC && !busy) b->state = BUF_FREE;
            if (b->state == BUF_READY && (!oldest || b->captured_at < oldest->captured_at)) {
                oldest     = b;
                oldest_buf = k;
            }
        }
        if (!busy && oldest) {
            s_enc_buf[i]   = oldest_buf;
            s_enc_time[i]  = oldest->captured_at;
            s_enc_codec[i] = s_rec_codec;
            oldest->state  = BUF_ENC;
            __atomic_store_n(&s_enc_busy[i], true, __ATOMIC_RELEASE);
        }
    }
}

/* Game-thread side of sessions (v0.3.0). A session captures continuously; a manual recording keeps its segments,
 * Replay keeps a rolling window that the save combo turns into a clip. */
typedef enum { SESS_OFF, SESS_STARTING, SESS_ON, SESS_STOPPING } sess_t;
static sess_t s_sess = SESS_OFF;
static bool s_manual = false;          /* a manual recording is (being) kept */
static OSTime s_manual_start = 0;
static bool s_replay_failed = false;   /* don't retry Replay in this process after a failure */
static bool s_manual_pending = false;  /* record pressed while the session was still starting */
/* One Replay save at a time (v0.3.3: repeated presses while a slow save was copying queued several clips). The
 * dynamic notification appears immediately and turns into the result when the clip is done. */
static OSTime s_last_save_press = 0;
#define WR_CLIP_DEBOUNCE_MS 1500u

/* Memory guard (v0.6.5). Everything comes from the game's own MEM2 heap. Mario Kart 8 froze the console the moment
 * Replay started, right after the recorder took ~18 MB (TV + GamePad + shared buffers) - most likely the game then
 * failed an allocation of its own. Before the first allocation, check what the game has free and keep a margin for
 * it; if the full set doesn't fit, record the TV only; if that doesn't fit either, don't record. */
#define WR_MEM_MARGIN (10u * 1024u * 1024u)

/* What the recorder takes from the game's heap (GPU copy buffers, the SD staging buffer, thread stacks). The rest is
 * in the plugin heap (cpu_alloc). */
static uint32_t shared_bytes(void) {
    return WR_STAGE_CAP + 4u * WR_THREAD_STACK + WR_IO_CHUNK + 128u * 1024u;
}

static uint32_t stream_bytes(uint32_t i, uint32_t nbufs) {
    return s_seen_src[i] ? nbufs * s_last_src[i].width * s_last_src[i].height * 4u + 64u * 1024u : 0u;
}

/* Low-memory ladder (v0.6.6): both screens with 2 copy buffers each -> GamePad with 1 -> both with 1 -> TV only (2,
 * then 1). One copy buffer means a copy can't overlap the previous frame's encode, so a few more frames are skipped,
 * but nothing else changes. Returns false if not even TV-only fits. */
static bool memory_check(bool want[2]) {
    if (s_shared_ready && (s_streams[0].ready || !want[0]) && (s_streams[1].ready || !want[1])) return true;
    MEMHeapHandle mem2 = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2);
    uint32_t free      = mem2 ? MEMGetAllocatableSizeForExpHeapEx(mem2, 64) : 0u;
    uint32_t base      = s_shared_ready ? 0u : shared_bytes();
    static const uint8_t ladder[][3] = {{2, 2, 0}, {2, 1, 0}, {1, 1, 0}, {2, 0, 1}, {1, 0, 1}}; /* tv, gp, tv-only */
    for (uint32_t i = 0; i < sizeof(ladder) / sizeof(ladder[0]); i++) {
        uint32_t tv = want[0] ? ladder[i][0] : 0u, gp = want[1] ? ladder[i][1] : 0u;
        if (!tv && !gp) continue;
        uint32_t need = base + (tv && !s_streams[0].ready ? stream_bytes(0, tv) : 0u) +
                        (gp && !s_streams[1].ready ? stream_bytes(1, gp) : 0u);
        if (free < need + WR_MEM_MARGIN) continue;
        wr_log("memory: game heap largest free block %u KB; using tv=%u gp=%u copy buffers (%u KB, %u KB margin)",
               free >> 10, tv, gp, need >> 10, WR_MEM_MARGIN >> 10);
        if (!s_streams[0].ready) s_streams[0].nbufs = tv;
        if (!s_streams[1].ready) s_streams[1].nbufs = gp;
        if (want[1] && !gp) {
            want[1] = false;
            notify("wiiu-recorder: low memory in this game - recording the TV only");
        }
        if (want[0] && !tv) want[0] = false;
        return true;
    }
    wr_log("memory: game heap largest free block %u KB is too small even for TV-only", free >> 10);
    notify("wiiu-recorder: this game doesn't have enough free memory to record");
    return false;
}

static bool start_session(bool manual) {
    bool want[2] = {s_cfg_screens != 1u, s_cfg_screens != 0u};
    bool any     = false;
    if (!memory_check(want)) {
        rumble(1, true);
        return false;
    }
    if (!ensure_shared()) {
        notify("wiiu-recorder: couldn't start (not enough memory)");
        rumble(1, true);
        return false;
    }
    for (uint32_t i = 0; i < 2; i++) {
        s_streams[i].wanted = want[i] && s_seen_src[i] && ensure_stream(i, &s_last_src[i]);
        if (want[i] && !s_streams[i].wanted && s_seen_src[i]) {
            notify("wiiu-recorder: %s screen can't be recorded in this game", s_stream_name[i]);
        }
        any = any || s_streams[i].wanted;
    }
    if (!any) {
        rumble(1, true);
        return false;
    }
    if (!ensure_writer() || !s_encoder[0]) {
        /* TV encoder on core 0, GamePad encoder + writer on core 2 (the game renders on core 1). */
        if (!s_encoder[0]) {
            s_encoder[0] = start_thread("wiiu-recorder tv encoder", encoder_main, 0, OS_THREAD_ATTRIB_AFFINITY_CPU0);
            s_encoder[1] = start_thread("wiiu-recorder gamepad encoder", encoder_main, 1, OS_THREAD_ATTRIB_AFFINITY_CPU2);
        }
        if (!s_encoder[0] || !s_encoder[1] || !s_writer) {
            notify("wiiu-recorder: couldn't start (not enough memory)");
            rumble(1, true);
            return false;
        }
    }
    for (uint32_t i = 0; i < 2; i++) s_streams[i].slots = s_streams[i].drop_busy = 0;
    s_drop_ring = s_too_big = s_encoded = s_enc_us_sum = s_written = 0;
    s_rec_codec        = s_cfg_quality == 2u ? 3u : s_cfg_quality ? 2u : 1u;
    s_interval_us      = 1000000u / (s_cfg_fps ? s_cfg_fps : 15u);
    s_replay_window_us = s_cfg_replay_s * 1000000u;
    s_keep_at_open     = manual;
    s_manual           = manual;
    s_file_failed      = false;
    s_saved_event      = 0;
    s_open_req         = true;
    s_sess             = SESS_STARTING;
    wr_log("session start manual=%d replay_s=%u fps=%u quality=%u res=%u tv=%d gamepad=%d debug_stage=%u", manual,
           s_cfg_replay_s, s_cfg_fps, s_cfg_quality, s_res_active, s_streams[0].wanted, s_streams[1].wanted, s_dbg_stage);
    if (!s_warmed_up) notify("wiiu-recorder: preparing SD card...");
    return true;
}

static void stop_session(const char *why) {
    s_aud_on    = false;
    s_close_req = true;
    s_sess      = SESS_STOPPING;
    wr_log("session stop (%s)", why);
    log_stats("final");
}

static NotificationModuleHandle s_stop_note = 0;

static void manual_stop(const char *why) {
    wr_log("recording stop (%s)", why);
    s_stop_note = 0;
    if (!s_notify_ready ||
        NotificationModule_AddDynamicNotification("wiiu-recorder: stopping recording...", &s_stop_note) !=
            NOTIFICATION_MODULE_RESULT_SUCCESS) {
        s_stop_note = 0;
    }
    rumble(1, false);
    if (s_replay_window_us) {
        s_unkeep_req = true; /* Replay keeps running */
        s_manual     = false;
    } else {
        stop_session(why);
    }
}

/* A save-combo press: a clip and/or a marker. Called on the game thread, or (v0.6.1) directly from the combo callback
 * while the HOME Menu is open, so a clip can be saved from the pause menu (the game's thread is paused, but its writer
 * keeps running and does the actual saving). From HOME there are no notifications; clip results are shown when the
 * game is back. */
static void process_save_press(OSTime now, bool in_home) {
    bool recording = s_sess == SESS_ON && s_manual;
    bool want_mark = recording && (s_cfg_rec_save != 0u || !s_replay_window_us); /* always a marker w/o Replay */
    bool want_clip = s_sess == SESS_ON && s_replay_window_us && (!recording || s_cfg_rec_save != 1u);
    if (s_last_save_press && OSTicksToMilliseconds(now - s_last_save_press) < WR_CLIP_DEBOUNCE_MS) {
        wr_log("save press ignored (within %u ms of the previous one)", WR_CLIP_DEBOUNCE_MS);
    } else if (!want_mark && !want_clip) {
        if (!in_home) notify(s_cfg_replay_s ? "wiiu-recorder: Replay is still starting" : "wiiu-recorder: Replay is off");
    } else {
        s_last_save_press = now;
        if (!in_home || s_fb_wpad < 0) rumble(1, false); /* Wii Remote rumble is timed from the game thread */
        if (want_mark) {
            if (s_mark_tail - s_mark_head < 8u) {
                s_mark_q[s_mark_tail % 8u] = (uint32_t) OSTicksToMicroseconds(now - s_rec_start);
                __atomic_add_fetch(&s_mark_tail, 1u, __ATOMIC_RELEASE);
            }
            uint32_t secs = (uint32_t) OSTicksToSeconds(now - s_manual_start);
            if (in_home) wr_log("marker added in HOME at %u:%02u", secs / 60u, secs % 60u);
            else notify("wiiu-recorder: marker added at %u:%02u", secs / 60u, secs % 60u);
        }
        if (want_clip && s_clip_req_tail - s_clip_req_head >= WR_CLIP_Q) {
            if (!in_home) notify("wiiu-recorder: too many clips saving at once");
        } else if (want_clip) {
            NotificationModuleHandle note = 0;
            if (in_home || !s_notify_ready || /* no notifications from the HOME process */
                NotificationModule_AddDynamicNotification("wiiu-recorder: saving clip...", &note) !=
                    NOTIFICATION_MODULE_RESULT_SUCCESS) {
                note = 0;
            }
            clip_req_t *rq = &s_clip_req[s_clip_req_tail % WR_CLIP_Q];
            rq->press_us   = (uint32_t) OSTicksToMicroseconds(now - s_rec_start);
            rq->note       = note;
            __atomic_add_fetch(&s_clip_req_tail, 1u, __ATOMIC_RELEASE);
            wr_log("clip requested at %u ms", rq->press_us / 1000u);
        }
    }
}

static bool s_sess_is_on(void) {
    return s_sess == SESS_ON;
}

static void process_save_press_home(void) {
    process_save_press(OSGetTime(), true);
}

/* Start/stop requests and session state; runs once per frame (on the first screen copied). Returns true while
 * frames should be captured. */
static bool update_recording_state(OSTime now) {
    wiimote_rumble_tick(now);
    if (s_wm_save_at) {
        if (s_toggle_request) {
            s_wm_save_at = 0; /* the same hold was 1+2+Down: record only */
        } else if (now >= s_wm_save_at) {
            s_wm_save_at   = 0;
            s_save_request = true;
        }
    }
    if (s_toggle_request) {
        s_toggle_request = false;
        if (!s_cfg_enabled) {
            /* ignore */
        } else if (s_sess == SESS_OFF) {
            start_session(true);
        } else if (s_sess == SESS_ON && !s_manual && !s_keep_req) {
            s_keep_req     = true;
            s_manual       = true;
            s_manual_start = now;
            notify("wiiu-recorder: recording started");
            rumble(1, false);
        } else if (s_sess == SESS_ON && s_manual) {
            manual_stop("button");
        } else if (s_sess == SESS_STARTING && !s_manual) {
            /* v0.6.1: presses while Replay was still starting (SD warm-up) were silently ignored. Start the recording
             * as soon as the session is up instead. */
            s_manual_pending = true;
            notify("wiiu-recorder: recording will start when the recorder is ready...");
            rumble(1, false);
        } else {
            wr_log("combo ignored (session %d)", s_sess);
        }
    }
    if (s_save_request) {
        s_save_request = false;
        process_save_press(now, false);
    }
    /* Finished clips, in order, once their background copies are done. */
    while (s_clip_res_head != s_clip_res_tail) {
        clip_res_t *rs = &s_clip_res[s_clip_res_head % WR_CLIP_Q];
        if ((int32_t) (s_copy_head - rs->copy_tail) < 0) break;
        char text[96];
        uint32_t secs = rs->us / 1000000u;
        if (rs->status == 2) snprintf(text, sizeof(text), "wiiu-recorder: clip saved: last %u:%02u", secs / 60u, secs % 60u);
        else if (rs->status == 3)
            snprintf(text, sizeof(text), "wiiu-recorder: clip saved: %u:%02u (all recorded so far)", secs / 60u,
                     secs % 60u);
        else snprintf(text, sizeof(text), "wiiu-recorder: nothing to save yet");
        if (rs->note) {
            NotificationModule_UpdateDynamicNotificationText(rs->note, text);
            NotificationModule_FinishDynamicNotification(rs->note, 3.0f);
            wr_log("notify: %s", text);
        } else {
            notify("%s", text);
        }
        rumble(rs->status > 0 ? 2 : 1, rs->status < 0);
        __atomic_add_fetch(&s_clip_res_head, 1u, __ATOMIC_RELEASE);
    }
    int ev = s_saved_event;
    if (ev) {
        s_saved_event = 0;
        uint32_t secs = s_last_saved_us / 1000000u;
        if (ev == 1) {
            char text[96];
            snprintf(text, sizeof(text), "wiiu-recorder: recording saved %u:%02u (%u MB)", secs / 60u, secs % 60u,
                     s_last_saved_mb);
            if (s_stop_note) {
                NotificationModule_UpdateDynamicNotificationText(s_stop_note, text);
                NotificationModule_FinishDynamicNotification(s_stop_note, 3.0f);
                s_stop_note = 0;
                wr_log("notify: %s", text);
            } else {
                notify("%s", text);
            }
        }
        rumble(2, false);
    }

    switch (s_sess) {
    case SESS_OFF:
        if (s_cfg_enabled && OSTicksToSeconds(now - s_app_start) >= 15) {
            if (s_cfg_replay_s && !s_replay_failed) {
                if (!start_session(false)) s_replay_failed = true;
            } else if (s_cfg_prewarm && !s_prewarm_started && !s_warmed_up) {
                s_prewarm_started = true; /* only the writer thread and a 512 KB buffer; no recording buffers */
                if (ensure_writer()) s_warm_req = true;
                wr_log("prewarm requested");
            }
        }
        return false;
    case SESS_STARTING:
        if (s_file_failed) {
            s_sess           = SESS_OFF;
            s_manual_pending = false;
            if (!s_manual) s_replay_failed = true;
            notify("wiiu-recorder: couldn't create a file on the SD card");
            rumble(1, true);
        } else if (s_file_open) {
            s_sess                    = SESS_ON;
            s_rec_start               = now;
            s_ar_tv.r                 = s_ar_tv.w; /* audio starts with the session */
            s_ar_drc.r                = s_ar_drc.w;
            s_aud_on                  = s_ax_installed;
            s_manual_start            = now;
            s_streams[0].next_capture = now;
            s_streams[1].next_capture = now + OSMicrosecondsToTicks(s_interval_us / 2u); /* staggered (v0.6.11) */
            s_last_stats              = now;
            if (s_manual) {
                notify("wiiu-recorder: recording started");
                rumble(1, false);
            } else if (s_manual_pending) {
                s_keep_req = true; /* the queued record press */
                s_manual   = true;
                notify("wiiu-recorder: recording started");
                rumble(1, false);
            } else {
                notify("wiiu-recorder: Replay on (last %u s)", s_cfg_replay_s);
            }
            s_manual_pending = false;
        }
        return false;
    case SESS_STOPPING:
        if (!s_file_open && !s_close_req) {
            s_sess = SESS_OFF;
            /* the game is closing: close any clip notifications that never finished */
            for (uint32_t i = s_clip_req_head; i != s_clip_req_tail; i++) {
                if (s_clip_req[i % WR_CLIP_Q].note) NotificationModule_FinishDynamicNotification(s_clip_req[i % WR_CLIP_Q].note, 0.5f);
            }
            for (uint32_t i = s_clip_res_head; i != s_clip_res_tail; i++) {
                if (s_clip_res[i % WR_CLIP_Q].note) NotificationModule_FinishDynamicNotification(s_clip_res[i % WR_CLIP_Q].note, 0.5f);
            }
            s_clip_req_head = s_clip_req_tail = s_clip_res_head = s_clip_res_tail = 0;
            if (s_stop_note) NotificationModule_FinishDynamicNotification(s_stop_note, 0.5f);
            s_stop_note = 0;
        }
        return false;
    case SESS_ON:
        break;
    }
    if (s_manual && OSTicksToSeconds(now - s_manual_start) >= (OSTime) s_cfg_max_min * 60) manual_stop("limit");
    if (!s_manual && !s_replay_window_us) stop_session("replay turned off");
    if (s_file_failed) stop_session("write error");
    if (OSTicksToSeconds(now - s_last_stats) >= 10) {
        s_last_stats = now;
        log_stats(s_manual ? "rec" : "replay");
    }
    return s_sess == SESS_ON;
}

/* ============================================================================================================
 * GX2 hooks (registered only in game processes)
 * ========================================================================================================== */
/* HOME-process side (only ever runs inside the HOME Menu process). Its buffers come from the HOME Menu's own heap and
 * are kept across HOME openings (the HOME Menu process stays resident). No logging here: WHB is set up for the game
 * process, so results go into shared counters that the game logs when it gets the foreground back. */
typedef struct {
    GX2Surface surf;
    int phase; /* 0 idle, 1 copy queued, 2 copy in flight */
    OSTime ts, next, captured_at;
    bool ready, failed;
} hbuf_t;
static hbuf_t s_hb[2];
static volatile uint32_t s_hb_copies[2], s_hb_alloc_fail[2], s_hb_mismatch[2], s_hb_us_max;

static void home_capture(uint32_t i, const GX2ColorBuffer *buffer) {
    stream_t *st = &s_streams[i];
    hbuf_t *hb   = &s_hb[i];
    if (s_sess != 2 /* SESS_ON */ || !st->wanted) return;
    const GX2Surface *src = &buffer->surface;
    if (src->width != st->src_w || src->height != st->src_h || src->aa != GX2_AA_MODE1X ||
        !(src->format == GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8 || src->format == GX2_SURFACE_FORMAT_SRGB_R8_G8_B8_A8 ||
          src->format == GX2_SURFACE_FORMAT_UNORM_R10_G10_B10_A2)) {
        s_hb_mismatch[i]++;
        return;
    }
    if (hb->ready && hb->surf.format != src->format) hb->ready = false; /* reallocate below */
    if (!hb->ready) {
        if (hb->failed) return;
        memset(&hb->surf, 0, sizeof(hb->surf));
        hb->surf.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
        hb->surf.width     = src->width;
        hb->surf.height    = src->height;
        hb->surf.depth     = 1;
        hb->surf.mipLevels = 1;
        hb->surf.format    = src->format;
        hb->surf.aa        = GX2_AA_MODE1X;
        hb->surf.use       = GX2_SURFACE_USE_TEXTURE;
        hb->surf.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
        GX2CalcSurfaceSizeAndAlignment(&hb->surf);
        hb->surf.image = mem2_alloc(hb->surf.imageSize, hb->surf.alignment);
        if (!hb->surf.image) {
            hb->failed = true;
            s_hb_alloc_fail[i]++;
            return;
        }
        hb->ready = true;
        hb->phase = 0;
    }
    OSTime now = OSGetTime();
    if (hb->phase == 2 && GX2GetRetiredTimeStamp() >= hb->ts) {
        xframe_t *xf = &s_xf[i];
        if (__atomic_load_n(&xf->state, __ATOMIC_ACQUIRE) == 0u) {
            OSTime t0 = OSGetTime();
            downscale(st, &hb->surf, xf->pix, 0xFFFFu);
            xf->w           = st->out_w;
            xf->h           = st->out_h;
            xf->captured_at = hb->captured_at;
            __atomic_store_n(&xf->state, 1u, __ATOMIC_RELEASE);
            uint32_t us = (uint32_t) OSTicksToMicroseconds(OSGetTime() - t0);
            if (us > s_hb_us_max) s_hb_us_max = us;
            s_hb_copies[i]++;
        } else {
            s_xf_dropped[i]++;
        }
        hb->phase = 0;
    }
    if (hb->phase != 0 || now < hb->next) return;
    uint32_t interval = s_interval_us * (i == 1 && s_cfg_gp_div == 2u ? 2u : 1u);
    hb->next          = now + OSMicrosecondsToTicks(interval);
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, hb->surf.image, hb->surf.imageSize);
    GX2CopySurface(src, buffer->viewMip, buffer->viewFirstSlice, &hb->surf, 0, 0);
    hb->captured_at = now;
    hb->phase       = 1;
}

/* System-menu probe (v0.5.0). Our patches use FP_TARGET_PROCESS_ALL, so they may also run inside other processes
 * (HOME Menu overlay, etc.) while the game is in the background. Pointers to our buffers are only valid in the game
 * process, so anything else is only counted and described here, never captured. */
static uint32_t s_game_upid = 0;
static volatile uint32_t s_foreign_copies[2], s_foreign_swaps, s_foreign_upid, s_foreign_w[2], s_foreign_h[2],
    s_foreign_fmt[2], s_foreign_aa[2];
static volatile uint64_t s_foreign_title;

static bool foreign_process(void) {
    return s_game_upid && OSGetUPID() != s_game_upid;
}


static volatile uint32_t s_game_swaps;                   /* game-process GX2SwapScanBuffers calls */
static uint32_t s_copy_frame[2] = {0xFFFFFFFFu, 0xFFFFFFFFu}; /* s_game_swaps when each screen was last copied */
static uint32_t s_deferred;                               /* captures moved to the next frame */

static void capture_tick(const GX2ColorBuffer *buffer, GX2ScanTarget target) {
    if (!buffer || (target != GX2_SCAN_TARGET_TV && target != GX2_SCAN_TARGET_DRC)) return;
    if (foreign_process()) {
        uint32_t i = target == GX2_SCAN_TARGET_TV ? 0u : 1u;
        if (s_cfg_home && OSGetUPID() == 5u) home_capture(i, buffer);
        s_foreign_copies[i]++;
        s_foreign_upid  = OSGetUPID();
        s_foreign_title = OSGetTitleID();
        s_foreign_w[i]  = buffer->surface.width;
        s_foreign_h[i]  = buffer->surface.height;
        s_foreign_fmt[i] = buffer->surface.format;
        s_foreign_aa[i]  = buffer->surface.aa;
        return;
    }
    uint32_t idx = target == GX2_SCAN_TARGET_TV ? 0u : 1u;
    OSTime now   = OSGetTime();
    s_last_src[idx] = buffer->surface;
    s_seen_src[idx] = true;

    advance_pipeline();
    /* State changes once per frame: on the TV copy, or on the GamePad copy when only the GamePad is recorded or
     * the game never copies to the TV. */
    if ((idx == 0 || !s_seen_src[0] || s_cfg_screens == 1u) && !update_recording_state(now)) return;
    if (s_sess != SESS_ON) return;

    stream_t *st = &s_streams[idx];
    if (!st->wanted || now < st->next_capture) return;
    /* v0.6.11: never copy both screens in the same game frame. The copies are the recorder's main GPU cost
     * (measured: MK8 200cc 59 -> ~53 fps with copies alone), so spreading them keeps each frame's extra work to
     * one screen. A deferred capture just happens on the next frame, 1/60 s later. */
    if (s_copy_frame[idx ^ 1u] == s_game_swaps && s_streams[idx ^ 1u].wanted) {
        s_deferred++;
        return;
    }
    uint32_t interval_us = s_interval_us * (idx == 1 ? (s_cfg_gp_div == 2u ? 2u : 1u) : 1u);
    st->next_capture += OSMicrosecondsToTicks(interval_us);
    if (st->next_capture < now) st->next_capture = now + OSMicrosecondsToTicks(interval_us); /* game ran slow */
    st->slots++;
    if (idx == 1 && s_streams[0].wanted && WR_RING_SLOTS - ring_used() < WR_RING_RESERVE) {
        st->drop_busy++; /* SD is behind: keep the remaining room for the TV */
        return;
    }
    if (!ensure_stream(idx, &buffer->surface)) {
        stop_session("source changed");
        return;
    }
    copy_buf_t *dst = NULL;
    for (uint32_t k = 0; k < 2 && !dst; k++) {
        if (st->bufs[k].state == BUF_FREE) dst = &st->bufs[k];
    }
    if (!dst) {
        st->drop_busy++;
        return;
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, dst->surf.image, dst->surf.imageSize);
    if (!st->gpu || !gs_draw(buffer, dst, st->bgr)) {
        if (st->gpu) { /* no known game context state any more: this buffer can't take a full-size copy */
            st->drop_busy++;
            return;
        }
        GX2CopySurface(&buffer->surface, buffer->viewMip, buffer->viewFirstSlice, &dst->surf, 0, 0);
    }
    s_copy_frame[idx] = s_game_swaps;
    dst->captured_at = now;
    dst->pad_hold    = s_pad_hold;
    for (uint32_t k = 0; k < 4; k++) dst->pad_sticks[k] = s_pad_sticks[k];
    dst->wait        = 0;
    dst->state       = BUF_QUEUED;
}

/* Our copy is queued BEFORE calling the rest of the chain: overlays drawn by other hooks of this function (Aroma's
 * NotificationModule, other plugins) land in the color buffer after our copy, so they stay out of recordings
 * (v0.1.1 recorded its own "recording started" notification). */
DECL_FUNCTION(void, GX2CopyColorBufferToScanBuffer, const GX2ColorBuffer *buffer, GX2ScanTarget target) {
    capture_tick(buffer, target);
    real_GX2CopyColorBufferToScanBuffer(buffer, target);
}

static void audio_probe_tick(OSTime now);
static void home_audio_tick(void);

/* v0.6.9: the game's own frame rate, logged every 10 s whether or not we record, so the recorder's cost shows up
 * as a difference: average fps, frames slower than 1/20 s (visible stutter), and the longest frame. */
static void game_fps_tick(OSTime now) {
    static OSTime start, last;
    static uint32_t swaps, slow, worst_us;
    if (last) {
        uint32_t us = (uint32_t) OSTicksToMicroseconds(now - last);
        if (us > 50000u) slow++;
        if (us > worst_us) worst_us = us;
    }
    last = now;
    if (!start) start = now;
    swaps++;
    uint64_t span = OSTicksToMicroseconds(now - start);
    if (span >= 10000000u) {
        uint32_t fps10 = (uint32_t) ((uint64_t) swaps * 10000000u / span); /* fps x 10 */
        wr_log("game fps=%u.%u slow_frames=%u worst_ms=%u session=%d deferred=%u", fps10 / 10u, fps10 % 10u,
               slow, worst_us / 1000u, (int) s_sess, s_deferred);
        start = now;
        swaps = slow = worst_us = 0;
    }
}

DECL_FUNCTION(void, GX2SetContextState, GX2ContextState *state) {
    real_GX2SetContextState(state);
    if (!s_gs_own_ctx && !foreign_process()) s_game_ctx = state;
}

DECL_FUNCTION(void, GX2SwapScanBuffers, void) {
    real_GX2SwapScanBuffers();
    if (foreign_process()) {
        s_foreign_swaps++;
        if (OSGetUPID() == 5u) home_audio_tick();
        for (uint32_t i = 0; i < 2; i++) {
            if (s_hb[i].phase == 1) { /* HOME Menu copy submitted with this swap */
                s_hb[i].ts    = GX2GetLastSubmittedTimeStamp();
                s_hb[i].phase = 2;
            }
        }
        return;
    }
    OSTime now = OSGetTime();
    s_game_swaps++;
    audio_probe_tick(now);
    game_fps_tick(now);
    for (uint32_t i = 0; i < 2; i++) {
        for (uint32_t k = 0; k < 2; k++) {
            copy_buf_t *b = &s_streams[i].bufs[k];
            if (b->state == BUF_QUEUED) {
                /* The swap submitted the command buffer holding our copy; its timestamp says when it is done. */
                b->ts    = GX2GetLastSubmittedTimeStamp();
                b->state = BUF_GPU;
            }
        }
    }
}

/* GamePad state for the optional button overlay (v0.2.0). Pro Controllers / Wii Remotes (KPAD) are not covered. */
DECL_FUNCTION(int32_t, VPADRead, VPADChan chan, VPADStatus *buffers, uint32_t count, VPADReadError *outError) {
    VPADReadError err = VPAD_READ_SUCCESS;
    int32_t n = real_VPADRead(chan, buffers, count, outError ? outError : &err);
    if (foreign_process()) {
        /* v0.6.1: Aroma's button-combo callbacks never fire inside the HOME Menu, so detect the save combo on the
         * GamePad here (WUPS combo bits match VPAD bits for the GamePad's buttons). */
        if (OSGetUPID() == 5u && chan == VPAD_CHAN_0 && n > 0 && buffers &&
            (outError ? *outError : err) == VPAD_READ_SUCCESS && s_sess_is_on()) {
            uint32_t combo = s_cfg_save_combo & 0x000FFFFFu;
            if (combo && (buffers[0].hold & combo) == combo && (buffers[0].trigger & combo)) {
                s_fb_wpad = -1;
                process_save_press_home();
            }
        }
        return n;
    }
    if (chan == VPAD_CHAN_0 && n > 0 && buffers && (outError ? *outError : err) == VPAD_READ_SUCCESS) {
        s_pad_hold = buffers[0].hold & 0x000FFFFFu;
        float v[4] = {buffers[0].leftStick.x, buffers[0].leftStick.y, buffers[0].rightStick.x, buffers[0].rightStick.y};
        for (uint32_t k = 0; k < 4; k++) {
            float c = v[k] < -1.0f ? -1.0f : (v[k] > 1.0f ? 1.0f : v[k]);
            s_pad_sticks[k] = (int8_t) (c * 127.0f);
        }
    }
    return n;
}

/* ============================================================================================================
 * Audio probe (diagnostic only; records nothing). The AX final-mix callback receives each device's final mix every
 * audio frame, but its argument's layout is undocumented in wut, so we snapshot it and log it.
 * v0.4.0 never logged "installed" (AXIsInit from sndcore2 stayed false) and pressing HOME crashed the console with
 * its AXRegisterDeviceFinalMixCallback patch active. v0.4.1 drops that patch, looks up whichever AX library the game
 * actually loaded (sndcore2.rpl or the older snd_core.rpl) without loading anything, and removes its callback before
 * the game leaves the foreground.
 * ========================================================================================================== */
typedef BOOL (*ax_isinit_fn)(void);
typedef AXResult (*ax_getcb_fn)(AXDeviceType, AXDeviceFinalMixCallback *);
typedef AXResult (*ax_regcb_fn)(AXDeviceType, AXDeviceFinalMixCallback);
static ax_isinit_fn s_ax_isinit;
static ax_getcb_fn s_ax_getcb;
static ax_regcb_fn s_ax_regcb;
static const char *s_ax_lib = NULL;
static volatile bool s_ax_bg = false;
static AXDeviceFinalMixCallback s_ax_prev = NULL;
static bool s_ax_installed = false;
static volatile uint32_t s_ax_calls = 0;
static OSTime s_ax_last_log = 0;

/* Audio capture (v0.4.2). Layout of the final-mix argument, from the v0.4.1 probe in SM3DW (sndcore2, 48 kHz,
 * ~333 calls/s): word 0 = pointer to an array of per-channel pointers, each to N int32 samples (16-bit range);
 * word 1 = channels << 16 | samples (0x00060090: 6 x 144 in SM3DW; 0x00060060: 6 x 96 in Mario Kart 8);
 * word 2 = devices << 16 | output channels. Channels 0 and 1 (front left/right) are recorded as 16-bit stereo. */
static volatile uint32_t s_aud_dropped = 0, s_aud_bad = 0, s_aud_bad_layout = 0;
static volatile int32_t s_aud_peak[6];

static bool plausible_ptr(uint32_t a) {
    return (a >= 0x10000000u && a < 0x50000000u) || (a >= 0xF4000000u && a < 0xF6000000u);
}

static inline int16_t sat16(int32_t v) {
    return (int16_t) (v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
}

/* Callback side: append one block (channels 0/1 of a final-mix argument), optionally adding another block of the
 * same size (HOME: GamePad sound into the TV audio). Rejects layouts we don't understand. */
static bool aring_put(aring_t *a, const uint32_t *w, const int16_t *mix) {
    if (!a->ring || !w || !plausible_ptr(w[0])) return false;
    uint32_t nch = w[1] >> 16, nsmp = w[1] & 0xFFFFu;
    const uint32_t *chs = (const uint32_t *) (uintptr_t) w[0];
    if (nch < 2 || nch > 8 || nsmp < 32u || nsmp > 1024u || !plausible_ptr(chs[0]) || !plausible_ptr(chs[1])) {
        return false;
    }
    const int32_t *l = (const int32_t *) (uintptr_t) chs[0];
    const int32_t *r = (const int32_t *) (uintptr_t) chs[1];
    uint32_t wpos    = a->w;
    for (uint32_t i = 0; i < nsmp; i++) {
        int16_t *dst = &a->ring[((wpos + i) % a->frames) * 2];
        dst[0]       = sat16(l[i] + (mix ? mix[i * 2] : 0));
        dst[1]       = sat16(r[i] + (mix ? mix[i * 2 + 1] : 0));
    }
    uint32_t k             = a->tn % WR_AUD_TIMES;
    a->tpos[k]             = wpos;
    a->ttime[k]            = OSGetTime();
    a->rate                = nsmp * 1000u / 3u; /* one callback per 3 ms: 144 -> 48000, 96 -> 32000 */
    __atomic_store_n(&a->tn, a->tn + 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&a->w, wpos + nsmp, __ATOMIC_RELEASE);
    return true;
}

/* Capture time of frame `pos`: the latest recorded block start at or before it, plus the frames since. */
static OSTime aring_time(const aring_t *a, uint32_t pos) {
    uint32_t tn = __atomic_load_n(&a->tn, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < WR_AUD_TIMES && i < tn; i++) {
        uint32_t k = (tn - 1u - i) % WR_AUD_TIMES;
        if ((int32_t) (pos - a->tpos[k]) >= 0) {
            return a->ttime[k] + OSMicrosecondsToTicks((uint64_t) (pos - a->tpos[k]) * 1000000u / (a->rate ? a->rate : 48000u));
        }
    }
    return OSGetTime();
}

/* Writer side: AUDI record = "AUDI", capture time of the first frame (us, session-relative like frame times),
 * frame count, then a word: 2 channels | stream << 16 | sample rate in kHz << 24 (0 = 48 in older files), then
 * frames x 2 big-endian int16. Writes at least WR_AUD_FLUSH frames unless `all`. */
static bool aring_flush(aring_t *a, bool all) {
    if (!s_seg_open || !a->ring) return false;
    uint32_t w = __atomic_load_n(&a->w, __ATOMIC_ACQUIRE), r = a->r;
    if (w - r > a->frames - 2048u) { /* the writer fell behind: skip to the newer half */
        uint32_t nr = w - a->frames / 2u;
        s_aud_dropped += nr - r;
        r = nr;
    }
    uint32_t avail = w - r;
    if (avail > WR_AUD_FLUSH) avail = WR_AUD_FLUSH;
    if (avail == 0 || (!all && avail < WR_AUD_FLUSH)) {
        a->r = r;
        return false;
    }
    uint8_t *h = s_fs_small;
    memset(h, 0, 64);
    memcpy(h, "AUDI", 4);
    put_be32(h + 4, (uint32_t) OSTicksToMicroseconds(aring_time(a, r) - s_rec_start));
    put_be32(h + 8, avail);
    put_be32(h + 12, 2u | (a->stream << 16) | ((a->rate / 1000u) << 24));
    stage_write(h, 16, false);
    uint32_t start = r % a->frames, first = avail;
    if (start + first > a->frames) first = a->frames - start;
    stage_write((const uint8_t *) &a->ring[start * 2], first * 4u, false);
    if (first < avail) stage_write((const uint8_t *) &a->ring[0], (avail - first) * 4u, false);
    a->r = r + avail;
    return true;
}

/* HOME Menu rings live in plugin memory (shared across processes): TV + GamePad mix, and GamePad alone. */
static int16_t s_htv_ring[57600u * 2u], s_hdrc_ring[57600u * 2u];
static aring_t s_ar_htv  = {.ring = s_htv_ring, .frames = 57600u, .stream = 0};
static aring_t s_ar_hdrc = {.ring = s_hdrc_ring, .frames = 57600u, .stream = 1};

static bool audio_flush_all(bool all) {
    return aring_flush(&s_ar_tv, all) || aring_flush(&s_ar_htv, all) || aring_flush(&s_ar_drc, all) ||
           aring_flush(&s_ar_hdrc, all);
}

static AXDeviceFinalMixCallback s_axd_prev = NULL; /* game's DRC callback */

static void ax_drc_cb(void *arg) {
    if (s_axd_prev) s_axd_prev(arg);
    if (s_ax_bg || !s_aud_on || !s_streams[1].wanted) return;
    aring_put(&s_ar_drc, (const uint32_t *) arg, NULL);
}

static void ax_tv_cb(void *arg) {
    if (s_ax_prev) s_ax_prev(arg); /* the game's own processing first */
    s_ax_calls++;
    const uint32_t *w = (const uint32_t *) arg;
    if (!w || s_ax_bg || !plausible_ptr(w[0])) return;
    uint32_t nch = w[1] >> 16, nsmp = w[1] & 0xFFFFu;
    const uint32_t *chs = (const uint32_t *) (uintptr_t) w[0];
    if (nch < 2 || nch > 8 || nsmp < 32u || nsmp > 1024u || !plausible_ptr(chs[0]) || !plausible_ptr(chs[1])) {
        s_aud_bad++;
        s_aud_bad_layout = w[1];
        return;
    }
    for (uint32_t c = 0; c < nch && c < 6; c++) { /* diagnostics: per-channel peaks, every 8th sample */
        if (!plausible_ptr(chs[c])) continue;
        const int32_t *x = (const int32_t *) (uintptr_t) chs[c];
        int32_t pk       = s_aud_peak[c];
        for (uint32_t i = 0; i < nsmp; i += 8) {
            int32_t v = x[i] < 0 ? -x[i] : x[i];
            if (v > pk) pk = v;
        }
        s_aud_peak[c] = pk;
    }
    if (!s_aud_on) return;
    aring_put(&s_ar_tv, w, NULL);
}


static bool ax_resolve(void) {
    static const char *const libs[] = {"sndcore2.rpl", "snd_core.rpl"};
    for (int i = 0; i < 2; i++) {
        OSDynLoad_Module m = NULL;
        if (OSDynLoad_IsModuleLoaded(libs[i], &m) != OS_DYNLOAD_OK || !m) continue;
        void *a = NULL, *g = NULL, *r = NULL;
        OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, "AXIsInit", &a);
        OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, "AXGetDeviceFinalMixCallback", &g);
        OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, "AXRegisterDeviceFinalMixCallback", &r);
        wr_log("audio: %s loaded isinit=%p get=%p reg=%p", libs[i], a, g, r);
        if (a && g && r) {
            s_ax_isinit = (ax_isinit_fn) a;
            s_ax_getcb  = (ax_getcb_fn) g;
            s_ax_regcb  = (ax_regcb_fn) r;
            s_ax_lib    = libs[i];
            return true;
        }
    }
    return false;
}

/* ---------------------------------------------------------------------------------------------------------------
 * HOME Menu audio (v0.5.5). The HOME Menu has its own AX instance. From its process (our swap hook runs there), we
 * install a final-mix tap through whichever AX library it loaded, and write its front L/R into a ring in plugin
 * memory (shared between processes; the game's audio ring is in the game's own heap and unreachable from HOME).
 * The tap stays installed in the resident HOME process but only records while the game is in the background with a
 * session running; the game's writer stores it as ordinary AUDI records on the same timeline.
 * ------------------------------------------------------------------------------------------------------------- */
static volatile bool s_home_audio_on = false;
static volatile bool s_hax_installed = false;
static AXDeviceFinalMixCallback s_hax_prev = NULL;
static volatile uint32_t s_hax_calls = 0, s_hax_bad = 0, s_hax_layout = 0, s_hax_lib = 0, s_hax_reinstalls = 0;
/* v0.5.6 diagnostics: HOME audio was captured but silent in channels 0/1, so log every channel's peak, for the TV
 * and the GamePad (DRC) device, to find where the HOME Menu's sound actually goes. */
static volatile int32_t s_hax_peak[2][8];
static volatile uint32_t s_hax_drc_calls = 0, s_hax_drc_layout = 0;
static AXDeviceFinalMixCallback s_hax_drc_prev = NULL;

static void hax_peaks(uint32_t dev, const uint32_t *w) {
    if (!w || !plausible_ptr(w[0])) return;
    uint32_t nch = w[1] >> 16, nsmp = w[1] & 0xFFFFu;
    const uint32_t *chs = (const uint32_t *) (uintptr_t) w[0];
    for (uint32_t c = 0; c < nch && c < 8; c++) {
        if (!plausible_ptr(chs[c]) || nsmp > 1024u) continue;
        const int32_t *x = (const int32_t *) (uintptr_t) chs[c];
        int32_t pk       = s_hax_peak[dev][c];
        for (uint32_t i = 0; i < nsmp; i += 4) {
            int32_t v = x[i] < 0 ? -x[i] : x[i];
            if (v > pk) pk = v;
        }
        s_hax_peak[dev][c] = pk;
    }
}

/* Inside HOME the navigation sounds play on the GamePad. The HOME Menu's GamePad mix goes into the GamePad video's
 * audio (v0.6.1) and is also mixed into the TV audio, since HOME is the one place where the TV video should carry
 * GamePad sound (user decision, v0.6.2). The DRC callback keeps its latest block; the TV callback adds it in. */
static int16_t s_hdrc_block[WR_AUD_BLOCK * 2];
static volatile uint32_t s_hdrc_seq = 0, s_hdrc_used = 0;

static ax_getcb_fn s_hax_get = NULL; /* resolved in the HOME Menu process */
static ax_regcb_fn s_hax_reg = NULL;
static uint32_t s_hax_check = 0;

static void ax_home_drc_cb(void *arg) {
    if (s_hax_drc_prev) s_hax_drc_prev(arg);
    s_hax_drc_calls++;
    const uint32_t *w = (const uint32_t *) arg;
    if (!w || !plausible_ptr(w[0])) return;
    s_hax_drc_layout = w[1];
    hax_peaks(1, w);
    uint32_t nch = w[1] >> 16, nsmp = w[1] & 0xFFFFu;
    const uint32_t *chs = (const uint32_t *) (uintptr_t) w[0];
    if (nch >= 2 && nsmp <= WR_AUD_BLOCK && plausible_ptr(chs[0]) && plausible_ptr(chs[1])) {
        const int32_t *l = (const int32_t *) (uintptr_t) chs[0];
        const int32_t *r = (const int32_t *) (uintptr_t) chs[1];
        for (uint32_t i = 0; i < nsmp; i++) {
            s_hdrc_block[i * 2]     = sat16(l[i]);
            s_hdrc_block[i * 2 + 1] = sat16(r[i]);
        }
        s_hdrc_seq++;
    }
    if (s_home_audio_on && s_streams[1].wanted) aring_put(&s_ar_hdrc, w, NULL);
}

static void ax_home_cb(void *arg) {
    if (s_hax_prev) s_hax_prev(arg);
    s_hax_calls++;
    const uint32_t *w = (const uint32_t *) arg;
    if (!w || !plausible_ptr(w[0])) return;
    s_hax_layout = w[1];
    hax_peaks(0, w);
    uint32_t nch = w[1] >> 16, nsmp = w[1] & 0xFFFFu;
    const uint32_t *chs = (const uint32_t *) (uintptr_t) w[0];
    if (nch < 2 || nch > 8 || nsmp < 32u || nsmp > 1024u || !plausible_ptr(chs[0]) || !plausible_ptr(chs[1])) {
        s_hax_bad++;
        return;
    }
    if (!s_home_audio_on) return;
    bool add_drc = s_hdrc_seq != s_hdrc_used && nsmp <= WR_AUD_BLOCK; /* a fresh GamePad block since the last one */
    s_hdrc_used  = s_hdrc_seq;
    aring_put(&s_ar_htv, w, add_drc ? s_hdrc_block : NULL);
}

/* Runs in the HOME Menu process (from our swap hook). Function pointers are resolved there, per process. */
static void home_audio_tick(void) {
    if (!s_cfg_home) return;
    /* v0.5.5 recorded HOME audio only on the first HOME visit: the HOME Menu re-registers its own final-mix callback
     * (or restarts AX) each time it opens, replacing ours. Re-check about twice a second and re-chain. */
    if (s_hax_installed) {
        if (++s_hax_check < 30u) return;
        s_hax_check                  = 0;
        AXDeviceFinalMixCallback cur = NULL;
        s_hax_get(AX_DEVICE_TYPE_TV, &cur);
        if (cur != ax_home_cb) {
            s_hax_prev = cur;
            s_hax_reg(AX_DEVICE_TYPE_TV, ax_home_cb);
            s_hax_reinstalls++;
        }
        cur = NULL;
        s_hax_get(AX_DEVICE_TYPE_DRC, &cur);
        if (cur != ax_home_drc_cb) {
            s_hax_drc_prev = cur == ax_home_drc_cb ? NULL : cur;
            s_hax_reg(AX_DEVICE_TYPE_DRC, ax_home_drc_cb);
        }
        return;
    }
    static const char *const libs[] = {"sndcore2.rpl", "snd_core.rpl"};
    for (int i = 0; i < 2; i++) {
        OSDynLoad_Module m = NULL;
        if (OSDynLoad_IsModuleLoaded(libs[i], &m) != OS_DYNLOAD_OK || !m) continue;
        void *a = NULL, *g = NULL, *r = NULL;
        OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, "AXIsInit", &a);
        OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, "AXGetDeviceFinalMixCallback", &g);
        OSDynLoad_FindExport(m, OS_DYNLOAD_EXPORT_FUNC, "AXRegisterDeviceFinalMixCallback", &r);
        if (!a || !g || !r || !((ax_isinit_fn) a)()) continue;
        s_hax_get = (ax_getcb_fn) g;
        s_hax_reg = (ax_regcb_fn) r;
        s_hax_get(AX_DEVICE_TYPE_TV, &s_hax_prev);
        if (s_hax_prev == ax_home_cb) s_hax_prev = NULL; /* never chain to ourselves */
        s_hax_reg(AX_DEVICE_TYPE_TV, ax_home_cb);
        s_hax_installed = true;
        s_hax_lib       = (uint32_t) i + 1u;
        return;
    }
}


static void audio_probe_remove(void) {
    if (s_ax_installed && s_ax_regcb) {
        s_ax_regcb(AX_DEVICE_TYPE_TV, s_ax_prev);
        s_ax_regcb(AX_DEVICE_TYPE_DRC, s_axd_prev);
        wr_log("audio: callback removed");
    }
    s_ax_installed = false;
}

static void audio_probe_tick(OSTime now) {
    if (s_ax_bg || OSTicksToSeconds(now - s_ax_last_log) < 3) return;
    uint32_t secs = (uint32_t) OSTicksToSeconds(now - s_ax_last_log);
    s_ax_last_log = now;
    if (!s_ax_installed) {
        if (!s_ax_lib && !ax_resolve()) {
            wr_log("audio: no AX library loaded yet");
            return;
        }
        if (!s_ax_isinit()) {
            wr_log("audio: %s not initialised yet", s_ax_lib);
            return;
        }
        s_ax_getcb(AX_DEVICE_TYPE_TV, &s_ax_prev);
        AXResult r     = s_ax_regcb(AX_DEVICE_TYPE_TV, ax_tv_cb);
        s_ax_getcb(AX_DEVICE_TYPE_DRC, &s_axd_prev);
        if (s_axd_prev == ax_drc_cb) s_axd_prev = NULL;
        s_ax_regcb(AX_DEVICE_TYPE_DRC, ax_drc_cb);
        s_ax_installed = true;
        s_ax_calls     = 0;
        wr_log("audio: installed on %s r=%d prev=%p", s_ax_lib, r, (void *) s_ax_prev);
        return;
    }
    AXDeviceFinalMixCallback cur = NULL;
    s_ax_getcb(AX_DEVICE_TYPE_TV, &cur);
    if (cur != ax_tv_cb) { /* the game registered its own since: chain it */
        s_ax_prev = cur;
        s_ax_regcb(AX_DEVICE_TYPE_TV, ax_tv_cb);
        wr_log("audio: re-chained game callback %p", (void *) cur);
    }
    cur = NULL;
    s_ax_getcb(AX_DEVICE_TYPE_DRC, &cur);
    if (cur != ax_drc_cb) {
        s_axd_prev = cur;
        s_ax_regcb(AX_DEVICE_TYPE_DRC, ax_drc_cb);
    }
    wr_log("audio: calls/s=%u bad=%u (layout %08X) captured=%u dropped=%u peaks=%d %d %d %d %d %d",
           s_ax_calls / (secs ? secs : 1), s_aud_bad, s_aud_bad_layout, s_ar_tv.w, s_aud_dropped, s_aud_peak[0], s_aud_peak[1], s_aud_peak[2], s_aud_peak[3],
           s_aud_peak[4], s_aud_peak[5]);
    for (int c = 0; c < 6; c++) s_aud_peak[c] = 0;
    s_ax_calls = 0;
}

/* TVii -> viewer: on the Wii U Menu the TVii icon calls SYSSwitchTo(SYSAPP_PFID_TVII). Launch our
 * viewer through RPXLoader instead (resolved at run time; no librpxloader needed). Nothing on the
 * console's system storage is changed. */
#define WR_VIEWER_WUHB "wiiu/apps/wiiu-recorder-viewer.wuhb" /* relative to the SD root */
static bool launch_viewer(void) {
    OSDynLoad_Module rl = NULL;
    int32_t (*launch)(const char *) = NULL;
    if (OSDynLoad_Acquire("homebrew_rpx_loader", &rl) != OS_DYNLOAD_OK) {
        wr_log("tvii: RPXLoader module not found");
        return false;
    }
    if (OSDynLoad_FindExport(rl, OS_DYNLOAD_EXPORT_FUNC, "RL_LaunchHomebrew", (void **) &launch) != OS_DYNLOAD_OK || !launch) {
        wr_log("tvii: RL_LaunchHomebrew missing");
        return false;
    }
    int32_t r = launch(WR_VIEWER_WUHB);
    wr_log("tvii: RL_LaunchHomebrew(%s) = %d", WR_VIEWER_WUHB, (int) r);
    return r == 0;
}

DECL_FUNCTION(int32_t, SYSSwitchTo, SysAppPFID pfid) {
    wr_log("menu: SYSSwitchTo(%d)", (int) pfid);
    if (s_cfg_tvii && pfid == SYSAPP_PFID_TVII && launch_viewer()) return 0;
    return real_SYSSwitchTo(pfid);
}
WUPS_MUST_REPLACE_FOR_PROCESS(SYSSwitchTo, WUPS_LOADER_LIBRARY_SYSAPP, SYSSwitchTo, WUPS_FP_TARGET_PROCESS_WII_U_MENU);

DECL_FUNCTION(int32_t, _SYSSwitchTo, SysAppPFID pfid) {
    wr_log("menu: _SYSSwitchTo(%d)", (int) pfid);
    if (s_cfg_tvii && pfid == SYSAPP_PFID_TVII && launch_viewer()) return 0;
    return real__SYSSwitchTo(pfid);
}
WUPS_MUST_REPLACE_FOR_PROCESS(_SYSSwitchTo, WUPS_LOADER_LIBRARY_SYSAPP, _SYSSwitchTo, WUPS_FP_TARGET_PROCESS_WII_U_MENU);

/* TVii icon on the Wii U Menu. men.rpx (USA, title version 213 = 5.5.2) hides the TVii tile when a tiny
 * check at .text+0x1e0a10 (`return cfg->field16 == 0;`) says so. Make it return 1 (same change Rosé
 * Patcher makes on 5.5.5+). Only applied if the exact original bytes are there; nothing on system storage
 * changes. */
static bool is_wiiu_menu(uint64_t t) {
    return t == 0x0005001010040000ull || t == 0x0005001010040100ull || t == 0x0005001010040200ull;
}
#define WR_MEN_TVII_OFF  0x001e0a10u
static uint32_t s_men_text = 0;

/* Menu crash logger: where it died, as men.rpx text offsets when inside it. */
static void men_log_addr(const char *what, uint32_t a) {
    if (s_men_text && a >= s_men_text && a < s_men_text + 0x400000u)
        wr_log("crash: %s %08X = men +%06X", what, (unsigned) a, (unsigned) (a - s_men_text));
    else
        wr_log("crash: %s %08X", what, (unsigned) a);
}
static BOOL men_crash_cb(OSContext *c, const char *kind) {
    wr_log("crash: %s in Menu, srr0=%08X lr=%08X dar=%08X dsisr=%08X r1=%08X r3=%08X", kind, (unsigned) c->srr0,
           (unsigned) c->lr, (unsigned) c->dar, (unsigned) c->dsisr, (unsigned) c->gpr[1], (unsigned) c->gpr[3]);
    men_log_addr("pc", c->srr0);
    men_log_addr("lr", c->lr);
    uint32_t sp = c->gpr[1];
    for (int i = 0; i < 12 && sp && OSIsAddressValid(sp) && OSIsAddressValid(sp + 4); i++) {
        uint32_t next = *(uint32_t *) (uintptr_t) sp;
        if (!next || !OSIsAddressValid(next + 4)) break;
        men_log_addr("frame", *(uint32_t *) (uintptr_t) (next + 4));
        sp = next;
    }
    return FALSE;
}
static BOOL men_dsi_cb(OSContext *c) { return men_crash_cb(c, "DSI"); }
static BOOL men_isi_cb(OSContext *c) { return men_crash_cb(c, "ISI"); }
static BOOL men_prog_cb(OSContext *c) { return men_crash_cb(c, "PROGRAM"); }
static BOOL men_align_cb(OSContext *c) { return men_crash_cb(c, "ALIGNMENT"); }

/* Patch the one instruction in place (srwi r3,r0,5 -> li r3,1), like Rosé Patcher. A function hook is not
 * possible: callers rely on the check leaving r4-r11 untouched, and the hook's jump clobbers r11 (v0.8.6-8 DSI'd
 * at men +1E1900). The code is found by its exact bytes in the Menu's code area; written with Aroma's
 * KernelCopyData (homebrew_kernel), resolved at run time. RAM only. */
static uint32_t s_men_tvii_instr = 0; /* address of the patched srwi, 0 = not patched */
static void (*s_kcopy)(uint32_t dst, uint32_t src, uint32_t len) = NULL;

static bool men_write_instr(uint32_t addr, uint32_t value) {
    if (!s_kcopy) {
        OSDynLoad_Module km = NULL;
        if (OSDynLoad_Acquire("homebrew_kernel", &km) != OS_DYNLOAD_OK ||
            OSDynLoad_FindExport(km, OS_DYNLOAD_EXPORT_FUNC, "KernelCopyData", (void **) &s_kcopy) != OS_DYNLOAD_OK)
            s_kcopy = NULL;
        if (!s_kcopy) { wr_log("tvii icon: KernelCopyData unavailable"); return false; }
    }
    static uint32_t v __attribute__((aligned(32)));
    v = value;
    DCFlushRange(&v, 4);
    s_kcopy((uint32_t) OSEffectiveToPhysical(addr), (uint32_t) OSEffectiveToPhysical((uint32_t) (uintptr_t) &v), 4);
    DCFlushRange((void *) (uintptr_t) addr, 4);
    ICInvalidateRange((void *) (uintptr_t) addr, 4);
    return *(volatile uint32_t *) (uintptr_t) addr == value;
}

/* Rename the TVii icon's label: the Menu's messages (AllMessage.szs, UTF-16BE) are decompressed into its heap at
 * start-up. A short-lived thread scans the Menu's memory a few times and rewrites "Nintendo TVii" to "Riiplay"
 * inside each string in place (shorter, so the rest is NUL-padded). Nothing on storage changes. */
static const uint16_t s_tvii_u16[] = {'N', 'i', 'n', 't', 'e', 'n', 'd', 'o', ' ', 'T', 'V', 'i', 'i'};
static const uint16_t s_riiplay_u16[] = {'R', 'i', 'i', 'p', 'l', 'a', 'y'};
#define WR_TVII_LEN    13u
#define WR_RIIPLAY_LEN 7u

/* p points at "Nintendo TVii" inside a NUL-terminated UTF-16 string; rewrite that string. */
static void men_rename_at(uint16_t *p, uint32_t limit) {
    uint16_t *src = p + WR_TVII_LEN, *dst = p;
    for (uint32_t i = 0; i < WR_RIIPLAY_LEN; i++) *dst++ = s_riiplay_u16[i];
    uint32_t n = 0;
    while (n < limit && src[n] != 0) n++;
    for (uint32_t i = 0; i < n; i++) dst[i] = src[i];
    for (uint32_t i = n; i < n + (WR_TVII_LEN - WR_RIIPLAY_LEN); i++) dst[i] = 0;
    DCFlushRange(p, (WR_TVII_LEN + n) * 2);
}

static uint32_t men_rename_pass(void) {
    uint32_t done = 0;
    for (uint32_t page = 0x10000000u; page < 0x50000000u; page += 0x1000u) {
        if (!OSIsAddressValid(page)) continue;
        const uint32_t *w = (const uint32_t *) (uintptr_t) page;
        for (uint32_t i = 0; i < 0x1000u / 4u; i++) {
            /* "Nintendo" holds "nt" at an even char offset or "te" at an odd one, so one of them is 4-aligned */
            uint16_t *cand;
            if (w[i] == 0x006E0074u) cand = (uint16_t *) &w[i] - 2;       /* N i [n t] */
            else if (w[i] == 0x00740065u) cand = (uint16_t *) &w[i] - 3;  /* N i n [t e] */
            else continue;
            uint32_t a = (uint32_t) (uintptr_t) cand;
            if (a < page || a + WR_TVII_LEN * 2 + 64 > page + 0x2000u) continue;
            if (!OSIsAddressValid(page + 0x1000u) && a + WR_TVII_LEN * 2 + 64 > page + 0x1000u) continue;
            if (memcmp(cand, s_tvii_u16, sizeof(s_tvii_u16)) != 0) continue;
            men_rename_at(cand, 256);
            done++;
        }
    }
    return done;
}

static OSThread s_rename_thread __attribute__((aligned(16)));
static uint8_t s_rename_stack[0x4000] __attribute__((aligned(16)));
static int men_rename_main(int argc, void *argv) {
    (void) argc; (void) argv;
    static const uint32_t delays_ms[] = {1500, 3000, 5000, 8000, 12000};
    uint32_t total = 0;
    for (uint32_t i = 0; i < sizeof(delays_ms) / sizeof(delays_ms[0]); i++) {
        OSSleepTicks(OSMillisecondsToTicks(delays_ms[i]));
        uint32_t n = men_rename_pass();
        total += n;
        wr_log("tvii label: pass %u renamed %u (total %u)", (unsigned) i, (unsigned) n, (unsigned) total);
    }
    return 0;
}
static void men_rename_start(void) {
    memset(&s_rename_thread, 0, sizeof(s_rename_thread));
    if (OSCreateThread(&s_rename_thread, (OSThreadEntryPointFn) (void *) men_rename_main, 0, NULL,
                       s_rename_stack + sizeof(s_rename_stack), sizeof(s_rename_stack), 31,
                       OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
        OSSetThreadName(&s_rename_thread, "wiiu-recorder tvii label");
        OSDetachThread(&s_rename_thread);
        OSResumeThread(&s_rename_thread);
    }
}

static void men_show_tvii(void) {
    if (s_men_tvii_instr) return;
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_DSI, men_dsi_cb);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ISI, men_isi_cb);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_PROGRAM, men_prog_cb);
    OSSetExceptionCallbackEx(OS_EXCEPTION_MODE_GLOBAL_ALL_CORES, OS_EXCEPTION_TYPE_ALIGNMENT, men_align_cb);
    /* lis r12,?; lwz r12,?(r12); lwz r0,16(r12); cntlzw r0,r0; srwi r3,r0,5; blr; stwu r1,-136(r1); stmw r20,88(r1) */
    static const uint32_t tail[6] = {0x800c0010, 0x7c000034, 0x5403d97e, 0x4e800020, 0x9421ff78, 0xbe810058};
    uint32_t found = 0, hits = 0;
    for (uint32_t page = 0x0D000000u; page < 0x10000000u; page += 0x1000u) {
        if (!OSIsAddressValid(page)) continue;
        const uint32_t *w = (const uint32_t *) (uintptr_t) page;
        for (uint32_t i = 0; i < 0x1000u / 4u - 8u; i++) {
            if (w[i + 4] != 0x5403d97eu || (w[i] >> 16) != 0x3d80u || (w[i + 1] >> 16) != 0x818cu) continue;
            if (memcmp(&w[i + 2], tail, sizeof(tail)) != 0) continue;
            found = (uint32_t) (uintptr_t) &w[i];
            hits++;
        }
    }
    wr_log("tvii icon: check function at %08X (hits=%u)", (unsigned) found, (unsigned) hits);
    if (hits != 1) return;
    s_men_text = found - 0x1e0a10u;
    if (men_write_instr(found + 16, 0x38600001u)) s_men_tvii_instr = found + 16; /* li r3,1 */
    wr_log("tvii icon: patched=%d", s_men_tvii_instr ? 1 : 0);
}


/* Library exports, so use the library-export patch type (executable-by-name does not resolve them). */
static function_replacement_data_t s_patches[] = {
    REPLACE_FUNCTION_FOR_PROCESS(GX2SwapScanBuffers, LIBRARY_GX2, GX2SwapScanBuffers, FP_TARGET_PROCESS_ALL),
    REPLACE_FUNCTION_FOR_PROCESS(GX2CopyColorBufferToScanBuffer, LIBRARY_GX2, GX2CopyColorBufferToScanBuffer,
                                 FP_TARGET_PROCESS_ALL),
    REPLACE_FUNCTION_FOR_PROCESS(VPADRead, LIBRARY_VPAD, VPADRead, FP_TARGET_PROCESS_ALL),
    REPLACE_FUNCTION_FOR_PROCESS(GX2SetContextState, LIBRARY_GX2, GX2SetContextState, FP_TARGET_PROCESS_ALL),
};

/* Everything above belonged to the previous process (heap, threads, FS client, patches); forget it. */
static void reset_for_new_process(void) {
    for (uint32_t i = 0; i < WR_PATCHES; i++) {
        if (s_patch_handles[i]) FunctionPatcher_RemoveFunctionPatch(s_patch_handles[i]);
        s_patch_handles[i] = 0;
    }
    s_men_tvii_instr = 0; /* the old Menu process (and its patched code) is gone */
    s_men_text = 0;
    s_patched_game = false;
    memset(s_streams, 0, sizeof(s_streams));
    memset(&s_gs, 0, sizeof(s_gs)); /* its memory was the previous process's heap */
    s_game_ctx   = NULL;
    s_gs_own_ctx = false;
    memset(s_last_src, 0, sizeof(s_last_src));
    s_seen_src[0] = s_seen_src[1] = false;
    s_shared_ready = s_shared_failed = false;
    cpu_free_all(); /* the previous process's threads are gone, so nothing uses these any more */
    memset(s_ring, 0, sizeof(s_ring));
    s_frame[0] = s_frame[1] = NULL;
    s_stage = NULL;
    s_stage_len = 0;
    s_enc_slot = s_wr_slot = 0;
    s_enc_busy[0] = s_enc_busy[1] = false;
    s_enc_claim[0] = s_enc_claim[1] = 0;
    s_stop_threads = s_open_req = s_close_req = s_file_open = s_file_failed = false;
    s_warmed_up = false;
    s_encoder[0] = s_encoder[1] = s_writer = s_copier = NULL;
    s_copy_head = s_copy_tail = 0;
    s_clip_req_head = s_clip_req_tail = s_clip_res_head = s_clip_res_tail = 0;
    s_last_save_press = 0;
    s_copy_block = NULL;
    s_copy_buf = NULL;
    s_sess = SESS_OFF;
    s_manual = s_replay_failed = false;
    s_manual_pending = false;
    s_keep_req = s_unkeep_req = s_keeping = false;
    s_finish_pending = false;
    s_stop_note = 0;
    s_seg_open = false;
    s_seg_count = 0;
    s_saved_event = 0;
    s_save_request = false;

    s_fs_client = NULL;
    s_fs_block = NULL;
    s_fs_small = NULL;
    s_toggle_request = false;
    s_prewarm_started = false;
    s_warm_req = false;
    s_pad_hold = 0;
    s_game_upid = 0;
    s_ax_installed = false;
    s_ax_prev = NULL;
    s_aud_on = false;
    s_ar_tv.ring = s_ar_drc.ring = NULL; /* freed with the other plugin-heap buffers */
    s_ar_tv.w = s_ar_tv.r = s_ar_tv.tn = 0;
    s_ar_drc.w = s_ar_drc.r = s_ar_drc.tn = 0;
    s_axd_prev = NULL;
    s_ax_lib = NULL;
    s_ax_bg = false;
}

static bool is_game_title(uint64_t title) {
    return (title >> 32) == 0x00050000u; /* applications; excludes system apps (00050010) and the menus */
}

/* ============================================================================================================
 * WUPS hooks
 * ========================================================================================================== */
INITIALIZE_PLUGIN() {
    log_init_for_process();
    storage_get_bool("enabled", &s_cfg_enabled);
    storage_get_u32("fps", &s_cfg_fps);
    storage_get_u32("res", &s_cfg_res);
    storage_get_u32("quality", &s_cfg_quality);
    storage_get_u32("max_minutes", &s_cfg_max_min);
    storage_get_u32("combo", &s_cfg_combo);
    storage_get_u32("screens", &s_cfg_screens);
    storage_get_u32("gamepad_rate", &s_cfg_gp_div);
    storage_get_bool("prewarm", &s_cfg_prewarm);
    storage_get_bool("buttons", &s_cfg_buttons);
    storage_get_bool("sdlog", &s_cfg_sdlog);
    storage_get_bool("tvii_redirect", &s_cfg_tvii);
    s_cfg_home = true; /* not a setting any more: a recording should never stop at the HOME Menu */
    storage_get_u32("replay", &s_cfg_replay_s);
    storage_get_u32("save_combo", &s_cfg_save_combo);
    storage_get_u32("wm_combo", &s_cfg_wm_combo);
    storage_get_u32("wm_save_combo", &s_cfg_wm_save_combo);
    storage_get_u32("clip_fresh", &s_cfg_clip_fresh);
    storage_get_u32("rec_save", &s_cfg_rec_save);
    WUPSStorageAPI_SaveStorage(false);

    WUPSConfigAPIOptionsV1 options = {.name = "Capture Plugin"};
    WUPSConfigAPIStatus cs = WUPSConfigAPI_Init(options, config_opened, config_closed);
    WUPSButtonCombo_ComboStatus status = WUPS_BUTTON_COMBO_COMBO_STATUS_INVALID_STATUS;
    WUPSButtonCombo_Error be = WUPSButtonComboAPI_AddButtonComboPressDown(
        "wiiu-recorder: record", (WUPSButtonCombo_Buttons) s_cfg_combo, on_record_combo, NULL, &s_combo_handle, &status);
    WUPSButtonCombo_ComboStatus status2 = WUPS_BUTTON_COMBO_COMBO_STATUS_INVALID_STATUS;
    WUPSButtonCombo_Error be2 = WUPSButtonComboAPI_AddButtonComboPressDown(
        "wiiu-recorder: save replay", (WUPSButtonCombo_Buttons) s_cfg_save_combo, on_save_combo, NULL,
        &s_save_combo_handle, &status2);
    WUPSButtonCombo_ComboStatus st3 = WUPS_BUTTON_COMBO_COMBO_STATUS_INVALID_STATUS, st4 = st3;
    WUPSButtonCombo_Error be3 = WUPSButtonComboAPI_AddButtonComboHoldEx(
        "wiiu-recorder: record (Wii Remote)", WUPS_BUTTON_COMBO_CONTROLLER_WPAD, (WUPSButtonCombo_Buttons) s_cfg_wm_combo,
        WM_HOLD_MS, on_record_combo, NULL, true, &s_wm_combo_handle, &st3);
    WUPSButtonCombo_Error be4 = WUPSButtonComboAPI_AddButtonComboHoldEx(
        "wiiu-recorder: save clip (Wii Remote)", WUPS_BUTTON_COMBO_CONTROLLER_WPAD,
        (WUPSButtonCombo_Buttons) s_cfg_wm_save_combo, WM_HOLD_MS, on_save_combo, NULL, true, &s_wm_save_combo_handle,
        &st4);
    wr_log("%s loaded config=%d combos=%d/%d/%d/%d status=%d/%d/%d/%d replay_s=%u", WR_VERSION, cs, be, be2, be3, be4,
           status, status2, st3, st4, s_cfg_replay_s);
}

DEINITIALIZE_PLUGIN() {
    WUPSButtonComboAPI_RemoveButtonCombo(s_combo_handle);
    WUPSButtonComboAPI_RemoveButtonCombo(s_save_combo_handle);
    WUPSButtonComboAPI_RemoveButtonCombo(s_wm_combo_handle);
    WUPSButtonComboAPI_RemoveButtonCombo(s_wm_save_combo_handle);
}

ON_APPLICATION_START() {
    if (process_changed()) {
        log_init_for_process();
        reset_for_new_process();
    }
    s_notify_ready = NotificationModule_InitLibrary() == NOTIFICATION_MODULE_RESULT_SUCCESS;
    uint64_t title = OSGetTitleID();
    if (s_cfg_tvii && is_wiiu_menu(title)) {
        men_show_tvii();
        men_rename_start();
    }
    if (!is_game_title(title) || s_patched_game) return;
    s_app_start = OSGetTime();
    s_game_upid = OSGetUPID();
    if (FunctionPatcher_InitLibrary() != FUNCTION_PATCHER_RESULT_SUCCESS) {
        wr_log("FunctionPatcher unavailable");
        return;
    }
    bool ok = true;
    for (uint32_t i = 0; i < WR_PATCHES; i++) {
        bool patched = false;
        ok = FunctionPatcher_AddFunctionPatch(&s_patches[i], &s_patch_handles[i], &patched) ==
                 FUNCTION_PATCHER_RESULT_SUCCESS && ok;
    }
    s_patched_game = ok;
    wr_log("game 0x%016llX hooks=%d", (unsigned long long) title, ok ? 1 : 0);
    WUPSButtonCombo_ComboStatus cs[4] = {0, 0, 0, 0};
    WUPSButtonComboAPI_GetButtonComboStatus(s_combo_handle, &cs[0]);
    WUPSButtonComboAPI_GetButtonComboStatus(s_save_combo_handle, &cs[1]);
    WUPSButtonComboAPI_GetButtonComboStatus(s_wm_combo_handle, &cs[2]);
    WUPSButtonComboAPI_GetButtonComboStatus(s_wm_save_combo_handle, &cs[3]);
    wr_log("combo status (1 valid, 2 conflict): record=%d clip=%d wiimote record=%d wiimote clip=%d", cs[0], cs[1],
           cs[2], cs[3]);
}

ON_APPLICATION_REQUESTS_EXIT() {
    s_ax_bg = true;
    audio_probe_remove();
    if (s_sess == SESS_ON || s_sess == SESS_STARTING) {
        stop_session("game exit"); /* a manual recording is moved into its folder; Replay segments are deleted */
    }
    /* Give the writer up to ~3 s to drain the ring and close the file, so the recording stays complete. */
    for (int i = 0; i < 150 && (s_file_open || s_close_req); i++) {
        OSSleepTicks(OSMillisecondsToTicks(20));
    }
    s_stop_threads = true;
    if (s_fs_client) {
        FSDelClient(s_fs_client, FS_ERROR_FLAG_ALL);
        s_fs_client = NULL;
    }
}

/* HOME Menu / other foreground switches: take the audio probe out of the game's mixer while the game is in the
 * background, and log the switch (the capture itself stops anyway: the game does not render in the background). */
ON_RELEASE_FOREGROUND() {
    s_ar_htv.r      = s_ar_htv.w;
    s_ar_hdrc.r     = s_ar_hdrc.w;
    s_home_audio_on = s_cfg_home && s_sess == SESS_ON; /* the HOME Menu's audio fills the gap */
    s_ax_bg = true;
    audio_probe_remove();
    wr_log("foreground released (written=%u ring=%u session=%d)", s_written, ring_used(), s_sess);
}

ON_ACQUIRED_FOREGROUND() {
    s_home_audio_on = false;
    s_ax_bg = false;
    wr_log("foreground acquired");
    wr_log("menu probe: other process upid=%u title=%016llX tv_copies=%u (%ux%u fmt=0x%X aa=%u) drc_copies=%u "
           "(%ux%u fmt=0x%X aa=%u) swaps=%u",
           s_foreign_upid, (unsigned long long) s_foreign_title, s_foreign_copies[0], s_foreign_w[0], s_foreign_h[0],
           s_foreign_fmt[0], s_foreign_aa[0], s_foreign_copies[1], s_foreign_w[1], s_foreign_h[1], s_foreign_fmt[1],
           s_foreign_aa[1], s_foreign_swaps);
    wr_log("menu probe: game threads while away: written=%u ring=%u session=%d", s_written, ring_used(), s_sess);
    wr_log("home capture: frames tv=%u gp=%u encoded tv=%u gp=%u dropped tv=%u gp=%u alloc_fail=%u/%u mismatch=%u/%u "
           "downscale_max_ms=%u",
           s_hb_copies[0], s_hb_copies[1], s_xf_done[0], s_xf_done[1], s_xf_dropped[0], s_xf_dropped[1],
           s_hb_alloc_fail[0], s_hb_alloc_fail[1], s_hb_mismatch[0], s_hb_mismatch[1], s_hb_us_max / 1000u);
    s_hb_copies[0] = s_hb_copies[1] = s_xf_done[0] = s_xf_done[1] = s_xf_dropped[0] = s_xf_dropped[1] = 0;
    s_hb_us_max = 0;
    wr_log("home audio: lib=%u installed=%d reinstalls=%u calls=%u bad=%u layout=%08X frames=%u", s_hax_lib,
           s_hax_installed, s_hax_reinstalls, s_hax_calls, s_hax_bad, s_hax_layout, s_ar_htv.w);
    wr_log("home audio peaks tv=%d %d %d %d %d %d drc(calls=%u layout=%08X)=%d %d %d %d", s_hax_peak[0][0],
           s_hax_peak[0][1], s_hax_peak[0][2], s_hax_peak[0][3], s_hax_peak[0][4], s_hax_peak[0][5], s_hax_drc_calls,
           s_hax_drc_layout, s_hax_peak[1][0], s_hax_peak[1][1], s_hax_peak[1][2], s_hax_peak[1][3]);
    for (int dv = 0; dv < 2; dv++)
        for (int c = 0; c < 8; c++) s_hax_peak[dv][c] = 0;
    s_hax_drc_calls = 0;
    s_hax_calls = 0;
    s_foreign_copies[0] = s_foreign_copies[1] = s_foreign_swaps = 0;
}
