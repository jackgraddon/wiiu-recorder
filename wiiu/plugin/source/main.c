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
#include <coreinit/filesystem.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memheap.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <coreinit/title.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vpad/input.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>

#include <function_patcher/function_patching.h>
#include <notifications/notifications.h>

#include "codec.h"

#define WR_VERSION "v0.1.2"

WUPS_PLUGIN_NAME("wiiu-recorder");
WUPS_PLUGIN_DESCRIPTION("Record the TV image of games to the SD card (.rwu, convert on a PC)");
WUPS_PLUGIN_VERSION(WR_VERSION);
WUPS_PLUGIN_AUTHOR("wiiu-recorder contributors");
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

static void wr_log(const char *fmt, ...) {
    if (!s_module_ready && !s_udp_ready) return;
    char line[224];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    WHBLogPrintf("[wiiu-recorder] %s\n", line);
}

/* ============================================================================================================
 * Settings (WUPS storage + config menu)
 * ========================================================================================================== */
#define DEFAULT_COMBO (WUPS_BUTTON_COMBO_BUTTON_MINUS | WUPS_BUTTON_COMBO_BUTTON_STICK_R)

static bool s_cfg_enabled      = true;
static uint32_t s_cfg_fps      = 15;  /* 10, 15, 20 */
static uint32_t s_cfg_quality  = 0;   /* 0 lossless (q565), 1 smaller (q565 after dropping 1 low bit/channel) */
static uint32_t s_cfg_max_min  = 10;  /* auto-stop after this many minutes */
static uint32_t s_cfg_combo    = DEFAULT_COMBO;

static WUPSButtonCombo_ComboHandle s_combo_handle = {0};
static volatile bool s_toggle_request = false;

static ConfigItemMultipleValuesPair s_fps_values[] = {{10, "10 fps"}, {15, "15 fps"}, {20, "20 fps"}};
static ConfigItemMultipleValuesPair s_quality_values[] = {{0, "Lossless"}, {1, "Smaller (slightly lossy)"}};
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
    (void) item;
    s_cfg_enabled = value;
    WUPSStorageAPI_StoreItem(NULL, "enabled", WUPS_STORAGE_ITEM_BOOL, &value, sizeof(value));
}

static void on_multi_changed(ConfigItemMultipleValues *item, uint32_t value) {
    if (strcmp(item->identifier, "fps") == 0) s_cfg_fps = value;
    else if (strcmp(item->identifier, "quality") == 0) s_cfg_quality = value;
    else if (strcmp(item->identifier, "max_minutes") == 0) s_cfg_max_min = value;
    WUPSStorageAPI_StoreItem(NULL, item->identifier, WUPS_STORAGE_ITEM_U32, &value, sizeof(value));
}

static bool s_reset_requested = false;

static void on_reset_changed(ConfigItemBoolean *item, bool value) {
    (void) item;
    s_reset_requested = value; /* applied when the menu closes */
}

static void on_combo_changed(ConfigItemButtonCombo *item, uint32_t combo) {
    (void) item;
    s_cfg_combo = combo;
    WUPSStorageAPI_StoreItem(NULL, "combo", WUPS_STORAGE_ITEM_U32, &combo, sizeof(combo));
}

