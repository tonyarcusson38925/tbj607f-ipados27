// SPDX-License-Identifier: MIT
// Board glue for BootResetCore.h on Lenovo TB-J607F (SM7225 / lagoon):
//   spmi@c440000 (all26.hybrid.pp.dts): core 0x0c440000+0x1100, chnls 0x0c600000,
//   obsrvr 0x0e600000, intr 0x0e700000, cnfg 0x0c40a000+0x26000, ee 0.
// Ported from UniXNU-tb128fu/package/BootReset.c.
// SAFETY: never reads qfprom0, never modifies dtbo_a/persist/modemst1/2/fsg/fsc.
#include <kern/thread.h>
#include <machine/machine_routines.h>
#include <string.h>
#include <pexpert/pexpert.h>
#include "BootResetCore.h"

enum {
  SpmiCore = 0x0c440000u, SpmiCoreSize = 0x2000u,
  SpmiChnls = 0x0c600000u,
  SpmiObsrvr = 0x0e600000u,
  SpmiCnfg = 0x0c40a000u, SpmiCnfgSize = 0x2000u,
  SpmiPage = 0x1000u
};
enum {
  PsciVersion = 0x84000000u, PsciFeatures = 0x8400000au,
  PsciSystemReset = 0x84000009u, PsciSystemReset2_32 = 0x84000012u,
  PsciSystemReset2_64 = 0xc4000012u
};

static uint64_t psci(uint64_t fid, uint64_t a1) {
  register uint64_t x0 __asm__("x0") = fid, x1 __asm__("x1") = a1, x2 __asm__("x2") = 0, x3 __asm__("x3") = 0;
  __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory",
                   "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13",
                   "x14", "x15", "x16", "x17");
  return x0;
}

extern vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, uint32_t flags);
static volatile uint32_t *map(uint64_t phys, uint64_t size) {
  return (volatile uint32_t *)ml_io_map_unmappable((vm_offset_t)phys, (vm_size_t)size, 7);
}

struct reset_maps {
  struct br_arbiter a;
  struct br_found f;
  volatile uint32_t *obs_page, *chn_page;
  volatile uint32_t *obs, *chn;
  int find;
};

static void unmap_all(struct reset_maps *m) {
  if (m->a.core) ml_io_unmap((vm_offset_t)m->a.core, SpmiCoreSize);
  if (m->a.cnfg) ml_io_unmap((vm_offset_t)m->a.cnfg, SpmiCnfgSize);
  if (m->obs_page) ml_io_unmap((vm_offset_t)m->obs_page, SpmiPage);
  if (m->chn_page) ml_io_unmap((vm_offset_t)m->chn_page, SpmiPage);
  memset(m, 0, sizeof *m);
}

static int open_maps(struct reset_maps *m, int want_write) {
  memset(m, 0, sizeof *m);
  m->find = -1;
  m->a.ee = 0;
  m->a.core = map(SpmiCore, SpmiCoreSize);
  m->a.cnfg = map(SpmiCnfg, SpmiCnfgSize);
  if (!m->a.core || !m->a.cnfg) return 1;
  m->find = br_find(&m->a, &m->f);
  if (m->find) return 2;
  const uint64_t obs = (uint64_t)BR_OBS_EE_STRIDE * m->a.ee + (uint64_t)BR_OBS_APID_STRIDE * (uint64_t)m->f.apid;
  m->obs_page = map((uint64_t)SpmiObsrvr + (obs & ~(uint64_t)(SpmiPage - 1)), SpmiPage);
  if (!m->obs_page) return 3;
  m->obs = m->obs_page + (obs & (SpmiPage - 1)) / 4;
  if (want_write) {
    m->chn_page = map((uint64_t)SpmiChnls + (uint64_t)BR_CHNL_APID_STRIDE * (uint64_t)m->f.apid, SpmiPage);
    if (!m->chn_page) return 4;
    m->chn = m->chn_page;
  }
  return 0;
}

int boot_reset_probe(char *text, unsigned cap) {
  const uint64_t ver = psci(PsciVersion, 0);
  const int64_t f_reset = (int64_t)psci(PsciFeatures, PsciSystemReset);
  const int64_t f2_32 = (int64_t)psci(PsciFeatures, PsciSystemReset2_32);
  const int64_t f2_64 = (int64_t)psci(PsciFeatures, PsciSystemReset2_64);
  struct reset_maps m;
  uint8_t type = 0xff, subtype = 0xff, cell = 0xff;
  int open_rc = open_maps(&m, 0), pon_rc = -1, read_rc = -1;
  if (!open_rc) pon_rc = br_check_pon(m.obs, &type, &subtype);
  if (!open_rc) read_rc = br_read8(m.obs, BR_REBOOT_CELL, &cell);
  const int writable = !open_rc && !pon_rc && !read_rc && m.f.owner == m.a.ee;
  snprintf(text, cap,
           "psci v%x reset=%lld reset2_32=%lld reset2_64=%lld | spmi v%08x apids=%u open=%d find=%d apid=%d owner=%d "
           "pon=%02x/%02x(%d) spare8f=%02x read=%d ok=%d",
           (unsigned)ver, (long long)f_reset, (long long)f2_32, (long long)f2_64,
           m.a.core ? m.f.version : 0, m.a.core ? m.f.apids : 0, open_rc,
           m.find, m.find ? -1 : m.f.apid, m.find ? -1 : m.f.owner,
           type, subtype, pon_rc, cell, read_rc, writable);
  unmap_all(&m);
  return writable ? 0 : 1;
}

int boot_reset_bootloader(char *text, unsigned cap) {
  struct reset_maps m;
  uint8_t before = 0xff, after = 0xff, type = 0xff, subtype = 0xff;
  int rc = open_maps(&m, 1);
  if (rc) {
    snprintf(text, cap, "reset refused: open=%d find=%d", rc, m.find);
    unmap_all(&m);
    return rc;
  }
  if (m.f.owner != m.a.ee) {
    snprintf(text, cap, "reset refused: apid %d is owned by EE %d", m.f.apid, m.f.owner);
    unmap_all(&m);
    return 5;
  }
  rc = br_check_pon(m.obs, &type, &subtype);
  if (rc) {
    snprintf(text, cap, "reset refused: peripheral %02x/%02x is not a gen2 PON (rc=%d)", type, subtype, rc);
    unmap_all(&m);
    return 6;
  }
  rc = br_set_bootloader(m.obs, m.chn, &before, &after);
  snprintf(text, cap, "reset: spare8f %02x -> %02x rc=%d", before, after, rc);
  unmap_all(&m);
  if (rc) return 10 + rc;
  psci(PsciSystemReset, 0);
  return 99;
}
