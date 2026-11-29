/* Minimal WUPS load test for wiiu-recorder.
 *
 * If the loader executes this plugin, its config menu gains a stub item named
 * "PROBE CODE RAN - v0.0.5" and WHB logs show init_plugin config_init=0.
 * No filesystem writes, no GX2 hook and no function patching: v0.0.4's raw coreinit FS call hung the console
 * at boot, so this build deliberately does not touch storage.
 */
#include <wups.h>

#include <stdbool.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>
#include <wups/config/WUPSConfigItemStub.h>
#include <wups/config_api.h>

WUPS_PLUGIN_NAME("wiiu-recorder-minimal");
WUPS_PLUGIN_DESCRIPTION("Minimal load test: adds a PROBE CODE RAN item to the plugin config menu");
WUPS_PLUGIN_VERSION("v0.0.5-minimal");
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
    WUPSConfigAPIStatus addResult = WUPSConfigItemStub_AddToCategory(root, "PROBE CODE RAN - v0.0.5");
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

INITIALIZE_PLUGIN() {
    init_whb_log();
    WUPSConfigAPIOptionsV1 options = {.name = "wiiu-recorder-minimal"};
    WUPSConfigAPIStatus status     = WUPSConfigAPI_Init(options, config_opened, config_closed);
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] init_plugin config_init=%d\n", status);
    }
}

ON_APPLICATION_START() {
    init_whb_log();
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] app_start ran\n");
    }
}
