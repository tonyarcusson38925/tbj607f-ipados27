// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal stage-1 hidden bring-up stubs matching device/configs/tbj607f_ipados27_defconfig.
// Compiled with -fvisibility=hidden so chained fixups never emit runtime imports.
// Replace individual definitions when their real driver archives are linked in later stages.

#include <stddef.h>
#include <stdint.h>

void native_legacy_display_probe(void) {}
void native_legacy_display_late_probe(void) {}
void boot_progress_poll(void) {}
void native_touch_probe(void) {}
void native_backlight_probe(void) {}

// Placeholder until com.apple.kec.corecrypto or source-storage archive is linked.
int corecrypto_kext_start(void *info, void *data) {
    (void)info;
    (void)data;
    return 0;
}

int native_ram_block_gpu_addon(const uint8_t **addon, uint64_t *bytes) {
    if (addon) {
        *addon = NULL;
    }
    if (bytes) {
        *bytes = 0;
    }
    return 0;
}

int native_ram_block_volume_seed(const char *uuid, int *dev, char *path,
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

int native_verified_block_manifest_sha384(int dev, const char *uuid,
                                          uint8_t digest[48]) {
    (void)dev;
    (void)uuid;
    (void)digest;
    return 0;
}

int native_verified_block_root_authorized(int dev) {
    (void)dev;
    return 0;
}

int native_verified_block_volume_device(const char *uuid, int *dev,
                                        char *path, size_t path_len) {
    (void)uuid;
    (void)dev;
    (void)path;
    (void)path_len;
    return 0;
}

// ArmCpu optional platform idle/sleep hooks (disabled in stage-1 bring-up).
void (*arm64_platform_idle_enter_hook)(void) = NULL;
void (*arm64_platform_idle_resume_hook)(void) = NULL;
void (*arm64_platform_sleep_hook)(int) = NULL;
volatile uint32_t native_external_display_active = 0;
volatile uint32_t native_legacy_panel_off = 0;
volatile uint32_t sheng_system_sleeping = 0;
int sheng_sched_has_active_gpu_render(void) { return 0; }
