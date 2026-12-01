# Hardware test request: GX2 capture probe

Goal: decide whether the TV framebuffer can be captured reliably enough to build a recorder. This probe only
counts calls to `GX2SwapScanBuffers`; it does not copy pixels or write recordings.

**Report your results in chat, not in [issue #1](https://github.com/jackgraddon/wiiu-recorder/issues/1).**

## What you need

- A Wii U with **Aroma** and the **WUPS backend** installed (`PluginBackend.wms` in the active environment's
  `modules/` directory).
- An SD card mounted at `sd:/`.
- Optional but useful: `LoggingModule.wms` in the active environment's `modules/` directory so WHB logs have a
  destination. It is not installed in every Aroma setup; see the
  [standalone release](https://github.com/wiiu-env/LoggingModule/releases/tag/LoggingModule-20230723-083901).
  Without it, the probe falls back to UDP port 4405.
- The `wiiu-recorder-capture-probe.wps` from the latest
  [release](https://github.com/jackgraddon/wiiu-recorder/releases) (use **v0.0.12-libexport** or newer), or the artifact
  from the latest successful
  [Wii U plugin workflow](https://github.com/jackgraddon/wiiu-recorder/actions/workflows/wiiu-plugin.yml) run,
  or a locally built `wiiu/plugin/wiiu-recorder.wps` with `CAPTURE_HOOK=1`.

## Install and run

1. Copy the `.wps` to `sd:/wiiu/environments/<your-environment>/plugins/`.
2. Boot into Aroma, then **launch Super Mario 3D World (JPN, title ID `0005000010106100`)** — this build only
   patches that exact title. Plugin code runs on title start, not just at boot.
3. Play or navigate for ~30 seconds, open the HOME Menu, wait a few seconds, return to the title, then exit the
   title normally.
4. Capture the WHB output via `LoggingModule` on the console or `udplogserver` on UDP port 4405. No SD file is
   written. Expected lines:

   ```text
   whb_init upid=15 title=0x000500101004E100 module=1 udp=1
   plugin_loaded upid=15 frames_seen=0 accepted=0 dropped=0
   boot_title_id=0x000500101004E100
   app_title_id=0x000500101004E100 upid=15
   target_title_id=0x0005000010106100
   app_started upid=15 frames_seen=0 accepted=0 dropped=0
   foreground_released upid=15 frames_seen=0 accepted=0 dropped=0

   whb_init upid=15 title=0x0005000010106100 module=1 udp=1
   app_title_id=0x0005000010106100 upid=15
   app_started upid=15 frames_seen=0 accepted=0 dropped=0
   fp_init status=0
   fp_add status=0 patched=1 handle=...
   patch_registered upid=15 frames_seen=0 accepted=0 dropped=0
   gx2_hook_first_call upid=15 title=0x0005000010106100
   fp_is_patched status=0 patched=1
   foreground_released upid=15 frames_seen=1812 accepted=0 dropped=0
   foreground_acquired upid=15 frames_seen=1812 accepted=0 dropped=0
   app_requests_exit upid=15 frames_seen=2145 accepted=0 dropped=0
   app_ended upid=15 frames_seen=2145 accepted=0 dropped=0
   ```

   `app_title_id` is the title of the process hosting that lifecycle callback. A game launch should produce a
   second `app_started` block whose title is `0x0005000010106100`; `upid` alone is not a reliable menu/game
   discriminator on this setup (both blocks may show `upid=15`). `target_title_id` is the title the patch is
   restricted to. `frames_seen` should increase while the game is rendering; it is logged at lifecycle events.
   `fp_*` lines come from the direct FunctionPatcher API: `status=0` is success, and `patched=1` means the
   title-specific patch is active. `accepted`/`dropped` stay at zero until actual recording is implemented;
   they are there to catch state-machine errors.

Diagnostics in v0.0.12-libexport:

- Every line is sent to **both** Aroma WHB backends: `LoggingModule.wms` (console output) and UDP port 4405.
  `whb_init` reports which backends actually succeeded. The backend does not clear plugin BSS when it re-enters for
  a new title, so v0.0.11 deinitializes and reinitializes logging whenever the UPID/title changes; v0.0.10 kept the
  menu process's stale UDP socket in the game process and produced no game-process packets.
  Install [`LoggingModule.wms`](https://github.com/wiiu-env/LoggingModule/releases/tag/LoggingModule-20230723-083901)
  into `sd:/wiiu/environments/<environment>/modules/` to see these on the console, or run `udplogserver` on your
  PC and allow UDP 4405 to capture them even with no working SD write.
- The GX2 patch is registered through the **FunctionPatcherModule API** only when `ON_APPLICATION_START()` sees
  title ID `0005000010106100` (Super Mario 3D World JPN). It is a library-export patch for
  `LIBRARY_GX2!GX2SwapScanBuffers`; registration is title-gated, so the HOME Menu is not patched. v0.0.6-all patched
  all processes and froze the console on a second HOME Menu open.
- v0.0.11 proved the per-process reset works: the game block appeared with `app_title_id=0x0005000010106100`, but
  `fp_add patched=0` showed that the executable-by-name patch type could not resolve a system-library export.
  v0.0.12 switches to the library-export patch type. FunctionPatcher handles and our own static flags still need the
  per-process reset; without it the game process inherits the menu process's `patched=0` state.
- `boot_title_id`, `app_title_id`, `target_title_id` and `upid` are logged so we can see which process/title produced
  each line. A single `gx2_hook_first_call` line is emitted from the hook to confirm it is running.
- No filesystem writes are attempted. v0.0.4-fs called raw coreinit FS from `INITIALIZE_PLUGIN()` and hung the
  console at boot; do not use v0.0.4 on hardware.

### v0.0.12 hardware result: PASS

Two target-title runs succeeded. Representative lines:

```text
whb_init upid=15 title=0x0005000010106100 module=1 udp=1
app_title_id=0x0005000010106100 upid=15
fp_init status=0
fp_add status=0 patched=1 handle=10612032
fp_is_patched status=0 patched=1
gx2_hook_first_call upid=15 title=0x0005000010106100
foreground_released upid=15 frames_seen=1628 accepted=0 dropped=0
foreground_acquired upid=15 frames_seen=1686 accepted=0 dropped=0
app_ended upid=15 frames_seen=1878 accepted=0 dropped=0
```

A second run reached `frames_seen=2125` after opening and closing the HOME Menu. The installed `.wps` read back from
FTP had `.wups.meta` `version=v0.0.12-libexport`. No freeze, crash, delayed exit, or visible regression was reported.

This closes the first gate: a title-targeted `GX2SwapScanBuffers` hook is safe on real hardware and gives a reliable
per-frame trigger. It does **not** yet prove framebuffer capture; the next probe must inspect TV and DRC buffer
metadata and pixel contents before any encoding or transfer work.

## Scenarios (highest value first)

1. **Super Mario 3D World (JPN)** with the HOME Menu opened and closed once — do the counts increase before the
   HOME Menu opens and resume after returning to the game?
2. Repeat with **other Aroma plugins enabled**, especially anything else hooking GX2, to check for patch-order
   interactions.
3. Optional: a title that changes resolution or switches the GamePad/TV presentation. A different game needs a new
   build with its title ID added to `WR_TARGET_TITLE_ID` in `wiiu/plugin/source/main.c`.

Note the TV output mode if you know it (480p/720p/1080p) and whether the GamePad was on.

## What to report

Please include:

- Wii U model and firmware (5.5.5 / 5.5.6), Aroma version and environment name;
- list of modules/plugins installed in that environment;
- SD card brand/capacity/speed class, and whether USB storage was attached;
- game names (and title IDs if handy) and which scenario each log section belongs to;
- the probe log itself;
- anything abnormal: freezes, crashes, long delays when exiting a title, missing log lines, or counts that do
   not change while the screen is visibly animating.

Copy/paste template:

```text
Console/model:
Firmware / Aroma version / environment:
SD card:
Installed plugins/modules:
Games tested (name + title ID):
TV mode / GamePad state:
Probe log:
Problems observed:
```

## If nothing is logged

Work down this list and report where it stops:

- [ ] The `.wps` is in `sd:/wiiu/environments/<environment>/plugins/` (not `modules/`), and the plugin is
      **enabled** in the Aroma plugin menu (not greyed out/disabled).
- [ ] The active environment contains `PluginBackend.wms`, `FunctionPatcherModule.wms`, `MemoryMappingModule.wms`,
      `NotificationModule.wms` and the WUMSLoader setup files. Without the backend the plugin is only listed, never
      loaded.
- [ ] You launched a game/title after booting; v0.0.5-safe logs most lines on `ON_APPLICATION_START`, not at boot.
- [ ] Check Aroma's own WHB output (`LoggingModule.wms`, UDP 4405, or CafeOS) for the `[wiiu-recorder]` lines, or
      for loader errors such as
      `Failed to load plugin: .../wiiu-recorder.wps`, `Relocations failed`, or a heap-corruption/compat warning.
      Backend version gating is described in [`docs/wiiu-research.md`](wiiu-research.md).
- [ ] Try with all other plugins disabled, then re-enable them one at a time.

## Minimal load test (if still nothing)

`wiiu-recorder-minimal.wps` is a stripped-down plugin with no GX2 hook, no function patching, and no filesystem
access. If the loader runs its code, two things happen:

- the plugin config menu (opened with **L + DPAD-DOWN + MINUS**) gains a stub item named
  **`PROBE CODE RAN - v0.0.5`**;
- WHB lines such as `init_plugin config_init=0` appear via `LoggingModule` and UDP 4405.

If neither appears, the loader is not executing our plugin code at all (build/load/enable problem). This build is
intentionally filesystem-free because v0.0.4's raw `FSOpenFile` call hung the console during plugin init.

### Recovery from a v0.0.4 black screen

Power the console off by holding the power button, remove the SD card, and delete these files on a computer:

- `sd:/wiiu/environments/aroma/plugins/wiiu-recorder-minimal.wps`
- `sd:/wiiu/environments/aroma/plugins/wiiu-recorder-capture-probe.wps`

Then reinstall only v0.0.5. FTP is not usable while the console is stuck inside the v0.0.4 filesystem call.

## What this tells us

- `fp_add patched=1`, `fp_is_patched patched=1`, and counts increasing in the target game → **confirmed on v0.0.12**:
  a title-gated GX2 swap hook is a viable per-frame trigger. Next step is to inspect the buffer contents (TV first,
  DRC second).
- Counts staying at zero while `fp_is_patched patched=1` → the hook is applied but not called for this title; test
  a different GX2 function (e.g. `GX2SetTVBuffer`) before abandoning the approach.
- No `app_started` block with the target title, or `whb_init udp=0` in that block → the plugin/UDP logger did not
  initialize in the game process; check the config menu and backend logs before changing the hook.
- `fp_add status != 0`, `fp_is_patched patched=0` in the target-title block, freezes, or delayed title exits → patch
  registration/targeting is the problem; test other hooks from `docs/wiiu-capture-plan.md` before writing any
  recorder code.

Background on WUPS loading, config menus and WHB logging is in [`docs/wiiu-research.md`](wiiu-research.md).

## v0.0.13-bufmeta (passed, 2026-11-30)

Built locally on macOS and installed over FTP (FTP is writable). Super Mario 3D World JPN, with a HOME Menu
open/close and exit: `fp_add patched=1`, `frames_seen` reached 1988, no freeze or slowdown. `GX2GetLastFrame`
was stable on every sample:

- TV: `image=0xe3500000 size=3686400 1280x720 pitch=1280 fmt=0x41A (SRGB_R8_G8_B8_A8) tile=1 (LINEAR_ALIGNED)`
- DRC: `image=0xe38c0000 size=1720320 854x480 pitch=896 fmt=0x41A tile=1`

Both buffers are linear (not tiled) RGBA8, so readback needs no detiling. Only one address per display was ever
reported. Next step: a rate-limited readback/hash probe (v0.0.14). Note: the UDP listener must accept every
sender (not `nc -ul`), because each process re-inits WHB UDP from a new source port.

## v0.0.14-hash (safe, but wrong buffer, 2026-11-30)

Reads were safe and fast (213–348 µs for 8 rows, no skips, no freeze, 1931 frames with HOME Menu round-trip).
But `GX2GetLastFrame` is **not the live scan buffer**: the TV hash stayed `19EE0D24` and DRC `9364071C` for all
of gameplay (frames 1–1261), and changed exactly once, to a near-white frame (`centre=F2F2F2FF`), after the
HOME Menu opened. It looks like the snapshot the system keeps for the HOME Menu / task switcher, not a per-frame
buffer. Next: get the real per-frame source, e.g. hook `GX2CopyColorBufferToScanBuffer` (source color buffer per
display) and/or `GX2SetTVBuffer`/`GX2SetDRCBuffer` (actual scan buffer addresses).

## v0.0.15-copyhook (passed, 2026-11-30)

Both patches `patched=1` all session; 5265 frames incl. two HOME Menu round-trips, no freeze. `GX2CopyColorBufferToScanBuffer`
fires exactly once per frame per display (`copies_tv == copies_drc ≈ frames_seen`). The source buffers never changed:

- TV: `image=0xf5800800 1280x720 pitch=1280 size=3686400 fmt=0x19 (R10_G10_B10_A2_UNORM) tile=4 (2D_TILED_THIN1) aa=0`
- DRC: `image=0xf5d55800 854x480 pitch=864 size=1658880 fmt=0x19 tile=4 aa=0`

So SM3DW renders each screen into one fixed, tiled 10-bit color buffer. Reading it needs detiling: the cheap path is
a GPU copy into our own linear surface of the same format (`GX2CopySurface`), then convert/encode on the CPU.

## v0.0.16–v0.0.18: first real frame readback (passed, 2026-11-30)

- v0.0.16 crashed at the first sample and v0.0.17 froze in `GX2DrawDone`. Cause: inside a WUPS plugin,
  `MEMAllocFromDefaultHeapEx` returns Aroma mapped memory (`0x80ba1200`), which the GPU cannot write.
- v0.0.18 allocates the linear target from the game's MEM2 exp heap (`MEMGetBaseHeapHandle(MEM_BASE_HEAP_MEM2)`,
  got `0x49901800`) and refuses anything outside `0x10000000–0x50000000`. It worked: `GX2CopySurface` from the
  tiled TV color buffer into the linear R10G10B10A2 surface, then CPU hash.
- 29 samples, 27 distinct hashes; centre pixel colours track gameplay (oranges/blues/black fades).
- Cost per sample: `GX2DrawDone` wait 2.2–14.3 ms (usually ~13 ms, because it also waits for the game's own queued
  GPU work), CPU hash of 8 rows ~0.9 ms. That is up to about one frame of stall per sample.

## v0.0.19-framesend: first full captured frames (passed, 2026-11-30)

Three 1280×720 TV frames were captured and streamed to a PC over TCP (`tools/wiiu/frame_receiver.py`), and they
decode to correct images (World 3 map, HUD, Japanese UI) with correct colours. See
`screenshots/wiiu/v0.0.19-first-frame.png`. The GPU-detile path is proven.

- Transfer: 3.69 MB per frame in 9.0–11.1 s (~3 Mbit/s) with a 256 KB/frame send budget.
- The user noticed stutter while frames were sending (the `send()` calls run on the game thread); the GPU copy
  itself was ~2.2 ms in this run. Raw frames over the network are far too slow for video: recording needs a
  worker thread plus reduced resolution/frame rate and/or compression.

## wiiload hot-reload (does not work for this probe, 2026-11-30)

Sending the `.wps` with `wiiload` (port 4299, Aroma wiiload plugin) was accepted and restarted the Wii U Menu,
but the reloaded probe logged nothing, and launching SM3DW afterwards crashed the console. Likely cause: the
probe's static state (WHB/patch flags, FunctionPatcher handles) is not valid in the reloaded instance. Until the
probe resets all of that on load, install by FTP to the SD card and do a full reboot.

## v0.0.20-sendthread (2026-11-30)

Frames are sent from a detached worker thread (priority 28, core 2, stack/OSThread from game MEM2). All 3 frames
arrived (9.2–10.9 s each, so throughput is unchanged at ~3 Mbit/s: the bottleneck is the Wii U network path, not
the game thread). Game exited cleanly back to the Wii U Menu. GPU-copy wait per sample: 2.2–14.5 ms.

## v0.0.21–v0.0.22 (2026-11-30)

- v0.0.21: no `GX2DrawDone`. Queuing the copy costs the game thread ~0.7 ms; the GPU retires it within 1 frame
  (`wait_frames=1` on all 32 samples). Stutter remained, but **only while frames were being sent**.
- v0.0.22: frames written to SD (`fs:/vol/external01/wiiu-recorder/frame-N.wrf`) via newlib `fopen/fwrite` from
  the worker. All 3 saved and decode correctly (World 1 map). Speed only 1.4–4.2 MB/s, and the game still stuttered
  during writes. So heavy worker I/O (network or SD) disturbs the game, not the game-thread work.

## v0.0.23–v0.0.24 stutter isolation (2026-11-30)

- v0.0.23 (direct coreinit FS writes, three pacing profiles): 1.7–3.5 MB/s overall (6.2 MB/s busy with 64 KB
  pieces). User felt stutter at all three write moments, so pacing was not the trigger.
- v0.0.24: memory-only 3.7 MB copy took 55 ms; a tiny 64 KB open/write/close took **1110 ms**; a paced full write
  took 4.1 s. User's stopwatch laps (started a few seconds after launch): 24, 35, 55, 90 s, which do not clearly
  match the ~30/40/50 s events (and 90 s had no event). Next: v0.0.25 control run with no frame events, to see
  whether SM3DW stutters on its own.

## v0.0.25 control run (no frame events, no SD I/O) — 2026-11-30

Timestamped log vs. the user's stopwatch (started on pressing A ≈ 09:49:58.8; game process started 09:50:00.7,
first frame 09:50:05.0). World 1 map visible at ~09:50:32. The user still felt three stutters, at ~09:50:46,
~09:50:59 and ~09:51:15, with the plugin doing only its 1-per-second 0.7 ms copy queue (60+ of those ran without
a felt stutter). So at least these hitches are not caused by our frame writes; SM3DW appears to hitch on its own
on the world map. Earlier "stutter during sends/writes" reports were probably coincidence. A no-plugin baseline
would confirm.

## v0.0.26-downscale (passed, 2026-11-30)

Baseline note: the user disabled the plugin and still felt occasional stutter; likely GamePad radio congestion,
not the plugin. CPU downscale on the worker (core 0, prio 31; game renders on core 1) works:
640×360 RGB565 frames decode correctly (`screenshots/wiiu/v0.0.26-640x360.png`).

- Conversion: 21.9 ms avg, 23.7 ms max per frame (point-sample 2×2 + 10-bit → RGB565).
- Steady state: exactly 15 captures per second at the 15 fps target with 0 drops.
- Drops: 44 at the window start, all caused by the first SD save (2.9 s: FS client setup + mkdir + open). A later
  save took 95 ms (1 drop). 104 captures in the 10 s window (3rd save index 150 was never reached).
- So: open the recording file before capture starts, and never do FS work inline with the capture path.

## v0.0.27-rwu: first .rwu recording (works, 2026-11-30)

30 s window, 640×360 RGB565 at a 15 fps target. `tools/wiiu/rwu2mp4.py` converted it to a correct 30 s MP4
(World 2 map, `screenshots/wiiu/v0.0.27-first-recording.png`).

- 450 capture slots → 374 frames written (7 keyframes); 76 dropped, all `drop_ring` (writer too slow), 0 GPU drops.
  Effective ~12.5 fps.
- Encode (downscale + XOR-RLE) 33 ms avg, 39 ms max on core 0.
- **XOR-RLE barely compresses 3D gameplay: 426 KB avg per frame vs 450 KB raw.** 163 MB for 30 s.
- SD writer sustained ~5.4 MB/s. File open ahead of time took 240 ms.
- Bug: the writer re-opened a new file after closing (519 empty `.rwu` files, since deleted); fixed in v0.0.28.
- FTP download of the 163 MB file took ~2 min (~1.4 MB/s).

## Codec comparison on the v0.0.27 recording (offline, 2026-11-30)

`tools/wiiu/codec_bench.c` over the 374 real 640×360 frames. SD budget measured on hardware: ~5.4 MB/s.
Console time is estimated by scaling host time by ~29× (calibrated: XOR-RLE took ~11 ms on console, 375 µs here).

| codec | avg KB/frame | ratio | MB/s @15 | MB/s @30 | PSNR dB | est. console ms |
|---|---|---|---|---|---|---|
| xrle (v0.0.27) | 427 | 1.05× | 6.56 | 13.1 | lossless | ~11 |
| xrle+huff | 302 | 1.49× | 4.63 | 9.3 | lossless | ~42 |
| **q565** | 237 | 1.90× | 3.64 | 7.3 | lossless | ~33 |
| q565+huff | 204 | 2.20× | 3.14 | 6.3 | lossless | ~48 |
| cr2+xrle+huff | 217 | 2.08× | 3.33 | 6.7 | 33.4 | ~40 |
| **q1+q565+huff** | 161 | 2.79× | 2.48 | 5.0 | 33.7 | ~41 |
| q2+q565+huff | 107 | 4.20× | 1.65 | 3.3 | 24.8 | ~29 |

(q*N* = drop *N* low bits per channel; cr*t* = keep the previous pixel unless a channel changes by more than *t*.)
Visual check: `screenshots/wiiu/codec-q0-q1-q2.png` (lossless / q1 / q2 crops) — q1 is hard to tell from
lossless; q2 shows banding. Add ~22 ms/frame for the downscale.

## v0.0.29: lossless q565 vs lossy q1+q565 on hardware (2026-11-30)

Two 20 s windows in one session, 640×360 @ 15 fps target. Both converted cleanly with `rwu2mp4.py`.

| window | codec | frames written / 300 | drops | file | avg KB/frame | encode avg / max ms (incl. ~13–21 ms downscale) |
|---|---|---|---|---|---|---|
| 0 (~30–50 s) | q565 lossless | 213 | 87, all in the first ~6 s | 40.0 MB | 188 | 24 / 32 |
| 1 (~60–80 s) | q1 + q565 lossy | 281 | 19, all in the first ~5 s | 62.9 MB | 224 | 31 / 38 |

- q565 on console is much faster than the offline estimate (~8–11 ms on top of the downscale, not ~33 ms).
- Both windows kept up at 15 fps once warmed up; every drop happened at the start of a window, while the SD writer
  was slow (as low as 0.5 MB/s at first, ~5.2 MB/s later), with the 5-slot ring full.
- The windows recorded different scenes, so their sizes are not directly comparable (window 1 had more motion).

## v0.0.30: same-frame lossless vs lossy A/B (2026-11-30)

Every captured frame was encoded both ways; only lossless was written. 30 s window, file complete (END! record).

- **Size on identical frames: lossless q565 ~240 KB, lossy q1+q565 ~205 KB** (lossy only ~15% smaller on console,
  vs ~30% in the offline set).
- **Time: downscale 19 ms, lossless encode 10 ms, lossy 18 ms** (separate mask pass + encode).
- SD warm-up wrote 4 MB at only 588 KB/s (7.1 s) — the slow start is real and the warm-up absorbed it. During
  recording the SD sustained **6.2–6.7 MB/s**, ring peak 2 of 10, `drop_ring=0`.
- 319 of 450 frames written. All drops were `drop_gpu` (encoder still busy when the next slot came): doing both
  encodes (~47 ms/frame) plus the single shared copy buffer serialises the pipeline. Not a codec or SD limit.
- UDP lost the end-of-recording log lines; the file itself was fine.

Decision: **lossless q565 is the default** (better quality, only ~15% bigger, faster to encode, and 15 fps lossless
≈ 3.6 MB/s is well within the SD's ~6.5 MB/s). Lossy stays a later option for higher frame rates/resolutions.

## v0.0.31-pipeline: zero-drop recording (passed, 2026-11-30)

Lossless q565, 640×360, 15 fps, 30 s, with two GPU copy buffers overlapping copy and encode.

- **450 of 450 frames written, 0 drops of any kind**, ring peak 3 of 8. File 113 MB (~3.8 MB/s), END! present,
  converts to a smooth 30.0 s MP4.
- Encode 30 ms avg / 36 ms max per frame (19 ms downscale + ~11 ms q565) — ~45% of one core at 15 fps.
- SD sustained 5.9–6.7 MB/s after the 4 MB warm-up. Game ran normally and exited cleanly.

## v0.1.0–v0.1.1: usable recorder on hardware (2026-11-30)

- Button combo API, WUPS config menu and storage all work on the user's Aroma (combo status 1, reset-to-defaults
  re-registered the combo).
- SM3DW: 19.5 s recording, 293 slots / 291+ written, 0 busy/ring drops, encode 31 ms avg.
- **Mario Kart 8 (`000500001010EC00`) records too** (1280×720 R10G10B10A2, same pipeline): 14.9 s, 224 frames.
  Ended by quitting the game: the exit hook drained and closed the file (END! present).
  `screenshots/wiiu/v0.1.1-mario-kart-8.png`.
- v0.1.0 rumble was too weak to notice; v0.1.1 added NotificationModule messages and longer pulses.
- The "recording started" notification appeared in the recording: our copy ran after the rest of the
  `GX2CopyColorBufferToScanBuffer` chain. v0.1.2 queues our copy before calling the chain.

## v0.1.2–v0.1.3: GamePad capture (passed, 2026-11-30)

SM3DW, TV + GamePad, 15 fps lossless, 23.9 s. Both streams converted cleanly (`…-tv.mp4` 640×360,
`…-gamepad.mp4` 426×240, `screenshots/wiiu/v0.1.3-gamepad.png`).

- The "recording started" notification is **no longer in the TV video** (v0.1.2: copy before the hook chain).
- 358 slots per screen, 0 busy drops; 690 of 716 frames written. 26 `drop_ring` drops (~4%), all in the second
  10 s: two screens need ~4.1 MB/s and the SD dipped below that. Encode 19 ms avg per picture.
- Warm-up 8.6 s this time. Memory for both screens was available in SM3DW.

## v0.1.4: SD-limited two-screen recording (2026-11-30)

- GamePad at the same rate as the TV: 26 s, 784 slots, 27 lost (3.4%): TV 4 skipped, GamePad 17 skipped to protect
  the TV, 6 ring drops. The scene needed ~5.0 MB/s and the SD delivered ~5.0–5.1 MB/s: a bandwidth limit, not
  buffering.
- GamePad at **Half**: 28 s, 639 frames written, **0 drops**, ~4.3 MB/s.

## v0.1.5 SD speed test (2026-11-30)

8 MB per variant, after the warm-up, in SM3DW:

| writes | in flight | MB/s |
|---|---|---|
| 128 KB | 1 | 4.2 |
| **512 KB** | 1 | **16.0** |
| 2 MB | 1 | 11.3 |
| 512 KB | 4 | ~16 (log line lost; reported as best) |
| 2 MB | 4 | 9.7 |

**The SD card is not the limit: write size is.** The recorder wrote each ~100–250 KB frame record separately and
got ~5 MB/s, in line with the 128 KB result. v0.1.6 batches records into 512 KB writes. Async writes gave no gain.

## v0.1.6: batching did not raise sustained throughput (2026-11-30)

Both screens at the same rate, 36 s, 512 KB batched writes: 1110 slots, 1016 written (8.5% lost: TV 18,
GamePad 59 skipped, 15 ring drops). The recording needed ~5.0–5.3 MB/s and the writer did not keep up, so the
v0.1.5 16 MB/s figure (8 MB runs) was likely a short burst (e.g. the card's write cache), not sustained speed.
v0.1.7 makes GamePad "Half" the default, adds a sustained SD test (128 MB at 512 KB, 64 MB at 128 KB, logged per
16 MB) and logs the writer's real SD speed (bytes / time inside FSWriteFile).

## v0.1.7 sustained SD test: the SD was never the bottleneck (2026-11-30)

- Sustained: 128 MB at 512 KB = 12.0 MB/s average (16 MB segments 5.6, 15.5, 11.4, 17.2, 17.2, 15.5 MB/s; the
  first segment is the usual slow start); 64 MB at 128 KB = 13.0 MB/s (12.8–14.6 per segment).
- During a 51 s two-screen, same-rate recording the writer achieved **~16 MB/s while writing** (`sd_kbps`), with
  the ring almost always empty (`drop_ring=1`). The recording only needed ~5–5.7 MB/s.
- The losses (TV 32, GamePad 68 of 771 slots each) were all **busy copy buffers**: one encoder thread at
  ~24 ms/picture serving two screens at 15 fps each (~72% of a core, sharing core 0 with the game at the lowest
  priority) fell behind. Earlier "SD-limited" readings (v0.1.4, v0.1.6) were likely this too.
- v0.1.8: one encoder thread per screen (TV on core 0, GamePad on core 2 with the writer), and the downscaler
  invalidates only the rows it samples.

## v0.1.8: per-screen encoders (2026-11-30)

Both screens, same rate, 35 s: TV **0 skipped** of 533; GamePad 30 skipped, 26 ring drops — all within the first
10 s (none after), while the SD was still ramping up (writer 9.7 MB/s in the first 10 s, 12.4–13.5 MB/s after).
Encode 19–21 ms per picture. v0.1.9 raises the warm-up from 4 MB to 20 MB.

## v0.1.9: zero-drop two-screen recording (2026-11-30)

20 MB warm-up (10.6 s), then 45 s of TV + GamePad at the same rate: 1355 of 1356 frames written (1 GamePad skip),
SD writer 15.1–15.7 MB/s, encode 16–20 ms per picture.

## v0.2.0: SD prewarm at game start + button capture (passed, 2026-11-30)

- Prewarm ran 15 s after launch (11.7 s, in the background). Recording 34 s later started immediately (no
  "preparing"), and 1002 of 1006 frames were written (TV 0 skipped, GamePad 3, 1 ring drop) at ~15 MB/s.
- VPADRead hook worked: every frame carries GamePad buttons/sticks (A/B/D-pad/L/R/ZL/ZR and full stick range seen);
  `rwu2mp4.py --buttons` overlay: `screenshots/wiiu/v0.2.0-button-overlay.png`. No game issues from the hook.

## v0.3.0: Replay (works, 2026-11-30)

Replay 30 s, both screens at the same rate. "Replay on" came 11 s after the 15 s delay (warm-up). The save combo
moved 10 parts into `…-replay/` instantly; the clip converts to 33.2 s TV + GamePad videos. `.work/` was empty after
the game closed. Losses ~2.6% (GamePad 14 skipped, 10 ring drops) — segment rotation adds SD work every 5 s.
Bug: 3 of the 10 parts were tiny (90–140 KB) because an unsigned time difference wrapped when a GamePad frame was
slightly older than the segment start; fixed in v0.3.1.

## v0.3.1: manual recording during Replay (2026-11-30)

Replay 30 s. Sequence in the log: Replay save at 14:03:52 (0:32, 7 parts) → recording started 14:04:11 → Replay save
at 14:04:29 (**0:14**, 3 parts) → recording stopped 14:04:41 (7 parts, converts to 30.5 s) → game closed.
Part sizes are normal now (13–30 MB; the v0.3.0 tiny-part bug is gone).
The 0:14 clip is a design limitation, not a crash: saving *moves* parts, so a clip can only contain history that is
newer than the previous clip and not already being kept by a running recording (here: 14:03:52 → 14:04:11).

## v0.3.2: full-length clips, but copying stalled the recording (2026-11-30)

- Clip during a recording: **0:32** (moved 2, copied 6 = 140 MB). Second clip right after: 0:33 (copied 89 MB).
  Recording: 0:54, 10 parts. Clip after the recording: 0:33, all 7 parts moved (no copy).
- But the copies ran on the writer thread: from ~14:20:28 to 14:20:48 nothing was written (`written` stuck at
  1950–1975), the ring stayed full and ~320 frames were dropped — a ~20 s hole in the recording and Replay.
- v0.3.3: copies run on a separate copier thread (own FS command block and buffer, core 0) and pause whenever the
  ring holds more than 3 frames. "Replay saved" appears once the copies finish; stopping a recording waits for
  copies that read its parts.

## v0.3.3: background copies (passed, 2026-11-30)

Recording during Replay (0:38, 9 parts), then a Replay save that needed 7 of those parts copied (156 MB): the copy
ran in the background for ~30 s while Replay kept writing normally (`written` kept rising, ring ≤ 2, 3 ring drops in
that window). "Replay saved: last 0:33" appeared when the copies finished. v0.3.4 adds an immediate "saving Replay..."
notification (updated in place with the result), a buzz on press, and ignores extra presses until the clip is done.

## v0.3.5: two clips ~15 s apart (passed, 2026-11-30)

Clip 1 at 41.9 s: 7 parts moved, "clip saved: last 0:31". Clip 2 at 57.8 s: saved in full (user-confirmed; its log
lines were lost over UDP), overlapping footage copied in the background.

## v0.3.6: marker + clip during a recording (2026-11-30)

Recording started 14:51:58; save combo at 0:14 → "marker added at 0:14" + clip (4 parts moved, 3 copied = 76 MB,
"clip saved: last 0:30" after ~15 s). The marker converts at 14.9 s (`--markers` cut a clip). Bug: the stop press at
14:52:19 waited for the clip's copies before ending the recording, so the recording kept going ~9 s longer (30.1 s
instead of ~21 s) with no on-screen response. v0.3.7 ends the recording at the press (only the folder move waits)
and shows "stopping recording..." immediately, updated to "recording saved …".

## v0.3.7: stop during a clip copy (passed, 2026-11-30)

Recording 14:59:12.5 → marker + clip at 0:18 (4 moved, 4 copied = 90 MB) → stop 0.9 s later at 14:59:31.9. The
recording is **19.3 s** (matches the press; v0.3.6 would have run on until the copy finished), marker at 18.1 s.
Its parts were moved into the folder after the clip's copies finished ("clip saved: last 0:34" at 14:59:47).

## v0.4.0-audioprobe: HOME crash (2026-11-30)

The probe never logged "installed" (AXIsInit from sndcore2 stayed false the whole session), and pressing HOME in
SM3DW crashed the console. The only new active code was the `AXRegisterDeviceFinalMixCallback` function patch
(LIBRARY_SNDCORE2). v0.4.1 removes that patch, resolves the AX library the game actually loaded (sndcore2.rpl or
snd_core.rpl) with OSDynLoad_IsModuleLoaded/FindExport, and removes its callback on foreground release and exit.

## v0.4.1-audioprobe: final-mix layout found (2026-11-30)

SM3DW loads `sndcore2.rpl`; the TV final-mix callback ran ~333 times/s with the game's sound audible and HOME
working (the probe unhooked on foreground release). Argument layout:
`w0 = pointer to per-channel pointers (stride 0x240 = 144 int32)`, `w1 = 0x00060090` (6 channels × 144 samples),
`w2 = 0x00010006` (1 device, 6 output channels), `w3/w4` a second 4-channel table. Samples are int32 in 16-bit range
(peaks ~6000–9000). 144 × 333 ≈ 48 kHz. v0.4.2 records channels 0/1 as 16-bit stereo (AUDI records).

## v0.4.2: first recording with sound (passed, 2026-11-30)

SM3DW loaded `snd_core.rpl` this time (the probe found `sndcore2` before), so resolving either library matters.
41.2 s recording with HOME pressed at the end: MP4 video 41.20 s, AAC audio 41.17 s, in sync. Audio content is only
in channels 0/1 (2–5 peak 0). ~2.8 s of audio was dropped right after the session opened (1.2 s ring, SD still slow);
v0.4.3 uses a 6 s ring in MEM2. FTP downloads ran at only ~0.26 MB/s this time (console wired, on the Wii U Menu).
- User confirmed v0.4.2 audio is in sync with the picture.

## v0.5.0-menuprobe: HOME Menu runs our hooks (2026-11-30)

Four HOME open/close cycles during Replay in SM3DW, no freeze. While HOME was open, our GX2 hooks ran in the HOME
Menu process: **UPID 5, title 000500301001010A**, TV 1280×720 RGBA8 (0x1A) and GamePad 854×480 RGBA8, both copied
every frame (~50/s), no MSAA. The counters it updated were visible from the game process afterwards, so plugin
memory is shared between processes. The game's writer kept running in the background (drained its ring). v0.4.3's
audio ring: `dropped=0` for the whole session. Plan: a small HOME-process capture (its own GPU copy buffers from its
own heap, CPU downscale into frames in plugin-shared memory) feeding the game process's encoders and writer.

## v0.5.1: recording through the HOME Menu (partly working, 2026-11-30)

Four HOME visits during a recording in SM3DW, no freeze, no allocation failures in the HOME process (TV + GamePad
copy buffers fit), downscale ≤ 10 ms. **GamePad: every HOME frame recorded** (70, 59, 65, 36 per visit).
**TV: only the first HOME frame per visit** (then 69, 58, 64, 35 dropped): the TV encoder thread (core 0, priority
31) stopped consuming while the game was in the background, while the core-2 GamePad encoder kept going. v0.5.2 lets
either encoder take either screen's HOME frame. Session closed cleanly on game exit from HOME.
- The v0.5.1 GamePad video shows the HOME Menu ("Suspended Software", Friend List, Miiverse, …) in the middle of the recording: `screenshots/wiiu/v0.5.1-home-menu-gamepad.png`.

## v0.5.3 (2026-11-30)

- **HOME Menu video now complete on both screens:** two HOME visits, TV 84/84 and 81/81 HOME frames encoded,
  GamePad the same, 0 dropped (v0.5.2's shared encoder fix).
- **Wii Remote combos did nothing.** Likely cause per the WUPS docs: non-observer combos that overlap are inactive
  (CONFLICT) — "1+2" overlaps "1+2+Down". v0.5.4 makes them observers, suppresses the clip when the same hold was
  1+2+Down, and logs every combo's status when a game starts.

## v0.5.4: Wii Remote combos work (2026-11-30)

All four combos report status 1 (valid) at game start. Holding 1+2+D-pad Down and 1+2 on a Wii Remote worked. Held
sideways, Aroma reports the D-pad in the upright orientation (so "Down" is the physical right when sideways);
that is how the button-combo system reads Wii Remote buttons, and the combo can be changed in the settings.

## v0.5.5: HOME Menu audio (first visit only, 2026-11-30)

HOME visit 1: tap installed in the HOME process via `snd_core.rpl` (lib=2), same layout as games (`00060090`,
6 ch × 144), 3393 callbacks, ~10 s of audio captured. HOME visit 2: `calls=0` — our callback was no longer being
called, so the HOME Menu evidently re-registers its own final-mix callback (or restarts AX) when it opens again.
HOME video: 145/146 and 167/165 frames per screen encoded. v0.5.6 re-checks the HOME callback about twice a second
and re-chains it.
- Decoding the v0.5.5 recording: HOME-period AUDI records **are present** (full sample counts at 12–20 s) but are
  **silent** (peak 0–37), while game audio around them is normal (peaks 5000–11500). So the tap ran but the HOME
  Menu's sound is not in TV channels 0/1. v0.5.7 logs per-channel peaks for the TV and GamePad (DRC) devices in HOME.
  HOME capture is no longer a setting (always on): a recording should not stop at the pause menu.

## v0.5.7 test: UDP log lost (2026-11-30)

The whole 16:25–16:27 game session's UDP lines (including the HOME audio probe) never arrived except "session
closed", so the probe result is unknown. The save-clip combo pressed inside HOME never reached the game (expected:
it is handled on the game's thread). v0.5.8 also writes every log line to `sd:/wiiu-recorder/wiiu-recorder.log`
(ring in plugin memory, appended by the writer every 5 s and at session close).

## v0.5.8: SD log works; where HOME audio goes (2026-11-30)

`sd:/wiiu-recorder/wiiu-recorder.log` had the full session. Inside HOME: TV mix layout `00060090`, channels 0/1 peak
11539 (others 0); GamePad (DRC) mix layout `00040090` (4 ch × 144), channels 0/1 peak 12779. Re-chaining worked
(`reinstalls=1` on the second visit, 1791 calls). The user heard HOME navigation sounds from the GamePad, not the TV.
v0.5.9 records HOME audio as TV + GamePad mixed.

## v0.5.9: HOME Menu audio works (2026-11-30)

Two HOME visits (5–13 s and 17–27 s of a 30 s recording) now have sound: per-second peaks 12500–13100 during HOME
(navigation clicks, mixed from the GamePad output), normal game audio (5000–8000) around them. Video: 102/101 and
138/139 HOME frames per screen, 0 dropped.

## v0.6.1 test (2026-11-30)

- HOME video 133/133 frames, HOME audio on both outputs.
- **Save combo inside HOME did nothing** (no clip folder): Aroma's button-combo callbacks are evidently not called in
  the HOME Menu process. v0.6.3 detects the GamePad save combo in our own VPADRead hook there.
- **Record presses during the Replay warm-up were silently ignored** ("combo ignored (session 1)" twice, ~20 s
  after launch). v0.6.3 queues the press and starts the recording when the session is up, with a notification.
- The SD debug log was empty for this run because the new setting defaults to off.
- Decoded v0.6.1 recording: GamePad audio stream present — game GamePad sound during play (peaks 4000–6800) and HOME clicks (12500–13200) only in the GamePad stream; TV stream silent during HOME (v0.6.2 mixes HOME GamePad sound into TV).

## v0.6.3: queued record press and save combo in HOME work (2026-11-30)

Record pressed 4 s into the Replay warm-up → "will start when ready" → recording started when the session opened.
Save combo pressed inside HOME 4.5 s into the session → "marker added in HOME at 0:04" + clip `-replay1` (1 part
moved, 1 copied). The clip was short only because Replay had just started, but the notification said "last 0:02"
(part-boundary arithmetic). v0.6.4 reports press time minus the clip's first frame, and says "(all recorded so far)"
when Replay had less history than its full length.

## v0.6.4: Mario Kart 8 froze the console when Replay started (2026-11-30)

Launched from the GamePad quick-start menu. Log: audio tap installed but **every** MK8 audio block was rejected
(`bad` ≈ 333/s: a different final-mix layout), then TV + GamePad buffers were allocated, "Replay on" was shown and
the console froze within a second. `.work/seg-000001.rwu` was created but 0 bytes; the SD log had nothing from the
session (crashed before the 5 s flush). The ~15 s SD warm-up did not happen (its 512 KB buffer is allocated after
the ~18 MB of recording buffers), which points at the game heap running out: the recorder took ~18 MB and MK8 then
failed an allocation of its own. v0.6.5 checks the game's free heap before allocating (16 MB margin), falls back
to TV-only, or refuses with a notification, and logs the rejected audio layout.

## v0.6.5 in Mario Kart 8 (2026-11-30)

Memory guard: MK8's game heap had a largest free block of **19,274 KB**; the recorder needed 18,997 KB plus the
16 MB margin, so it refused (no crash). MK8's audio layout is `00060060` (6 ch × **96** samples at 333 calls/s =
**32 kHz**), which the 144-sample check rejected. v0.6.6 moves CPU-only buffers (compressed-frame queue, frame
scratch, audio rings, ~6.5 MB) to the plugin heap (freed when the next game starts), uses a 10 MB margin and a
low-memory ladder (fewer GPU copy buffers, then TV only). 32 kHz audio is next.

## v0.6.6 in Mario Kart 8: full race recorded (passed, 2026-11-30)

Memory ladder picked **1 copy buffer per screen** (7.2 MB from MK8's heap, 10 MB margin left); 6.6 MB of CPU buffers
came from the plugin heap. Recording from the menu through a whole race: **3:35, 814 MB, 44 parts**, no crash.
A clip mid-race: 7 parts copied from the recording (149 MB) in the background, "clip saved: last 0:30". Skipped
frames: TV 218 of 3290 (6.6%, the cost of a single copy buffer), GamePad 66, 7 ring drops; SD writer ~14.7 MB/s.
No audio yet (MK8's 32 kHz layout `00060060` is still rejected).
