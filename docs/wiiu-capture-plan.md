# Wii U capture feasibility plan

This is the first technical gate for `wiiu-recorder`. Do not build the rest of the application until the
capture path has been proven. The current probe only counts GX2 swap calls and logs lifecycle events through Aroma
WHB (LoggingModule and UDP 4405); it copies no pixels and writes no files. See
[`wiiu-hardware-testing.md`](wiiu-hardware-testing.md) for the exact hardware request.

## Questions to answer on hardware

1. Which hook observes the **final composited TV image**, after game rendering and any system overlay?
2. Is the **GamePad (DRC)** image available from the same hook, and are TV and DRC buffers independent?
3. Can the **HOME Menu / Wii U Menu / system applets** be captured, or do they use a different rendering path?
4. What does a captured frame cost in CPU time and memory, and can it be written fast enough to SD/USB?
5. Which modes cannot be captured at all (e.g. vWii, DS/GBA-style compatibility modes)?

## Candidate hooks (test in this order)

| Hook | What it gives | Caveats |
|---|---|---|
| `GX2SwapScanBuffers(void)` | one call per presented frame; easy frame counting | does not by itself identify which scan buffer holds the new image; Aroma's own backend already patches it for its config menu, so `real_*` may be a chain of plugins |
| `GX2CopyColorBufferToScanBuffer(const GX2ColorBuffer *, GX2ScanTarget)` | the source color buffer and target (TV/DRC) just before the copy | called per display per frame; surfaces may be tiled/swizzled; must not block the game thread |
| `GX2SetTVBuffer` / `GX2SetDRCBuffer` | scan buffer address, size, render mode, surface format, buffering mode | good for discovery, not for per-frame capture |
| `GX2GetLastFrame(GX2ScanTarget, GX2Texture *)` | documented wut readback of the last frame | verify availability and behaviour inside games and the HOME Menu; check whether it returns the composited scan buffer |
| `GX2GetCurrentScanBuffer(GX2ScanTarget, GX2ColorBuffer *)` | current scan buffer descriptor | internal function used by Aroma's NotificationModule; not a stable public API, use only as a fallback |

Status: `GX2SwapScanBuffers` is **proven** as a safe, title-gated per-frame trigger by v0.0.12 on real hardware
(`frames_seen` > 1800 with a HOME Menu open/close, no freeze). Buffer contents are still unproven. Prefer extending
this working hook to log scan-buffer metadata (`GX2DebugCaptureInterface.onSwapScanBuffers`,
`GX2GetLastFrame`, or a `GX2CopyColorBufferToScanBuffer` probe) before changing the trigger.

References: [wut GX2 swap/display docs](https://wut.devkitpro.org/group__gx2__swap.html),
[wut GX2 display docs](https://wut.devkitpro.org/group__gx2__display.html),
[WUPS function patching](https://wiiu-env.github.io/WiiUPluginSystem/dev_plugin_function_patching),
[ScreenshotWUPS](https://github.com/wiiu-env/ScreenshotWUPS) (GPL-3.0: study the approach, do not copy its code
into this MIT-licensed fork).

## Experiment matrix

Run the frame-counting probe (`make wiiu-plugin CAPTURE_HOOK=1`) and then a capture probe for each hook:

- at least three representative games with different renderers/resolutions;
- Wii U Menu, HOME Menu, a system applet with an overlay, and a title that switches display mode;
- TV only, GamePad only, and both together; 480p, 720p and 1080p if the title supports them;
- with other Aroma plugins enabled, to catch patch-order interactions.

For each case, record:

- frames seen / accepted / dropped (the state machine in `wiiu/plugin/source/recorder_state.c` already tracks these);
- hook execution time (`OSTime` before/after), buffer address, width, height, format, tile mode;
- memory high-water mark, SD/USB write throughput, and visible game slowdown, tearing or hangs;
- whether the captured image matches the TV output pixel-for-pixel after decoding (compare a still frame to a
  screenshot plugin's output).

## Throughput sanity check

A 1280×720 RGBA8 TV buffer is about 3.5 MB; at 60 fps that is roughly 210 MB/s before any conversion. Even
15 fps raw TV capture needs ~53 MB/s sustained, which many SD cards cannot guarantee while a game is running.
This is why the first milestone is conservative: **one display, low frame rate, short clips**, with explicit
drop-frame reporting. Do not assume on-console hardware H.264 encoding is available or fast enough; benchmark
it separately against an intermediate frame format converted later on a computer.

## Audio (separate probe)

Do not couple audio to the first video prototype. Investigate AX / `snd_core` output hooks and a timestamp
source that both video and audio can use; verify drift over long recordings. Record audio only after video
capture is dependable.

## Go / no-go criteria

Proceed to the minimal recorder only if, on representative games and the HOME Menu:

- the captured frames match the displayed image and include system UI overlays where expected;
- capture runs for several minutes without hangs, crashes, or visible game slowdown;
- dropped frames are detected and accounted for, not silently hidden;
- sustained storage throughput meets the chosen frame rate and resolution;
- memory use stays within the budget of the plugin environment.

If any of these fail, narrow the target (TV only, lower resolution/frame rate, different hook) rather than
claiming whole-console capture.
