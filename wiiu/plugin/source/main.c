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
WUPS_PLUGIN_VERSION("v0.0.25-control");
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

/* v0.0.21: the game thread no longer waits for the GPU (v0.0.18-v0.0.20 called GX2DrawDone, a 2-14 ms stall).
 * It only queues the copy. The swap hook records the GPU timestamp of the command buffer that contains it, and
 * a later frame hands the buffer to the worker once GX2GetRetiredTimeStamp() shows the GPU has finished. */
typedef enum { COPY_IDLE, COPY_QUEUED, COPY_IN_FLIGHT } copy_phase_t;

static volatile copy_phase_t s_copy_phase = COPY_IDLE;
static OSTime s_copy_ts                   = 0;
static uint32_t s_copy_n                  = 0;
static uint32_t s_copy_wait_frames        = 0;
static bool s_copy_send                   = false;
#define WR_COPY_TIMEOUT_FRAMES 120u

static bool issue_copy(const GX2ColorBuffer *buffer, uint32_t n, bool send) {
    const GX2Surface *src = &buffer->surface;
    if (src->aa != GX2_AA_MODE1X || !ensure_linear(src)) {
        probe_log("copy skip aa=%d ready=%d", (int) src->aa, s_linear_ready ? 1 : 0);
        return false;
    }
    OSTime t0 = OSGetTime();
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, s_linear.image, s_linear.imageSize);
    GX2CopySurface(src, buffer->viewMip, buffer->viewFirstSlice, &s_linear, 0, 0);
    OSTime t1 = OSGetTime();
    if (!s_logged_first_copy) {
        s_logged_first_copy = true;
        probe_log("copy first queued src=%p issue_us=%u", src->image, (unsigned) OSTicksToMicroseconds(t1 - t0));
    }
    s_copy_n           = n;
    s_copy_send        = send;
    s_copy_wait_frames = 0;
    s_copy_phase       = COPY_QUEUED;
    return true;
}

/* Runs on the worker thread after the GPU has retired the copy. */
static void analyse_linear(uint32_t n, uint32_t wait_frames) {
    OSTime t0 = OSGetTime();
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
    uint32_t le = __builtin_bswap32(px); /* GPU little-endian: R bits 0-9, G 10-19, B 20-29 */
    probe_log("sample tv n=%u hash=%08X rgb8=%02X%02X%02X wait_frames=%u worker_us=%u", n, hash,
              (le & 0x3FF) >> 2, ((le >> 10) & 0x3FF) >> 2, ((le >> 20) & 0x3FF) >> 2, wait_frames,
              (unsigned) OSTicksToMicroseconds(OSGetTime() - t0));
}

/* v0.0.20: stream a few complete TV frames to a PC for visual verification, from a low-priority worker thread so
 * the game thread never touches the network (v0.0.19 sent on the game thread and stuttered). The game thread only
 * does the GPU copy into the linear buffer and raises a request; the buffer is not refreshed until the worker is
 * done with it. Protocol: "WRF1" + width, height, pitch, format, byte count (big-endian u32 each), then the raw
 * R10G10B10A2 surface. Receiver: tools/wiiu/frame_receiver.py. */
#define WR_FRAME_HOST     "10.0.0.174"
#define WR_FRAME_PORT     4406
#define WR_FRAME_FIRST    1801u /* ~30 s in, past loading */
#define WR_FRAME_SPACING  600u  /* ~10 s apart */
#define WR_FRAME_COUNT    0u /* v0.0.25 control run: no frame events at all */
#define WR_SEND_CHUNK     (64u * 1024u)
#define WR_THREAD_STACK   (64u * 1024u)
#define WR_THREAD_PRIO    31 /* lowest application priority */

static OSThread *s_send_thread    = NULL;
static uint8_t *s_send_stack      = NULL;
static volatile bool s_send_busy  = false; /* set by game thread, cleared by worker */
static volatile bool s_send_stop  = false;
static uint32_t s_frames_requested = 0;
static uint32_t s_job_n            = 0; /* written by the game thread before s_send_busy is raised */
static uint32_t s_job_wait         = 0;
static bool s_job_send             = false;

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t) (v >> 24);
    p[1] = (uint8_t) (v >> 16);
    p[2] = (uint8_t) (v >> 8);
    p[3] = (uint8_t) v;
}

