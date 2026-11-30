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
WUPS_PLUGIN_VERSION("v0.0.31-pipeline");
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
 * Recorder pipeline (v0.0.27: first .rwu recording). Proven on hardware:
 *   - GX2CopyColorBufferToScanBuffer gives the game's TV color buffer once per frame (1280x720, 2D-tiled,
 *     R10G10B10A2). GX2CopySurface into our own linear surface detiles it on the GPU (v0.0.15-18).
 *   - All GPU-visible buffers come from the game's MEM2 heap; MEMAllocFromDefaultHeapEx inside a plugin returns
 *     Aroma mapped memory the GPU cannot write (v0.0.17).
 *   - The game thread only queues the copy (~0.7 ms); the swap hook records the GPU timestamp and a later frame
 *     hands the buffer on once GX2GetRetiredTimeStamp() passes it (v0.0.21).
 *   - CPU downscale to 640x360 RGB565 takes ~22 ms on core 0 and holds 15 fps (v0.0.26).
 *   - SD writes via coreinit FS work but are slow (~2-6 MB/s) and opening a file can take seconds (v0.0.22-26).
 *
 * Threads:
 *   game thread   queue GPU copy every WR_CAPTURE_EVERY TV frames, hand finished copies to the encoder
 *   encoder       core 0: downscale into `cur`, XOR-RLE encode against `prev` (upstream 3DS codec) into a free
 *                 ring slot, swap cur/prev
 *   writer        core 2: open the .rwu file before recording starts, drain ring slots to SD, close at the end
 * A capture slot is skipped (counted as a drop) whenever the GPU copy or encoder is still busy, or the ring is
 * full. Deltas are always against the last *encoded* frame, so skipped frames never break the chain.
 *
 * .rwu v1 (all integers big-endian):
 *   header  "RWU1", version=1, width, height, pixel format (8 = RGB565), source frame rate x1000 (60000),
 *           capture interval (source frames), reserved -> 32 bytes
 *   frame   "FRAM", sequence, source frame number, flags (bit 0 keyframe), payload bytes, then payload:
 *           XOR-RLE stream (codec_xrle_encode) of the frame's RGB565 words against the previous frame
 *           (keyframe: against zero)
 *   end     "END!", frames written, frames dropped, 0, 0
 * ------------------------------------------------------------------------------------------------------------- */
#include "codec.h"

static bool s_hook_seen = false;

/* v0.0.31: one 30 s lossless (q565) recording. Lossless won the v0.0.30 same-frame A/B. Two GPU copy buffers
 * let the next frame's copy overlap the current frame's encode, to remove the v0.0.30 encoder-busy drops. */
#define WR_REC_FRAMES     1800u  /* ~30 s */
static const uint32_t s_win_start[2] = {1801u, 0xFFFFFFF0u};
static const uint32_t s_win_codec[2] = {1u, 1u}; /* codec ids, stored in frame flags bits 8-15 */
#define WR_WARMUP_BYTES   (4u * 1024u * 1024u) /* written and deleted before the file opens (v0.0.29 start drops) */
#define WR_CAPTURE_EVERY  4u     /* every 4th TV frame = 15 fps at 60 fps */
#define WR_OPEN_AHEAD     600u   /* start opening the file ~10 s before recording */
#define WR_KEYFRAME_EVERY 60u    /* encoded frames */
#define WR_SMALL_W        640u
#define WR_SMALL_H        360u
#define WR_SMALL_PIXELS   (WR_SMALL_W * WR_SMALL_H)
#define WR_RING_SLOTS     8u
#define WR_COPY_TIMEOUT_FRAMES 120u
#define WR_THREAD_STACK   (64u * 1024u)
#define WR_THREAD_PRIO    31
#define WR_IO_CHUNK       (128u * 1024u)
#define WR_SD_DIR_FS      "/vol/external01/wiiu-recorder"

static uint32_t s_copy_calls[2];

/* GPU copy targets: two linear surfaces, each FREE -> GPU (copy queued/in flight) -> READY (copy retired) ->
 * ENC (encoder reading it) -> FREE. Only the game thread changes these states. */
typedef enum { BUF_FREE, BUF_QUEUED, BUF_GPU, BUF_READY, BUF_ENC } buf_state_t;
typedef struct {
    GX2Surface surf;
    buf_state_t state;
    OSTime ts;        /* GPU timestamp of the command buffer holding the copy */
    uint32_t wait;    /* frames spent in BUF_GPU */
    uint32_t source_n;
} copy_buf_t;
static copy_buf_t s_bufs[2];
static bool s_buffers_ready  = false;
static bool s_buffers_failed = false;
static uint16_t *s_cur       = NULL;
static uint16_t *s_prev      = NULL;
static bool s_win_prepared[2] = {false, false};

