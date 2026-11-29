# Hardware test request: GX2 capture probe

Goal: decide whether the TV framebuffer can be captured reliably enough to build a recorder. This probe only
counts calls to `GX2SwapScanBuffers`; it does not copy pixels or write recordings.

**Report your results in [issue #1](https://github.com/jackgraddon/wiiu-recorder/issues/1).**

## What you need

- A Wii U with **Aroma** and the **WUPS backend** installed (`PluginBackend.wms` in the active environment's
  `modules/` directory).
- An SD card mounted at `sd:/`.
- The `wiiu-recorder-capture-probe.wps` artifact from the latest successful
  [Wii U plugin workflow](https://github.com/jackgraddon/wiiu-recorder/actions/workflows/wiiu-plugin.yml) run,
  or a locally built `wiiu/plugin/wiiu-recorder.wps` with `CAPTURE_HOOK=1`.

## Install and run

1. Copy the `.wps` to `sd:/wiiu/environments/<your-environment>/plugins/`.
2. Boot into Aroma. The plugin writes `sd:/wiiu-recorder-probe.log` when it loads. Delete that file between test
   sessions if you want a clean log.
3. For each scenario below: launch the title, play or navigate for ~30 seconds, open the HOME Menu, wait a few
   seconds, return to the title, then exit the title normally.
4. Copy `sd:/wiiu-recorder-probe.log` off the SD card. It has lines like:

   ```text
   plugin_loaded frames_seen=0 accepted=0 dropped=0
   foreground_released frames_seen=1812 accepted=0 dropped=0
   foreground_acquired frames_seen=1812 accepted=0 dropped=0
   app_ends frames_seen=2145 accepted=0 dropped=0
   ```

   `frames_seen` should increase while a title is rendering. `accepted`/`dropped` stay at zero until actual
   recording is implemented; they are there to catch state-machine errors.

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

## What this tells us

- Counts increasing in games **and** the HOME Menu → a GX2 swap hook is a viable per-frame trigger; next step is
  to inspect the buffer contents (TV first, DRC second).
- Counts increasing only in games → system UI needs a different hook or process target.
- No counts, hangs, or delayed title exits → capture via this hook is not viable; test other hooks from
  `docs/wiiu-capture-plan.md` before writing any recorder code.
