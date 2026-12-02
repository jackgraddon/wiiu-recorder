# Platform research: Aroma, WUPS, and logging

These notes record how the Wii U plugin stack behaves, as learned from reading the
[Olavo635/wiiu-guide docs](https://github.com/Olavo635/wiiu-guide/tree/main/docs) (especially
[10-plugins-wups.md](https://github.com/Olavo635/wiiu-guide/blob/main/docs/10-plugins-wups.md),
[11-modules-aroma.md](https://github.com/Olavo635/wiiu-guide/blob/main/docs/11-modules-aroma.md), and
[08-logging-debugging.md](https://github.com/Olavo635/wiiu-guide/blob/main/docs/08-logging-debugging.md)) and from
probe builds run on a real console. No code was copied from the guide. The measurements that came out of the same
work are in [`wiiu-hardware-testing.md`](wiiu-hardware-testing.md).

## Loader architecture

WUPS has two cooperating parts. `libwups` links into every plugin and provides the metadata macros, lifecycle hooks,
function patching, storage, button combos, and the config API. `WiiUPluginLoaderBackend` (`PluginBackend.wms`, export
name `homebrew_wupsbackend`) scans `sd:/wiiu/environments/<env>/plugins/`, parses `.wups.meta`, relocates and links
the plugin, resolves `.wups.load` and `.wups.hooks`, calls the hooks, and applies the memory patches.

The backend draws the config menu. Seeing a plugin's name and version there proves only that its metadata parsed. It
says nothing about whether the plugin relocated or ran, so a boot marker or a log line is the only real proof.

## Findings

**Lifecycle.** `INITIALIZE_PLUGIN()` runs once at load, and `ON_APPLICATION_START()` runs on every title start. Both
ran on hardware. The backend calls the lifecycle hooks for UPID 2 and UPID 15. `WUPS_PLUGIN_NAME()` is mandatory, and
it also pulls in `WUPS_USE_WUT_SOCKETS()`. `WUPS_USE_WUT_DEVOPTAB()` is the opt-in for `sd:` and `usb:` access.

**Process identity.** `OSGetUPID()` can't tell the Wii U Menu from a game here. Both reported `upid=15`. The title ID
(`OSGetTitleID()`) is the reliable key. The HOME Menu runs as its own process (UPID 5, title `000500301001010A`).

**Plugin state across processes.** The backend does not clear plugin BSS when it re-enters for a new process or
title, because the `memsetBSS` call is commented out. A plugin that keeps flags, sockets, or patch handles in
statics inherits them from the previous process. Early probes lost their game-process logs this way (a stale UDP
socket) and never registered their patch (a stale "already added" flag). The fix is to key all state on
`(OSGetUPID(), OSGetTitleID())` and reset it when that pair changes.

**Patching `GX2SwapScanBuffers`.** Four approaches, in the order they were tried:

| Approach | Result |
|---|---|
| WUPS patch with the process-class filter `WUPS_FP_TARGET_PROCESS_GAME` | Applied, but the filter never matched the title, so the hook counted zero frames. |
| Same patch on all processes | Counted frames, but also patched the HOME Menu and froze the console on the second HOME Menu open. |
| FunctionPatcherModule `REPLACE_FOR_EXECUTABLE_BY_NAME` | `AddFunctionPatch` returned success, but the patch never applied. It looks symbols up in an RPX or RPL symbol table, and `GX2SwapScanBuffers` is a system-library export resolved through `OSDynLoad_FindExport`. |
| FunctionPatcherModule `REPLACE_FUNCTION_FOR_PROCESS` with `LIBRARY_GX2` and `FP_TARGET_PROCESS_ALL`, registered only when `ON_APPLICATION_START()` sees the target title | Works. Frame counts rose past 2,000 across a HOME Menu round trip with no freeze. |

The working pattern is three things together: per-process state reset, registration gated on the title ID, and a
library-export patch. The backend also hooks `GX2SwapScanBuffers` itself to open the config menu. Multiple patches on
the function coexist through trampolines.

**Config menu.** `WUPSConfigAPI_Init()` needs a non-NULL menu-closed callback. Passing `NULL` returns
`WUPSCONFIG_API_RESULT_INVALID_ARGUMENT` and the plugin shows "This plugin can not be configured". A no-op callback
fixes it. The menu title comes from `WUPSConfigAPIOptionsV1.name`, which is separate from `WUPS_PLUGIN_NAME`.

**Version gating.** The backend rejects some old builds through version gating and a `_reent` compatibility
heuristic. The plugin's `.wups.meta` is stamped `wups=0.9.1`, and the installed backend (v0.4.1) accepts it.

**Filesystem.** Early probes found that `fopen("sd:/...")` and `fopen("usb:/...")` fail with errno 88 (`ENOSYS`) from
inside `INITIALIZE_PLUGIN()`. Raw `coreinit/filesystem.h` calls (`FSAddClient`, `FSOpenFile`) from the same place
hung the console at boot. The recorder keeps all filesystem work out of plugin init and does it from worker threads
after a game starts, where both `fopen` and raw FS calls work.

**Reloading.** Sending a `.wps` with `wiiload` (port 4299) restarts the Wii U Menu, but a probe reloaded that way
logged nothing, and launching a game afterwards crashed the console. The likely cause is stale static state in the
reloaded instance. Install by FTP and do a full reboot instead.

## Logging

`WHBLogModuleInit()` routes WHB messages into Aroma's `LoggingModule.wms`. `WHBLogUdpInit()` also sends them to UDP
port 4405. The plugin starts both, and it reinitializes them whenever the process changes. CafeOS logging is a third
backend that the plugin doesn't use.

`LoggingModule` isn't part of every Aroma install. The latest standalone release is
[LoggingModule-20230723-083901](https://github.com/wiiu-env/LoggingModule/releases/tag/LoggingModule-20230723-083901).
Extract `LoggingModule.wms` into `sd:/wiiu/environments/<environment>/modules/` and reboot into Aroma. For UDP only,
run `udplogserver` (it ships with wut) on the PC and allow UDP 4405 through the firewall.

Two practical limits apply. Every process re-initializes WHB UDP from a new source port, so the listener has to
accept any sender (`tools/wiiu/udp_log_listener.py` does, and `nc -ul` doesn't). UDP also loses lines, especially
around session end. The plugin's **Debug log** setting writes the same lines to `sd:/wiiu-recorder/wiiu-recorder.log`,
appended every 5 seconds and at session close.

## Aroma paths used by this project

| Path | Purpose |
|---|---|
| `sd:/wiiu/environments/<env>/modules/*.wms` | WUMS modules, including `PluginBackend.wms` and optional `LoggingModule.wms` |
| `sd:/wiiu/environments/<env>/modules/setup/*.rpx` | setup payloads run before the environment |
| `sd:/wiiu/environments/<env>/plugins/*.wps` | WUPS plugins |
| `sd:/wiiu/environments/<env>/plugins/config/<id>.json` | per-plugin config |
| `sd:/wiiu/environments/<env>/modules/configs/wupsbackend.json` | backend config (`inactive_plugins`, `possibly_broken_reent_plugins`) |

The Aroma plugin config menu opens with L + D-pad Down + Minus.

## When a plugin logs nothing

Work down this list and note where it stops.

- The `.wps` is in `sd:/wiiu/environments/<environment>/plugins/` (not `modules/`), and the plugin is enabled in the
  Aroma plugin menu.
- The environment has `PluginBackend.wms`, `FunctionPatcherModule.wms`, `MemoryMappingModule.wms`,
  `NotificationModule.wms`, and the WUMSLoader setup files. Without the backend the plugin is listed but never loaded.
- A game has been launched since boot. Most lines log from `ON_APPLICATION_START`, not at boot.
- The WHB output (`LoggingModule.wms`, UDP 4405, or CafeOS) has no loader errors such as
  `Failed to load plugin: .../wiiu-recorder.wps`, `Relocations failed`, or a heap-corruption warning.
- The result is the same with every other plugin disabled. Re-enable them one at a time.

If a build that touched the filesystem from plugin init leaves the console on a black screen, hold the power button
to turn it off, remove the SD card, and delete the `.wps` files from `sd:/wiiu/environments/aroma/plugins/` on a
computer. FTP isn't usable while the console is stuck.
