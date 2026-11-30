# Background research: Aroma/WUPS and WHB logging

Source: [Olavo635/wiiu-guide docs](https://github.com/Olavo635/wiiu-guide/tree/main/docs), especially
[10-plugins-wups.md](https://github.com/Olavo635/wiiu-guide/blob/main/docs/10-plugins-wups.md),
[11-modules-aroma.md](https://github.com/Olavo635/wiiu-guide/blob/main/docs/11-modules-aroma.md) and
[08-logging-debugging.md](https://github.com/Olavo635/wiiu-guide/blob/main/docs/08-logging-debugging.md).
These are approach notes only; no code was copied from the guide.

## What a `.wps` listing actually proves

WUPS is two cooperating pieces:

- `libwups`, linked into every plugin, provides metadata macros, lifecycle hooks, function patching, storage,
  button combos and the config API.
- `WiiUPluginLoaderBackend` (`PluginBackend.wms`, export name `homebrew_wupsbackend`) scans
  `sd:/wiiu/environments/<env>/plugins/`, parses `.wups.meta`, relocates/links the plugin, resolves `.wups.load`
  and `.wups.hooks`, calls the hooks, and performs the actual memory patching.

The config menu is rendered by the backend. Seeing our plugin name/version in that menu proves its **metadata**
parsed; it does not prove the loader successfully relocated it or called any of our functions. That is why the
boot-marker and config-stub tests matter.

## Lifecycle and build facts relevant to our probes

- `INITIALIZE_PLUGIN()` runs once when the plugin is loaded; `ON_APPLICATION_START()` runs on each title start.
  Hardware UDP capture proved both hooks run: v0.0.3-minimal logged `init_plugin config_init=0` and added its
  config stub. v0.0.5 logs both plus foreground/exit hooks over WHB only.
- `WUPS_PLUGIN_NAME()` is mandatory and expands the WUT facilities/init wrappers. We have it in both probes.
- `WUPS_USE_WUT_DEVOPTAB()` is the explicit devoptab opt-in for `sd:` / `usb:` access; we have it too.
- Function patches registered through WUPS default to games and the menu. `GX2SwapScanBuffers` is also hooked by
  the backend itself to open the config menu, so multiple patches on that function are expected to coexist via
  trampolines.
- v0.0.5 reported `frames_seen=0` at title exit despite the config-menu combo working through
  `GX2SwapScanBuffers`, pointing to patch target/application rather than the function choice. v0.0.6-all widened the
  patch to all processes and counted `frames_seen=20`, proving the hook works, but also patched the HOME Menu and
  froze the console on a second HOME Menu open. v0.0.7-game used `WUPS_FP_TARGET_PROCESS_GAME` and still reported
  zero, so the WUPS process-class filter does not match the target title in practice.
- v0.0.8 through v0.0.11 switched to the FunctionPatcherModule API directly. They registered a
  `FUNCTION_PATCHER_REPLACE_FOR_EXECUTABLE_BY_NAME` patch for `gx2.rpl!GX2SwapScanBuffers` restricted to title ID
  `0005000010106100` (Super Mario 3D World JPN). That patch type looks up a symbol in an RPX/RPL symbol table;
  `GX2SwapScanBuffers` is a system-library export resolved through `OSDynLoad_FindExport`, so `AddFunctionPatch`
  succeeded (`status=0`) but the patch was never applied (`patched=0`).
- v0.0.12 keeps the title-gated registration but changes the patch to `REPLACE_FUNCTION_FOR_PROCESS` with
  `LIBRARY_GX2` and `FP_TARGET_PROCESS_ALL`. Because registration only happens in the target-title process, this
  does not patch the HOME Menu or other games even though the patch struct itself has no title-ID list.
- Hardware confirmed v0.0.12: `fp_add patched=1`, `fp_is_patched patched=1`, a one-time `gx2_hook_first_call`, and
  `frames_seen` increasing to 1878 and 2125 across two runs, including a HOME Menu open/close. No freeze or delayed
  exit was observed. This establishes the working pattern: per-process state reset + title-gated registration +
  library-export patch. The first gate is passed; buffer inspection is now the open question.
- Hardware showed the boot lifecycle block has `app_title_id=0x000500101004E100` (Wii U Menu) and `upid=15`.
  `OSGetUPID()` is therefore not a reliable menu/game discriminator here; the title ID is. v0.0.8 conditioned
  registration on the target title and never registered, v0.0.9 registered only in the menu process, and v0.0.10
  gated on `upid == 15` which also matched the menu process.
- The backend does **not** clear plugin BSS when it re-enters for a new process/title (the `memsetBSS` call is
  commented out). v0.0.10 therefore kept the menu process's `s_whb_attempted` and UDP socket, so the game process
  sent no UDP packets even if its lifecycle hook ran; it also kept the menu process's `s_gx2_patch_added` flag and
  stale FunctionPatcher handle. v0.0.11 keys all state on `(OSGetUPID(), OSGetTitleID())`, deinitializes/reinitializes
  WHB logging on change, drops the old patch handle/flags, and registers a fresh title-scoped patch when the target
  title starts. Hardware confirmed this: the target-title block appeared with a fresh UDP socket, but the patch was
  still not applied because of the executable-by-name lookup described above.
- The plugin backend gates lifecycle hooks to UPID 2 and UPID 15 and calls them in both. `WUPS_PLUGIN_NAME()`
  already pulls in `WUPS_USE_WUT_SOCKETS()`. v0.0.12 logs each WHB backend result after every reinitialization.
- Backend version-gating and the `_reent` compatibility heuristic reject some old builds. Our `.wups.meta` is
  stamped `wups=0.9.1`, and the installed backend is `v0.4.1`, which supports 0.9.1, so this is not the current
  suspect.
- `WUPSConfigAPI_Init()` requires a non-NULL menu-closed callback; passing `NULL` returns
  `WUPSCONFIG_API_RESULT_INVALID_ARGUMENT` and leaves the plugin showing “This plugin can not be configured”.
  The v0.0.2 minimal test had this bug; v0.0.3 supplies a no-op closed callback.
- Hardware UDP capture showed `fopen("sd:/...")` and `fopen("usb:/...")` both fail with errno 88 (`ENOSYS`)
  from inside our WUPS plugins. v0.0.4 replaced them with raw `coreinit/filesystem.h` calls, but
  `FSAddClient`/`FSOpenFile` from `INITIALIZE_PLUGIN()` hung the console at boot. v0.0.5 removes all filesystem
  access; future FS work must be instrumented step by step and kept out of plugin init.

## Logging

`WHBLogModuleInit()` routes WHB messages into Aroma's `LoggingModule.wms`. `WHBLogUdpInit()` also sends them to UDP
port 4405; CafeOS logging is another backend. Our v0.0.5 probes initialize **both** module and UDP backends and do
not attempt file logging.

The LoggingModule is not part of every Aroma install. Latest standalone release:
[LoggingModule-20230723-083901](https://github.com/wiiu-env/LoggingModule/releases/tag/LoggingModule-20230723-083901).
Extract `LoggingModule.wms` into `sd:/wiiu/environments/<environment>/modules/` and reboot into Aroma.
For UDP-only capture, run `udplogserver` (ships with wut) on the PC and allow UDP 4405 through the firewall.

## Aroma paths used by this project

| Path | Purpose |
|---|---|
| `sd:/wiiu/environments/<env>/modules/*.wms` | WUMS modules, including `PluginBackend.wms` and optional `LoggingModule.wms` |
| `sd:/wiiu/environments/<env>/modules/setup/*.rpx` | setup payloads run before the environment |
| `sd:/wiiu/environments/<env>/plugins/*.wps` | WUPS plugins |
| `sd:/wiiu/environments/<env>/plugins/config/<id>.json` | per-plugin config |
| `sd:/wiiu/environments/<env>/modules/configs/wupsbackend.json` | backend config (`inactive_plugins`, `possibly_broken_reent_plugins`) |

The Aroma plugin config menu opens with **L + DPAD-DOWN + MINUS**. That is how to check for the
`PROBE CODE RAN - v0.0.5` stub item from the minimal load test.