/* Encoder hand-off (game thread -> encoder) */
static volatile bool s_enc_busy = false;
static uint32_t s_enc_source_n  = 0;
static uint32_t s_enc_buf       = 0;
static uint32_t s_enc_codec     = 1; /* 0 xrle, 1 q565, 2 q565 after dropping 1 low bit per channel */

/* Ring (encoder -> writer). A slot is free when its state is 0, filled when 1. */
typedef struct {
    volatile uint32_t state;
    uint32_t seq, source_n, flags, size;
    uint8_t *data; /* 64-byte aligned; first 32 bytes reserved for the record header */
} ring_slot_t;
static ring_slot_t s_ring[WR_RING_SLOTS];
static uint32_t s_ring_cap      = 0;
static uint32_t s_enc_slot      = 0;
static uint32_t s_wr_slot       = 0;

/* Recording control */
static volatile bool s_stop        = false;
static volatile bool s_open_req    = false;
static volatile bool s_file_open   = false;
static volatile bool s_close_req   = false;
static volatile bool s_file_failed = false;

/* Stats */
static uint32_t s_slots_total          = 0; /* capture slots inside the window */
static uint32_t s_drop_gpu             = 0; /* GPU copy or encoder still busy */
static volatile uint32_t s_drop_ring   = 0; /* encoder found no free ring slot */
static volatile uint32_t s_encoded     = 0;
static volatile uint32_t s_keyframes   = 0;
static volatile uint32_t s_enc_bytes   = 0;
static volatile uint32_t s_enc_us_sum  = 0;
static volatile uint32_t s_enc_us_max  = 0;
static volatile uint32_t s_scale_us_sum = 0;
static volatile uint32_t s_too_big      = 0;
static uint32_t s_drop_late             = 0; /* a READY frame was replaced before the encoder took it */
static volatile uint32_t s_written     = 0;
static volatile uint32_t s_wr_bytes    = 0;
static volatile uint32_t s_wr_us       = 0;
static volatile uint32_t s_ring_peak   = 0;

static OSThread *s_encoder = NULL;
static OSThread *s_writer  = NULL;

/* FS (writer only) */
static FSClient *s_fs_client  = NULL;
static FSCmdBlock *s_fs_block = NULL;
static FSFileHandle s_fs_file = 0;
static uint8_t *s_fs_small    = NULL; /* 64-byte aligned scratch for file header / end record */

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

static uint32_t ring_used(void) {
    uint32_t used = 0;
    for (uint32_t i = 0; i < WR_RING_SLOTS; i++) {
        used += s_ring[i].state ? 1u : 0u;
    }
    return used;
}

static bool ensure_buffers(const GX2Surface *src) {
    if (s_buffers_ready) {
        const GX2Surface *l = &s_bufs[0].surf;
        return l->width == src->width && l->height == src->height && l->format == src->format;
    }
    if (s_buffers_failed) {
        return false;
    }
    s_buffers_failed = true; /* until everything below succeeds */
    if (src->format != GX2_SURFACE_FORMAT_UNORM_R10_G10_B10_A2 || src->width != WR_SMALL_W * 2u ||
        src->height != WR_SMALL_H * 2u) {
        probe_log("capture unsupported fmt=0x%X %ux%u", (unsigned) src->format, src->width, src->height);
        return false;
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
            probe_log("copy buffer %u alloc failed", k);
            return false;
        }
    }
    s_cur      = mem2_alloc(WR_SMALL_PIXELS * 2u, 64);
    s_prev     = mem2_alloc(WR_SMALL_PIXELS * 2u, 64);
    s_ring_cap = 400u * 1024u; /* lossless q565 averaged ~240 KB in 3D (v0.0.30); bigger frames are dropped */
    total += WR_SMALL_PIXELS * 4u;
    for (uint32_t i = 0; i < WR_RING_SLOTS; i++) {
        s_ring[i].state = 0;
        s_ring[i].data  = mem2_alloc(32u + s_ring_cap, 64);
        total += 32u + s_ring_cap;
        if (!s_ring[i].data) {
            probe_log("ring alloc failed at slot %u", i);
            return false;
        }
    }
    if (!s_cur || !s_prev) {
        probe_log("frame buffer alloc failed");
        return false;
    }
    probe_log("buffers ready total=%u B copy_bufs=2 ring=%ux%u", total, WR_RING_SLOTS, s_ring_cap);
    s_buffers_failed = false;
    s_buffers_ready  = true;
    return true;
}

