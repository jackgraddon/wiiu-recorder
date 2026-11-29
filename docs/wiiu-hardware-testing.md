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
  [release](https://github.com/jackgraddon/wiiu-recorder/releases) (use **v0.0.4-fs** or newer), or the artifact
  from the latest successful
  [Wii U plugin workflow](https://github.com/jackgraddon/wiiu-recorder/actions/workflows/wiiu-plugin.yml) run,
  or a locally built `wiiu/plugin/wiiu-recorder.wps` with `CAPTURE_HOOK=1`.

## Install and run

1. Copy the `.wps` to `sd:/wiiu/environments/<your-environment>/plugins/`.
2. Boot into Aroma, then **launch a game or system title** — plugin code runs on title start, not just at boot.
3. For each scenario below: launch the title, play or navigate for ~30 seconds, open the HOME Menu, wait a few
   seconds, return to the title, then exit the title normally.
4. Copy `sd:/wiiu-recorder-probe.log` off the SD card (or `usb:/wiiu-recorder-probe.log` if you use USB storage).
   Delete old log/boot marker files first for a clean run. Expected lines:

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

Two extra diagnostics in v0.0.4-fs:

- `sd:/wiiu-recorder-probe.boot` (or `usb:/…`) is created whenever plugin code executes. If it exists but the
  `.log` does not, filesystem writes are failing after the marker.
- Every line is also sent to **both** Aroma WHB backends: `LoggingModule.wms` (console output) and UDP port 4405.
  Install [`LoggingModule.wms`](https://github.com/wiiu-env/LoggingModule/releases/tag/LoggingModule-20230723-083901)
  into `sd:/wiiu/environments/<environment>/modules/` to see these on the console, or run `udplogserver` on your
  PC and allow UDP 4405 to capture them even with no working SD write.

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

## If nothing is written

Work down this list and report where it stops:

- [ ] The `.wps` is in `sd:/wiiu/environments/<environment>/plugins/` (not `modules/`), and the plugin is
      **enabled** in the Aroma plugin menu (not greyed out/disabled).
- [ ] The active environment contains `PluginBackend.wms`, `FunctionPatcherModule.wms`, `MemoryMappingModule.wms`,
      `NotificationModule.wms` and the WUMSLoader setup files. Without the backend the plugin is only listed, never
      loaded.
- [ ] You launched a game/title after booting; v0.0.4-fs writes most lines on `ON_APPLICATION_START`, not at boot.
- [ ] `wiiu-recorder-probe.boot` exists on the SD card. If yes, the plugin code ran and only file logging failed.
- [ ] Check Aroma's own log output (`LoggingModule.wms`, UDP 4405, or CafeOS) for a message such as
      `Failed to load plugin: .../wiiu-recorder.wps`, `Relocations failed`, or a heap-corruption/compat warning.
      Backend version gating is described in [`docs/wiiu-research.md`](wiiu-research.md).
- [ ] Try with all other plugins disabled, then re-enable them one at a time.

## Minimal load test (if still nothing)

`wiiu-recorder-minimal.wps` is a stripped-down plugin with no GX2 hook and no function patching. If the loader runs
its code, three things happen:

- the plugin config menu (opened with **L + DPAD-DOWN + MINUS**) gains a stub item named
  **`PROBE CODE RAN - v0.0.4`**;
- `sd:/wiiu-recorder-minimal.boot` is created via the raw coreinit FS API;
- WHB lines such as `init_plugin config_init=0` appear via `LoggingModule` and UDP 4405.

If none appear, the loader is not executing our plugin code at all (build/load/enable problem). If the config item
and WHB lines appear but the boot file does not, the plugin runs but SD writes from plugin code are failing. That
cleanly separates "plugin never loaded" from "filesystem broken".

## What this tells us

- Counts increasing in games **and** the HOME Menu → a GX2 swap hook is a viable per-frame trigger; next step is
  to inspect the buffer contents (TV first, DRC second).
- Counts increasing only in games → system UI needs a different hook or process target.
- No counts, hangs, or delayed title exits → capture via this hook is not viable; test other hooks from
  `docs/wiiu-capture-plan.md` before writing any recorder code.

Background on WUPS loading, config menus and WHB logging is in [`docs/wiiu-research.md`](wiiu-research.md).