static WUPSConfigAPICallbackStatus config_opened(WUPSConfigCategoryHandle root) {
    if (WUPSConfigItemBoolean_AddToCategory(root, "enabled", "Recorder enabled", true, s_cfg_enabled,
                                            on_enabled_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemButtonCombo_AddToCategory(root, "combo", "Start / stop recording", DEFAULT_COMBO,
                                                s_combo_handle, on_combo_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "fps", "Frame rate", 1, index_of(s_fps_values, 3, s_cfg_fps),
                                                   s_fps_values, 3, on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "quality", "Quality", 0,
                                                   index_of(s_quality_values, 2, s_cfg_quality), s_quality_values, 2,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemMultipleValues_AddToCategory(root, "max_minutes", "Stop recording after", 1,
                                                   index_of(s_length_values, 3, s_cfg_max_min), s_length_values, 3,
                                                   on_multi_changed) != WUPSCONFIG_API_RESULT_SUCCESS ||
        WUPSConfigItemBoolean_AddToCategory(root, "reset", "Reset all settings to defaults (on menu close)", false,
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
        s_cfg_quality     = 0;
        s_cfg_max_min     = 10;
        s_cfg_combo       = DEFAULT_COMBO;
        WUPSStorageAPI_StoreItem(NULL, "enabled", WUPS_STORAGE_ITEM_BOOL, &s_cfg_enabled, sizeof(s_cfg_enabled));
        WUPSStorageAPI_StoreItem(NULL, "fps", WUPS_STORAGE_ITEM_U32, &s_cfg_fps, sizeof(s_cfg_fps));
        WUPSStorageAPI_StoreItem(NULL, "quality", WUPS_STORAGE_ITEM_U32, &s_cfg_quality, sizeof(s_cfg_quality));
        WUPSStorageAPI_StoreItem(NULL, "max_minutes", WUPS_STORAGE_ITEM_U32, &s_cfg_max_min, sizeof(s_cfg_max_min));
        WUPSStorageAPI_StoreItem(NULL, "combo", WUPS_STORAGE_ITEM_U32, &s_cfg_combo, sizeof(s_cfg_combo));
        WUPSButtonCombo_ComboStatus status;
        WUPSButtonComboAPI_UpdateButtonCombo(s_combo_handle, (WUPSButtonCombo_Buttons) s_cfg_combo, &status);
        wr_log("settings reset to defaults (combo status %d)", status);
    }
    WUPSStorageAPI_SaveStorage(false);
}

static void on_record_combo(WUPSButtonCombo_ControllerTypes by, WUPSButtonCombo_ComboHandle handle, void *ctx) {
    (void) by;
    (void) handle;
    (void) ctx;
    s_toggle_request = true; /* acted on by the game thread in the GX2 hook */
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
 * .rwu v2 (integers big-endian):
 *   header 32 B  "RWU1", version 2, width, height, pixel format (8 = RGB565), target fps, source width,
 *                source height
 *   frame        "FRAM", sequence, time since recording start in microseconds, flags (bit 0 keyframe,
 *                bits 8-15 codec: 1 q565, 2 q565 of a frame with 1 low bit dropped per channel), payload bytes,
 *                12 reserved bytes, payload
 *   end          "END!", frames written, frames dropped, 0, 0   (missing if the game was killed mid-recording)
 * ========================================================================================================== */
#define WR_MAX_W          640u
#define WR_MAX_PIXELS     (640u * 360u)  /* buffers are sized for this; bigger outputs are refused */
#define WR_RING_SLOTS     8u
#define WR_RING_CAP       (400u * 1024u) /* q565 3D frames averaged ~240 KB at 640x360; larger ones are dropped */
#define WR_THREAD_STACK   (64u * 1024u)
#define WR_THREAD_PRIO    31
#define WR_IO_CHUNK       (128u * 1024u)
#define WR_WARMUP_BYTES   (4u * 1024u * 1024u)
#define WR_MAX_FILE_BYTES (3900u * 1024u * 1024u) /* FAT32 limit is 4 GiB */
#define WR_COPY_TIMEOUT   120u
#define WR_SD_DIR         "/vol/external01/wiiu-recorder"

typedef enum { BUF_FREE, BUF_QUEUED, BUF_GPU, BUF_READY, BUF_ENC } buf_state_t;
typedef struct {
    GX2Surface surf;
    buf_state_t state;
    OSTime ts;
    uint32_t wait;
    OSTime captured_at;
} copy_buf_t;

typedef struct {
    volatile uint32_t state; /* 0 free, 1 filled */
    uint32_t seq, time_us, flags, size;
    uint8_t *data; /* first 32 bytes reserved for the record header */
} ring_slot_t;

typedef enum { REC_IDLE, REC_STARTING, REC_RECORDING, REC_STOPPING } rec_state_t;

static bool s_patched_game = false;
static PatchedFunctionHandle s_patch_handles[2];

static copy_buf_t s_bufs[2];
static bool s_buffers_ready = false, s_buffers_failed = false;
static uint32_t s_src_w, s_src_h, s_src_fmt, s_step, s_out_w, s_out_h;
static uint16_t *s_frame = NULL;
static ring_slot_t s_ring[WR_RING_SLOTS];
static uint32_t s_enc_slot = 0, s_wr_slot = 0;

static volatile bool s_enc_busy = false;
static uint32_t s_enc_buf = 0, s_enc_codec = 1;
static OSTime s_enc_time = 0;

static volatile bool s_stop_threads = false;
static volatile bool s_open_req = false, s_close_req = false;
static volatile bool s_file_open = false, s_file_failed = false;
static bool s_warmed_up = false;
static OSThread *s_encoder = NULL, *s_writer = NULL;

static rec_state_t s_rec = REC_IDLE;
static OSTime s_rec_start = 0, s_next_capture = 0, s_rec_end = 0;
static uint32_t s_interval_us = 66666;
static uint32_t s_rec_codec = 1;

/* stats, per recording */
static uint32_t s_slots, s_drop_busy;
static volatile uint32_t s_drop_ring, s_too_big, s_encoded, s_enc_us_sum, s_written;
static volatile uint64_t s_wr_bytes;
static OSTime s_last_stats = 0;

static FSClient *s_fs_client = NULL;
static FSCmdBlock *s_fs_block = NULL;
static FSFileHandle s_fs_file = 0;
static uint8_t *s_fs_small = NULL;

/* VPADControlMotor plays up to 120 bits; each set bit is one short motor tick. v0.1.0's pattern was too faint, so
 * use long solid runs with a clear gap between pulses. */
static void rumble(int pulses, bool long_pulse) {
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

/* Allocate everything once per process, sized from the first source buffer seen. ~11.6 MB at 720p. */
static bool ensure_buffers(const GX2Surface *src) {
    if (s_buffers_ready) {
        return src->width == s_src_w && src->height == s_src_h && src->format == s_src_fmt;
    }
    if (s_buffers_failed) return false;
    s_buffers_failed = true;
    if (!format_supported(src->format) || src->aa != GX2_AA_MODE1X || src->width < 64 || src->height < 64) {
        wr_log("source unsupported fmt=0x%X aa=%d %ux%u", (unsigned) src->format, (int) src->aa, src->width,
               src->height);
        return false;
    }
    s_src_w   = src->width;
    s_src_h   = src->height;
    s_src_fmt = src->format;
    s_step    = (s_src_w + WR_MAX_W - 1u) / WR_MAX_W;
    s_out_w   = s_src_w / s_step;
    s_out_h   = s_src_h / s_step;
    while (s_out_w * s_out_h > WR_MAX_PIXELS) {
        s_step++;
        s_out_w = s_src_w / s_step;
        s_out_h = s_src_h / s_step;
    }
    uint32_t total = 0;
    for (uint32_t k = 0; k < 2; k++) {
        GX2Surface *l = &s_bufs[k].surf;
        memset(&s_bufs[k], 0, sizeof(s_bufs[k]));
        l->dim       = GX2_SURFACE_DIM_TEXTURE_2D;
        l->width     = src->width;
        l->height    = src->height;
        l->depth     = 1;
        l->mipLevels = 1;
        l->format    = src->format;
        l->aa        = GX2_AA_MODE1X;
        l->use       = GX2_SURFACE_USE_TEXTURE;
        l->tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
        GX2CalcSurfaceSizeAndAlignment(l);
        l->image = mem2_alloc(l->imageSize, l->alignment);
        total += l->imageSize;
        if (!l->image) {
            wr_log("copy buffer alloc failed (%u B)", l->imageSize);
            return false;
        }
    }
    s_frame = mem2_alloc(WR_MAX_PIXELS * 2u, 64);
    total += WR_MAX_PIXELS * 2u;
    for (uint32_t i = 0; i < WR_RING_SLOTS; i++) {
        s_ring[i].state = 0;
        s_ring[i].data  = mem2_alloc(32u + WR_RING_CAP, 64);
        total += 32u + WR_RING_CAP;
        if (!s_ring[i].data) {
            wr_log("ring alloc failed at slot %u", i);
            return false;
        }
    }
    if (!s_frame) return false;
    wr_log("buffers ready src=%ux%u fmt=0x%X out=%ux%u step=%u total=%u B", s_src_w, s_src_h, s_src_fmt, s_out_w,
           s_out_h, s_step, total);
    s_buffers_failed = false;
    s_buffers_ready  = true;
    return true;
}

/* Encoder: point-sample by s_step, convert to RGB565. GPU surfaces are little-endian in memory. */
static void downscale(const GX2Surface *lin, uint16_t mask) {
    DCInvalidateRange(lin->image, lin->imageSize);
    const uint32_t *src = (const uint32_t *) lin->image;
    uint16_t *dst       = s_frame;
    bool ten_bit        = lin->format == GX2_SURFACE_FORMAT_UNORM_R10_G10_B10_A2;
    for (uint32_t y = 0; y < s_out_h; y++) {
        const uint32_t *row = src + (size_t) (y * s_step) * lin->pitch;
        for (uint32_t x = 0; x < s_out_w; x++) {
            uint32_t v = __builtin_bswap32(row[x * s_step]);
            uint32_t r5, g6, b5;
            if (ten_bit) { /* R bits 0-9, G 10-19, B 20-29 */
                r5 = (v & 0x3FFu) >> 5;
                g6 = ((v >> 10) & 0x3FFu) >> 4;
                b5 = ((v >> 20) & 0x3FFu) >> 5;
            } else { /* RGBA8: R bits 0-7, G 8-15, B 16-23 */
                r5 = (v & 0xFFu) >> 3;
                g6 = ((v >> 8) & 0xFFu) >> 2;
                b5 = ((v >> 16) & 0xFFu) >> 3;
            }
            *dst++ = mask & (uint16_t) (r5 << 11 | g6 << 5 | b5);
        }
    }
}

static int encoder_main(int argc, void *argv) {
    (void) argc;
    (void) argv;
    while (!s_stop_threads) {
        if (!__atomic_load_n(&s_enc_busy, __ATOMIC_ACQUIRE)) {
            OSSleepTicks(OSMillisecondsToTicks(2));
            continue;
        }
        ring_slot_t *slot = &s_ring[s_enc_slot];
        if (slot->state != 0) {
            s_drop_ring++;
        } else {
            OSTime t0      = OSGetTime();
            uint32_t codec = s_enc_codec;
            downscale(&s_bufs[s_enc_buf].surf, codec == 2u ? (uint16_t) 0xF7DEu : (uint16_t) 0xFFFFu);
            size_t n = codec_q565_encode((const uint8_t *) s_frame, s_out_h, s_out_w, s_out_w * 2u, slot->data + 32,
                                         WR_RING_CAP);
            if (n == 0) {
                s_too_big++;
            } else {
                slot->seq     = s_encoded + 1u;
                slot->time_us = (uint32_t) OSTicksToMicroseconds(s_enc_time - s_rec_start);
                slot->flags   = 1u | (codec << 8);
                slot->size    = (uint32_t) n;
                __atomic_store_n(&slot->state, 1u, __ATOMIC_RELEASE);
                s_enc_slot = (s_enc_slot + 1u) % WR_RING_SLOTS;
                s_encoded++;
                s_enc_us_sum += (uint32_t) OSTicksToMicroseconds(OSGetTime() - t0);
            }
        }
        __atomic_store_n(&s_enc_busy, false, __ATOMIC_RELEASE);
    }
    return 0;
}

static bool fs_write(const uint8_t *p, uint32_t len) {
    while (len > 0) {
        uint32_t n  = len > WR_IO_CHUNK ? WR_IO_CHUNK : len;
        int32_t got = FSWriteFile(s_fs_client, s_fs_block, (uint8_t *) p, 1, n, s_fs_file, 0, FS_ERROR_FLAG_ALL);
        if (got != (int32_t) n) {
            wr_log("write error %d", got);
            return false;
        }
        p += n;
        len -= n;
    }
    return true;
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

static void writer_open(void) {
    if (!fs_ready()) {
        s_file_failed = true;
        return;
    }
    if (!s_warmed_up) {
        OSTime w0       = OSGetTime();
        FSFileHandle wf = 0;
        if (FSOpenFile(s_fs_client, s_fs_block, WR_SD_DIR "/warmup.tmp", "w", &wf, FS_ERROR_FLAG_ALL) == FS_STATUS_OK) {
            FSFileHandle keep = s_fs_file;
            s_fs_file         = wf;
            for (uint32_t done = 0; done < WR_WARMUP_BYTES; done += WR_RING_CAP) fs_write(s_ring[0].data, WR_RING_CAP);
            s_fs_file = keep;
            FSCloseFile(s_fs_client, s_fs_block, wf, FS_ERROR_FLAG_ALL);
            FSRemove(s_fs_client, s_fs_block, WR_SD_DIR "/warmup.tmp", FS_ERROR_FLAG_ALL);
        }
        s_warmed_up = true;
        wr_log("sd warmup ms=%u", (unsigned) (OSTicksToMicroseconds(OSGetTime() - w0) / 1000u));
    }
    char path[112];
    snprintf(path, sizeof(path), WR_SD_DIR "/%016llX-%08X.rwu", (unsigned long long) OSGetTitleID(),
             (unsigned) (OSTicksToSeconds(OSGetTime()) & 0xFFFFFFFFu));
    if (FSOpenFile(s_fs_client, s_fs_block, path, "w", &s_fs_file, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) {
        wr_log("open failed %s", path);
        s_file_failed = true;
        return;
    }
    uint8_t *h = s_fs_small;
    memset(h, 0, 64);
    memcpy(h, "RWU1", 4);
    put_be32(h + 4, 2);
    put_be32(h + 8, s_out_w);
    put_be32(h + 12, s_out_h);
    put_be32(h + 16, GX2_SURFACE_FORMAT_UNORM_R5_G6_B5);
    put_be32(h + 20, s_cfg_fps);
    put_be32(h + 24, s_src_w);
    put_be32(h + 28, s_src_h);
    if (!fs_write(h, 32)) {
        s_file_failed = true;
        return;
    }
    s_wr_bytes = 32;
    __atomic_store_n(&s_file_open, true, __ATOMIC_RELEASE);
    wr_log("recording to %s", path);
}

static void writer_close(void) {
    uint8_t *e = s_fs_small;
    memset(e, 0, 64);
    memcpy(e, "END!", 4);
    put_be32(e + 4, s_written);
    put_be32(e + 8, s_drop_busy + s_drop_ring + s_too_big);
    fs_write(e, 20);
    FSCloseFile(s_fs_client, s_fs_block, s_fs_file, FS_ERROR_FLAG_ALL);
    s_close_req = false;
    __atomic_store_n(&s_file_open, false, __ATOMIC_RELEASE);
    wr_log("closed frames=%u bytes=%llu", s_written, (unsigned long long) s_wr_bytes);
}

static int writer_main(int argc, void *argv) {
    (void) argc;
    (void) argv;
    while (!s_stop_threads) {
        if (s_open_req && !s_file_open) {
            s_open_req = false;
            writer_open();
            continue;
        }
        ring_slot_t *slot = &s_ring[s_wr_slot];
        if (s_file_open && __atomic_load_n(&slot->state, __ATOMIC_ACQUIRE) == 1u) {
            uint8_t *r = slot->data;
            memcpy(r, "FRAM", 4);
            put_be32(r + 4, slot->seq);
            put_be32(r + 8, slot->time_us);
            put_be32(r + 12, slot->flags);
            put_be32(r + 16, slot->size);
            memset(r + 20, 0, 12);
            if (fs_write(r, 32u + slot->size)) {
                s_written++;
                s_wr_bytes += 32u + slot->size;
            }
            __atomic_store_n(&slot->state, 0u, __ATOMIC_RELEASE);
            s_wr_slot = (s_wr_slot + 1u) % WR_RING_SLOTS;
            continue;
        }
        if (s_close_req && s_file_open && ring_used() == 0 && !s_enc_busy) {
            writer_close();
            continue;
        }
        OSSleepTicks(OSMillisecondsToTicks(2));
    }
    return 0;
}

static OSThread *start_thread(const char *name, OSThreadEntryPointFn fn, OSThreadAttributes core) {
    OSThread *thread = mem2_alloc(sizeof(OSThread), 16);
    uint8_t *stack   = mem2_alloc(WR_THREAD_STACK, 16);
    if (!thread || !stack) return NULL;
    memset(thread, 0, sizeof(OSThread));
    if (!OSCreateThread(thread, fn, 0, NULL, stack + WR_THREAD_STACK, WR_THREAD_STACK, WR_THREAD_PRIO, core)) {
        return NULL;
    }
    OSSetThreadName(thread, name);
    OSDetachThread(thread);
    OSResumeThread(thread);
    return thread;
}

static void log_stats(const char *tag) {
    uint32_t enc = s_encoded;
    wr_log("%s slots=%u written=%u drop_busy=%u drop_ring=%u too_big=%u enc_ms=%u mb=%u ring=%u", tag, s_slots,
           s_written, s_drop_busy, s_drop_ring, s_too_big, enc ? s_enc_us_sum / enc / 1000u : 0u,
           (unsigned) (s_wr_bytes >> 20), ring_used());
}

/* Game thread: start a recording (allocates on first use), or stop one. */
static void begin_recording(const GX2Surface *src) {
    if (!ensure_buffers(src)) {
        notify("wiiu-recorder: can't record this game (format or memory)");
        rumble(1, true);
        return;
    }
    if (!s_encoder) {
        s_stop_threads = false;
        s_encoder = start_thread("wiiu-recorder encoder", encoder_main, OS_THREAD_ATTRIB_AFFINITY_CPU0);
        s_writer  = start_thread("wiiu-recorder writer", writer_main, OS_THREAD_ATTRIB_AFFINITY_CPU2);
        if (!s_encoder || !s_writer) {
            notify("wiiu-recorder: couldn't start (not enough memory)");
            rumble(1, true);
            return;
        }
    }
    s_slots = s_drop_busy = s_drop_ring = s_too_big = s_encoded = s_enc_us_sum = s_written = 0;
    s_rec_codec   = s_cfg_quality ? 2u : 1u;
    s_interval_us = 1000000u / (s_cfg_fps ? s_cfg_fps : 15u);
    s_file_failed = false;
    s_open_req    = true;
    s_rec         = REC_STARTING;
    wr_log("start requested fps=%u quality=%u", s_cfg_fps, s_cfg_quality);
    if (!s_warmed_up) notify("wiiu-recorder: preparing SD card...");
}

static void end_recording(const char *why) {
    s_rec_end   = OSGetTime();
    s_close_req = true;
    s_rec       = REC_STOPPING;
    wr_log("stop (%s)", why);
    log_stats("final");
}

/* ============================================================================================================
 * GX2 hooks (registered only in game processes)
 * ========================================================================================================== */
static void capture_tick(const GX2ColorBuffer *buffer, GX2ScanTarget target) {
    if (target != GX2_SCAN_TARGET_TV || !buffer) return;
    OSTime now = OSGetTime();

    /* Advance the copy buffers: retire GPU copies, free buffers the encoder finished, feed the encoder. */
    bool enc_busy  = __atomic_load_n(&s_enc_busy, __ATOMIC_ACQUIRE);
    OSTime retired = GX2GetRetiredTimeStamp();
    int ready      = -1;
    for (uint32_t k = 0; k < 2; k++) {
        copy_buf_t *b = &s_bufs[k];
        if (b->state == BUF_GPU) {
            if (retired >= b->ts) b->state = BUF_READY;
            else if (++b->wait > WR_COPY_TIMEOUT) b->state = BUF_FREE;
        }
        if (b->state == BUF_ENC && !enc_busy) b->state = BUF_FREE;
        if (b->state == BUF_READY && (ready < 0 || b->captured_at < s_bufs[ready].captured_at)) ready = (int) k;
    }
    if (!enc_busy && ready >= 0) {
        s_enc_buf   = (uint32_t) ready;
        s_enc_time  = s_bufs[ready].captured_at;
        s_enc_codec = s_rec_codec;
        s_bufs[ready].state = BUF_ENC;
        __atomic_store_n(&s_enc_busy, true, __ATOMIC_RELEASE);
    }

    /* Start/stop requests from the button combo. */
    if (s_toggle_request) {
        s_toggle_request = false;
        if (s_cfg_enabled && s_rec == REC_IDLE) {
            begin_recording(&buffer->surface);
        } else if (s_rec == REC_RECORDING) {
            end_recording("button");
        } else {
            wr_log("combo ignored while %s", s_rec == REC_STARTING ? "starting" : "stopping");
        }
    }

    switch (s_rec) {
    case REC_IDLE:
        return;
    case REC_STARTING:
        if (s_file_failed) {
            s_rec = REC_IDLE;
            notify("wiiu-recorder: couldn't create a file on the SD card");
            rumble(1, true);
        } else if (s_file_open) {
            s_rec          = REC_RECORDING;
            s_rec_start    = now;
            s_next_capture = now;
            s_last_stats   = now;
            notify("wiiu-recorder: recording started");
            rumble(1, false);
        }
        return;
    case REC_STOPPING:
        if (!s_file_open && !s_close_req) {
            s_rec = REC_IDLE;
            uint32_t secs = (uint32_t) OSTicksToSeconds(s_rec_end - s_rec_start);
            notify("wiiu-recorder: saved %u:%02u (%u MB)", secs / 60u, secs % 60u, (unsigned) (s_wr_bytes >> 20));
            rumble(2, false);
        }
        return;
    case REC_RECORDING:
        break;
    }

    if (OSTicksToSeconds(now - s_rec_start) >= (OSTime) s_cfg_max_min * 60 || s_wr_bytes >= WR_MAX_FILE_BYTES) {
        end_recording("limit");
        return;
    }
    if (OSTicksToSeconds(now - s_last_stats) >= 10) {
        s_last_stats = now;
        log_stats("rec");
    }
    if (now < s_next_capture) return;
    s_next_capture += OSMicrosecondsToTicks(s_interval_us);
    if (s_next_capture < now) s_next_capture = now + OSMicrosecondsToTicks(s_interval_us); /* game ran slow */
    s_slots++;
    if (!ensure_buffers(&buffer->surface)) {
        end_recording("source changed");
        return;
    }
    copy_buf_t *dst = NULL;
    for (uint32_t k = 0; k < 2 && !dst; k++) {
        if (s_bufs[k].state == BUF_FREE) dst = &s_bufs[k];
    }
    if (!dst) {
        s_drop_busy++;
        return;
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, dst->surf.image, dst->surf.imageSize);
    GX2CopySurface(&buffer->surface, buffer->viewMip, buffer->viewFirstSlice, &dst->surf, 0, 0);
    dst->captured_at = now;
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

DECL_FUNCTION(void, GX2SwapScanBuffers, void) {
    real_GX2SwapScanBuffers();
    for (uint32_t k = 0; k < 2; k++) {
        if (s_bufs[k].state == BUF_QUEUED) {
            /* The swap submitted the command buffer holding our copy; its timestamp tells us when it is done. */
            s_bufs[k].ts    = GX2GetLastSubmittedTimeStamp();
            s_bufs[k].state = BUF_GPU;
        }
    }
}

/* Library exports, so use the library-export patch type (executable-by-name does not resolve them). */
static function_replacement_data_t s_patches[] = {
    REPLACE_FUNCTION_FOR_PROCESS(GX2SwapScanBuffers, LIBRARY_GX2, GX2SwapScanBuffers, FP_TARGET_PROCESS_ALL),
    REPLACE_FUNCTION_FOR_PROCESS(GX2CopyColorBufferToScanBuffer, LIBRARY_GX2, GX2CopyColorBufferToScanBuffer,
                                 FP_TARGET_PROCESS_ALL),
};

/* Everything above belonged to the previous process (heap, threads, FS client, patches); forget it. */
static void reset_for_new_process(void) {
    for (uint32_t i = 0; i < 2; i++) {
        if (s_patch_handles[i]) FunctionPatcher_RemoveFunctionPatch(s_patch_handles[i]);
        s_patch_handles[i] = 0;
    }
    s_patched_game = false;
    memset(s_bufs, 0, sizeof(s_bufs));
    memset(s_ring, 0, sizeof(s_ring));
    s_buffers_ready = s_buffers_failed = false;
    s_frame = NULL;
    s_enc_slot = s_wr_slot = 0;
    s_enc_busy = false;
    s_stop_threads = s_open_req = s_close_req = s_file_open = s_file_failed = false;
    s_warmed_up = false;
    s_encoder = s_writer = NULL;
    s_rec = REC_IDLE;
    s_fs_client = NULL;
    s_fs_block = NULL;
    s_fs_small = NULL;
    s_toggle_request = false;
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
    storage_get_u32("quality", &s_cfg_quality);
    storage_get_u32("max_minutes", &s_cfg_max_min);
    storage_get_u32("combo", &s_cfg_combo);
    WUPSStorageAPI_SaveStorage(false);

    WUPSConfigAPIOptionsV1 options = {.name = "wiiu-recorder"};
    WUPSConfigAPIStatus cs = WUPSConfigAPI_Init(options, config_opened, config_closed);
    WUPSButtonCombo_ComboStatus status = WUPS_BUTTON_COMBO_COMBO_STATUS_INVALID_STATUS;
    WUPSButtonCombo_Error be = WUPSButtonComboAPI_AddButtonComboPressDown(
        "wiiu-recorder: record", (WUPSButtonCombo_Buttons) s_cfg_combo, on_record_combo, NULL, &s_combo_handle, &status);
    wr_log("%s loaded config=%d combo=%d status=%d buttons=0x%X", WR_VERSION, cs, be, status, s_cfg_combo);
}

DEINITIALIZE_PLUGIN() {
    WUPSButtonComboAPI_RemoveButtonCombo(s_combo_handle);
}

ON_APPLICATION_START() {
    if (process_changed()) {
        log_init_for_process();
        reset_for_new_process();
    }
    s_notify_ready = NotificationModule_InitLibrary() == NOTIFICATION_MODULE_RESULT_SUCCESS;
    uint64_t title = OSGetTitleID();
    if (!is_game_title(title) || s_patched_game) return;
    if (FunctionPatcher_InitLibrary() != FUNCTION_PATCHER_RESULT_SUCCESS) {
        wr_log("FunctionPatcher unavailable");
        return;
    }
    bool ok = true;
    for (uint32_t i = 0; i < 2; i++) {
        bool patched = false;
        ok = FunctionPatcher_AddFunctionPatch(&s_patches[i], &s_patch_handles[i], &patched) ==
                 FUNCTION_PATCHER_RESULT_SUCCESS && ok;
    }
    s_patched_game = ok;
    wr_log("game 0x%016llX hooks=%d", (unsigned long long) title, ok ? 1 : 0);
}

ON_APPLICATION_REQUESTS_EXIT() {
    if (s_rec == REC_RECORDING || s_rec == REC_STARTING) {
        end_recording("game exit");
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
