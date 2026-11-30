/* wiiu-recorder: Aroma/WUPS diagnostic probe.
 *
 * This is NOT a recorder. It counts GX2SwapScanBuffers calls and logs lifecycle events. It copies no pixels.
 * Logging uses Aroma's WHB log (LoggingModule + UDP). Raw filesystem writes were removed after v0.0.4 hung
 * the console at boot; see docs/wiiu-hardware-testing.md.
 */
#include <wups.h>

#include <coreinit/cache.h>
#include <coreinit/debug.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memheap.h>
#include <coreinit/time.h>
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
WUPS_PLUGIN_VERSION("v0.0.19-framesend");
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

/* v0.0.16: the game renders each screen into one fixed, 2D-tiled R10G10B10A2 color buffer (v0.0.15). Once per
 * WR_META_LOG_INTERVAL TV copies, have the GPU detile it into our own linear surface of the same format, wait
 * for the GPU, and hash a few rows on the CPU. TV only for now, to keep the heap cost to one ~3.7 MB buffer. */
static uint32_t s_copy_calls[2];
static GX2Surface s_linear;
static bool s_linear_ready  = false;
static bool s_linear_failed = false;
static bool s_logged_first_copy = false;

/* v0.0.16 crashed on the first sample, during the loading screen. Start later and log each step once. */
#define WR_SAMPLE_START_FRAME 1200u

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
    probe_log("step calc w=%u h=%u fmt=0x%X", src->width, src->height, (unsigned) src->format);
    GX2CalcSurfaceSizeAndAlignment(&s_linear);
    /* v0.0.17 froze in GX2DrawDone: inside a plugin, MEMAllocFromDefaultHeapEx is redirected to Aroma's mapped
     * memory (0x80xxxxxx), which the GPU cannot write. Allocate from the game's own MEM2 heap instead, and refuse
     * anything outside the MEM2 range so a bad pointer never reaches the GPU. */
    MEMHeapHandle mem2 = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2);
    probe_log("step alloc size=%u align=%u mem2=%p", s_linear.imageSize, s_linear.alignment, (void *) mem2);
    s_linear.image = mem2 ? MEMAllocFromExpHeapEx(mem2, s_linear.imageSize, (int) s_linear.alignment) : NULL;
    uintptr_t addr = (uintptr_t) s_linear.image;
    if (s_linear.image && (addr < 0x10000000u || addr + s_linear.imageSize > 0x50000000u)) {
        probe_log("linear_alloc outside MEM2 image=%p; not using it", s_linear.image);
        MEMFreeToExpHeap(mem2, s_linear.image);
        s_linear.image = NULL;
    }
    probe_log("linear_alloc image=%p size=%u align=%u pitch=%u", s_linear.image, s_linear.imageSize,
              s_linear.alignment, s_linear.pitch);
    if (!s_linear.image) {
        s_linear_failed = true;
        return false;
    }
    memset(s_linear.image, 0, s_linear.imageSize);
    DCFlushRange(s_linear.image, s_linear.imageSize);
    s_linear_ready = true;
    return true;
}

