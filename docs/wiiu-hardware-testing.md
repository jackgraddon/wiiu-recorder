# Hardware test request: GX2 capture probe

Goal: decide whether the TV framebuffer can be captured reliably enough to build a recorder. This probe only
counts calls to `GX2SwapScanBuffers`; it does not copy pixels or write recordings.

**Report your results in [issue #1](https://github.com/jackgraddon/wiiu-recorder/issues/1).**

## What you need

- A Wii U with **Aroma** and the **WUPS backend** installed (`PluginBackend.wms` in the active environment's
  `modules/` directory).
- An SD card mounted at `sd:/`.
- Optional but useful: `LoggingModule.wms` in the active environment's `modules/` directory so WHB logs have a
  destination. It is not installed in every Aroma setup; see the
  [standalone release](https://github.com/wiiu-env/LoggingModule/releases/tag/LoggingModule-20230723-083901).
  Without it, the probe falls back to UDP port 4405.
- The `wiiu-recorder-capture-probe.wps` from the latest
  [release](https://github.com/jackgraddon/wiiu-recorder/releases) (use **v0.0.6-all** or newer), or the artifact
  from the latest successful
  [Wii U plugin workflow](https://github.com/jackgraddon/wiiu-recorder/actions/workflows/wiiu-plugin.yml) run,
  or a locally built `wiiu/plugin/wiiu-recorder.wps` with `CAPTURE_HOOK=1`.

## Install and run

1. Copy the `.wps` to `sd:/wiiu/environments/<your-environment>/plugins/`.
2. Boot into Aroma, then **launch a game or system title** — plugin code runs on title start, not just at boot.
3. For each scenario below: launch the title, play or navigate for ~30 seconds, open the HOME Menu, wait a few
   seconds, return to the title, then exit the title normally.
4. Capture the WHB output via `LoggingModule` on the console or `udplogserver` on UDP port 4405. No SD file is
   written. Expected lines:

   ```text
   plugin_loaded frames_seen=0 accepted=0 dropped=0
   app_started frames_seen=0 accepted=0 dropped=0
   heartbeat frames_seen=600 accepted=0 dropped=0
   foreground_released frames_seen=1812 accepted=0 dropped=0
   foreground_acquired frames_seen=1812 accepted=0 dropped=0
   app_requests_exit frames_seen=2145 accepted=0 dropped=0
   app_ended frames_seen=2145 accepted=0 dropped=0
   ```

   `frames_seen` should increase while a title is rendering; `heartbeat` is written roughly every 600 frames
   (~10 s at 60 fps). `accepted`/`dropped` stay at zero until actual recording is implemented; they are there to
   catch state-machine errors.

Diagnostics in v0.0.6-all:

- Every line is sent to **both** Aroma WHB backends: `LoggingModule.wms` (console output) and UDP port 4405.
  Install [`LoggingModule.wms`](https://github.com/wiiu-env/LoggingModule/releases/tag/LoggingModule-20230723-083901)
  into `sd:/wiiu/environments/<environment>/modules/` to see these on the console, or run `udplogserver` on your
  PC and allow UDP 4405 to capture them even with no working SD write.
- `gx2_hook_first_call` proves the replacement ran at least once. `heartbeat frames_seen=600` is logged every 600
  swap calls even when recording is idle.
- The GX2 patch targets **all processes** for this diagnostic, because v0.0.5 with the default game/menu target
  still reported `frames_seen=0` even though Aroma's own config-menu combo (also on `GX2SwapScanBuffers`) worked.
- No filesystem writes are attempted. v0.0.4-fs called raw coreinit FS from `INITIALIZE_PLUGIN()` and hung the
  console at boot; do not use v0.0.4 on hardware.

## Scenarios (highest value first)

1. **Three games** with different engines/resolutions. Name each game and its title ID if convenient.
2. **Wii U Menu**, then **HOME Menu** over a running game — do the counts keep increasing while the HOME Menu is
   open?
3. **A system applet** with overlays/notifications (e.g. eShop or the Internet Browser).
4. Repeat one game with **other Aroma plugins enabled**, especially anything else hooking GX2, to check for
   patch-order interactions.
5. Optional: a title that changes resolution or switches the GamePad/TV presentation.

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

- Counts increasing in games **and** the HOME Menu → a GX2 swap hook is a viable per-frame trigger; next step is
  to inspect the buffer contents (TV first, DRC second).
- Counts increasing only in games → system UI needs a different hook or process target.
- No counts, hangs, or delayed title exits → capture via this hook is not viable; test other hooks from
  `docs/wiiu-capture-plan.md` before writing any recorder code.

Background on WUPS loading, config menus and WHB logging is in [`docs/wiiu-research.md`](wiiu-research.md).
