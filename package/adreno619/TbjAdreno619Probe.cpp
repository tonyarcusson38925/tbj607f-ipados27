// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default-off staged bring-up probe for TB-J607F Adreno 619 (SM7225 / lagoon).
// Boot-arg: `tbj-gpu=<stage | (flags << 8)>`:
//   stage 1 = read-only probe
//   stage 2 = CX power-on + SMMU CBAR writeability check
//   stage 3 = full Stage 3 (SMMU+RSCC/PDC+GMU+GX+HFI+ZAP+CP/SQE+SELFTEST)
//   flags (avoid CI rebuilds during bring-up!):
//     0x0100 = skip rpmh_init (keep bootloader RSCC/PDC state)
//     0x0200 = skip HFI_H2F_MSG_INIT
//     0x0400 = run ZAP before CP_ME_INIT
//     0x0800 = dump cmd-db gfx/mx/cx ARC level arrays
//     0x1000 = use mid OPP level 192 (430 MHz) instead of 64 (253 MHz)
//     0x2000 = try 32-bit PAS SMC (0x0200xxxx) if 64-bit fails
//
// Firmware is NEVER committed to git; Stage 3 reads local-only ADT /chosen props:
//   tbj607f-gpu-zap-mdt, tbj607f-gpu-zap-b02, tbj607f-gpu-gmu, tbj607f-gpu-sqe.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" void bootlog_stage(const char *stage) __attribute__((weak_import));
extern "C" vm_offset_t phystokv(uint64_t pa);
extern "C" boolean_t pmap_valid_address(uint64_t physical);

extern "C" {
#include "TbjA619Cp.h"
#include "TbjA619Gmu.h"
#include "TbjA619Power.h"
#include "TbjA619Smmu.h"
#include "TbjA619Zap.h"
#include "TbjAdreno619Core.h"
#include "TbjAdreno619Regs.h"
#include "TbjNativeAdrenoABI.h"
}

namespace {

// Fixed IOVA layout (all < 4 GiB per ADRENO_QUIRK_4GB_VA).
static constexpr uint64_t kIovaGmuHfi  = 0x60010000ull; // CB1 (GMU SID 5), 16 KiB
static constexpr uint64_t kIovaGmuLog  = 0x60020000ull; // CB1 (GMU SID 5), 16 KiB
static constexpr uint64_t kIovaGmuDbg  = 0x60030000ull; // CB1 (GMU SID 5), 16 KiB
static constexpr uint64_t kIovaZeroBase = 0x00000000ull; // CB0 read-only null-CBV zero guard
static constexpr uint64_t kIovaZeroBytes = 0x00100000ull; // 1 MiB mapped to one 4 KiB zero page
static constexpr uint64_t kIovaGpuSqe  = 0x01000000ull; // CB0 (GPU SID 0), <= 64 KiB
static constexpr uint64_t kIovaGpuRb   = 0x01020000ull; // CB0 (GPU SID 0), 32 KiB
static constexpr uint64_t kIovaGpuRptr = 0x01030000ull; // CB0 (GPU SID 0), 4 KiB
static constexpr uint64_t kPaMask36Bit = 0x0000000ffffff000ull; // < 64 GiB (TCR2 PASIZE=36)
static constexpr uint32_t kPtChunkBytes = 64u * 4096u;          // 256 KiB = 64 PT pages
static constexpr uint32_t kPtChunkMax = 16u;
static constexpr uint32_t kVmPtChunkBytes = 16u * 4096u;        // 64 KiB = 16 PT pages per client chunk
static constexpr uint32_t kVmPtChunkMax = 128u;                 // up to 2048 PT pages (4 GiB VA) per client
static constexpr uint32_t kAsidBase = 16u;
static constexpr uint32_t kAsidCount = 256u;
static constexpr uint32_t kGmuLogPages = 4u;
static constexpr uint32_t kGmuDbgBytes = 16384u;
static constexpr uint32_t kSelftestSentinel = 0x6190c0deu;
static constexpr uint64_t kIovaUserVaStart = 0x10000000ull; // client VA aperture start
static constexpr uint32_t kIb1Sentinel = 0x61904a01u;       // Stage 4A IB1 selftest value

struct Region {
    IOMemoryMap *keep;
    uint64_t phys;
    uint64_t size;
    uintptr_t va;
};

struct DmaBuf {
    IOBufferMemoryDescriptor *desc;
    uint8_t *va;
    uint64_t phys;
    size_t size;
};

struct ProbeState {
    Region gcc, gpucc, gpu, smmu, cmdDb, pdc, pdcSeq;
    DmaBuf ptChunks[kPtChunkMax];
    uint32_t ptChunkCount = 0;
    uint32_t ptChunkUsed = 0;
    DmaBuf hfiBuf, gmuLogBuf, gmuDbgBuf, zapMeta, sqeBuf, rbBuf, rptrBuf, zeroBuf;
    struct tbj_a619_power_snapshot pwr;
    struct tbj_a619_smmu_info smmuInfo;
    struct tbj_a619_cp_state cpSt;
    struct tbj_a619_smmu_domain domGpu;
    struct tbj_a619_smmu_ops smmuOps;
    struct tbj_a619_cp_ops cpOps;
    uint32_t gmuFwVer = 0, gmuInitRes = 0, gmuHfiSt = 0;
    uint32_t gmu2Host = 0, gmuAoIntr = 0, gmuPwrSt = 0;
    int stageDone = 0;
    int lastErr = 0;
};

volatile uint32_t gGpuStageReq = 0;
volatile uint32_t gGpuFlagsReq = 0;
volatile uint32_t gZapFnidBase = 0x42000000u;

// Core backend state (guarded by gCoreLock once live).
struct TbjGpuVm {
    struct tbj_a619_smmu_domain dom;
    struct tbj_a619_smmu_ops ops;
    DmaBuf ptChunks[kVmPtChunkMax];
    uint32_t ptChunkCount;
    uint32_t ptChunkUsed;
};

static ProbeState *gCoreState = nullptr;
static IOLock *gCoreLock = nullptr;
static bool gCoreReady = false;
static bool gCoreCoherent = false;
static uint64_t gCoreFaults = 0, gCoreSuspends = 0;
static TbjGpuVm *gActiveVm = nullptr;
static uint64_t gAsidBitmap[(kAsidCount + 63u) / 64u] = {};

void gpuLog(const char *msg) {
    IOLog("%s\n", msg);
    if (bootlog_stage) {
        bootlog_stage(msg);
    }
}

void cleanToPoc(const void *addr, size_t len) {
    if (!addr || !len) return;
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = 4u << ((ctr >> 16) & 0xfu);
    uintptr_t p = reinterpret_cast<uintptr_t>(addr) & ~(line - 1u);
    uintptr_t end = reinterpret_cast<uintptr_t>(addr) + len;
    __asm__ volatile("dsb ish" ::: "memory");
    for (; p < end; p += line) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

void dcacheCleanCb(void *, const void *addr, size_t len) {
    cleanToPoc(addr, len);
}

void dcacheInvCb(void *, void *addr, size_t len) {
    cleanToPoc(addr, len);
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

bool allocDma(size_t bytes, DmaBuf &b, uint64_t mask = kPaMask36Bit) {
    size_t aligned = (bytes + 0xfffu) & ~static_cast<size_t>(0xfffu);
    b.desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) |
            static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous),
        aligned, mask);
    if (!b.desc) return false;
    if (b.desc->prepare() != kIOReturnSuccess) {
        b.desc->release();
        b.desc = nullptr;
        return false;
    }
    IOByteCount segLen = 0;
    b.phys = b.desc->getPhysicalSegment(0, &segLen);
    b.va = static_cast<uint8_t *>(b.desc->getBytesNoCopy());
    b.size = aligned;
    if (!b.va || !b.phys || (b.phys & 0xfffu) != 0u || segLen < aligned) {
        b.desc->complete();
        b.desc->release();
        b = {};
        return false;
    }
    memset(b.va, 0, aligned);
    cleanToPoc(b.va, aligned);
    return true;
}

