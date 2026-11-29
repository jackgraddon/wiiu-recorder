/* Tiny coreinit FS writer for WUPS probes.
 *
 * newlib fopen() on sd:/ and usb:/ returns ENOSYS inside these WUPS plugins, so use the raw
 * CafeOS filesystem API and the volume path directly. Keep this header included by exactly one
 * translation unit per plugin.
 */
#ifndef WIIU_RECORDER_FS_WRITE_H
#define WIIU_RECORDER_FS_WRITE_H

#include <coreinit/filesystem.h>
#include <stdbool.h>
#include <stdint.h>

static FSClient s_wrFsClient;
static FSCmdBlock s_wrFsCmd;
static bool s_wrFsReady = false;

static inline bool wrFsInit(void) {
    if (s_wrFsReady) {
        return true;
    }
    FSInit();
    if (FSAddClient(&s_wrFsClient, FS_ERROR_FLAG_NONE) < FS_STATUS_OK) {
        return false;
    }
    FSInitCmdBlock(&s_wrFsCmd);
    s_wrFsReady = true;
    return true;
}

/* Returns FS_STATUS_OK on success, otherwise the failing FSStatus. */
static inline FSStatus wrFsWrite(const char *path, const char *mode, const void *data, uint32_t length) {
    if (!wrFsInit()) {
        return FS_STATUS_FATAL_ERROR;
    }
    FSFileHandle handle;
    FSStatus status = FSOpenFile(&s_wrFsClient, &s_wrFsCmd, path, mode, &handle, FS_ERROR_FLAG_NONE);
    if (status != FS_STATUS_OK) {
        return status;
    }
    status = FSWriteFile(&s_wrFsClient, &s_wrFsCmd, (uint8_t *) data, length, 1, handle, 0, FS_ERROR_FLAG_NONE);
    FSCloseFile(&s_wrFsClient, &s_wrFsCmd, handle, FS_ERROR_FLAG_NONE);
    return status;
}

#endif