static void sample_tv(const GX2ColorBuffer *buffer, uint32_t n) {
    const GX2Surface *src = &buffer->surface;
    if (src->aa != GX2_AA_MODE1X || !ensure_linear(src)) {
        probe_log("sample skip aa=%d ready=%d", (int) src->aa, s_linear_ready ? 1 : 0);
        return;
    }

    bool first = !s_logged_first_copy;
    if (first) {
        probe_log("step copy src=%p mip=%u slice=%u", src->image, buffer->viewMip, buffer->viewFirstSlice);
    }
    OSTime t0 = OSGetTime();
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, s_linear.image, s_linear.imageSize);
    GX2CopySurface(src, buffer->viewMip, buffer->viewFirstSlice, &s_linear, 0, 0);
    if (first) {
        probe_log("step drawdone");
    }
    GX2DrawDone();
    OSTime t1 = OSGetTime();
    if (first) {
        s_logged_first_copy = true;
        probe_log("step hash");
    }
    DCInvalidateRange(s_linear.image, s_linear.imageSize);

    uint32_t stride = s_linear.pitch * 4u; /* R10G10B10A2 is 32 bits per pixel */
    uint32_t hash   = 2166136261u;         /* FNV-1a */
    for (uint32_t i = 0; i < WR_HASH_ROWS; i++) {
        uint32_t y         = (s_linear.height - 1u) * i / (WR_HASH_ROWS - 1u);
        const uint8_t *row = (const uint8_t *) s_linear.image + (size_t) y * stride;
        for (uint32_t x = 0; x < s_linear.width * 4u; x++) {
            hash = (hash ^ row[x]) * 16777619u;
        }
    }
    uint32_t px = ((const uint32_t *) ((const uint8_t *) s_linear.image +
                                       (size_t) (s_linear.height / 2u) * stride))[s_linear.width / 2u];
    /* R10G10B10A2_UNORM, little-endian bit order: R in bits 0-9, G 10-19, B 20-29, A 30-31. Byte-swap first. */
    uint32_t le = __builtin_bswap32(px);
    OSTime t2   = OSGetTime();
    probe_log("sample tv n=%u frame=%u hash=%08X centre=%08X rgb8=%02X%02X%02X gpu_us=%u hash_us=%u", n,
              s_state.frames_seen, hash, px, (le & 0x3FF) >> 2, ((le >> 10) & 0x3FF) >> 2,
              ((le >> 20) & 0x3FF) >> 2, (unsigned) OSTicksToMicroseconds(t1 - t0),
              (unsigned) OSTicksToMicroseconds(t2 - t1));
}

/* v0.0.19: stream a few complete TV frames to a PC for visual verification. The linear copy is sent over a
 * non-blocking TCP socket, a slice per frame, so the game thread never waits on the network. While a frame is
 * being sent the linear buffer is not refreshed. Protocol: "WRF1" + width, height, pitch, format, byte count
 * (big-endian u32 each), then the raw R10G10B10A2 surface. Receiver: tools/wiiu/frame_receiver.py. */
#define WR_FRAME_HOST       "10.0.0.174"
#define WR_FRAME_PORT       4406
#define WR_FRAME_FIRST      1801u /* ~30 s in, past loading */
#define WR_FRAME_SPACING    600u  /* ~10 s apart */
#define WR_FRAME_COUNT      3u
#define WR_SEND_PER_FRAME   (256u * 1024u)
#define WR_CONNECT_TIMEOUT  180u /* frames */

typedef enum { SEND_IDLE, SEND_CONNECTING, SEND_STREAMING } send_phase_t;

static send_phase_t s_send_phase = SEND_IDLE;
static int s_send_fd             = -1;
static uint32_t s_send_wait      = 0;
static uint32_t s_send_off       = 0;
static uint32_t s_send_total     = 0;
static uint32_t s_frames_sent    = 0;
static OSTime s_send_started     = 0;
static uint8_t s_send_header[24];

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t) (v >> 24);
    p[1] = (uint8_t) (v >> 16);
    p[2] = (uint8_t) (v >> 8);
    p[3] = (uint8_t) v;
}

static void send_close(const char *why) {
    if (s_send_fd >= 0) {
        close(s_send_fd);
        s_send_fd = -1;
    }
    probe_log("frame_send end=%s sent=%u/%u errno=%d", why, s_send_off, s_send_total, errno);
    s_send_phase = SEND_IDLE;
}