void freeDma(DmaBuf &b) {
    if (b.desc) {
        b.desc->complete();
        b.desc->release();
    }
    b = {};
}

void freeProbeState(ProbeState *s, bool keepZapMeta = false) {
    if (!s) return;
    freeDma(s->zeroBuf);
    freeDma(s->rptrBuf);
    freeDma(s->rbBuf);
    freeDma(s->sqeBuf);
    // Keep zapMeta allocated if TZ may hold protection on the metadata page.
    if (!keepZapMeta) {
        freeDma(s->zapMeta);
    }
    freeDma(s->gmuDbgBuf);
    freeDma(s->gmuLogBuf);
    freeDma(s->hfiBuf);
    for (uint32_t i = 0; i < kPtChunkMax; i++) freeDma(s->ptChunks[i]);
    releaseRegion(s->pdcSeq);
    releaseRegion(s->pdc);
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
    const Region *regs[] = { &s->gcc, &s->gpucc, &s->gpu, &s->smmu, &s->pdc, &s->pdcSeq };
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

void *allocPtPage(void *ctx, uint64_t *physOut) {
    ProbeState *s = static_cast<ProbeState *>(ctx);
    if (!s) return nullptr;
    // Hand out pages from the current chunk; allocate a new 256 KiB chunk on demand.
    if (s->ptChunkUsed >= kPtChunkBytes) {
        if (s->ptChunkCount >= kPtChunkMax) return nullptr;
        DmaBuf &chunk = s->ptChunks[s->ptChunkCount];
        if (!allocDma(kPtChunkBytes, chunk)) return nullptr;
        s->ptChunkCount++;
        s->ptChunkUsed = 0;
    }
    DmaBuf &chunk = s->ptChunks[s->ptChunkCount - 1];
    uint32_t off = s->ptChunkUsed;
    s->ptChunkUsed += 4096u;
    if (physOut) *physOut = chunk.phys + off;
    return chunk.va + off;
}

void *ptPhysToVirt(void *ctx, uint64_t phys) {
    ProbeState *s = static_cast<ProbeState *>(ctx);
    if (!s) return nullptr;
    for (uint32_t i = 0; i < s->ptChunkCount; i++) {
        const DmaBuf &chunk = s->ptChunks[i];
        if (chunk.va && phys >= chunk.phys && phys - chunk.phys < chunk.size) {
            return chunk.va + (phys - chunk.phys);
        }
    }
    return nullptr;
}

void *vmAllocPtPage(void *ctx, uint64_t *physOut) {
    TbjGpuVm *vm = static_cast<TbjGpuVm *>(ctx);
    if (!vm) return nullptr;
    if (vm->ptChunkCount == 0u || vm->ptChunkUsed >= kVmPtChunkBytes) {
        if (vm->ptChunkCount >= kVmPtChunkMax) return nullptr;
        DmaBuf &chunk = vm->ptChunks[vm->ptChunkCount];
        if (!allocDma(kVmPtChunkBytes, chunk)) return nullptr;
        vm->ptChunkCount++;
        vm->ptChunkUsed = 0u;
    }
    DmaBuf &chunk = vm->ptChunks[vm->ptChunkCount - 1u];
    uint32_t off = vm->ptChunkUsed;
    vm->ptChunkUsed += 4096u;
    if (physOut) *physOut = chunk.phys + off;
    return chunk.va + off;
}

void *vmPtPhysToVirt(void *ctx, uint64_t phys) {
    TbjGpuVm *vm = static_cast<TbjGpuVm *>(ctx);
    if (!vm) return nullptr;
    for (uint32_t i = 0; i < vm->ptChunkCount; i++) {
        const DmaBuf &chunk = vm->ptChunks[i];
        if (chunk.va && phys >= chunk.phys && phys - chunk.phys < chunk.size) {
            return chunk.va + (phys - chunk.phys);
        }
    }
    return nullptr;
}

uint16_t allocAsidLocked() {
    for (uint32_t i = 0; i < kAsidCount; i++) {
        uint64_t mask = 1ull << (i & 63u);
        if ((gAsidBitmap[i >> 6] & mask) == 0u) {
            gAsidBitmap[i >> 6] |= mask;
            return static_cast<uint16_t>(kAsidBase + i);
        }
    }
    return 0u;
}

void freeAsidLocked(uint16_t asid) {
    if (asid < kAsidBase || asid >= kAsidBase + kAsidCount) return;
    uint32_t idx = asid - kAsidBase;
    gAsidBitmap[idx >> 6] &= ~(1ull << (idx & 63u));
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

// QCOM SCM SMC with ARM_SMCCC_QUIRK_QCOM_A6 (x0==1 interrupted retry loop).
// Rewrites 0x4200xxxx fnid prefix to gZapFnidBase when testing 32-bit/fast fallbacks.
int smcArm64(void *, uint64_t fnid, uint64_t arginfo,
    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *res0) {
    uint64_t callId = fnid;
    if ((fnid & 0xff000000ull) == 0x42000000ull && (fnid & 0x0000ff00ull) == 0x00000200ull) {
        callId = (static_cast<uint64_t>(gZapFnidBase) & 0xff000000ull) | (fnid & 0x00ffffffull);
    }
    uint64_t x6 = 0;
    for (unsigned tries = 0; tries < 64; tries++) {
        register uint64_t x0 __asm__("x0") = callId;
        register uint64_t x1 __asm__("x1") = arginfo;
        register uint64_t x2 __asm__("x2") = a0;
        register uint64_t x3 __asm__("x3") = a1;
        register uint64_t x4 __asm__("x4") = a2;
        register uint64_t x5 __asm__("x5") = 0;
        register uint64_t rx6 __asm__("x6") = x6;
        __asm__ volatile("smc #0"
            : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(rx6)
            :
            : "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
        if (x0 == 1ull) { // QCOM_SCM_INTERRUPTED
            callId = 1ull;
            x6 = rx6;
            continue;
        }
        if (res0) *res0 = x1;
        return static_cast<int>(static_cast<int64_t>(x0));
    }
    if (res0) *res0 = 0;
    return -100;
}

void zapCopyToPhys(void *ctx, uint64_t dstPhys, const void *src, size_t len) {
    ProbeState *s = static_cast<ProbeState *>(ctx);
    if (!src || !len) return;
    if (s && s->zapMeta.va && dstPhys >= s->zapMeta.phys &&
        (dstPhys - s->zapMeta.phys) + len <= s->zapMeta.size) {
        uint8_t *dst = s->zapMeta.va + (dstPhys - s->zapMeta.phys);
        memcpy(dst, src, len);
        cleanToPoc(dst, len);
        return;
    }
    // Carveout (pil_gpu_mem @ 0xf0d00000): map WC, copy, barrier, then unmap
    // BEFORE TrustZone takes ownership (avoids speculative CPU access / XPU fault).
    IODeviceMemory *m = IODeviceMemory::withRange(TBJ_PIL_GPU_MEM_BASE, TBJ_PIL_GPU_MEM_SIZE);
    if (!m) return;
    IOMemoryMap *map = m->map(kIOMapAnywhere | kIOMapWriteCombineCache);
    m->release();
    if (!map) return;
    if (dstPhys >= TBJ_PIL_GPU_MEM_BASE &&
        (dstPhys - TBJ_PIL_GPU_MEM_BASE) + len <= TBJ_PIL_GPU_MEM_SIZE) {
        volatile uint8_t *dst = reinterpret_cast<volatile uint8_t *>(
            map->getVirtualAddress() + (dstPhys - TBJ_PIL_GPU_MEM_BASE));
        const uint8_t *sb = static_cast<const uint8_t *>(src);
        for (size_t i = 0; i < len; i++) dst[i] = sb[i];
        __asm__ volatile("dsb sy" ::: "memory");
    }
    map->release();
}

void zapZeroPhys(void *, uint64_t dstPhys, size_t len) {
    if (dstPhys != TBJ_PIL_GPU_MEM_BASE || len > TBJ_PIL_GPU_MEM_SIZE) return;
    IODeviceMemory *m = IODeviceMemory::withRange(TBJ_PIL_GPU_MEM_BASE, TBJ_PIL_GPU_MEM_SIZE);
    if (!m) return;
    IOMemoryMap *map = m->map(kIOMapAnywhere | kIOMapWriteCombineCache);
    m->release();
    if (!map) return;
    volatile uint8_t *dst = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
    for (size_t i = 0; i < len; i++) dst[i] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    map->release();
}

// Parse cmd-db aux data (u16 ARC level array) matching Linux cmd-db.c.
const uint16_t *cmdDbAux(const void *base, size_t sz, const char *name, uint16_t *cntOut) {
    *cntOut = 0;
    if (!base || sz < 0x80u) return nullptr;
    const uint8_t *raw = static_cast<const uint8_t *>(base);
    if (raw[4] != 0xdbu || raw[5] != 0x30u || raw[6] != 0x03u || raw[7] != 0x0cu) return nullptr;
    uint8_t key[8] = {};
    for (size_t i = 0; i < 8 && name[i]; i++) key[i] = static_cast<uint8_t>(name[i]);
    const size_t dataBase = 8u + 8u * 16u + 8u; // sizeof(tbj_cmddb_hdr) = 144
    for (size_t r = 0; r < 8u; r++) {
        const uint8_t *rh = raw + 8u + r * 16u;
        uint16_t slv = static_cast<uint16_t>(rh[0] | (rh[1] << 8));
        uint16_t hOff = static_cast<uint16_t>(rh[2] | (rh[3] << 8));
        uint16_t dOff = static_cast<uint16_t>(rh[4] | (rh[5] << 8));
        uint16_t cnt = static_cast<uint16_t>(rh[6] | (rh[7] << 8));
        if (!slv || !cnt) continue;
        size_t entBase = dataBase + hOff;
        if (entBase + static_cast<size_t>(cnt) * 24u > sz) continue;
        for (uint16_t i = 0; i < cnt; i++) {
            const uint8_t *e = raw + entBase + static_cast<size_t>(i) * 24u;
            if (memcmp(e, key, 8) == 0) {
                uint16_t len = static_cast<uint16_t>(e[20] | (e[21] << 8));
                uint16_t off = static_cast<uint16_t>(e[22] | (e[23] << 8));
                size_t auxAt = dataBase + dOff + off;
                if (auxAt + len <= sz && len >= 2u) {
                    *cntOut = static_cast<uint16_t>(len / 2u);
                    return reinterpret_cast<const uint16_t *>(raw + auxAt);
                }
            }
        }
    }
    return nullptr;
}

void dumpArcArray(const char *tag, const uint16_t *arr, uint16_t cnt) {
    char line[160];
    size_t pos = static_cast<size_t>(snprintf(line, sizeof(line), "tbj-gpu: s3 %s[%u]:", tag, cnt));
    for (uint16_t i = 0; i < cnt && i < 16u && pos + 8u < sizeof(line); i++) {
        pos += static_cast<size_t>(snprintf(line + pos, sizeof(line) - pos, " %u", arr[i]));
    }
    gpuLog(line);
}

void pickArcVotes(const void *cmdDbBase, size_t cmdDbSz, uint32_t targetLvl,
    bool dumpAll, uint32_t *gxIdx, uint32_t *mxIdx, char *line, size_t cap) {
    *gxIdx = 0;
    *mxIdx = 0;
    uint16_t gxCnt = 0, mxCnt = 0, cxCnt = 0;
    const uint16_t *gx = cmdDbAux(cmdDbBase, cmdDbSz, "gfx.lvl", &gxCnt);
    const uint16_t *mx = cmdDbAux(cmdDbBase, cmdDbSz, "mx.lvl", &mxCnt);
    const uint16_t *cx = cmdDbAux(cmdDbBase, cmdDbSz, "cx.lvl", &cxCnt);
    if (dumpAll) {
        if (gx && gxCnt) dumpArcArray("gfx", gx, gxCnt);
        if (mx && mxCnt) dumpArcArray("mx", mx, mxCnt);
        if (cx && cxCnt) dumpArcArray("cx", cx, cxCnt);
    }
    uint16_t gxVal = 0;
    if (gx && gxCnt) {
        for (uint16_t i = 0; i < gxCnt; i++) {
            if (gx[i] >= targetLvl) { *gxIdx = i; gxVal = gx[i]; break; }
            if (gx[i]) { *gxIdx = i; gxVal = gx[i]; }
        }
    }
    if (mx && mxCnt && gxVal) {
        for (uint16_t i = 0; i < mxCnt; i++) {
            if (mx[i] >= gxVal) { *mxIdx = i; break; }
            if (mx[i]) { *mxIdx = i; }
        }
    }
    snprintf(line, cap, "tbj-gpu: s3 arc lvl=%u gx_cnt=%u mx_cnt=%u gx_idx=%u(%u) mx_idx=%u",
        targetLvl, gxCnt, mxCnt, *gxIdx, gxVal, *mxIdx);
}

int mapRange4k(const struct tbj_a619_smmu_ops *ops, struct tbj_a619_smmu_domain *dom,
    uint64_t iova, uint64_t phys, size_t bytes, bool ro) {
    size_t pages = (bytes + 0xfffu) >> 12;
    for (size_t i = 0; i < pages; i++) {
        int rc = tbj_a619_smmu_map_4k(ops, dom, iova + (i << 12), phys + (i << 12), ro, false);
        if (rc != 0) return rc;
    }
    return 0;
}

int mapZeroGuard4k(const struct tbj_a619_smmu_ops *ops, struct tbj_a619_smmu_domain *dom,
    uint64_t zeroPhys) {
    size_t pages = static_cast<size_t>(kIovaZeroBytes >> 12);
    for (size_t i = 0; i < pages; i++) {
        int rc = tbj_a619_smmu_map_4k_attr(ops, dom, kIovaZeroBase + (i << 12),
            zeroPhys, true, false, 2u);
        if (rc != 0) return rc;
    }
    return 0;
}

void logSmmuFaults(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info, const char *tag) {
    char line[128];
    uint64_t f0 = 0, f1 = 0;
    uint32_t s0 = 0, s1 = 0;
    uint32_t r0 = tbj_a619_smmu_read_clear_faults(ops, info, 0u, &f0, &s0);
    uint32_t r1 = tbj_a619_smmu_read_clear_faults(ops, info, 1u, &f1, &s1);
    snprintf(line, sizeof(line), "tbj-gpu: %s smmu cb0=%#x/%#llx/%#x cb1=%#x/%#llx/%#x",
        tag, r0, static_cast<unsigned long long>(f0), s0,
        r1, static_cast<unsigned long long>(f1), s1);
    gpuLog(line);
}

void gpuProbeThread(void *, wait_result_t) {
    unsigned stage = gGpuStageReq;
    unsigned flags = gGpuFlagsReq;
    ProbeState *s = static_cast<ProbeState *>(IOMallocZero(sizeof(ProbeState)));
    if (!s) {
        gpuLog("tbj-gpu: alloc ProbeState failed");
        return;
    }

    char line[160];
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
    s->smmuOps = {
        mmioRd32, mmioWr32, mmioWr64, mmioDelayUs, allocPtPage, ptPhysToVirt, dcacheCleanCb, s
    };
    struct tbj_a619_smmu_ops &smmuOps = s->smmuOps;
    struct tbj_a619_gmu_ops gmuOps = {
        mmioRd32, mmioWr32, mmioDelayUs, dcacheCleanCb, dcacheInvCb, s
    };
    s->cpOps = {
        mmioRd32, mmioWr32, mmioDelayUs, dcacheCleanCb, dcacheInvCb, s
    };
    struct tbj_a619_cp_ops &cpOps = s->cpOps;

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

    // 3a: Map PDC + PDC_SEQ for A619 RPMH init and log pre-init state.
    if (!mapMmio(TBJ_GMU_PDC_BASE, TBJ_GMU_PDC_SIZE, s->pdc) ||
        !mapMmio(TBJ_GMU_PDC_SEQ_BASE, TBJ_GMU_PDC_SEQ_SIZE, s->pdcSeq)) {
        gpuLog("tbj-gpu: s3 pdc MMIO map failed");
        freeProbeState(s);
        return;
    }
    snprintf(line, sizeof(line),
        "tbj-gpu: s3 fw=%zu/%zu/%zu/%zu pdc_en=%#x rscc_seq0=%#x rscc_ack=%#x",
        zapMdtLen, zapB02Len, gmuFwLen, sqeFwLen,
        mmioRd32(s, TBJ_GMU_PDC_BASE + (TBJ_PDC_GPU_ENABLE_PDC << 2)),
        mmioRd32(s, TBJ_GMU_RSCC_BASE + (TBJ_RSCC_SEQ_MEM_0_DRV0 << 2)),
        mmioRd32(s, TBJ_GPU_BASE + (TBJ_GMU_RSCC_CONTROL_ACK << 2)));
    gpuLog(line);

    // 3b: Diagnostic TZ SCM probe (non-blocking — proceeds straight to bring-up).
    uint64_t rA = 0, rB = 0, rC = 0, rD = 0;
    gZapFnidBase = 0x42000000u;
    int sA = smcArm64(s, 0x02000201u, 1u, 0u, 0u, 0u, &rA);
    int sB = smcArm64(s, 0x42000201u, 1u, 0u, 0u, 0u, &rB);
    int sC = smcArm64(s, 0x42000207u, 1u, TBJ_A619_GPU_PAS_ID, 0u, 0u, &rC);
    int sD = smcArm64(s, 0xc2000207u, 1u, 1u, 0u, 0u, &rD);
    snprintf(line, sizeof(line),
        "tbj-gpu: s3 flags=%#x scm(c2)=%d/%#llx (42)=%d/%#llx p13(c2)=%d/%#llx p1=%d/%#llx",
        flags,
        sA, static_cast<unsigned long long>(rA), sB, static_cast<unsigned long long>(rB),
        sC, static_cast<unsigned long long>(rC), sD, static_cast<unsigned long long>(rD));
    gpuLog(line);

    // 3c: Allocate physically contiguous 4K-aligned DMA buffers (< 36-bit PA).
    if (!allocDma(kPtChunkBytes, s->ptChunks[0]) ||
        !allocDma(TBJ_A619_HFI_BUF_BYTES, s->hfiBuf) ||
        !allocDma(kGmuLogPages * 4096u, s->gmuLogBuf) ||
        !allocDma(kGmuDbgBytes, s->gmuDbgBuf) ||
        !allocDma(0x4000u, s->zapMeta) ||
        !allocDma(0x10000u, s->sqeBuf) ||
        !allocDma(TBJ_A619_RB_BYTES, s->rbBuf) ||
        !allocDma(4096u, s->rptrBuf) ||
        !allocDma(4096u, s->zeroBuf)) {
        gpuLog("tbj-gpu: s3 DMA alloc failed");
        freeProbeState(s);
        return;
    }
    s->ptChunkCount = 1;
    if (sqeFwLen <= 4u || (sqeFwLen - 4u) > s->sqeBuf.size) {
        gpuLog("tbj-gpu: s3 sqeFw bad size");
        freeProbeState(s);
        return;
    }
    // Linux adreno_gpu.c:658 strips a 4-byte file header before the SQE blob.
    const uint8_t *sqeBody = static_cast<const uint8_t *>(sqeFw) + 4u;
    size_t sqeBodyLen = sqeFwLen - 4u;
    uint32_t sqeVer = static_cast<uint32_t>(sqeBody[0]) |
        (static_cast<uint32_t>(sqeBody[1]) << 8) |
        (static_cast<uint32_t>(sqeBody[2]) << 16) |
        (static_cast<uint32_t>(sqeBody[3]) << 24);
    memcpy(s->sqeBuf.va, sqeBody, sqeBodyLen);
    cleanToPoc(s->sqeBuf.va, s->sqeBuf.size);
    snprintf(line, sizeof(line),
        "tbj-gpu: s3 dma pt=%#llx hfi=%#llx meta=%#llx sqe=%#llx sqe_ver=%#x len=%zu",
        static_cast<unsigned long long>(s->ptChunks[0].phys),
        static_cast<unsigned long long>(s->hfiBuf.phys),
        static_cast<unsigned long long>(s->zapMeta.phys),
        static_cast<unsigned long long>(s->sqeBuf.phys),
        sqeVer, sqeBodyLen);
    gpuLog(line);

    // 3d: Attach adreno_smmu CB1 (GMU SID 5) and CB0 (GPU SID 0).
    struct tbj_a619_smmu_domain domGmu = {};
    struct tbj_a619_smmu_domain *domGpu = &s->domGpu;
    int rGmuDom = tbj_a619_smmu_domain_init(&smmuOps, &domGmu, 1u, 1u, TBJ_ADRENO_SMMU_SID_GMU);
    int rGpuDom = tbj_a619_smmu_domain_init(&smmuOps, domGpu, 0u, 0u, TBJ_ADRENO_SMMU_SID_GPU);
    if (rGmuDom == 0) {
        rGmuDom = mapRange4k(&smmuOps, &domGmu, kIovaGmuHfi, s->hfiBuf.phys, TBJ_A619_HFI_BUF_BYTES, false);
        if (rGmuDom == 0)
            rGmuDom = mapRange4k(&smmuOps, &domGmu, kIovaGmuLog, s->gmuLogBuf.phys, kGmuLogPages * 4096u, false);
        if (rGmuDom == 0)
            rGmuDom = mapRange4k(&smmuOps, &domGmu, kIovaGmuDbg, s->gmuDbgBuf.phys, kGmuDbgBytes, false);
        if (rGmuDom == 0)
            rGmuDom = tbj_a619_smmu_attach(&smmuOps, &s->smmuInfo, &domGmu);
    }
    if (rGpuDom == 0) {
        rGpuDom = mapZeroGuard4k(&smmuOps, domGpu, s->zeroBuf.phys);
        if (rGpuDom == 0)
            rGpuDom = mapRange4k(&smmuOps, domGpu, kIovaGpuSqe, s->sqeBuf.phys, s->sqeBuf.size, true);
        if (rGpuDom == 0)
            rGpuDom = mapRange4k(&smmuOps, domGpu, kIovaGpuRb, s->rbBuf.phys, TBJ_A619_RB_BYTES, false);
        if (rGpuDom == 0)
            rGpuDom = mapRange4k(&smmuOps, domGpu, kIovaGpuRptr, s->rptrBuf.phys, 4096u, false);
        if (rGpuDom == 0)
            rGpuDom = tbj_a619_smmu_attach(&smmuOps, &s->smmuInfo, domGpu);
    }
    snprintf(line, sizeof(line), "tbj-gpu: s3 smmu attach gmu=%d gpu=%d pt_used=%u",
        rGmuDom, rGpuDom, s->ptChunkUsed / 4096u);
    gpuLog(line);
    if (rGmuDom != 0 || rGpuDom != 0) {
        freeProbeState(s);
        return;
    }

    // Keep DMA buffers and SMMU mappings pinned once hardware contexts are attached.
    // (Prevents OS reuse while GMU/CP/TZ may reference these pages.)
    static ProbeState *gLiveProbe = nullptr;
    gLiveProbe = s;

    // 3e: Pick real ARC vote indices from cmd-db (64=253MHz default, 192=430MHz with 0x1000).
    uint32_t targetLvl = (flags & 0x1000u) ? 192u : 64u;
    uint32_t gxIdx = 0, mxIdx = 0;
    pickArcVotes(reinterpret_cast<const void *>(s->cmdDb.va), static_cast<size_t>(s->cmdDb.size),
        targetLvl, (flags & 0x0800u) != 0u, &gxIdx, &mxIdx, line, sizeof(line));
    gpuLog(line);

    // 3f: A619 RPMH/RSCC/PDC init + HFI table + load a619_gmu.bin + start CM3 + GX + HFI.
    struct tbj_a619_gmu_state gmuSt = {};
    uint32_t pdcEnPre = mmioRd32(s, TBJ_GMU_PDC_BASE + (TBJ_PDC_GPU_ENABLE_PDC << 2));
    if ((flags & 0x0100u) != 0u || pdcEnPre == 0x80000001u) {
        snprintf(line, sizeof(line), "tbj-gpu: s3 rpmh_init skipped (flags=%#x pdc_en=%#x)",
            flags, pdcEnPre);
        gpuLog(line);
    } else {
        tbj_a619_gmu_rpmh_init(&gmuOps);
        snprintf(line, sizeof(line), "tbj-gpu: s3 rpmh_init done pdc_en=%#x rscc_seq0=%#x",
            mmioRd32(s, TBJ_GMU_PDC_BASE + (TBJ_PDC_GPU_ENABLE_PDC << 2)),
            mmioRd32(s, TBJ_GMU_RSCC_BASE + (TBJ_RSCC_SEQ_MEM_0_DRV0 << 2)));
        gpuLog(line);
    }
    rc = tbj_a619_gmu_hfi_init(&gmuSt, &gmuOps, s->hfiBuf.va, s->hfiBuf.size,
        static_cast<uint32_t>(kIovaGmuHfi));
    gmuSt.log_iova = static_cast<uint32_t>(kIovaGmuLog);
    gmuSt.log_pages = kGmuLogPages;
    uint32_t gmuVerPre = 0;
    if (rc == 0) {
        rc = tbj_a619_gmu_load_fw(&gmuOps, gmuFw, gmuFwLen, &gmuVerPre);
    }
    snprintf(line, sizeof(line), "tbj-gpu: s3 gmu load rc=%d ver_pre=%#x", rc, gmuVerPre);
    gpuLog(line);
    if (rc != 0) {
        logSmmuFaults(&smmuOps, &s->smmuInfo, "gmu_load");
        return;
    }

    rc = tbj_a619_gmu_start(&gmuSt, &gmuOps);
    snprintf(line, sizeof(line), "tbj-gpu: s3 gmu start rc=%d init=%#x intr=%#x ver=%#x",
        rc, gmuSt.last_init_res, gmuSt.last_intr_info, gmuSt.fw_version);
    gpuLog(line);
    if (rc != 0) {
        logSmmuFaults(&smmuOps, &s->smmuInfo, "gmu_start");
        return;
    }

    rc = tbj_a619_gmu_gx_power_on(&gmuSt, &gmuOps, gxIdx, mxIdx);
    snprintf(line, sizeof(line), "tbj-gpu: s3 gx_on rc=%d intr=%#x pwr=%#x",
        rc, gmuSt.last_intr_info, gmuSt.last_pwr_st);
    gpuLog(line);
    if (rc != 0) {
        logSmmuFaults(&smmuOps, &s->smmuInfo, "gx_on");
        return;
    }

    int hfiRc = tbj_a619_gmu_hfi_start(&gmuSt, &gmuOps);
    uint32_t hfiErr = 0;
    if (hfiRc == 0 && (flags & 0x0200u) == 0u) {
        uint32_t seq = gmuSt.hfi_seq++;
        uint32_t initCmd[5] = {
            TBJ_HFI_HDR(TBJ_HFI_H2F_MSG_INIT, 5u, seq),
            0u,
            static_cast<uint32_t>(kIovaGmuDbg),
            kGmuDbgBytes,
            1u /* GMU_COLD_BOOT */
        };
        int sRc = tbj_a619_gmu_hfi_send(&gmuSt, &gmuOps, initCmd, 5u);
        if (sRc == 0) sRc = tbj_a619_gmu_hfi_poll_ack(&gmuSt, &gmuOps, initCmd[0], 100000u, &hfiErr);
        hfiRc = sRc;
    }
    snprintf(line, sizeof(line), "tbj-gpu: s3 hfi rc=%d err=%#x ver=%#x hs=%#x",
        hfiRc, hfiErr, gmuSt.fw_version, gmuSt.last_hfi_st);
    gpuLog(line);
    if (hfiRc != 0) {
        logSmmuFaults(&smmuOps, &s->smmuInfo, "hfi");
    }

    auto runZap = [&](struct tbj_a619_zap_result &zapRes) -> int {
        struct tbj_a619_zap_ops zapOps = { smcArm64, zapCopyToPhys, zapZeroPhys, s };
        static const uint32_t bases[] = { 0x42000000u, 0x02000000u, 0xc2000000u };
        unsigned startIdx = (flags & 0x2000u) ? 1u : 0u;
        int zRc = -1;
        for (unsigned i = startIdx; i < 3u; i++) {
            gZapFnidBase = bases[i];
            zRc = tbj_a619_zap_load_and_auth(&zapOps, s->zapMeta.phys,
                zapMdt, zapMdtLen, zapB02, zapB02Len, &zapRes);
            snprintf(line, sizeof(line),
                "tbj-gpu: s3 zap[%#x] rc=%d step=%d smc=%d tz=%#llx segs=%u span=%#llx",
                bases[i], zRc, zapRes.step, zapRes.smc_rc,
                static_cast<unsigned long long>(zapRes.tz_res0),
                zapRes.loadable, static_cast<unsigned long long>(zapRes.span_bytes));
            gpuLog(line);
            if (zRc == 0) break;
        }
        gZapFnidBase = 0x42000000u;
        return zRc;
    };

    // 3g: A619 GPU hardware init + SQE/RB0 + optional early ZAP + CP_ME_INIT.
    tbj_a619_cp_hw_init_a619(&cpOps);
    struct tbj_a619_zap_result zapRes = {};
    int zRc = -999;
    if ((flags & 0x0400u) != 0u) {
        zRc = runZap(zapRes);
    }
    struct tbj_a619_cp_state *cpSt = &s->cpSt;
    rc = tbj_a619_cp_init(cpSt, &cpOps,
        reinterpret_cast<uint32_t *>(s->rbBuf.va), kIovaGpuRb,
        reinterpret_cast<uint32_t *>(s->rptrBuf.va), kIovaGpuRptr,
        kIovaGpuSqe);
    if (rc == 0) {
        rc = tbj_a619_cp_me_init(cpSt, &cpOps, 100000u);
    }
    snprintf(line, sizeof(line),
        "tbj-gpu: s3 cp_me_init rc=%d rptr=%u wptr=%u rbbm=%#x int=%#x pwr=%#x gmu_ir=%#x",
        rc, mmioRd32(s, TBJ_GPU_BASE + (TBJ_CP_RB_RPTR << 2)), cpSt->wptr,
        mmioRd32(s, TBJ_GPU_BASE + (TBJ_RBBM_STATUS << 2)),
        mmioRd32(s, TBJ_GPU_BASE + (TBJ_RBBM_INT_0_STATUS << 2)),
        mmioRd32(s, TBJ_GPU_BASE + (TBJ_GMU_SPTPRAC_PWR_CLK_STATUS << 2)),
        mmioRd32(s, TBJ_GPU_BASE + (TBJ_GMU_CM3_FW_INIT_RESULT << 2)));
    gpuLog(line);
    if (rc != 0) {
        logSmmuFaults(&smmuOps, &s->smmuInfo, "cp_me_init");
        mmioWr32(s, TBJ_GPU_BASE + (0x0908u << 2), 0u); /* CPdebug_PC (clear/latch) */
        uint32_t sqePc = mmioRd32(s, TBJ_GPU_BASE + (0x0909u << 2));
        snprintf(line, sizeof(line), "tbj-gpu: cp_me_init sqe_pc=%#x", sqePc);
        gpuLog(line);
        return;
    }

    // 3h: ZAP shader authentication + CP_SET_SECURE_MODE(0).
    if ((flags & 0x0400u) == 0u) {
        zRc = runZap(zapRes);
    }
    if (zRc == 0) {
        int smRc = tbj_a619_cp_set_secure_mode(cpSt, &cpOps, 0u, 100000u);
        snprintf(line, sizeof(line), "tbj-gpu: s3 set_secure_mode rc=%d rptr=%u wptr=%u",
            smRc, mmioRd32(s, TBJ_GPU_BASE + (TBJ_CP_RB_RPTR << 2)), cpSt->wptr);
        gpuLog(line);
    }

    // 3i: Phase 1 live selftest (CP_NOP + CP_MEM_WRITE + WFI + CACHE_FLUSH_TS).
    int stRc = tbj_a619_cp_selftest(cpSt, &cpOps, kSelftestSentinel, 200000u);
    uint32_t *sh = reinterpret_cast<uint32_t *>(s->rptrBuf.va);
    snprintf(line, sizeof(line),
        "tbj-gpu: s3 SELFTEST rc=%d rptr=%u/%u sh=%#x/%#x/%#x rbbm=%#x int=%#x",
        stRc, mmioRd32(s, TBJ_GPU_BASE + (TBJ_CP_RB_RPTR << 2)), cpSt->wptr,
        sh[0], sh[1], sh[2],
        mmioRd32(s, TBJ_GPU_BASE + (TBJ_RBBM_STATUS << 2)),
        mmioRd32(s, TBJ_GPU_BASE + (TBJ_RBBM_INT_0_STATUS << 2)));
    gpuLog(line);
    logSmmuFaults(&smmuOps, &s->smmuInfo, "selftest");
    s->stageDone = (stRc == 0) ? 3 : 2;
    (void)gLiveProbe;
    if (stRc != 0) {
        return;
    }

    // Stage 4A: reset fence shadow and publish live core backend.
    sh[1] = 0u;
    sh[2] = 0u;
    cleanToPoc(sh, 16u);
    cpSt->fence = 0u;

    gCoreLock = IOLockAlloc();
    if (!gCoreLock) {
        gpuLog("tbj-gpu: s4a IOLockAlloc failed");
        return;
    }
    gCoreState = s;
    __atomic_store_n(&gCoreReady, true, __ATOMIC_RELEASE);

    // In-kernel Stage 4A IB1 selftest inside the client VA aperture [0x10000000, ...).
    DmaBuf ibBuf = {};
    int ibRc = -1;
    uint32_t ibFence = 0u;
    uint32_t ibVal = 0u;
    if (allocDma(4096u, ibBuf)) {
        ibRc = tbj_gpu_core_map_pages(kIovaUserVaStart, ibBuf.desc, 4096u, true, true, 3u);
        if (ibRc == 0) {
            uint32_t *ib = reinterpret_cast<uint32_t *>(ibBuf.va);
            uint64_t dstIova = kIovaGpuRptr + 4u;
            ib[0] = tbj_a619_pm4_pkt7(TBJ_PM4_CP_MEM_WRITE, 3u);
            ib[1] = static_cast<uint32_t>(dstIova & 0xffffffffu);
            ib[2] = static_cast<uint32_t>(dstIova >> 32);
            ib[3] = kIb1Sentinel;
            cleanToPoc(ib, 64u);

            uint64_t ibIova = kIovaUserVaStart;
            uint32_t ibDwords = 4u;
            ibFence = tbj_gpu_core_submit(&ibIova, &ibDwords, 1u);
            if (ibFence != 0u && tbj_gpu_core_wait_fence(ibFence, 200000000ull)) {
                cleanToPoc(sh, 16u);
                ibVal = sh[1];
                ibRc = (ibVal == kIb1Sentinel) ? 0 : -2;
            } else {
                ibRc = -3;
            }
            tbj_gpu_core_unmap_pages(kIovaUserVaStart, 4096u);
        }
        freeDma(ibBuf);
    }
    snprintf(line, sizeof(line), "tbj-gpu: s4a ib1_selftest rc=%d fence=%u val=%#x",
        ibRc, ibFence, ibVal);
    gpuLog(line);
    logSmmuFaults(&smmuOps, &s->smmuInfo, "s4a_ib1");

    // Bidirectional hardware IO-coherence probe (WB-IS SMMU PTEs without CPU cache flushes).
    DmaBuf cohBuf = {};
    uint32_t cohVal = 0u;
    bool cohOk = false;
    if (allocDma(4096u, cohBuf)) {
        if (tbj_gpu_core_map_pages(kIovaUserVaStart, cohBuf.desc, 4096u, false, true, 3u) == 0) {
            volatile uint32_t *p = reinterpret_cast<volatile uint32_t *>(cohBuf.va);
            // Pre-warm CPU cache line at +0x100 with stale sentinel (no cleanToPoc!).
            p[64] = 0xdeadbeefu;
            uint64_t dstIova = kIovaUserVaStart + 0x100u;
            // Write IB into CPU cache WITHOUT cleanToPoc so GPU must snoop CPU cache.
            p[0] = tbj_a619_pm4_pkt7(TBJ_PM4_CP_MEM_WRITE, 3u);
            p[1] = static_cast<uint32_t>(dstIova & 0xffffffffu);
            p[2] = static_cast<uint32_t>(dstIova >> 32);
            p[3] = 0x6190c04eu;
            __asm__ volatile("dsb ish" ::: "memory");
            uint64_t cIova = kIovaUserVaStart;
            uint32_t cDwords = 4u;
            uint32_t cFence = tbj_gpu_core_submit(&cIova, &cDwords, 1u);
            if (cFence != 0u && tbj_gpu_core_wait_fence(cFence, 200000000ull)) {
                __asm__ volatile("dsb ish" ::: "memory");
                // Read back WITHOUT invalidating CPU cache so GPU write must snoop CPU cache.
                cohVal = p[64];
                cohOk = (cohVal == 0x6190c04eu);
            }
            tbj_gpu_core_unmap_pages(kIovaUserVaStart, 4096u);
        }
        freeDma(cohBuf);
    }
    __atomic_store_n(&gCoreCoherent, cohOk, __ATOMIC_RELEASE);
    snprintf(line, sizeof(line), "tbj-gpu: s4a coh val=%#x coherent=%d", cohVal, cohOk ? 1 : 0);
    gpuLog(line);

    tbj_adreno619_publish_services();
}

} // namespace

extern "C" bool tbj_gpu_core_ready(void) {
    return __atomic_load_n(&gCoreReady, __ATOMIC_ACQUIRE) && gCoreState != nullptr && gCoreLock != nullptr;
}

extern "C" bool tbj_gpu_core_is_coherent(void) {
    return __atomic_load_n(&gCoreCoherent, __ATOMIC_ACQUIRE);
}

extern "C" void tbj_gpu_core_get_params(void *out) {
    if (!out) return;
    NativeAdrenoAbiParams p = {};
    p.abi_version = NativeAdrenoAbiVersion;
    p.input_bits = 32u;
    p.output_bits = 36u;
    p.flags = NativeAdrenoParamsHostImport | NativeAdrenoParamsOwnedCoherent;
    p.max_bo_bytes = 256ull << 20;
    __builtin_memcpy(out, &p, sizeof(p));
}

extern "C" void tbj_gpu_core_get_device_info(void *out) {
    if (!out) return;
    NativeAdrenoAbiDeviceInfo info = {};
    info.chip_id = 0x06010900u; // Adreno 619 (SM7225 / lagoon) -> Turnip gpu_id 619
    info.gmem_bytes = 512u * 1024u;
    info.gmem_base = 0x00100000ull;
    info.uche_trap_base = 0x0001fffffffff000ull;
    info.va_start = kIovaUserVaStart;
    info.va_size = 0xe0000000ull; // [0x10000000, 0xf0000000) < 4 GiB
    info.highest_bank_bit = 14u;
    info.ubwc_swizzle = 6u;       // UBWC 2.0: LVL2 | LVL3
    info.macrotile_mode = 0u;     // 4-channel
    info.ubwc_version = 2u;       // UBWC 2.0
    info.flags = NativeAdrenoDeviceClientIova | NativeAdrenoDeviceCachedCoherent;
    info.reserved = 0u;
    __builtin_memcpy(out, &info, sizeof(info));
}

extern "C" void *tbj_gpu_core_vm_create(void) {
    if (!tbj_gpu_core_ready()) return nullptr;
    IOLockLock(gCoreLock);
    uint16_t asid = allocAsidLocked();
    ProbeState *s = gCoreState;
    IOLockUnlock(gCoreLock);
    if (asid == 0u) return nullptr;

    TbjGpuVm *vm = static_cast<TbjGpuVm *>(IOMallocZero(sizeof(TbjGpuVm)));
    if (!vm) {
        IOLockLock(gCoreLock);
        freeAsidLocked(asid);
        IOLockUnlock(gCoreLock);
        return nullptr;
    }
    vm->ops = {
        nullptr, nullptr, nullptr, mmioDelayUs, vmAllocPtPage, vmPtPhysToVirt, dcacheCleanCb, vm
    };
    int rc = tbj_a619_smmu_domain_init(&vm->ops, &vm->dom, 0u, 0u, TBJ_ADRENO_SMMU_SID_GPU);
    if (rc == 0) {
        vm->dom.asid = asid;
        // Map read-only zero guard [0x0, 0x100000) for null-CBV soft-fault parity
        // (matching upstream NativeAdrenoGpuContext::createVm) plus fixed kernel buffers.
        rc = mapZeroGuard4k(&vm->ops, &vm->dom, s->zeroBuf.phys);
        if (rc == 0)
            rc = mapRange4k(&vm->ops, &vm->dom, kIovaGpuSqe, s->sqeBuf.phys, s->sqeBuf.size, true);
        if (rc == 0)
            rc = mapRange4k(&vm->ops, &vm->dom, kIovaGpuRb, s->rbBuf.phys, TBJ_A619_RB_BYTES, false);
        if (rc == 0)
            rc = mapRange4k(&vm->ops, &vm->dom, kIovaGpuRptr, s->rptrBuf.phys, 4096u, false);
    }
    if (rc != 0) {
        for (uint32_t i = 0; i < vm->ptChunkCount; i++) freeDma(vm->ptChunks[i]);
        IOFree(vm, sizeof(TbjGpuVm));
        IOLockLock(gCoreLock);
        freeAsidLocked(asid);
        IOLockUnlock(gCoreLock);
        return nullptr;
    }
    return vm;
}

extern "C" void tbj_gpu_core_vm_destroy(void *vmPtr) {
    if (!vmPtr || !tbj_gpu_core_ready()) return;
    TbjGpuVm *vm = static_cast<TbjGpuVm *>(vmPtr);
    IOLockLock(gCoreLock);
    ProbeState *s = gCoreState;
    if (gActiveVm == vm) {
        (void)tbj_a619_cp_wait_idle(&s->cpSt, &s->cpOps, 1000000u);
        (void)tbj_a619_smmu_switch_ttbr0(&s->smmuOps, &s->smmuInfo, &s->domGpu);
        gActiveVm = nullptr;
    } else {
        (void)tbj_a619_smmu_tlb_sync_asid(&s->smmuOps, &s->smmuInfo, 0u, vm->dom.asid);
    }
    freeAsidLocked(vm->dom.asid);
    IOLockUnlock(gCoreLock);
    for (uint32_t i = 0; i < vm->ptChunkCount; i++) freeDma(vm->ptChunks[i]);
    IOFree(vm, sizeof(TbjGpuVm));
}

extern "C" int tbj_gpu_core_vm_map_pages(void *vmPtr, uint64_t iova, IOMemoryDescriptor *mem,
    uint64_t size, bool ro, bool wb, uint32_t sh) {
    if (!tbj_gpu_core_ready() || !mem || size == 0 || ((iova | size) & 0xfffull) != 0) {
        return -1;
    }
    ProbeState *s = gCoreState;
    TbjGpuVm *vm = static_cast<TbjGpuVm *>(vmPtr);
    if (!vm) IOLockLock(gCoreLock);
    const struct tbj_a619_smmu_ops *ptOps = vm ? &vm->ops : &s->smmuOps;
    struct tbj_a619_smmu_domain *dom = vm ? &vm->dom : &s->domGpu;
    uint16_t asid = dom->asid;

    uint64_t mapped = 0;
    int rc = 0;
    while (mapped < size) {
        IOByteCount segLen = 0;
        addr64_t seg = mem->getPhysicalSegment(static_cast<IOByteCount>(mapped), &segLen);
        if (seg == 0 || seg >= (1ull << 36) || segLen == 0 || (seg & 0xfffull) != 0) {
            rc = -2;
            break;
        }
        uint64_t remain = size - mapped;
        uint64_t chunk = (static_cast<uint64_t>(segLen) < remain)
            ? static_cast<uint64_t>(segLen) : remain;
        chunk &= ~0xfffull;
        if (chunk == 0) {
            rc = -3;
            break;
        }
        for (uint64_t p = 0; p < chunk; p += 4096ull) {
            rc = tbj_a619_smmu_map_4k_attr(ptOps, dom,
                iova + mapped + p, static_cast<uint64_t>(seg) + p, ro, wb, sh);
            if (rc != 0) break;
        }
        if (rc != 0) break;
        mapped += chunk;
    }
    if (rc != 0 && mapped > 0) {
        for (uint64_t p = 0; p < mapped; p += 4096ull) {
            (void)tbj_a619_smmu_unmap_4k(ptOps, dom, iova + p);
        }
    }
    if (vm) IOLockLock(gCoreLock);
    (void)tbj_a619_smmu_tlb_sync_asid(&s->smmuOps, &s->smmuInfo, 0u, asid);
    IOLockUnlock(gCoreLock);
    return rc;
}

extern "C" void tbj_gpu_core_vm_unmap_pages(void *vmPtr, uint64_t iova, uint64_t size) {
    if (!tbj_gpu_core_ready() || size == 0 || ((iova | size) & 0xfffull) != 0) {
        return;
    }
    ProbeState *s = gCoreState;
    TbjGpuVm *vm = static_cast<TbjGpuVm *>(vmPtr);
    if (!vm) IOLockLock(gCoreLock);
    const struct tbj_a619_smmu_ops *ptOps = vm ? &vm->ops : &s->smmuOps;
    struct tbj_a619_smmu_domain *dom = vm ? &vm->dom : &s->domGpu;
    uint16_t asid = dom->asid;

    for (uint64_t off = 0; off < size; off += 4096ull) {
        (void)tbj_a619_smmu_unmap_4k(ptOps, dom, iova + off);
    }
    if (vm) IOLockLock(gCoreLock);
    (void)tbj_a619_smmu_tlb_sync_asid(&s->smmuOps, &s->smmuInfo, 0u, asid);
    IOLockUnlock(gCoreLock);
}

extern "C" uint32_t tbj_gpu_core_vm_submit(void *vmPtr, const uint64_t *ib_iovas,
    const uint32_t *ib_dwords, uint32_t count) {
    if (!tbj_gpu_core_ready()) return 0u;
    TbjGpuVm *vm = static_cast<TbjGpuVm *>(vmPtr);
    IOLockLock(gCoreLock);
    ProbeState *s = gCoreState;
    if (vm != gActiveVm) {
        // Drain in-flight work before switching CB0 TTBR0 (mode 1 CPU table switch).
        if (!tbj_a619_cp_wait_idle(&s->cpSt, &s->cpOps, 1000000u)) {
            IOLockUnlock(gCoreLock);
            return 0u;
        }
        const struct tbj_a619_smmu_domain *target = vm ? &vm->dom : &s->domGpu;
        if (tbj_a619_smmu_switch_ttbr0(&s->smmuOps, &s->smmuInfo, target) != 0) {
            IOLockUnlock(gCoreLock);
            return 0u;
        }
        gActiveVm = vm;
    }
    uint32_t fence = tbj_a619_cp_submit_ibs(&s->cpSt, &s->cpOps, ib_iovas, ib_dwords, count);
    IOLockUnlock(gCoreLock);
    return fence;
}

extern "C" int tbj_gpu_core_map_pages(uint64_t iova, IOMemoryDescriptor *mem,
    uint64_t size, bool ro, bool wb, uint32_t sh) {
    return tbj_gpu_core_vm_map_pages(nullptr, iova, mem, size, ro, wb, sh);
}

extern "C" void tbj_gpu_core_unmap_pages(uint64_t iova, uint64_t size) {
    tbj_gpu_core_vm_unmap_pages(nullptr, iova, size);
}

extern "C" uint32_t tbj_gpu_core_submit(const uint64_t *ib_iovas,
    const uint32_t *ib_dwords, uint32_t count) {
    return tbj_gpu_core_vm_submit(nullptr, ib_iovas, ib_dwords, count);
}

extern "C" bool tbj_gpu_core_wait_fence(uint32_t fence, uint64_t timeout_ns) {
    if (fence == 0u) return true;
    if (!tbj_gpu_core_ready()) return false;
    if (timeout_ns > 5000000000ull) timeout_ns = 5000000000ull;

    uint64_t startNs = 0, curNs = 0;
    uint64_t now = 0;
    clock_get_uptime(&now);
    absolutetime_to_nanoseconds(now, &startNs);

    uint32_t spin = 0u;
    for (;;) {
        IOLockLock(gCoreLock);
        ProbeState *s = gCoreState;
        bool done = tbj_a619_cp_fence_done(&s->cpSt, &s->cpOps, fence);
        IOLockUnlock(gCoreLock);
        if (done) return true;
        clock_get_uptime(&now);
        absolutetime_to_nanoseconds(now, &curNs);
        if (timeout_ns == 0ull || (curNs - startNs) >= timeout_ns) {
            // Never treat non-blocking polls (timeout_ns == 0) as GPU faults.
            if (timeout_ns < 100000000ull) {
                return false;
            }
            static uint32_t gStallFence = 0u;
            static uint32_t gStallPolls = 0u;
            bool shouldDump = (timeout_ns >= 500000000ull);
            IOLockLock(gCoreLock);
            if (fence == gStallFence) {
                gStallPolls++;
            } else {
                gStallFence = fence;
                gStallPolls = 1u;
            }
            if (gStallPolls == 5u || gStallPolls == 25u) shouldDump = true;
            if (shouldDump) {
                gCoreFaults++;
                ProbeState *s2 = gCoreState;
                char line[256];
                snprintf(line, sizeof(line),
                    "tbj-gpu: fault fence=%u poll=%u rp=%u/%u hw=%#x int=%#x prot=%#x ib1=%#x_%08x/%#x ib2=%#x_%08x/%#x rbbm=%#x",
                    fence, gStallPolls,
                    mmioRd32(s2, TBJ_GPU_BASE + (TBJ_CP_RB_RPTR << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (TBJ_CP_RB_WPTR << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (TBJ_CP_HW_FAULT << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (TBJ_CP_INTERRUPT_STATUS << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (TBJ_CP_PROTECT_STATUS << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (TBJ_CP_IB1_BASE_HI << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (TBJ_CP_IB1_BASE_LO << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (TBJ_CP_IB1_REM_SIZE << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (0x092cu << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (0x092bu << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (0x092du << 2)),
                    mmioRd32(s2, TBJ_GPU_BASE + (TBJ_RBBM_STATUS << 2)));
                gpuLog(line);
                uint32_t sqe[4] = {};
                for (uint32_t si = 0; si < 4u; si++) {
                    mmioWr32(s2, TBJ_GPU_BASE + (0x0830u << 2), si);
                    sqe[si] = mmioRd32(s2, TBJ_GPU_BASE + (0x0831u << 2));
                }
                snprintf(line, sizeof(line), "tbj-gpu: fault sqe=%#x/%#x/%#x/%#x",
                    sqe[0], sqe[1], sqe[2], sqe[3]);
                gpuLog(line);
                logSmmuFaults(&s2->smmuOps, &s2->smmuInfo, "wait_timeout");
            }
            IOLockUnlock(gCoreLock);
            return false;
        }
        if (spin < 16u) {
            IODelay(100u);
            spin++;
        } else {
            IOSleep(1u);
        }
    }
}

extern "C" uint64_t tbj_gpu_core_timestamp(void) {
    if (!tbj_gpu_core_ready()) return 0u;
    IOLockLock(gCoreLock);
    uint64_t t = tbj_a619_cp_read_ao_counter(&gCoreState->cpOps);
    IOLockUnlock(gCoreLock);
    return t;
}

extern "C" bool tbj_gpu_core_wait_idle(uint64_t timeout_ns) {
    if (!tbj_gpu_core_ready()) return true;
    IOLockLock(gCoreLock);
    uint32_t target = gCoreState->cpSt.fence;
    IOLockUnlock(gCoreLock);
    if (target == 0u) return true;
    return tbj_gpu_core_wait_fence(target, timeout_ns);
}

extern "C" bool native_adreno_fences(uint32_t *submitted, uint32_t *retired) {
    if (!tbj_gpu_core_ready()) return false;
    IOLockLock(gCoreLock);
    ProbeState *s = gCoreState;
    uint32_t sub = s->cpSt.fence;
    uint32_t ret = tbj_a619_cp_retired_fence(&s->cpSt, &s->cpOps);
    IOLockUnlock(gCoreLock);
    if (submitted) *submitted = sub;
    if (retired) *retired = ret;
    return true;
}

extern "C" void tbj_gpu_core_status(uint64_t *faults, uint64_t *suspends) {
    if (!gCoreLock) {
        if (faults) *faults = 0u;
        if (suspends) *suspends = 0u;
        return;
    }
    IOLockLock(gCoreLock);
    if (faults) *faults = gCoreFaults;
    if (suspends) *suspends = gCoreSuspends;
    IOLockUnlock(gCoreLock);
}

extern "C" void tbj_gpu_core_flush_desc(IOMemoryDescriptor *mem, uint64_t size) {
    if (!mem || size == 0) return;
    IOByteCount off = 0;
    while (off < static_cast<IOByteCount>(size)) {
        IOByteCount segLen = 0;
        addr64_t phys = mem->getPhysicalSegment(off, &segLen);
        if (phys == 0 || segLen == 0) break;
        IOByteCount remain = static_cast<IOByteCount>(size) - off;
        IOByteCount len = (segLen < remain) ? segLen : remain;
        if (pmap_valid_address(static_cast<uint64_t>(phys))) {
            vm_offset_t kva = phystokv(static_cast<uint64_t>(phys));
            if (kva) {
                cleanToPoc(reinterpret_cast<const void *>(kva), static_cast<size_t>(len));
            }
        }
        off += len;
    }
}

extern "C" void tbj_adreno619_probe(void) {
    unsigned val = 0;
    if (!PE_parse_boot_argn("tbj-gpu", &val, sizeof(val)) || (val & 0xffu) < 1u || gGpuStageReq) {
        return;
    }
    unsigned stage = val & 0xffu;
    if (stage > 3u) stage = 3u;
    gGpuFlagsReq = val & ~0xffu;
    gGpuStageReq = stage;
    thread_t thr = nullptr;
    if (kernel_thread_start(gpuProbeThread, nullptr, &thr) == KERN_SUCCESS) {
        thread_deallocate(thr);
    }
}
