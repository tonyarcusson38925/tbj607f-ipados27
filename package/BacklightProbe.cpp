// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB-J607F backlight probe for SGM37603/SGM37604 ("sgm-bl") @ i2c7 (0x00984000), 7-bit addr 0x36.
// Controlled by boot-arg `tbj607f-bl=<0..4096>` (default off at Stage 0-3 until QUPv3_1 I2C transport is wired).
// Pure register protocol lives in BacklightCore.h and is unit-tested by BacklightCoreTests.c on the host.
// Leaves hwen-gpio (TLMM 49) untouched; no qfprom0 / icc_osm_l3 access.
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
extern "C" {
#include "BacklightCore.h"
}

namespace {
// Stage 4 will bind QUPv3_1 SE7 GENI I2C callbacks here.
int unconfiguredWrite(void *, uint8_t, uint8_t, uint8_t) { return -6; }
int unconfiguredRead(void *, uint8_t, uint8_t, uint8_t *) { return -6; }

struct sgm_bus gBacklightBus = {nullptr, unconfiguredWrite, unconfiguredRead};
volatile int gBacklightLevel = -1;
volatile int gBacklightLastRc = 0;
}  // namespace

extern "C" void native_backlight_set_bus(struct sgm_bus bus) {
    gBacklightBus = bus;
}

extern "C" int native_backlight_set(int level) {
    int rc = sgm_set_brightness(&gBacklightBus, level);
    gBacklightLastRc = rc;
    if (!rc) gBacklightLevel = (int)sgm_clamp_code(level);
    return rc;
}

extern "C" void native_backlight_probe(void) {
    int level = -1;
    if (!PE_parse_boot_argn("tbj607f-bl", &level, sizeof level) || level < 0) return;
    int rc = sgm_init(&gBacklightBus);
    if (!rc) rc = sgm_set_brightness(&gBacklightBus, level);
    gBacklightLastRc = rc;
    if (!rc) gBacklightLevel = (int)sgm_clamp_code(level);
}
