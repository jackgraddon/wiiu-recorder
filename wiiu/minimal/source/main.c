/* Minimal WUPS load test for wiiu-recorder.
 *
 * If the loader actually runs this plugin, its config menu gains a stub item named
 * "PROBE CODE RAN - v0.0.2". It also writes sd:/wiiu-recorder-minimal.boot as a secondary check.
 * No GX2 hook, no WHB log, no function patching: just metadata + config API + one file write.
 */
#include <wups.h>

#include <stdio.h>
#include <wups/config/WUPSConfigItemStub.h>
#include <wups/config_api.h>

WUPS_PLUGIN_NAME("wiiu-recorder-minimal");
WUPS_PLUGIN_DESCRIPTION("Minimal load test: adds a PROBE CODE RAN item to the plugin config menu");
WUPS_PLUGIN_VERSION("v0.0.2-minimal");
WUPS_PLUGIN_AUTHOR("wiiu-recorder contributors");
WUPS_PLUGIN_LICENSE("MIT");

WUPS_USE_WUT_DEVOPTAB();

static WUPSConfigAPICallbackStatus config_opened(WUPSConfigCategoryHandle root) {
    WUPSConfigItemStub_AddToCategory(root, "PROBE CODE RAN - v0.0.2");
    return WUPSCONFIG_API_CALLBACK_RESULT_SUCCESS;
}

static void touch_marker(void) {
    FILE *f = fopen("sd:/wiiu-recorder-minimal.boot", "w");
    if (f != NULL) {
        fputs("minimal wups plugin code executed\n", f);
        fclose(f);
    }
}

INITIALIZE_PLUGIN() {
    WUPSConfigAPIOptionsV1 options = {.name = "wiiu-recorder-minimal"};
    WUPSConfigAPI_Init(options, config_opened, NULL);
    touch_marker();
}

ON_APPLICATION_START() {
    touch_marker();
}
