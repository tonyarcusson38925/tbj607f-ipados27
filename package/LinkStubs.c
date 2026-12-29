// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal weak bring-up stubs matching device/configs/tbj607f_ipados27_defconfig.
// Each stub is overridden when its real driver archive is linked in later stages.

__attribute__((weak)) void native_legacy_display_probe(void) {}
__attribute__((weak)) void boot_progress_poll(void) {}
__attribute__((weak)) void native_touch_probe(void) {}
__attribute__((weak)) void native_backlight_probe(void) {}
