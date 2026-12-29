// SPDX-License-Identifier: MIT
// Reboot-into-fastboot control for Lenovo TB-J607F (SM7225 / lagoon): PM6350 PON peripheral SOFT_RB_SPARE byte
// written through SPMI PMIC arbiter (spmi@c440000, version 5), then PSCI SYSTEM_RESET.
// Ported from UniXNU-tb128fu/package/BootResetCore.h.
// SAFETY: never accesses qfprom0, icc_osm_l3, or any protected partition (dtbo_a/persist/modemst1/2/fsg/fsc).
#ifndef BOOT_RESET_CORE_H
#define BOOT_RESET_CORE_H
#include <stdint.h>

enum {
  BR_VERSION_V5_MIN = 0x50000000u, BR_VERSION_V7_MIN = 0x70000000u,
  BR_FEATURES = 0x04, BR_FEATURES_APIDS_MASK = 0x7ffu,
  BR_MAX_APIDS = 512,
  BR_APID_MAP = 0x900,
  BR_CNFG_OWNER = 0x700,
  BR_OBS_EE_STRIDE = 0x10000, BR_OBS_APID_STRIDE = 0x80,
  BR_CHNL_APID_STRIDE = 0x10000,
  BR_CMD = 0x00, BR_STATUS = 0x08, BR_WDATA0 = 0x10, BR_RDATA0 = 0x18,
  BR_OP_EXT_WRITEL = 0, BR_OP_EXT_READL = 1,
  BR_STATUS_DONE = 1u << 0, BR_STATUS_ERRORS = 0xeu,
  BR_PON_PPID = 0x008,                      // PM6350 SID 0, peripheral 0x08: pon@800
  BR_PON_TYPE = 0x04, BR_PON_SUBTYPE = 0x05, BR_PERIPH_TYPE_PON = 0x01,
  BR_PON_GEN2_PRIMARY = 0x04, BR_PON_GEN2_SECONDARY = 0x05,
  BR_REBOOT_CELL = 0x8f,                    // SOFT_RB_SPARE
  BR_REBOOT_MASK = 0xfe, BR_REBOOT_SHIFT = 1, BR_REBOOT_BOOTLOADER = 2,
  BR_POLLS = 100000
};
struct br_arbiter {
  volatile uint32_t *core;
  volatile uint32_t *cnfg;
  uint8_t ee;
};
struct br_found { uint32_t version, apids; int apid, owner; };

static inline uint32_t br_cmd(uint8_t op, uint8_t byte_addr, uint8_t bc) {
  return ((uint32_t)op << 27) | ((uint32_t)byte_addr << 4) | (bc & 7u);
}

static inline int br_find(const struct br_arbiter *a, struct br_found *f) {
  f->version = a->core[0];
  f->apids = a->core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
  f->apid = -1;
  f->owner = -1;
  if (f->version < BR_VERSION_V5_MIN || f->version >= BR_VERSION_V7_MIN) return 1;
  if (!f->apids || f->apids > BR_MAX_APIDS) return 2;
  for (uint32_t i = 0; i < f->apids; ++i) {
    uint32_t map = a->core[(BR_APID_MAP + 4 * i) / 4];
    if (!map || ((map >> 8) & 0xfff) != BR_PON_PPID) continue;
    int owner = (int)(a->cnfg[(BR_CNFG_OWNER + 4 * i) / 4] & 7u);
    if (f->apid < 0 || owner == a->ee) { f->apid = (int)i; f->owner = owner; }
  }
  return f->apid < 0 ? 3 : 0;
}

static inline int br_wait(volatile uint32_t *ch) {
  for (unsigned n = 0; n < BR_POLLS; ++n) {
    uint32_t s = ch[BR_STATUS / 4];
    if (s & BR_STATUS_DONE) return (s & BR_STATUS_ERRORS) ? 2 : 0;
  }
  return 1;
}

static inline int br_read8(volatile uint32_t *obs, uint8_t byte_addr, uint8_t *value) {
  obs[BR_CMD / 4] = br_cmd(BR_OP_EXT_READL, byte_addr, 0);
  int rc = br_wait(obs);
  if (rc) return rc;
  *value = (uint8_t)obs[BR_RDATA0 / 4];
  return 0;
}

static inline int br_write8(volatile uint32_t *chn, uint8_t byte_addr, uint8_t value) {
  chn[BR_WDATA0 / 4] = value;
  chn[BR_CMD / 4] = br_cmd(BR_OP_EXT_WRITEL, byte_addr, 0);
  return br_wait(chn);
}

static inline int br_check_pon(volatile uint32_t *obs, uint8_t *type, uint8_t *subtype) {
  int rc = br_read8(obs, BR_PON_TYPE, type);
  if (!rc) rc = br_read8(obs, BR_PON_SUBTYPE, subtype);
  if (rc) return 10 + rc;
  if (*type != BR_PERIPH_TYPE_PON || (*subtype != BR_PON_GEN2_PRIMARY && *subtype != BR_PON_GEN2_SECONDARY)) return 20;
  return 0;
}

static inline int br_set_bootloader(volatile uint32_t *obs, volatile uint32_t *chn, uint8_t *before, uint8_t *after) {
  int rc = br_read8(obs, BR_REBOOT_CELL, before);
  if (rc) return 10 + rc;
  uint8_t next = (uint8_t)((*before & ~BR_REBOOT_MASK) | (BR_REBOOT_BOOTLOADER << BR_REBOOT_SHIFT));
  rc = br_write8(chn, BR_REBOOT_CELL, next);
  if (rc) return 20 + rc;
  rc = br_read8(obs, BR_REBOOT_CELL, after);
  if (rc) return 30 + rc;
  return *after == next ? 0 : 40;
}
#endif