static void send_start(void) {
    s_send_total = 24u + s_linear.pitch * s_linear.height * 4u;
    memcpy(s_send_header, "WRF1", 4);
    put_be32(s_send_header + 4, s_linear.width);
    put_be32(s_send_header + 8, s_linear.height);
    put_be32(s_send_header + 12, s_linear.pitch);
    put_be32(s_send_header + 16, (uint32_t) s_linear.format);
    put_be32(s_send_header + 20, s_send_total - 24u);
    s_send_off  = 0;
    s_send_wait = 0;

    s_send_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (s_send_fd < 0) {
        send_close("socket");
        return;
    }
    int one = 1;
    setsockopt(s_send_fd, SOL_SOCKET, SO_NONBLOCK, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(WR_FRAME_PORT);
    addr.sin_addr.s_addr = inet_addr(WR_FRAME_HOST);
    int rc = connect(s_send_fd, (struct sockaddr *) &addr, sizeof(addr));
    probe_log("frame_send start bytes=%u connect=%d errno=%d", s_send_total, rc, errno);
    s_send_started = OSGetTime();
    s_send_phase   = SEND_CONNECTING;
    if (rc == 0) {
        s_send_phase = SEND_STREAMING;
    } else if (errno != EINPROGRESS && errno != EALREADY && errno != EWOULDBLOCK) {
        send_close("connect");
    }
}

static void send_step(void) {
    if (s_send_phase == SEND_CONNECTING) {
        struct pollfd pfd = {.fd = s_send_fd, .events = POLLOUT, .revents = 0};
        int rc            = poll(&pfd, 1, 0);
        if (rc > 0 && (pfd.revents & (POLLERR | POLLHUP))) {
            send_close("connect_refused");
            return;
        }
        if (rc > 0 && (pfd.revents & POLLOUT)) {
            s_send_phase = SEND_STREAMING;
        } else if (++s_send_wait > WR_CONNECT_TIMEOUT) {
            send_close("connect_timeout");
            return;
        } else {
            return;
        }
    }

    uint32_t budget = WR_SEND_PER_FRAME;
    while (budget > 0 && s_send_off < s_send_total) {
        const uint8_t *src;
        uint32_t len;
        if (s_send_off < 24u) {
            src = s_send_header + s_send_off;
            len = 24u - s_send_off;
        } else {
            src = (const uint8_t *) s_linear.image + (s_send_off - 24u);
            len = s_send_total - s_send_off;
        }
        if (len > budget) {
            len = budget;
        }
        int n = send(s_send_fd, src, len, 0);
        if (n < 0) {
            if (errno == EWOULDBLOCK || errno == EAGAIN) {
                return;
            }
            send_close("send_error");
            return;
        }
        s_send_off += (uint32_t) n;
        budget -= (uint32_t) n;
    }
    if (s_send_off >= s_send_total) {
        s_frames_sent++;
        probe_log("frame_send done frame=%u ms=%u", s_frames_sent,
                  (unsigned) (OSTicksToMicroseconds(OSGetTime() - s_send_started) / 1000u));
        send_close("ok");
    }
}

DECL_FUNCTION(void, GX2CopyColorBufferToScanBuffer, const GX2ColorBuffer *buffer, GX2ScanTarget target) {
    real_GX2CopyColorBufferToScanBuffer(buffer, target);
    uint32_t idx = (target == GX2_SCAN_TARGET_DRC) ? 1u : 0u;
    uint32_t n   = ++s_copy_calls[idx];
    if (idx != 0 || !buffer) {
        return;
    }
    if (s_send_phase != SEND_IDLE) {
        send_step(); /* the linear buffer is in use; do not refresh it */
        return;
    }
    bool want_frame = s_frames_sent < WR_FRAME_COUNT && n >= WR_FRAME_FIRST &&
                      (n - WR_FRAME_FIRST) % WR_FRAME_SPACING == 0;
    if (want_frame || (n >= WR_SAMPLE_START_FRAME && n % WR_META_LOG_INTERVAL == 1)) {
        sample_tv(buffer, n);
        if (want_frame && s_linear_ready) {
            send_start();
        }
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
    /* A heap block from the previous process is not valid here; allocate again on first sample. */
    s_linear_ready      = false;
    s_linear_failed     = false;
    s_logged_first_copy = false;
    /* Sockets do not survive the process switch either. */
    s_send_phase  = SEND_IDLE;
    s_send_fd     = -1;
    s_frames_sent = 0;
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
