# Hardware findings

What the recorder's design rests on, measured on a real Wii U. The platform background (loader, patching, logging) is
in [`wiiu-research.md`](wiiu-research.md).

## Method

Every result here comes from one console running Aroma, tested on 2026-11-30. Builds were made locally on macOS and
installed over FTP, followed by a full reboot. Logs arrived over UDP (`tools/wiiu/udp_log_listener.py`) and, later,
from the plugin's SD log. Test games were Super Mario 3D World (Japan, `0005000010106100`) for most runs and Mario
Kart 8 (`000500001010EC00`) for the stress runs. Recordings were decoded with `tools/wiiu/rwu2raw.c` and
`tools/wiiu/rwu2mp4.py`, and checked by eye and against the stopwatch. Version numbers (v0.x.y) name the plugin build
that produced a result.

## Summary

- A title-gated hook on `GX2SwapScanBuffers` is a safe per-frame trigger. The GPU can detile the game's color buffer
  into a linear surface, and the CPU downscales it in about 20 ms.
- The lossless q565 codec is the right default. It's about 1.9x smaller than raw and encodes in about 10 ms.
- The SD card sustains 12 to 16 MB/s with 512 KB writes, three times what two screens need. Early "SD-limited"
  readings were really encoder saturation and a slow first few megabytes.
- Two screens record with zero drops once each screen has its own encoder thread and the card is warmed up.
- Replay, HOME Menu capture, and audio all work. Each one needed a fix for a problem described below.
- Memory is the hard limit in heavy games. Mario Kart 8 leaves too little game heap for the full pipeline, so the
  recorder checks free memory and steps down.

## 1. Capture hook

The first gate was whether any hook would run every frame without hurting the game. Hooking `GX2SwapScanBuffers`
for the target title only (see the research notes for the patch type) counted 1,628 to 2,145 frames per session,
including two HOME Menu round trips, with no freeze, delayed exit, or slowdown.

Finding the right buffer took three attempts:

1. `GX2GetLastFrame` returns stable, valid metadata (TV 1280x720, DRC 854x480, both linear RGBA8). It isn't the live
   scan buffer, though. Its hash stayed constant through all of gameplay and changed once, to a near-white frame,
   after the HOME Menu opened. It's the snapshot the system keeps for the HOME Menu.
2. Hooking `GX2CopyColorBufferToScanBuffer` gives the real source. It fires exactly once per frame per display, and
   the source buffers never move. Super Mario 3D World renders the TV into one fixed 1280x720 R10G10B10A2 buffer
   (`tile=4`, 2D_TILED_THIN1) and the GamePad into an 854x480 one (pitch 864).
3. Reading a tiled buffer needs detiling, which the GPU does for free. `GX2CopySurface` copies the tiled buffer into a
   linear surface of the same format, and the CPU converts from there.

The linear target must live in the game's MEM2 exp heap (`MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2)`). From inside a
plugin, `MEMAllocFromDefaultHeapEx` returns Aroma-mapped memory (`0x80ba1200`) that the GPU can't write. Using it
crashed the first readback attempt and froze the next. The allocator now refuses anything outside
`0x10000000` to `0x50000000`.

## 2. Readback cost and stutter

| Step | Cost |
|---|---|
| Queue the GPU copy (no wait) | about 0.7 ms on the game thread, retired by the GPU within one frame |
| Copy plus `GX2DrawDone` wait | 2.2 to 14.5 ms, usually about 13 ms, because it also waits for the game's queued work |
| CPU hash of 8 rows | about 0.9 ms |
| Downscale 1280x720 to 640x360 RGB565 (point-sample 2x2, 10-bit to RGB565) | 21.9 ms average, 23.7 ms maximum |

The recorder queues the copy and never waits. The first full-resolution frames went to a PC over TCP
(`tools/wiiu/frame_receiver.py`) and decoded correctly (`screenshots/wiiu/v0.0.19-first-frame.png`). Each 3.69 MB
frame took 9 to 11 seconds, about 3 Mbit/s, whether sent from the game thread or a worker, so the network path is the
bottleneck. Raw frames over the network are far too slow for video.