static bool send_all(int fd, const uint8_t *p, uint32_t len) {
    while (len > 0) {
        int n = send(fd, p, len > WR_SEND_CHUNK ? WR_SEND_CHUNK : len, 0);
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= (uint32_t) n;
    }
    return true;
}

static __attribute__((unused)) void send_one_frame(uint32_t index) {
    uint32_t payload = s_linear.pitch * s_linear.height * 4u;
    uint8_t header[24];
    memcpy(header, "WRF1", 4);
    put_be32(header + 4, s_linear.width);
    put_be32(header + 8, s_linear.height);
    put_be32(header + 12, s_linear.pitch);
    put_be32(header + 16, (uint32_t) s_linear.format);
    put_be32(header + 20, payload);

    OSTime t0 = OSGetTime();
    int fd    = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        probe_log("frame_send frame=%u end=socket errno=%d", index, errno);
        return;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(WR_FRAME_PORT);
    addr.sin_addr.s_addr = inet_addr(WR_FRAME_HOST);
    bool ok = connect(fd, (struct sockaddr *) &addr, sizeof(addr)) == 0;
    if (!ok) {
        probe_log("frame_send frame=%u end=connect errno=%d", index, errno);
    } else {
        ok = send_all(fd, header, sizeof(header)) && send_all(fd, (const uint8_t *) s_linear.image, payload);
        probe_log("frame_send frame=%u end=%s bytes=%u ms=%u errno=%d", index, ok ? "ok" : "send_error",
                  payload + 24u, (unsigned) (OSTicksToMicroseconds(OSGetTime() - t0) / 1000u), ok ? 0 : errno);
    }
    close(fd);
}

/* v0.0.23: v0.0.22 wrote via newlib fopen/fwrite at 1.4-4.2 MB/s and still stuttered. Write with coreinit FS
 * directly (big aligned writes, no newlib layer) and try a different pacing for each of the three frames, so the
 * user's "did frame N stutter?" tells us whether I/O rate is the trigger:
 *   frame 1: 1 MB writes, no pause (max speed)
 *   frame 2: 256 KB writes, 8 ms pause after each (~30 MB/s cap, spread out)
 *   frame 3: 64 KB writes, 8 ms pause after each (~8 MB/s cap)
 * The worker now runs at the lowest priority on core 0 (it was core 2). */
#define WR_SD_DIR_FS "/vol/external01/wiiu-recorder"

static FSClient *s_fs_client   = NULL;
static FSCmdBlock *s_fs_block  = NULL;
static uint8_t *s_fs_header    = NULL; /* 64-byte aligned copy of the 24-byte header */

static bool ensure_fs(void) {
    if (s_fs_client) {
        return true;
    }
    MEMHeapHandle mem2 = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2);
    FSClient *client   = MEMAllocFromExpHeapEx(mem2, sizeof(FSClient), 64);
    FSCmdBlock *block  = MEMAllocFromExpHeapEx(mem2, sizeof(FSCmdBlock), 64);
    uint8_t *hdr       = MEMAllocFromExpHeapEx(mem2, 64, 64);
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
    FSStatus mk = FSMakeDir(client, block, WR_SD_DIR_FS, FS_ERROR_FLAG_ALL);
    probe_log("fs ready mkdir=%d core=%u", mk, OSGetCoreId());
    s_fs_client = client;
    s_fs_block  = block;
    s_fs_header = hdr;
    return true;
}

/* v0.0.24: all three v0.0.23 pacing profiles stuttered, so pacing is not the trigger. Isolate the cause, one
 * candidate per frame event (~30 s / ~40 s / ~50 s after the first drawn frame):
 *   1: no I/O at all - read the whole 3.7 MB buffer and copy it into a second MEM2 buffer (memory bandwidth)
 *   2: tiny I/O - open, write 64 KB, close (does any SD access stutter?)
 *   3: full 3.7 MB write in 64 KB pieces with 30 ms pauses (~2 MB/s, spread over ~2 s) */
static uint8_t *s_scratch = NULL;