/* Encoder: point-sample 2x2 and convert 10-bit RGB to RGB565 (native u16 values). */
static void downscale_into(const GX2Surface *lin, uint16_t *dst, uint16_t mask) {
    DCInvalidateRange(lin->image, lin->imageSize);
    const uint32_t *src = (const uint32_t *) lin->image;
    uint32_t pitch      = lin->pitch;
    for (uint32_t y = 0; y < WR_SMALL_H; y++) {
        const uint32_t *row = src + (size_t) (y * 2u) * pitch;
        for (uint32_t x = 0; x < WR_SMALL_W; x++) {
            uint32_t v = __builtin_bswap32(row[x * 2u]); /* GPU little-endian: R bits 0-9, G 10-19, B 20-29 */
            *dst++     = mask & (uint16_t) ((((v & 0x3FFu) >> 5) << 11) | ((((v >> 10) & 0x3FFu) >> 4) << 5) |
                                            (((v >> 20) & 0x3FFu) >> 5));
        }
    }
}

static int encoder_main(int argc, void *argv) {
    (void) argc;
    (void) argv;
    uint32_t since_key = WR_KEYFRAME_EVERY; /* first frame is a keyframe */
    while (!s_stop) {
        if (!__atomic_load_n(&s_enc_busy, __ATOMIC_ACQUIRE)) {
            OSSleepTicks(OSMillisecondsToTicks(2));
            continue;
        }
        ring_slot_t *slot = &s_ring[s_enc_slot];
        if (slot->state != 0) {
            s_drop_ring++; /* writer is behind; skip this frame (prev stays the last encoded frame) */
        } else {
            OSTime t0      = OSGetTime();
            uint32_t codec = s_enc_codec;
            downscale_into(&s_bufs[s_enc_buf].surf, s_cur, codec == 2u ? (uint16_t) 0xF7DEu : (uint16_t) 0xFFFFu);
            OSTime t1 = OSGetTime();
            bool key  = true; /* q565 frames are self-contained */
            size_t n;
            if (codec == 0u) {
                key = since_key >= WR_KEYFRAME_EVERY;
                n   = codec_xrle_encode(key ? NULL : s_prev, s_cur, WR_SMALL_PIXELS, slot->data + 32);
            } else {
                /* row-major frame passed as WR_SMALL_H "columns" of WR_SMALL_W pixels */
                n = codec_q565_encode((const uint8_t *) s_cur, WR_SMALL_H, WR_SMALL_W, WR_SMALL_W * 2u,
                                      slot->data + 32, s_ring_cap);
            }
            OSTime t2 = OSGetTime();
            s_scale_us_sum += (uint32_t) OSTicksToMicroseconds(t1 - t0);
            if (n == 0) {
                s_too_big++;
                __atomic_store_n(&s_enc_busy, false, __ATOMIC_RELEASE);
                continue;
            }
            uint16_t *t = s_prev;
            s_prev      = s_cur;
            s_cur       = t;
            since_key   = key ? 1u : since_key + 1u;
            slot->seq      = s_encoded + 1u;
            slot->source_n = s_enc_source_n;
            slot->flags    = (key ? 1u : 0u) | (codec << 8);
            slot->size     = (uint32_t) n;
            __atomic_store_n(&slot->state, 1u, __ATOMIC_RELEASE);
            s_enc_slot = (s_enc_slot + 1u) % WR_RING_SLOTS;
            uint32_t us = (uint32_t) OSTicksToMicroseconds(t2 - t0); /* stored path only */
            s_encoded++;
            s_keyframes += key ? 1u : 0u;
            s_enc_bytes += (uint32_t) n;
            s_enc_us_sum += us;
            if (us > s_enc_us_max) {
                s_enc_us_max = us;
            }
            uint32_t used = ring_used();
            if (used > s_ring_peak) {
                s_ring_peak = used;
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
            probe_log("rwu write error %d", got);
            return false;
        }
        p += n;
        len -= n;
    }
    return true;
}

static void writer_open(void) {
    OSTime t0 = OSGetTime();
    s_fs_client = mem2_alloc(sizeof(FSClient), 64);
    s_fs_block  = mem2_alloc(sizeof(FSCmdBlock), 64);
    s_fs_small  = mem2_alloc(64, 64);
    if (!s_fs_client || !s_fs_block || !s_fs_small) {
        s_file_failed = true;
        return;
    }
    memset(s_fs_client, 0, sizeof(FSClient));
    if (FSAddClient(s_fs_client, FS_ERROR_FLAG_ALL) != FS_STATUS_OK) {
        s_fs_client   = NULL;
        s_file_failed = true;
        return;
    }
    FSInitCmdBlock(s_fs_block);
    FSMakeDir(s_fs_client, s_fs_block, WR_SD_DIR_FS, FS_ERROR_FLAG_ALL);
    /* Warm up the SD path: write and delete a scratch file (v0.0.29 wrote at ~0.5 MB/s for the first seconds). */
    {
        OSTime w0       = OSGetTime();
        FSFileHandle wf = 0;
        if (FSOpenFile(s_fs_client, s_fs_block, WR_SD_DIR_FS "/warmup.tmp", "w", &wf, FS_ERROR_FLAG_ALL) ==
            FS_STATUS_OK) {
            FSFileHandle keep = s_fs_file;
            s_fs_file         = wf;
            for (uint32_t done = 0; done < WR_WARMUP_BYTES; done += s_ring_cap) {
                fs_write(s_ring[0].data, s_ring_cap);
            }
            s_fs_file = keep;
            FSCloseFile(s_fs_client, s_fs_block, wf, FS_ERROR_FLAG_ALL);
            FSRemove(s_fs_client, s_fs_block, WR_SD_DIR_FS "/warmup.tmp", FS_ERROR_FLAG_ALL);
        }
        uint32_t ms = (uint32_t) (OSTicksToMicroseconds(OSGetTime() - w0) / 1000u);
        probe_log("sd warmup bytes=%u ms=%u kbps=%u", WR_WARMUP_BYTES, ms, ms ? WR_WARMUP_BYTES / ms : 0u);
    }
    char path[96];
    snprintf(path, sizeof(path), WR_SD_DIR_FS "/rec-%08X.rwu", (unsigned) (OSGetTime() & 0xFFFFFFFFu));
    FSStatus st = FSOpenFile(s_fs_client, s_fs_block, path, "w", &s_fs_file, FS_ERROR_FLAG_ALL);
    if (st != FS_STATUS_OK) {
        probe_log("rwu open failed %d", st);
        s_file_failed = true;
        return;
    }
    uint8_t *h = s_fs_small;
    memset(h, 0, 64);
    memcpy(h, "RWU1", 4);
    put_be32(h + 4, 1);
    put_be32(h + 8, WR_SMALL_W);
    put_be32(h + 12, WR_SMALL_H);
    put_be32(h + 16, GX2_SURFACE_FORMAT_UNORM_R5_G6_B5);
    put_be32(h + 20, 60000);
    put_be32(h + 24, WR_CAPTURE_EVERY);
    if (!fs_write(h, 32)) {
        s_file_failed = true;
        return;
    }
    __atomic_store_n(&s_file_open, true, __ATOMIC_RELEASE);
    probe_log("rwu opened %s ms=%u", path, (unsigned) (OSTicksToMicroseconds(OSGetTime() - t0) / 1000u));
}

static void writer_close(void) {
    uint8_t *e = s_fs_small;
    memset(e, 0, 64);
    memcpy(e, "END!", 4);
    put_be32(e + 4, s_written);
    put_be32(e + 8, s_drop_gpu + s_drop_ring);
    fs_write(e, 20);
    FSCloseFile(s_fs_client, s_fs_block, s_fs_file, FS_ERROR_FLAG_ALL);
    FSDelClient(s_fs_client, FS_ERROR_FLAG_ALL);
    s_fs_client = NULL;
    __atomic_store_n(&s_file_open, false, __ATOMIC_RELEASE);
    s_close_req = false;
    probe_log("rwu closed frames=%u bytes=%u write_ms=%u", s_written, s_wr_bytes, s_wr_us / 1000u);
}

static int writer_main(int argc, void *argv) {
    (void) argc;
    (void) argv;
    while (!s_stop) {
        if (s_open_req && !s_file_open && !s_file_failed) {
            s_open_req = false; /* one file per recording (v0.0.27 reopened after close: 519 empty files) */
            writer_open();
            continue;
        }
        ring_slot_t *slot = &s_ring[s_wr_slot];
        if (s_file_open && __atomic_load_n(&slot->state, __ATOMIC_ACQUIRE) == 1u) {
            uint8_t *r = slot->data; /* record header lives just before the payload */
            memcpy(r, "FRAM", 4);
            put_be32(r + 4, slot->seq);
            put_be32(r + 8, slot->source_n);
            put_be32(r + 12, slot->flags);
            put_be32(r + 16, slot->size);
            memset(r + 20, 0, 12);
            OSTime t0 = OSGetTime();
            bool ok   = fs_write(r, 32u + slot->size);
            s_wr_us += (uint32_t) OSTicksToMicroseconds(OSGetTime() - t0);
            if (ok) {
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
    if (!thread || !stack) {
        return NULL;
    }
    memset(thread, 0, sizeof(OSThread));
    if (!OSCreateThread(thread, fn, 0, NULL, stack + WR_THREAD_STACK, WR_THREAD_STACK, WR_THREAD_PRIO, core)) {
        return NULL;
    }
    OSSetThreadName(thread, name);
    OSDetachThread(thread);
    OSResumeThread(thread);
    return thread;
}

static void log_stats(const char *tag, uint32_t n) {
    static uint32_t last_bytes = 0, last_us = 0;
    uint32_t enc = s_encoded;
    uint32_t dbytes = s_wr_bytes - last_bytes, dus = s_wr_us - last_us;
    last_bytes = s_wr_bytes;
    last_us    = s_wr_us;
    probe_log("%s n=%u slots=%u enc=%u written=%u drop_gpu=%u drop_ring=%u too_big=%u ring_peak=%u", tag, n,
              s_slots_total, enc, s_written, s_drop_gpu, s_drop_ring, s_too_big, s_ring_peak);
    probe_log("%s codec kb=%u scale_ms=%u enc_ms=%u enc_max_ms=%u", tag, enc ? s_enc_bytes / enc / 1024u : 0u,
              enc ? s_scale_us_sum / enc / 1000u : 0u, enc ? s_enc_us_sum / enc / 1000u : 0u, s_enc_us_max / 1000u);
    probe_log("%s sd recent_kbps=%u overall_kbps=%u", tag, dus ? (unsigned) ((uint64_t) dbytes * 1000u / dus) : 0u,
              s_wr_us ? (unsigned) ((uint64_t) s_wr_bytes * 1000u / s_wr_us) : 0u);
}

DECL_FUNCTION(void, GX2CopyColorBufferToScanBuffer, const GX2ColorBuffer *buffer, GX2ScanTarget target) {
    real_GX2CopyColorBufferToScanBuffer(buffer, target);
    uint32_t idx = (target == GX2_SCAN_TARGET_DRC) ? 1u : 0u;
    uint32_t n   = ++s_copy_calls[idx];
    if (idx != 0 || !buffer) {
        return;
    }

    /* Advance the two copy buffers: retire GPU copies, free buffers the encoder finished, feed the encoder. */
    bool enc_busy = __atomic_load_n(&s_enc_busy, __ATOMIC_ACQUIRE);
    OSTime retired = GX2GetRetiredTimeStamp();
    int ready = -1;
    for (uint32_t k = 0; k < 2; k++) {
        copy_buf_t *b = &s_bufs[k];
        if (b->state == BUF_GPU) {
            if (retired >= b->ts) {
                b->state = BUF_READY;
            } else if (++b->wait > WR_COPY_TIMEOUT_FRAMES) {
                probe_log("copy timeout buf=%u", k);
                b->state = BUF_FREE;
            }
        }
        if (b->state == BUF_ENC && !enc_busy) {
            b->state = BUF_FREE;
        }
        if (b->state == BUF_READY && (ready < 0 || b->source_n < s_bufs[ready].source_n)) {
            ready = (int) k;
        }
    }
    if (!enc_busy && ready >= 0) {
        s_enc_buf      = (uint32_t) ready;
        s_enc_source_n = s_bufs[ready].source_n;
        s_bufs[ready].state = BUF_ENC;
        __atomic_store_n(&s_enc_busy, true, __ATOMIC_RELEASE);
    }

    /* Find the recording window this frame belongs to (or is preparing for). */
    uint32_t w = (n > s_win_start[0] + WR_REC_FRAMES) ? 1u : 0u; /* window 0 ends (and closes) first */
    uint32_t start = s_win_start[w];

    /* Start threads once, and open this window's file ahead of time (after the previous file has closed). */
    if (n >= start - WR_OPEN_AHEAD && n < start && !s_win_prepared[w] && !s_file_open && !s_close_req) {
        s_win_prepared[w] = true;
        if (ensure_buffers(&buffer->surface)) {
            if (!s_encoder) {
                s_stop    = false;
                s_encoder = start_thread("wiiu-recorder encoder", encoder_main, OS_THREAD_ATTRIB_AFFINITY_CPU0);
                s_writer  = start_thread("wiiu-recorder writer", writer_main, OS_THREAD_ATTRIB_AFFINITY_CPU2);
                probe_log("threads encoder=%p writer=%p game_core=%u", (void *) s_encoder, (void *) s_writer,
                          OSGetCoreId());
            }
            /* fresh stats for this window (pipeline is idle between windows) */
            s_slots_total = s_drop_gpu = s_drop_ring = s_encoded = s_keyframes = s_enc_bytes = 0;
            s_enc_us_sum = s_enc_us_max = s_scale_us_sum = s_written = s_wr_bytes = s_wr_us = s_ring_peak = 0;
            s_too_big = s_drop_late = 0;
            s_file_failed = false;
            s_open_req    = s_encoder && s_writer;
            probe_log("window %u prepare codec=%u", w, s_win_codec[w]);
        }
        return;
    }
    if (n < start || n > start + WR_REC_FRAMES) {
        return;
    }
    if (n == start) {
        probe_log("rec %u start codec=%u file_open=%d failed=%d", w, s_win_codec[w], s_file_open ? 1 : 0,
                  s_file_failed ? 1 : 0);
    }
    if (n == start + WR_REC_FRAMES) {
        s_close_req = true;
        log_stats("rec end", n);
        return;
    }
    if ((n - start) % 300u == 299u) {
        log_stats("rec", n);
    }
    if ((n - start) % WR_CAPTURE_EVERY != 0 || !s_file_open) {
        return;
    }
    s_slots_total++;
    if (buffer->surface.aa != GX2_AA_MODE1X || !ensure_buffers(&buffer->surface)) {
        s_drop_gpu++;
        return;
    }
    copy_buf_t *dst = NULL;
    for (uint32_t k = 0; k < 2 && !dst; k++) {
        if (s_bufs[k].state == BUF_FREE) {
            dst = &s_bufs[k];
        }
    }
    if (!dst) {
        s_drop_gpu++; /* both buffers are in the GPU, waiting for, or inside the encoder */
        return;
    }
    s_enc_codec = s_win_codec[w];
    GX2Invalidate(GX2_INVALIDATE_MODE_CPU, dst->surf.image, dst->surf.imageSize);
    GX2CopySurface(&buffer->surface, buffer->viewMip, buffer->viewFirstSlice, &dst->surf, 0, 0);
    dst->source_n = n;
    dst->wait     = 0;
    dst->state    = BUF_QUEUED;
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
    if (!s_hook_seen) {
        s_hook_seen = true;
        probe_log("gx2_hook_first_call upid=%u title=0x%016llX", OSGetUPID(),
                  (unsigned long long) OSGetTitleID());
    }
    wr_state_on_frame(&s_state, WR_DISPLAY_TV);
}

/* Everything above lived in the previous process's heap/threads; forget it on a process or title change. */
static void capture_reset(void) {
    s_hook_seen      = false;
    s_copy_calls[0]  = 0;
    s_copy_calls[1]  = 0;
    s_buffers_ready  = false;
    s_buffers_failed = false;
    s_cur            = NULL;
    s_prev           = NULL;
    memset(s_bufs, 0, sizeof(s_bufs));
    s_enc_busy       = false;
    memset(s_ring, 0, sizeof(s_ring));
    s_enc_slot = s_wr_slot = 0;
    s_stop = s_open_req = s_file_open = s_close_req = s_file_failed = false;
    s_slots_total = s_drop_gpu = s_drop_ring = s_encoded = s_keyframes = s_enc_bytes = 0;
    s_enc_us_sum = s_enc_us_max = s_written = s_wr_bytes = s_wr_us = s_ring_peak = 0;
    s_encoder = s_writer = NULL;
    s_win_prepared[0] = s_win_prepared[1] = false;
    s_scale_us_sum = 0;
    s_fs_client = NULL;
    s_fs_block  = NULL;
    s_fs_small  = NULL;
}

static void capture_on_exit(void) {
    /* If the game exits mid-recording, the file is left without its END! record (the converter tolerates that).
     * Stop both threads; the process teardown closes the FS client. */
    s_stop = true;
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