Stutter looked like a plugin problem at first. It wasn't. A control run with no frame events and no SD I/O still
felt three hitches on the Super Mario 3D World map, and a run with the plugin disabled stuttered too. The likely
cause is GamePad radio congestion plus the game itself. Earlier reports of "stutter during sends and writes" were
probably coincidence.

One cost was real. The first SD save took 2.9 seconds (FS client setup, `mkdir`, and open) and dropped 44 frames
inline with capture. The file is now opened before capture starts, and no filesystem work runs on the capture path.
The downscaled 640x360 output decodes correctly (`screenshots/wiiu/v0.0.26-640x360.png`) at exactly 15 captures per
second with no drops once running.

## 3. Codecs

The first recording used XOR-RLE and compressed 3D gameplay poorly: 426 KB per frame against 450 KB raw, 163 MB for
30 seconds. An offline comparison over those 374 real frames (`tools/wiiu/codec_bench.c`, console time estimated by
scaling host time about 29x) picked the candidates.

| Codec | KB/frame | Ratio | MB/s at 15 fps | PSNR | Est. console ms |
|---|---|---|---|---|---|
| xrle | 427 | 1.05x | 6.56 | lossless | 11 |
| xrle + huff | 302 | 1.49x | 4.63 | lossless | 42 |
| q565 | 237 | 1.90x | 3.64 | lossless | 33 |
| q565 + huff | 204 | 2.20x | 3.14 | lossless | 48 |
| cr2 + xrle + huff | 217 | 2.08x | 3.33 | 33.4 dB | 40 |
| q1 + q565 + huff | 161 | 2.79x | 2.48 | 33.7 dB | 41 |
| q2 + q565 + huff | 107 | 4.20x | 1.65 | 24.8 dB | 29 |

(qN drops N low bits per channel. crT keeps the previous pixel unless a channel changes by more than T.) The visual
check is in `screenshots/wiiu/codec-q0-q1-q2.png`: q1 is hard to tell from lossless, and q2 bands.

On the console, q565 ran much faster than the estimate (about 8 to 11 ms on top of the downscale). Two 20-second
windows at 15 fps compared lossless q565 (188 KB/frame, 24 ms average encode) with lossy q1 + q565 (224 KB/frame on
a busier scene, 31 ms). An A/B on identical frames settled it:

| | Size | Encode |
|---|---|---|
| Lossless q565 | about 240 KB | 10 ms |
| Lossy q1 + q565 | about 205 KB | 18 ms |

Lossy saved only about 15% on the console, against 30% offline, and cost more time. Lossless q565 became the default.
Lossy codecs stayed as later options for higher frame rates and resolutions.

## 4. SD card throughput

**Warm-up.** The first few megabytes written in a session are slow. 4 MB took 7.1 seconds (588 KB/s) in one test.
The recorder now writes and deletes a 20 MB scratch file (10.6 to 11.7 seconds). It does that in the background 15
seconds after a game starts, so the first recording begins at once.

**Write size.** Frame records of 100 to 250 KB written one at a time gave about 5 MB/s.

| Write size | In flight | MB/s |
|---|---|---|
| 128 KB | 1 | 4.2 |
| 512 KB | 1 | 16.0 |
| 2 MB | 1 | 11.3 |
| 2 MB | 4 | 9.7 |

Async writes gave no gain. Sustained tests confirmed the numbers after warm-up: 128 MB at 512 KB averaged 12.0 MB/s,
and 64 MB at 128 KB averaged 13.0 MB/s. During a two-screen recording the writer reached 15 to 16 MB/s while
writing, against the 4 to 5.7 MB/s the video needs.

**Where the losses came from.** Recordings kept losing frames at first, and the SD card looked like the cause. It
wasn't. A single encoder thread served both screens at about 24 ms per picture, roughly 72% of a core that it shared
with the game at the lowest priority. Busy copy buffers accounted for every loss. Giving each screen its own encoder
(TV on core 0, GamePad on core 2 with the writer) fixed it, and the downscaler now invalidates only the rows it
samples.

## 5. Recording pipeline

