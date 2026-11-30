/* wiiu-recorder: Aroma/WUPS diagnostic probe.
 *
 * This is NOT a recorder. It counts GX2SwapScanBuffers calls and logs lifecycle events. It copies no pixels.
 * Logging uses Aroma's WHB log (LoggingModule + UDP). Raw filesystem writes were removed after v0.0.4 hung
 * the console at boot; see docs/wiiu-hardware-testing.md.
 */
#include <wups.h>

#include <coreinit/cache.h>
#include <coreinit/core.h>
#include <coreinit/debug.h>
#include <coreinit/filesystem.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memheap.h>
#include <coreinit/time.h>
#include <coreinit/thread.h>
#include <coreinit/title.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>

#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <gx2/texture.h>

#include <function_patcher/function_patching.h>

#include "recorder_state.h"

WUPS_PLUGIN_NAME("wiiu-recorder");
WUPS_PLUGIN_DESCRIPTION("Diagnostic Wii U recorder probe; counts GX2 swaps, records no video");
WUPS_PLUGIN_VERSION("v0.0.26-downscale");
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
/* ---------------------------------------------------------------------------------------------------------------
 * Capture pipeline (v0.0.26). Proven on hardware so far:
 *   - GX2CopyColorBufferToScanBuffer gives the game's TV color buffer once per frame: 1280x720, 2D-tiled,
 *     R10G10B10A2 (v0.0.15).
 *   - GX2CopySurface into our own linear surface detiles it on the GPU; the target must come from the game's MEM2
 *     heap, because MEMAllocFromDefaultHeapEx inside a plugin returns Aroma mapped memory the GPU cannot write
 *     (v0.0.17/18).
 *   - The game thread only queues the copy; the swap hook records the GPU timestamp and a later frame hands the
 *     buffer to the worker once GX2GetRetiredTimeStamp() passes it (v0.0.21: ~0.7 ms on the game thread).
 *   - SD writes work from the worker via coreinit FS (v0.0.23), but only at ~2-6 MB/s.
 *
 * v0.0.26 adds downscaling. GX2 has no scaling copy, and a shader draw would need a shader toolchain plus saving
 * and restoring the game's GPU state, so the worker downscales on the CPU instead: point-sample every 2nd pixel of
 * every 2nd row into 640x360 RGB565 (460,800 bytes, 1/8 of the source). For a 10 s window it tries to capture
 * every 4th TV frame (~15 fps), counting drops when the pipeline is still busy, and logs a summary each second.
 * Three of the small frames are saved to SD as WRF1 files (format 0x8 = RGB565) for visual checks.
 * ------------------------------------------------------------------------------------------------------------- */
static bool s_hook_seen = false;

#define WR_WINDOW_FIRST   1801u /* ~30 s after the first drawn frame */
#define WR_WINDOW_FRAMES  600u  /* ~10 s */
#define WR_CAPTURE_EVERY  4u    /* every 4th TV frame = ~15 fps at 60 fps */
#define WR_SAVE_AT_0      1u    /* capture indexes (1-based) saved to SD */
#define WR_SAVE_AT_1      75u
#define WR_SAVE_AT_2      150u
#define WR_SMALL_W        640u
#define WR_SMALL_H        360u
#define WR_FMT_RGB565     0x8u
#define WR_COPY_TIMEOUT_FRAMES 120u
#define WR_THREAD_STACK   (64u * 1024u)
#define WR_THREAD_PRIO    31 /* lowest application priority */
#define WR_IO_CHUNK       (64u * 1024u)
#define WR_SD_DIR_FS      "/vol/external01/wiiu-recorder"

static uint32_t s_copy_calls[2];

/* GPU copy target (full-size linear R10G10B10A2) */
static GX2Surface s_linear;
static bool s_linear_ready  = false;
static bool s_linear_failed = false;

/* Downscaled output */
static uint16_t *s_small = NULL;

typedef enum { COPY_IDLE, COPY_QUEUED, COPY_IN_FLIGHT } copy_phase_t;
static copy_phase_t s_copy_phase = COPY_IDLE;
static OSTime s_copy_ts          = 0;
static uint32_t s_copy_wait      = 0;

/* Worker */
static OSThread *s_worker        = NULL;
static volatile bool s_job_ready = false; /* game thread raises, worker clears */
static volatile bool s_stop      = false;
static uint32_t s_job_index      = 0;    /* 1-based capture index, written before s_job_ready */