static void memory_only_pass(uint32_t index) {
    uint32_t payload = s_linear.pitch * s_linear.height * 4u;
    if (!s_scratch) {
        s_scratch = MEMAllocFromExpHeapEx(MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2), payload, 64);
    }
    if (!s_scratch) {
        probe_log("isolate frame=%u memory scratch alloc failed", index);
        return;
    }
    OSTime t0 = OSGetTime();
    memcpy(s_scratch, s_linear.image, payload);
    OSTime t1 = OSGetTime();
    probe_log("isolate frame=%u mode=memory_only bytes=%u ms=%u", index, payload,
              (unsigned) (OSTicksToMicroseconds(t1 - t0) / 1000u));
}

static void write_frame(uint32_t index, uint32_t total, uint32_t chunk, uint32_t pause) {
    if (!ensure_fs()) {
        return;
    }
    uint32_t payload = s_linear.pitch * s_linear.height * 4u;
    if (total > payload) {
        total = payload;
    }
    memset(s_fs_header, 0, 64);
    memcpy(s_fs_header, "WRF1", 4);
    put_be32(s_fs_header + 4, s_linear.width);
    put_be32(s_fs_header + 8, s_linear.height);
    put_be32(s_fs_header + 12, s_linear.pitch);
    put_be32(s_fs_header + 16, (uint32_t) s_linear.format);
    put_be32(s_fs_header + 20, total);

    char path[96];
    snprintf(path, sizeof(path), WR_SD_DIR_FS "/frame-%u.wrf", index);
    OSTime t0       = OSGetTime();
    FSFileHandle fh = 0;
    FSStatus st     = FSOpenFile(s_fs_client, s_fs_block, path, "w", &fh, FS_ERROR_FLAG_ALL);
    if (st != FS_STATUS_OK) {
        probe_log("isolate frame=%u end=open status=%d", index, st);
        return;
    }
    int32_t wrote = FSWriteFile(s_fs_client, s_fs_block, s_fs_header, 1, 24, fh, 0, FS_ERROR_FLAG_ALL);
    bool ok       = wrote == 24;
    for (uint32_t off = 0; ok && off < total; off += chunk) {
        uint32_t len = total - off > chunk ? chunk : total - off;
        wrote = FSWriteFile(s_fs_client, s_fs_block, (uint8_t *) s_linear.image + off, 1, len, fh, 0,
                            FS_ERROR_FLAG_ALL);
        ok    = wrote == (int32_t) len;
        if (pause) {
            OSSleepTicks(OSMillisecondsToTicks(pause));
        }
    }
    FSStatus cst = FSCloseFile(s_fs_client, s_fs_block, fh, FS_ERROR_FLAG_ALL);
    probe_log("isolate frame=%u mode=sd bytes=%u chunk=%u pause=%u end=%s close=%d total_ms=%u", index, total,
              chunk, pause, ok ? "ok" : "error", cst, (unsigned) (OSTicksToMicroseconds(OSGetTime() - t0) / 1000u));
}

static void save_one_frame(uint32_t index) {
    switch ((index - 1u) % 3u) {
    case 0: memory_only_pass(index); break;
    case 1: write_frame(index, 64u * 1024u, 64u * 1024u, 0u); break;
    default: write_frame(index, 0xFFFFFFFFu, 64u * 1024u, 30u); break;
    }
}

static int send_thread_main(int argc, void *argv) {
    (void) argc;
    (void) argv;
    uint32_t done = 0;
    while (!s_send_stop) {
        if (s_send_busy) {
            analyse_linear(s_job_n, s_job_wait);
            if (s_job_send) {
                save_one_frame(++done);
            }
            __atomic_store_n(&s_send_busy, false, __ATOMIC_RELEASE);
        } else {
            OSSleepTicks(OSMillisecondsToTicks(10));
        }
    }
    return 0;
}