| Run | Result |
|---|---|
| Lossless q565, 640x360, 15 fps, 30 s, two overlapping copy buffers | 450 of 450 frames, 0 drops, 113 MB (3.8 MB/s), encode 30 ms average (19 ms downscale plus 11 ms q565), about 45% of one core |
| TV + GamePad at the same rate, 45 s, 20 MB warm-up | 1,355 of 1,356 frames, writer 15.1 to 15.7 MB/s, encode 16 to 20 ms per picture |
| TV + GamePad with a background pre-warm, 34 s | 1,002 of 1,006 frames, started with no "preparing" delay |
| GamePad at half rate, 28 s | 639 frames, 0 drops, about 4.3 MB/s |
| Mario Kart 8, 14.9 s (1280x720 R10G10B10A2) | 224 frames, closed cleanly on game exit |

Two details mattered. The "recording started" notification showed up in the video, because the plugin's copy ran
after the rest of the `GX2CopyColorBufferToScanBuffer` chain. Queuing the copy before calling the chain removed it.
The GamePad stream is 426x240 (`screenshots/wiiu/v0.1.3-gamepad.png`), and a `VPADRead` hook records buttons and
sticks with every frame, which `rwu2mp4.py --buttons` draws (`screenshots/wiiu/v0.2.0-button-overlay.png`).

## 6. Replay

Replay writes 5-second segments continuously and keeps the last N seconds. Saving moves the parts into a clip
folder, which is instant. Four problems showed up and got fixed:

- An unsigned time difference wrapped when a GamePad frame was slightly older than its segment start, which produced
  tiny parts. Fixed with signed arithmetic.
- A clip could only hold history newer than the previous clip and not already kept by a running recording, so one
  came out 14 seconds long. Overlapping footage is now copied, so clips are always full length (0:32 with 2 parts
  moved and 6 copied, 140 MB).
- Those copies ran on the writer thread and stalled it for about 20 seconds, dropping about 320 frames. A separate
  copier thread now does them and pauses whenever the ring holds more than 3 frames. A later 156 MB copy ran for 30
  seconds while Replay wrote normally, with 3 ring drops in that window.
- Stopping a recording during a clip copy used to wait for the copy, so the recording ran 9 seconds long with no
  on-screen response. The recording now ends at the press, and only the folder move waits. The test recording came
  out at 19.3 seconds, matching the press.

Two clips 15 seconds apart both saved in full. A save during a recording adds a marker and a clip, and the marker
converts into a clip with `--markers`.

## 7. Audio

Audio comes from the game's final-mix callback. A direct function patch on `AXRegisterDeviceFinalMixCallback` never
installed and crashed the console when HOME opened. The working version resolves whichever AX library the game
loaded (`sndcore2.rpl` or `snd_core.rpl`, and both occurred) with `OSDynLoad_IsModuleLoaded` and
`OSDynLoad_FindExport`, and unhooks on foreground release and exit.

Super Mario 3D World's TV callback runs about 333 times per second with this layout:

- `w0` points to per-channel pointers with a stride of `0x240` (144 int32 values).
- `w1 = 0x00060090`, meaning 6 channels of 144 samples.
- `w2 = 0x00010006`, meaning 1 device and 6 output channels.
- Samples are int32 in 16-bit range, with peaks around 6,000 to 9,000. 144 samples at 333 calls per second is 48 kHz.

Only channels 0 and 1 carry sound. The first recording with audio had video of 41.20 s and AAC of 41.17 s, in sync.
It lost about 2.8 seconds of audio right after the session opened because the ring held only 1.2 seconds while the SD
card was still slow, so the ring is now 6 seconds in MEM2 and the whole session logged `dropped=0`. Mario Kart 8 uses
a different layout (`00060060`, 6 channels of 96 samples, which is 32 kHz). The 144-sample check rejected it, so that
test recorded no audio. The plugin now derives the rate from the block size, so 96-sample blocks record at 32 kHz.

## 8. HOME Menu

While HOME is open, the plugin's GX2 hooks run inside the HOME Menu process. Both screens are copied about 50 times
a second (TV 1280x720 and GamePad 854x480, both RGBA8, no MSAA), and plugin memory is visible to both processes. The
game's writer keeps running in the background and drains its ring.

