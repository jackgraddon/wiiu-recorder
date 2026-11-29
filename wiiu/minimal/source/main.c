/* Minimal WUPS load test for wiiu-recorder.
 *
 * If the loader actually runs this plugin, its config menu gains a stub item named
 * "PROBE CODE RAN - v0.0.4". It also writes /vol/external01/wiiu-recorder-minimal.boot via the raw
 * coreinit FS API (newlib fopen is ENOSYS in these plugins) and logs to WHB (module + UDP).
 * No GX2 hook and no function patching.
 */
#include <wups.h>

#include <stdbool.h>
#include <stdint.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>
#include <wups/config/WUPSConfigItemStub.h>
#include <wups/config_api.h>

#include "fs_write.h"

WUPS_PLUGIN_NAME("wiiu-recorder-minimal");
WUPS_PLUGIN_DESCRIPTION("Minimal load test: adds a PROBE CODE RAN item to the plugin config menu");
WUPS_PLUGIN_VERSION("v0.0.4-minimal");
WUPS_PLUGIN_AUTHOR("wiiu-recorder contributors");
WUPS_PLUGIN_LICENSE("MIT");

WUPS_USE_WUT_DEVOPTAB();

static bool s_whb_ready = false;

static void init_whb_log(void) {
    if (s_whb_ready) {
        return;
    }
    if (WHBLogModuleInit()) {
        s_whb_ready = true;
    }
    if (WHBLogUdpInit()) {
        s_whb_ready = true;
    }
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] WHB logging ready\n");
    }
}

static WUPSConfigAPICallbackStatus config_opened(WUPSConfigCategoryHandle root) {
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] config menu opened\n");
    }
    WUPSConfigAPIStatus addResult = WUPSConfigItemStub_AddToCategory(root, "PROBE CODE RAN - v0.0.4");
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] stub add=%d\n", addResult);
    }
    return WUPSCONFIG_API_CALLBACK_RESULT_SUCCESS;
}

static void config_closed(void) {
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] config menu closed\n");
    }
}

static void touch_marker(const char *event) {
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] %s\n", event);
    }
    static const char marker[] = "minimal wups plugin code executed\n";
    static const char *const paths[] = {"/vol/external01/wiiu-recorder-minimal.boot",
                                        "/vol/external02/wiiu-recorder-minimal.boot"};
    FSStatus errors[2]               = {FS_STATUS_OK, FS_STATUS_OK};
    for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        errors[i] = wrFsWrite(paths[i], "w", marker, sizeof(marker) - 1);
        if (errors[i] == FS_STATUS_OK) {
            return;
        }
    }
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] marker write failed sd=%d usb=%d\n", errors[0], errors[1]);
    }
}

INITIALIZE_PLUGIN() {
    init_whb_log();
    WUPSConfigAPIOptionsV1 options = {.name = "wiiu-recorder-minimal"};
    WUPSConfigAPIStatus status     = WUPSConfigAPI_Init(options, config_opened, config_closed);
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] init_plugin config_init=%d\n", status);
    }
    touch_marker("init_plugin ran");
}

ON_APPLICATION_START() {
    init_whb_log();
    touch_marker("app_start ran");
}
