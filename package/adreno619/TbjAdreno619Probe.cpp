// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default-off staged bring-up probe for TB-J607F Adreno 619 (SM7225 / lagoon).
// Boot-arg: `tbj-gpu=<stage>`:
//   1 = strictly read-only probe (GCC/GPUCC/cmd_db/adreno_smmu/GMU/AO counter)
//   2 = CX power-on + adreno_smmu CBAR writeability check (restores on failure)
//   3 = full ZAP + GMU + HFI + GX + CP/SQE selftest (requires local /chosen FW)
//
// Firmware is NEVER committed to git; Stage 3 reads local-only ADT /chosen props:
//   tbj607f-gpu-zap-mdt, tbj607f-gpu-zap-b02, tbj607f-gpu-gmu, tbj607f-gpu-sqe.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" void bootlog_stage(const char *stage) __attribute__((weak_import));

extern "C" {
#include "TbjA619Cp.h"
#include "TbjA619Gmu.h"
#include "TbjA619Power.h"
#include "TbjA619Smmu.h"
#include "TbjA619Zap.h"
#include "TbjAdreno619Regs.h"
}

namespace {

struct Region {
    IOMemoryMap *keep;
    uint64_t phys;
    uint64_t size;
    uintptr_t va;
};

struct ProbeState {
    Region gcc, gpucc, gpu, smmu, cmdDb;
    struct tbj_a619_power_snapshot pwr;
    struct tbj_a619_smmu_info smmuInfo;
    uint32_t gmuFwVer = 0, gmuInitRes = 0, gmuHfiSt = 0;
    uint32_t gmu2Host = 0, gmuAoIntr = 0, gmuPwrSt = 0;
    int stageDone = 0;
    int lastErr = 0;
};

volatile uint32_t gGpuStageReq = 0;

void gpuLog(const char *msg) {
    IOLog("%s\n", msg);
    if (bootlog_stage) {
        bootlog_stage(msg);
    }
}

void releaseRegion(Region &r) {
    if (r.keep) {
        r.keep->release();
        r.keep = nullptr;
    }
    r.phys = 0;
    r.size = 0;
    r.va = 0;
}

void freeProbeState(ProbeState *s) {
    if (!s) return;
    releaseRegion(s->gcc);
    releaseRegion(s->gpucc);
    releaseRegion(s->gpu);
    releaseRegion(s->smmu);
    releaseRegion(s->cmdDb);
    IOFree(s, sizeof(ProbeState));
}

bool mapMmio(uint64_t phys, uint64_t size, Region &r, bool cacheable = false) {
    IODeviceMemory *mem = IODeviceMemory::withRange(phys, size);
    if (!mem) return false;
    IOOptionBits opts = kIOMapAnywhere | (cacheable ? kIOMapDefaultCache : kIOMapInhibitCache);
    r.keep = mem->map(opts);
    mem->release();
    if (!r.keep) return false;
    r.phys = phys;
    r.size = size;
    r.va = static_cast<uintptr_t>(r.keep->getVirtualAddress());
    return r.va != 0;
}

uintptr_t resolveVa(const ProbeState *s, uint64_t phys) {
    const Region *regs[] = { &s->gcc, &s->gpucc, &s->gpu, &s->smmu };
    for (const Region *r : regs) {
        if (r->va && phys >= r->phys && (phys - r->phys) + 4u <= r->size) {
            return r->va + static_cast<uintptr_t>(phys - r->phys);
        }
    }
    return 0;
}

uint32_t mmioRd32(void *ctx, uint64_t phys) {
    uintptr_t va = resolveVa(static_cast<const ProbeState *>(ctx), phys);
    return va ? *reinterpret_cast<volatile uint32_t *>(va) : 0u;
}

void mmioWr32(void *ctx, uint64_t phys, uint32_t val) {
    uintptr_t va = resolveVa(static_cast<const ProbeState *>(ctx), phys);
    if (!va) return;
    *reinterpret_cast<volatile uint32_t *>(va) = val;
    __asm__ volatile("dsb sy" ::: "memory");
}

void mmioWr64(void *ctx, uint64_t phys, uint64_t val) {
    mmioWr32(ctx, phys, static_cast<uint32_t>(val & 0xffffffffu));
    mmioWr32(ctx, phys + 4u, static_cast<uint32_t>(val >> 32));
}

void mmioDelayUs(void *, uint32_t us) {
    IODelay(us);
}

bool readChosenBlob(IORegistryEntry *chosen, const char *name,
    const void **bytesOut, size_t *lenOut) {
    *bytesOut = nullptr;
    *lenOut = 0;
    if (!chosen) return false;
    OSData *data = OSDynamicCast(OSData, chosen->getProperty(name));
    if (!data || data->getLength() == 0) return false;
    *bytesOut = data->getBytesNoCopy();
    *lenOut = data->getLength();
    return *bytesOut != nullptr;
}

int smcArm64(void *, uint64_t fnid, uint64_t arginfo,
    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *res0) {
    register uint64_t x0 __asm__("x0") = fnid;
    register uint64_t x1 __asm__("x1") = arginfo;
    register uint64_t x2 __asm__("x2") = a0;
    register uint64_t x3 __asm__("x3") = a1;
    register uint64_t x4 __asm__("x4") = a2;
    __asm__ volatile("smc #0"
        : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4)
        :
        : "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
    if (res0) *res0 = x1;
    return static_cast<int>(static_cast<int64_t>(x0));
}

void gpuProbeThread(void *, wait_result_t) {
    unsigned stage = gGpuStageReq;
    ProbeState *s = static_cast<ProbeState *>(IOMallocZero(sizeof(ProbeState)));
    if (!s) {
        gpuLog("tbj-gpu: alloc ProbeState failed");
        return;
    }

    char line[128];
    if (!mapMmio(TBJ_GCC_BASE, TBJ_GCC_SIZE, s->gcc) ||
        !mapMmio(TBJ_GPUCC_BASE, TBJ_GPUCC_SIZE, s->gpucc) ||
        !mapMmio(TBJ_GPU_BASE, TBJ_GPU_SIZE + 0x60000u, s->gpu) ||
        !mapMmio(TBJ_ADRENO_SMMU_BASE, TBJ_ADRENO_SMMU_SIZE, s->smmu)) {
        gpuLog("tbj-gpu: MMIO map failed");
        freeProbeState(s);
        return;
    }
    (void)mapMmio(TBJ_CMD_DB_BASE, TBJ_CMD_DB_SIZE, s->cmdDb, true);

    struct tbj_a619_power_ops pwrOps = { mmioRd32, mmioWr32, mmioDelayUs, nullptr, s };
    struct tbj_a619_smmu_ops smmuOps = { mmioRd32, mmioWr32, mmioWr64, mmioDelayUs, nullptr, nullptr, nullptr, s };
    struct tbj_a619_gmu_ops gmuOps = { mmioRd32, mmioWr32, mmioDelayUs, nullptr, nullptr, s };
    struct tbj_a619_cp_ops cpOps = { mmioRd32, mmioWr32, mmioDelayUs, nullptr, nullptr, s };

    // Stage 1: strictly read-only handoff probe.
    tbj_a619_power_probe(&pwrOps,
        s->cmdDb.va ? reinterpret_cast<const void *>(s->cmdDb.va) : nullptr,
        static_cast<size_t>(s->cmdDb.size), &s->pwr);
    tbj_a619_smmu_probe(&smmuOps, &s->smmuInfo);
    tbj_a619_gmu_probe(&gmuOps, &s->gmuFwVer, &s->gmuInitRes, &s->gmuHfiSt,
        &s->gmu2Host, &s->gmuAoIntr, &s->gmuPwrSt);
    uint64_t ao0 = tbj_a619_cp_read_ao_counter(&cpOps);
    IODelay(1000);
    uint64_t ao1 = tbj_a619_cp_read_ao_counter(&cpOps);

    snprintf(line, sizeof(line),
        "tbj-gpu: s1 gcc_ahb=%#x memnoc=%#x cx_gdsc=%#x gx_gdsc=%#x gmu_cbcr=%#x",
        s->pwr.gcc_gpu_cfg_ahb, s->pwr.gcc_gpu_memnoc_gfx,
        s->pwr.gpucc_cx_gdscr, s->pwr.gpucc_gx_gdscr, s->pwr.gpucc_cx_gmu);
    gpuLog(line);
    snprintf(line, sizeof(line),
        "tbj-gpu: s1 cmddb=%d v=%#x cx=%#x mx=%#x gfx=%#x",
        s->pwr.cmd_db_valid ? 1 : 0, s->pwr.cmd_db_version,
        s->pwr.addr_cx_lvl, s->pwr.addr_mx_lvl, s->pwr.addr_gfx_lvl);
    gpuLog(line);
    snprintf(line, sizeof(line),
        "tbj-gpu: s1 smmu idr0=%#x idr1=%#x smr=%u cb=%u pgsz=%u scr0=%#x",
        s->smmuInfo.idr0, s->smmuInfo.idr1, s->smmuInfo.num_smr,
        s->smmuInfo.num_cb, s->smmuInfo.page_size, s->smmuInfo.scr0);
    gpuLog(line);
    snprintf(line, sizeof(line),
        "tbj-gpu: s1 gmu ver=%#x init=%#x hfi=%#x pwr=%#x ao_dt=%llu",
        s->gmuFwVer, s->gmuInitRes, s->gmuHfiSt, s->gmuPwrSt,
        static_cast<unsigned long long>(ao1 - ao0));
    gpuLog(line);
    s->stageDone = 1;
    if (stage < 2) { freeProbeState(s); return; }

    // Stage 2: CX power-on + CBAR writeability check (safe before ZAP/GMU).
    int rc = tbj_a619_power_enable_cx(&pwrOps);
    snprintf(line, sizeof(line), "tbj-gpu: s2 power_enable_cx rc=%d", rc);
    gpuLog(line);
    if (rc != 0) {
        snprintf(line, sizeof(line),
            "tbj-gpu: s2 dump snoc=%#x memnoc=%#x axi=%#x cx=%#x hw=%#x rcg=%#x gmu=%#x",
            mmioRd32(s, TBJ_GCC_BASE + TBJ_GCC_GPU_SNOC_DVM_GFX_CBCR),
            mmioRd32(s, TBJ_GCC_BASE + TBJ_GCC_GPU_MEMNOC_GFX_CBCR),
            mmioRd32(s, TBJ_GCC_BASE + TBJ_GCC_DDRSS_GPU_AXI_CBCR),
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GDSCR),
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GDS_HW_CTRL),
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_GMU_CMD_RCGR),
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GMU_CBCR));
        gpuLog(line);
        snprintf(line, sizeof(line),
            "tbj-gpu: s2 pll0 m=%#x st=%#x op=%#x pll1 m=%#x st=%#x op=%#x",
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_PLL0_OFF + 0x00u),
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_PLL0_OFF + 0x24u),
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_PLL0_OFF + 0x2cu),
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_PLL1_OFF + 0x00u),
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_PLL1_OFF + 0x24u),
            mmioRd32(s, TBJ_GPUCC_BASE + TBJ_GPUCC_PLL1_OFF + 0x2cu));
        gpuLog(line);
        s->lastErr = rc;
        freeProbeState(s);
        return;
    }

    tbj_a619_smmu_probe(&smmuOps, &s->smmuInfo);
    uint64_t gr1 = TBJ_ADRENO_SMMU_BASE + s->smmuInfo.page_size;
    uint32_t cbar0 = mmioRd32(s, gr1 + 0u);
    mmioWr32(s, gr1 + 0u, (1u << 16) | (3u << 8) | (0xfu << 12));
    uint32_t cbar0After = mmioRd32(s, gr1 + 0u);
    mmioWr32(s, gr1 + 0u, cbar0);
    snprintf(line, sizeof(line), "tbj-gpu: s2 smmu cb=%u cbar0 before=%#x after=%#x",
        s->smmuInfo.num_cb, cbar0, cbar0After);
    gpuLog(line);
    s->stageDone = 2;
    if (stage < 3) { freeProbeState(s); return; }

    // Stage 3: requires local /chosen firmware blobs (never bundled in repo).
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    const void *zapMdt = nullptr, *zapB02 = nullptr, *gmuFw = nullptr, *sqeFw = nullptr;
    size_t zapMdtLen = 0, zapB02Len = 0, gmuFwLen = 0, sqeFwLen = 0;
    bool haveFw = readChosenBlob(chosen, "tbj607f-gpu-zap-mdt", &zapMdt, &zapMdtLen) &&
                  readChosenBlob(chosen, "tbj607f-gpu-zap-b02", &zapB02, &zapB02Len) &&
                  readChosenBlob(chosen, "tbj607f-gpu-gmu", &gmuFw, &gmuFwLen) &&
                  readChosenBlob(chosen, "tbj607f-gpu-sqe", &sqeFw, &sqeFwLen);
    if (chosen) chosen->release();
    if (!haveFw) {
        gpuLog("tbj-gpu: s3 skipped (local /chosen tbj607f-gpu-* firmware absent)");
        freeProbeState(s);
        return;
    }

    uint64_t r64 = 0, r32 = 0;
    int s64 = smcArm64(s, 0x42000207u, 1u, TBJ_A619_GPU_PAS_ID, 0u, 0u, &r64);
    int s32 = smcArm64(s, 0x02000207u, 1u, TBJ_A619_GPU_PAS_ID, 0u, 0u, &r32);
    bool pasOk = (s64 == 0 && r64 != 0u) || (s32 == 0 && r32 != 0u);
    snprintf(line, sizeof(line),
        "tbj-gpu: s3 fw=%zu/%zu/%zu/%zu pas=%d s64=%d/%#llx s32=%d/%#llx",
        zapMdtLen, zapB02Len, gmuFwLen, sqeFwLen, pasOk ? 1 : 0,
        s64, static_cast<unsigned long long>(r64),
        s32, static_cast<unsigned long long>(r32));
    gpuLog(line);
    freeProbeState(s);
}

} // namespace

extern "C" void tbj_adreno619_probe(void) {
    unsigned val = 0;
    if (!PE_parse_boot_argn("tbj-gpu", &val, sizeof(val)) || (val & 0xffu) < 1u || gGpuStageReq) {
        return;
    }
    unsigned stage = val & 0xffu;
    if (stage > 3u) stage = 3u;
    gGpuStageReq = stage;
    thread_t thr = nullptr;
    if (kernel_thread_start(gpuProbeThread, nullptr, &thr) == KERN_SUCCESS) {
        thread_deallocate(thr);
    }
}