/* Stats (game thread writes captured/dropped; worker writes convert timings) */
static uint32_t s_captured        = 0;
static uint32_t s_dropped         = 0;
static volatile uint32_t s_conv_sum_us = 0;
static volatile uint32_t s_conv_max_us = 0;
static volatile uint32_t s_conv_count  = 0;

/* FS */
static FSClient *s_fs_client  = NULL;
static FSCmdBlock *s_fs_block = NULL;
static uint8_t *s_fs_header   = NULL;

static void *mem2_alloc(uint32_t size, uint32_t align) {
    MEMHeapHandle mem2 = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2);
    void *p            = mem2 ? MEMAllocFromExpHeapEx(mem2, size, (int) align) : NULL;
    uintptr_t a        = (uintptr_t) p;
    if (p && (a < 0x10000000u || a + size > 0x50000000u)) {
        probe_log("mem2_alloc outside MEM2 %p", p); /* never hand a non-MEM2 pointer to the GPU */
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

static bool ensure_linear(const GX2Surface *src) {
    if (s_linear_ready) {
        return s_linear.width == src->width && s_linear.height == src->height && s_linear.format == src->format;
    }
    if (s_linear_failed) {
        return false;
    }
    memset(&s_linear, 0, sizeof(s_linear));
    s_linear.dim       = GX2_SURFACE_DIM_TEXTURE_2D;
    s_linear.width     = src->width;
    s_linear.height    = src->height;
    s_linear.depth     = 1;
    s_linear.mipLevels = 1;
    s_linear.format    = src->format;
    s_linear.aa        = GX2_AA_MODE1X;
    s_linear.use       = GX2_SURFACE_USE_TEXTURE;
    s_linear.tileMode  = GX2_TILE_MODE_LINEAR_ALIGNED;
    GX2CalcSurfaceSizeAndAlignment(&s_linear);
    s_linear.image = mem2_alloc(s_linear.imageSize, s_linear.alignment);
    s_small        = mem2_alloc(WR_SMALL_W * WR_SMALL_H * 2u, 64);
    probe_log("buffers linear=%p (%u B, pitch %u) small=%p", s_linear.image, s_linear.imageSize, s_linear.pitch,
              (void *) s_small);
    if (!s_linear.image || !s_small || src->format != GX2_SURFACE_FORMAT_UNORM_R10_G10_B10_A2 ||
        src->width != WR_SMALL_W * 2u || src->height != WR_SMALL_H * 2u) {
        probe_log("capture unsupported fmt=0x%X %ux%u", (unsigned) src->format, src->width, src->height);
        s_linear_failed = true;
        return false;
    }
    s_linear_ready = true;
    return true;
}

/* Worker: point-sample 2x2 -> RGB565 (stored little-endian, like the GPU's own formats). */
static void downscale(void) {
    OSTime t0 = OSGetTime();
    DCInvalidateRange(s_linear.image, s_linear.imageSize);
    const uint32_t *src = (const uint32_t *) s_linear.image;
    uint32_t pitch      = s_linear.pitch;
    uint16_t *dst       = s_small;
    for (uint32_t y = 0; y < WR_SMALL_H; y++) {
        const uint32_t *row = src + (size_t) (y * 2u) * pitch;
        for (uint32_t x = 0; x < WR_SMALL_W; x++) {
            uint32_t v   = __builtin_bswap32(row[x * 2u]); /* R bits 0-9, G 10-19, B 20-29 */
            uint32_t r5  = (v & 0x3FFu) >> 5;
            uint32_t g6  = ((v >> 10) & 0x3FFu) >> 4;
            uint32_t b5  = ((v >> 20) & 0x3FFu) >> 5;
            uint16_t px  = (uint16_t) ((r5 << 11) | (g6 << 5) | b5);
            *dst++       = __builtin_bswap16(px);
        }
    }
    uint32_t us = (uint32_t) OSTicksToMicroseconds(OSGetTime() - t0);
    s_conv_sum_us += us;
    s_conv_count++;
    if (us > s_conv_max_us) {
        s_conv_max_us = us;
    }
}

static bool ensure_fs(void) {
    if (s_fs_client) {
        return true;
    }
    FSClient *client  = mem2_alloc(sizeof(FSClient), 64);
    FSCmdBlock *block = mem2_alloc(sizeof(FSCmdBlock), 64);
    uint8_t *hdr      = mem2_alloc(64, 64);
    if (!client || !block || !hdr) {
        probe_log("fs alloc failed");
        return false;
    }
    memset(client, 0, sizeof(FSClient));
    FSStatus st = FSAddClient(client, FS_ERROR_FLAG_ALL);
    if (st != FS_STATUS_OK) {
        probe_log("fs add_client status=%d", st);
        return false;
    }
    FSInitCmdBlock(block);
    FSMakeDir(client, block, WR_SD_DIR_FS, FS_ERROR_FLAG_ALL);
    s_fs_client = client;
    s_fs_block  = block;
    s_fs_header = hdr;
    return true;
}

static void save_small(uint32_t index) {
    if (!ensure_fs()) {
        return;
    }
    uint32_t payload = WR_SMALL_W * WR_SMALL_H * 2u;
    memset(s_fs_header, 0, 64);
    memcpy(s_fs_header, "WRF1", 4);
    put_be32(s_fs_header + 4, WR_SMALL_W);
    put_be32(s_fs_header + 8, WR_SMALL_H);
    put_be32(s_fs_header + 12, WR_SMALL_W);
    put_be32(s_fs_header + 16, WR_FMT_RGB565);
    put_be32(s_fs_header + 20, payload);

    char path[96];
    snprintf(path, sizeof(path), WR_SD_DIR_FS "/small-%03u.wrf", index);
    OSTime t0       = OSGetTime();
    FSFileHandle fh = 0;
    if (FSOpenFile(s_fs_client, s_fs_block, path, "w", &fh, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) {
        probe_log("save index=%u open failed", index);
        return;
    }
    bool ok = FSWriteFile(s_fs_client, s_fs_block, s_fs_header, 1, 24, fh, 0, FS_ERROR_FLAG_ALL) == 24;
    for (uint32_t off = 0; ok && off < payload; off += WR_IO_CHUNK) {
        uint32_t len = payload - off > WR_IO_CHUNK ? WR_IO_CHUNK : payload - off;
        ok = FSWriteFile(s_fs_client, s_fs_block, (uint8_t *) s_small + off, 1, len, fh, 0, FS_ERROR_FLAG_ALL) ==
             (int32_t) len;
    }
    FSCloseFile(s_fs_client, s_fs_block, fh, FS_ERROR_FLAG_ALL);
    probe_log("save index=%u %s ms=%u", index, ok ? "ok" : "error",
              (unsigned) (OSTicksToMicroseconds(OSGetTime() - t0) / 1000u));
}

static int worker_main(int argc, void *argv) {
    (void) argc;
    (void) argv;
    while (!s_stop) {
        if (!__atomic_load_n(&s_job_ready, __ATOMIC_ACQUIRE)) {
            OSSleepTicks(OSMillisecondsToTicks(2));
            continue;
        }
        uint32_t index = s_job_index;
        downscale();
        if (index == WR_SAVE_AT_0 || index == WR_SAVE_AT_1 || index == WR_SAVE_AT_2) {
            save_small(index);
        }
        __atomic_store_n(&s_job_ready, false, __ATOMIC_RELEASE);
    }
    return 0;
}

static bool ensure_worker(void) {
    if (s_worker) {
        return true;
    }
    OSThread *thread = mem2_alloc(sizeof(OSThread), 16);
    uint8_t *stack   = mem2_alloc(WR_THREAD_STACK, 16);
    if (!thread || !stack) {
        probe_log("worker alloc failed");
        return false;
    }
    memset(thread, 0, sizeof(OSThread));
    s_stop      = false;
    s_job_ready = false;
    if (!OSCreateThread(thread, worker_main, 0, NULL, stack + WR_THREAD_STACK, WR_THREAD_STACK, WR_THREAD_PRIO,
                        OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
        probe_log("worker create failed");
        return false;
    }
    OSSetThreadName(thread, "wiiu-recorder worker");
    OSDetachThread(thread);
    OSResumeThread(thread);
    s_worker = thread;
    probe_log("worker started prio=%d core=0 game_core=%u", WR_THREAD_PRIO, OSGetCoreId());
    return true;
}

static void log_window_stats(uint32_t n) {
    uint32_t count = s_conv_count;
    probe_log("window n=%u captured=%u dropped=%u conv_avg_us=%u conv_max_us=%u", n, s_captured, s_dropped,
              count ? s_conv_sum_us / count : 0u, s_conv_max_us);
}

DECL_FUNCTION(void, GX2CopyColorBufferToScanBuffer, const GX2ColorBuffer *buffer, GX2ScanTarget target) {
    real_GX2CopyColorBufferToScanBuffer(buffer, target);
    uint32_t idx = (target == GX2_SCAN_TARGET_DRC) ? 1u : 0u;
    uint32_t n   = ++s_copy_calls[idx];
    if (idx != 0 || !buffer) {
        return;
    }

    /* Hand a finished GPU copy to the worker. */
    if (s_copy_phase == COPY_IN_FLIGHT) {
        s_copy_wait++;
        if (GX2GetRetiredTimeStamp() >= s_copy_ts) {
            s_job_index  = ++s_captured;
            s_copy_phase = COPY_IDLE;
            __atomic_store_n(&s_job_ready, true, __ATOMIC_RELEASE);
        } else if (s_copy_wait > WR_COPY_TIMEOUT_FRAMES) {
            probe_log("copy timeout ts=%llu retired=%llu", (unsigned long long) s_copy_ts,
                      (unsigned long long) GX2GetRetiredTimeStamp());
            s_copy_phase = COPY_IDLE;
        }
    }

    if (n < WR_WINDOW_FIRST || n >= WR_WINDOW_FIRST + WR_WINDOW_FRAMES) {
        if (n == WR_WINDOW_FIRST + WR_WINDOW_FRAMES) {
            log_window_stats(n);
            probe_log("window done");
        }
        return;
    }
    if ((n - WR_WINDOW_FIRST) % 60u == 59u) {
        log_window_stats(n);
    }
    if ((n - WR_WINDOW_FIRST) % WR_CAPTURE_EVERY != 0) {
        return;
    }
    /* A capture slot: skip (and count a drop) if the previous frame is still in the GPU or with the worker. */
    if (s_copy_phase != COPY_IDLE || __atomic_load_n(&s_job_ready, __ATOMIC_ACQUIRE)) {
        s_dropped++;
        return;
    }
    const GX2Surface *src = &buffer->surface;
    if (src->aa != GX2_AA_MODE1X || !ensure_linear(src) || !ensure_worker()) {
        s_dropped++;
        return;
    }
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, s_linear.image, s_linear.imageSize);
    GX2CopySurface(src, buffer->viewMip, buffer->viewFirstSlice, &s_linear, 0, 0);
    s_copy_wait  = 0;
    s_copy_phase = COPY_QUEUED;
}

DECL_FUNCTION(void, GX2SwapScanBuffers, void) {
    real_GX2SwapScanBuffers();
    if (s_copy_phase == COPY_QUEUED) {
        /* The swap submitted the command buffer holding our copy; its timestamp tells us when it is done. */
        s_copy_ts    = GX2GetLastSubmittedTimeStamp();
        s_copy_phase = COPY_IN_FLIGHT;
    }
    if (!s_hook_seen) {
        s_hook_seen = true;
        probe_log("gx2_hook_first_call upid=%u title=0x%016llX", OSGetUPID(),
                  (unsigned long long) OSGetTitleID());
    }
    wr_state_on_frame(&s_state, WR_DISPLAY_TV);
}

/* Everything above lived in the previous process's heap/threads; forget it on a process or title change. */
static void capture_reset(void) {
    s_hook_seen     = false;
    s_copy_calls[0] = 0;
    s_copy_calls[1] = 0;
    s_linear_ready  = false;
    s_linear_failed = false;
    s_small         = NULL;
    s_copy_phase    = COPY_IDLE;
    s_worker        = NULL;
    s_job_ready     = false;
    s_stop          = false;
    s_captured      = 0;
    s_dropped       = 0;
    s_conv_sum_us   = 0;
    s_conv_max_us   = 0;
    s_conv_count    = 0;
    s_fs_client     = NULL;
    s_fs_block      = NULL;
    s_fs_header     = NULL;
}

static void capture_on_exit(void) {
    s_stop = true; /* let the worker leave its loop before the process is torn down */
    if (s_fs_client && !s_job_ready) {
        FSDelClient(s_fs_client, FS_ERROR_FLAG_ALL);
        s_fs_client = NULL;
    }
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
    capture_reset();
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
#if WIIU_RECORDER_ENABLE_CAPTURE_HOOK
    capture_on_exit();
#endif
    wr_state_stop(&s_state);
    log_state("app_requests_exit");
}

ON_APPLICATION_ENDS() {
    wr_state_stop(&s_state);
    log_state("app_ended");
}