static bool ensure_send_thread(void) {
    if (s_send_thread) {
        return true;
    }
    MEMHeapHandle mem2 = MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2);
    if (!mem2) {
        return false;
    }
    OSThread *thread = MEMAllocFromExpHeapEx(mem2, sizeof(OSThread), 16);
    uint8_t *stack   = MEMAllocFromExpHeapEx(mem2, WR_THREAD_STACK, 16);
    if (!thread || !stack) {
        probe_log("send_thread alloc failed thread=%p stack=%p", (void *) thread, (void *) stack);
        if (thread) MEMFreeToExpHeap(mem2, thread);
        if (stack) MEMFreeToExpHeap(mem2, stack);
        return false;
    }
    memset(thread, 0, sizeof(OSThread));
    s_send_stop = false;
    s_send_busy = false;
    if (!OSCreateThread(thread, send_thread_main, 0, NULL, stack + WR_THREAD_STACK, WR_THREAD_STACK,
                        WR_THREAD_PRIO, OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
        probe_log("send_thread create failed");
        MEMFreeToExpHeap(mem2, thread);
        MEMFreeToExpHeap(mem2, stack);
        return false;
    }
    OSSetThreadName(thread, "wiiu-recorder send");
    OSDetachThread(thread);
    OSResumeThread(thread);
    s_send_thread = thread;
    s_send_stack  = stack;
    probe_log("send_thread started prio=%d core=0 game_core=%u", WR_THREAD_PRIO, OSGetCoreId());
    return true;
}

DECL_FUNCTION(void, GX2CopyColorBufferToScanBuffer, const GX2ColorBuffer *buffer, GX2ScanTarget target) {
    real_GX2CopyColorBufferToScanBuffer(buffer, target);
    uint32_t idx = (target == GX2_SCAN_TARGET_DRC) ? 1u : 0u;
    uint32_t n   = ++s_copy_calls[idx];
    if (idx != 0 || !buffer) {
        return;
    }

    if (s_copy_phase == COPY_IN_FLIGHT) {
        s_copy_wait_frames++;
        if (GX2GetRetiredTimeStamp() >= s_copy_ts) {
            /* The GPU has finished writing the linear buffer: hand it to the worker. */
            s_job_n      = s_copy_n;
            s_job_wait   = s_copy_wait_frames;
            s_job_send   = s_copy_send;
            s_copy_phase = COPY_IDLE;
            __atomic_store_n(&s_send_busy, true, __ATOMIC_RELEASE);
        } else if (s_copy_wait_frames > WR_COPY_TIMEOUT_FRAMES) {
            probe_log("copy timeout n=%u ts=%llu retired=%llu", s_copy_n, (unsigned long long) s_copy_ts,
                      (unsigned long long) GX2GetRetiredTimeStamp());
            s_copy_phase = COPY_IDLE;
        }
        return;
    }
    if (s_copy_phase != COPY_IDLE || __atomic_load_n(&s_send_busy, __ATOMIC_ACQUIRE)) {
        return; /* a copy is queued, or the worker still owns the linear buffer */
    }

    bool want_frame = s_frames_requested < WR_FRAME_COUNT && n >= WR_FRAME_FIRST &&
                      (n - WR_FRAME_FIRST) % WR_FRAME_SPACING == 0;
    if (n % 600u == 0) {
        probe_log("tick n=%u", n); /* ~10 s markers to line the log up with a stopwatch */
    }
    if (!want_frame && !(n >= WR_SAMPLE_START_FRAME && n % WR_META_LOG_INTERVAL == 1)) {
        return;
    }
    if (!ensure_send_thread()) {
        return;
    }
    if (issue_copy(buffer, n, want_frame) && want_frame) {
        s_frames_requested++;
    }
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
    /* The worker thread, its stack and its socket belonged to the previous process. */
    s_send_thread      = NULL;
    s_send_stack       = NULL;
    s_send_busy        = false;
    s_send_stop        = false;
    s_frames_requested = 0;
    s_copy_phase       = COPY_IDLE;
    s_fs_client        = NULL; /* FS client/cmd block lived in the previous process's heap */
    s_fs_block         = NULL;
    s_fs_header        = NULL;
    s_scratch          = NULL;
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
    s_send_stop = true; /* let the worker leave its loop before the process is torn down */
    if (s_fs_client && !s_send_busy) {
        FSDelClient(s_fs_client, FS_ERROR_FLAG_ALL);
        s_fs_client = NULL;
    }
#endif
    wr_state_stop(&s_state);
    log_state("app_requests_exit");
}

ON_APPLICATION_ENDS() {
    wr_state_stop(&s_state);
    log_state("app_ended");
}
