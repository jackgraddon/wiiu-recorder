/* Minimal WUPS load test for wiiu-recorder.
 *
 * If the loader actually runs this plugin, its config menu gains a stub item named
 * "PROBE CODE RAN - v0.0.3". It also writes sd:/wiiu-recorder-minimal.boot and logs to WHB
 * (LoggingModule + UDP) as secondary checks.
 * No GX2 hook and no function patching: just metadata, config API, one file write and log lines.
 */
#include <wups.h>

#include <errno.h>
#include <stdio.h>
#include <whb/log.h>
#include <whb/log_module.h>
#include <whb/log_udp.h>
#include <wups/config/WUPSConfigItemStub.h>
#include <wups/config_api.h>

WUPS_PLUGIN_NAME("wiiu-recorder-minimal");
WUPS_PLUGIN_DESCRIPTION("Minimal load test: adds a PROBE CODE RAN item to the plugin config menu");
WUPS_PLUGIN_VERSION("v0.0.3-minimal");
WUPS_PLUGIN_AUTHOR("wiiu-recorder contributors");
WUPS_PLUGIN_LICENSE("MIT");

WUPS_USE_WUT_DEVOPTAB();

static bool s_whb_ready = false;

static void init_whb_log(void) {
    if (s_whb_ready) {
        return;
    }
    /* Use both backends: the module writes to the console, UDP lets us capture from a PC. */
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
    WUPSConfigAPIStatus addResult = WUPSConfigItemStub_AddToCategory(root, "PROBE CODE RAN - v0.0.3");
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
    int sdErr   = 0;
    int usbErr  = 0;
    FILE *f     = fopen("sd:/wiiu-recorder-minimal.boot", "w");
    if (f != NULL) {
        fputs("minimal wups plugin code executed\n", f);
        fclose(f);
        return;
    }
    sdErr = errno;
    f     = fopen("usb:/wiiu-recorder-minimal.boot", "w");
    if (f != NULL) {
        fputs("minimal wups plugin code executed\n", f);
        fclose(f);
        return;
    }
    usbErr = errno;
    if (s_whb_ready) {
        WHBLogPrintf("[wiiu-recorder-minimal] marker fopen failed sd=%d usb=%d\n", sdErr, usbErr);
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