- **Video.** The first HOME capture recorded every GamePad frame but only the first TV frame per visit. The TV
  encoder thread (core 0, lowest priority) stops consuming while the game is in the background. Letting either
  encoder take either screen's HOME frames fixed it, and a later run encoded 84 of 84 and 81 of 81 frames, 0 dropped.
  The HOME copy buffers fit in the HOME process heap, and downscale takes 10 ms or less
  (`screenshots/wiiu/v0.5.1-home-menu-gamepad.png`).
- **Audio.** HOME re-registers its own final-mix callback each time it opens, so a tap installed once went silent on
  the second visit. The recorder now rechecks the callback about twice a second and re-chains it. HOME's navigation
  sounds play on the GamePad (a 4-channel by 144-sample layout, `00040090`), so the TV audio was silent during HOME.
  Recording HOME audio as a TV and GamePad mix fixed that, with peaks of 12,500 to 13,100 during HOME and normal
  game audio around it.
- **Input.** Aroma's button-combo callbacks don't run in the HOME Menu process. The save combo is detected in the
  plugin's own `VPADRead` hook there instead. Wii Remote combos did nothing at first, because non-observer combos
  that overlap go into a CONFLICT state (1 + 2 overlaps 1 + 2 + Down). Making them observers fixed it. Held sideways,
  Aroma reports the D-pad in the upright orientation.
- **Early presses.** A record press during the Replay warm-up used to be dropped silently. It's now queued, and the
  recording starts when the session is up.

## 9. Memory pressure in Mario Kart 8

The first Mario Kart 8 test with Replay froze the console within a second. The recorder had taken about 18 MB of game
heap, MK8 then failed an allocation of its own, and the SD warm-up (whose 512 KB buffer is allocated last) never ran.
The largest free block in MK8's heap was 19,274 KB, and the recorder needed 18,997 KB.

The fix has three parts:

- It checks the game's free heap before allocating, with a margin (16 MB at first, 10 MB now).
- It moves CPU-only buffers (the compressed-frame queue, frame scratch, and audio rings, about 6.5 MB) to the plugin
  heap, which is freed when the next game starts.
- When memory is short it steps down: fewer GPU copy buffers, then TV only, then a refusal with a notification.

With that in place, a full race recorded from the menu to the end: 3:35, 814 MB, 44 parts, no crash. The ladder chose
one copy buffer per screen (7.2 MB from the game heap, 10 MB margin left). TV frames skipped were 218 of 3,290 (6.6%,
the price of a single copy buffer), the GamePad skipped 66, and 7 frames hit ring drops. The writer ran at about 14.7
MB/s, and a clip taken mid-race copied 7 parts (149 MB) in the background.

## Re-running the checks

These are the repeatable tests. Run them after changing the capture, encode, or write path.

| Check | How |
|---|---|
| Recorder state machine | `make test` |
| Codec size and speed on real frames | `cc -O2 -Icodec/include -o dist/codec_bench tools/wiiu/codec_bench.c codec/source/codec.c codec/source/huff.c`, then `dist/codec_bench path/to/part.rwu` |
| SD throughput | the **SD speed test** setting runs once before the next recording (about 30 s) and shows the result on screen |
| Drops and encode time | turn on **Debug log** and read `sd:/wiiu-recorder/wiiu-recorder.log` (written every 5 s) |
| Decoding and conversion | `tools/wiiu/rwu2mp4.py`, and `tools/wiiu/rwu2raw.c` for raw frames |
| Heavy game | one full Mario Kart 8 race at the chosen resolution. Compare skipped frames to 6.6% TV and watch for a freeze |
| HOME Menu | open and close HOME several times during a recording and a Replay. Every HOME frame should encode |
| Riiplay | the checklist in [`wiiu-viewer-test-notes.md`](wiiu-viewer-test-notes.md) |

Tools in `tools/wiiu/`: `udp_log_listener.py` (UDP log capture from any sender) and `frame_receiver.py` (raw frames
over TCP, from the early probes).
