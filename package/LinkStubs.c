// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal weak bring-up stubs matching device/configs/tbj607f_ipados27_defconfig.
// Each stub is overridden when its real driver archive or prelinked kext is linked.

#include <stddef.h>
#include <stdint.h>

__attribute__((weak)) void native_legacy_display_probe(void) {}
__attribute__((weak)) void native_legacy_display_late_probe(void) {}
__attribute__((weak)) void boot_progress_poll(void) {}
__attribute__((weak)) void native_touch_probe(void) {}
__attribute__((weak)) void native_backlight_probe(void) {}

// Overridden by prelinked com.apple.kec.corecrypto or source-storage archives.
__attribute__((weak)) int corecrypto_kext_start(void *info, void *data) {
    (void)info;
    (void)data;
    return 0;
}

__attribute__((weak)) int native_ram_block_gpu_addon(const uint8_t **addon, uint64_t *bytes) {
    if (addon) {
        *addon = NULL;
    }
    if (bytes) {
        *bytes = 0;
    }
    return 0;
}

__attribute__((weak)) int native_ram_block_volume_seed(const char *uuid, int *dev, char *path,
                                                       size_t path_len, uint64_t *offset,
                                                       uint64_t *size, uint8_t *digest) {
    (void)uuid;
    (void)dev;
    (void)path;
    (void)path_len;
    (void)offset;
    (void)size;
    (void)digest;
    return 0;
}

__attribute__((weak)) int native_verified_block_manifest_sha384(int dev, const char *uuid,
                                                                uint8_t digest[48]) {
    (void)dev;
    (void)uuid;
    (void)digest;
    return 0;
}

__attribute__((weak)) int native_verified_block_root_authorized(int dev) {
    (void)dev;
    return 0;
}

__attribute__((weak)) int native_verified_block_volume_device(const char *uuid, int *dev,
                                                              char *path, size_t path_len) {
    (void)uuid;
    (void)dev;
    (void)path;
    (void)path_len;
    return 0;
}
