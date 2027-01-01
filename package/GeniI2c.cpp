// SPDX-License-Identifier: BSD-2-Clause-Patent
// Polling-FIFO QUPv3_1 GENI I2C driver for Lenovo TB-J607F (SM7225 / lagoon).
// All register offsets and 19.2 MHz SCL timing constants verified against
// linux-7.3.9 (geni-se.h, qcom-geni-se.c, i2c-qcom-geni.c, pinctrl-sm6350.c).
// Polling-FIFO only (no DMA or SMMU required); strictly bounded polling loops.
#include "GeniI2c.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/libkern.h>

extern "C" void bootlog_stage(const char *stage) __attribute__((weak_import));

namespace {

constexpr uint64_t kGccBase      = 0x00100000ULL;
constexpr uint64_t kGccSize      = 0x00060000ULL; // covers RCGs 0x22xxx and vote 0x52000
constexpr uint64_t kTlmmBase     = 0x0f100000ULL;

// GCC QUPv3_1 vote & CBCR halt registers (gcc-sm6350.c).
constexpr uint32_t kGccGpll0Mode   = 0x00000u;
constexpr uint32_t kGccGpll0Enable = 0x52010u;
constexpr uint32_t kGccQup1Vote    = 0x52000u;
constexpr uint32_t kVoteCore2x   = 1u << 16;
constexpr uint32_t kVoteCore     = 1u << 17;
constexpr uint32_t kVoteMAhb     = 1u << 18;
constexpr uint32_t kVoteSAhb     = 1u << 19;
constexpr uint32_t kHaltCore2x   = 0x22004u;
constexpr uint32_t kHaltCore     = 0x22008u;
constexpr uint32_t kHaltMAhb     = 0x2200cu;
constexpr uint32_t kHaltSAhb     = 0x22010u;

// GENI SE register offsets.
constexpr uint32_t kSeGeniStatus       = 0x040u;
constexpr uint32_t kGeniSerMClkCfg     = 0x048u;
constexpr uint32_t kGeniIfDisableRo    = 0x064u;
constexpr uint32_t kGeniFwRevisionRo   = 0x068u;
constexpr uint32_t kSeGeniDmaModeEn    = 0x258u;
constexpr uint32_t kSeGeniTxPackCfg0   = 0x260u;
constexpr uint32_t kSeGeniTxPackCfg1   = 0x264u;
constexpr uint32_t kSeI2cTxTransLen    = 0x26cu;
constexpr uint32_t kSeI2cRxTransLen    = 0x270u;
constexpr uint32_t kSeI2cSclCounters   = 0x278u;
constexpr uint32_t kSeGeniRxPackCfg0   = 0x284u;
constexpr uint32_t kSeGeniRxPackCfg1   = 0x288u;
constexpr uint32_t kSeGeniMCmd0        = 0x600u;
constexpr uint32_t kSeGeniMCmdCtrl     = 0x604u;
constexpr uint32_t kSeGeniMIrqStatus   = 0x610u;
constexpr uint32_t kSeGeniMIrqClear    = 0x618u;
constexpr uint32_t kSeGeniMIrqEnClear  = 0x620u;
constexpr uint32_t kSeGeniTxFifo0      = 0x700u;
constexpr uint32_t kSeGeniRxFifo0      = 0x780u;
constexpr uint32_t kSeGeniRxFifoStat   = 0x804u;

constexpr uint32_t kMCmdActive         = 1u << 0;
constexpr uint32_t kMCmdCancel         = 1u << 1;
constexpr uint32_t kMCmdAbort          = 1u << 2;
constexpr uint32_t kSerClkEn           = 1u << 0;
constexpr uint32_t kFifoIfDisable      = 1u << 0;
constexpr uint32_t kRxFifoWcMask       = 0x01ffffffu;

// M_IRQ bits.
constexpr uint32_t kMIrqDone           = 1u << 0;
constexpr uint32_t kMIrqOverrun        = 1u << 1;
constexpr uint32_t kMIrqIllegalCmd     = 1u << 2;
constexpr uint32_t kMIrqCmdFailure     = 1u << 3;
constexpr uint32_t kMIrqCancelDone     = 1u << 4;
constexpr uint32_t kMIrqAbortDone      = 1u << 5;
constexpr uint32_t kMIrqAddrNack       = 1u << 10; // M_GP_IRQ_1_EN
constexpr uint32_t kMIrqBusProto       = 1u << 12; // M_GP_IRQ_3_EN
constexpr uint32_t kMIrqArbLost        = 1u << 13; // M_GP_IRQ_4_EN
constexpr uint32_t kMIrqErrMask        = kMIrqOverrun | kMIrqIllegalCmd | kMIrqCmdFailure |
                                         kMIrqAddrNack | kMIrqBusProto | kMIrqArbLost;

// I2C M_CMD opcodes & params.
constexpr uint32_t kOpI2cWrite         = 0x1u;
constexpr uint32_t kOpI2cRead          = 0x2u;
constexpr uint32_t kParamStopStretch   = 1u << 2;
constexpr uint32_t kOpcodeShift        = 27u;
constexpr uint32_t kSlvAddrShift       = 9u;

// RCG offsets relative to cmd_rcgr.
constexpr uint32_t kRcgCmd             = 0x00u;
constexpr uint32_t kRcgCfg             = 0x04u;
constexpr uint32_t kRcgCmdUpdate       = 1u << 0;
constexpr uint32_t kClkOffMask         = 1u << 31;

struct BusConfig {
    const char *name;
    uint64_t seBase;
    uint32_t seVoteBit;
    uint32_t seHaltOff;
    uint32_t seRcgOff;
    uint32_t pinSda;
    uint32_t pinScl;
    uint8_t  muxFunc;   // qup11=1 (gpio27/28), qup14=1 (gpio4/5)
    uint8_t  clkDiv;    // geni_i2c_clk_map_19p2mhz
    uint8_t  tHigh;
    uint8_t  tLow;
    uint8_t  tCycle;
};

constexpr BusConfig kBuses[TBJ_I2C_BUS_COUNT] = {
    {
        "i2c7-bl",
        0x00984000ULL, 1u << 21, 0x22144u, 0x22148u,
        27u, 28u, 1u,
        2u, 5u, 11u, 22u, // 400 kHz @ 19.2 MHz
    },
    {
        "i2c10-bat",
        0x00990000ULL, 1u << 24, 0x224d4u, 0x224d8u,
        4u, 5u, 1u,
        7u, 10u, 12u, 26u, // 100 kHz @ 19.2 MHz
    },
};

struct MappedWindow {
    IOMemoryDescriptor *desc = nullptr;
    IOMemoryMap *map = nullptr;
    volatile uint32_t *va = nullptr;
};

struct BusState {
    MappedWindow se;
    MappedWindow sdaPin;
    MappedWindow sclPin;
    IOLock *lock = nullptr;
    int initState = 0; // 0 = untried, 1 = ready, <0 = failed
};

MappedWindow gGcc;
BusState gBus[TBJ_I2C_BUS_COUNT];
IOLock *gGlobalLock = nullptr;

inline void mmioBarrier() {
    __asm__ volatile("dsb sy" ::: "memory");
}

inline uint32_t mmioRead(volatile uint32_t *base, uint32_t off) {
    uint32_t v = base[off / 4u];
    __asm__ volatile("dmb ld" ::: "memory");
    return v;
}

inline void mmioWrite(volatile uint32_t *base, uint32_t off, uint32_t val) {
    __asm__ volatile("dmb st" ::: "memory");
    base[off / 4u] = val;
}

void logMsg(const char *msg) {
    printf("%s\n", msg);
    if (&bootlog_stage) bootlog_stage(msg);
}

bool mapDevice(MappedWindow &w, uint64_t phys, uint64_t size) {
    if (w.va) return true;
    IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(phys),
        static_cast<IOByteCount>(size),
        kIODirectionInOut);
    if (!d) return false;
    IOMemoryMap *m = d->map(kIOMapInhibitCache);
    if (!m) {
        d->release();
        return false;
    }
    w.desc = d;
    w.map = m;
    w.va = reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress());
    return w.va != nullptr;
}

bool waitClockUnhalted(volatile uint32_t *gcc, uint32_t cbcrOff, bool allowHwcg, uint32_t *lastVal) {
    uint32_t v = 0;
    for (unsigned i = 0; i < 5000; ++i) {
        v = mmioRead(gcc, cbcrOff);
        // Hardware-gated AHB clocks (m_ahb/s_ahb, hwcg_bit=1) may keep CLK_OFF=1 while idle.
        if ((v & kClkOffMask) == 0u || (allowHwcg && (v & 2u) != 0u)) {
            if (lastVal) *lastVal = v;
            return true;
        }
        IODelay(1);
    }
    if (lastVal) *lastVal = v;
    return false;
}

bool enableBusClocks(const BusConfig &cfg) {
    if (!mapDevice(gGcc, kGccBase, kGccSize)) return false;
    volatile uint32_t *gcc = gGcc.va;

    // Ensure GPLL0 is voted on (matches TouchProbe.cpp:221-223).
    const uint32_t gpllVote = mmioRead(gcc, kGccGpll0Enable);
    if ((gpllVote & 1u) == 0u) {
        mmioWrite(gcc, kGccGpll0Enable, gpllVote | 1u);
        for (unsigned i = 0; i < 10000; ++i) {
            if ((mmioRead(gcc, kGccGpll0Mode) & kClkOffMask) != 0u) break;
            IODelay(2);
        }
    }

    const uint32_t want = kVoteCore2x | kVoteCore | kVoteMAhb | kVoteSAhb | cfg.seVoteBit;
    const uint32_t cur = mmioRead(gcc, kGccQup1Vote);
    if ((cur & want) != want) {
        mmioWrite(gcc, kGccQup1Vote, cur | want);
        mmioBarrier();
    }

    // If the SE clock is halted, park its RCG on 19.2 MHz XO (src=0, div=1).
    if ((mmioRead(gcc, cfg.seHaltOff) & kClkOffMask) != 0u) {
        mmioWrite(gcc, cfg.seRcgOff + kRcgCfg, 0u);
        mmioWrite(gcc, cfg.seRcgOff + kRcgCmd, mmioRead(gcc, cfg.seRcgOff + kRcgCmd) | kRcgCmdUpdate);
        for (unsigned i = 0; i < 1000; ++i) {
            if ((mmioRead(gcc, cfg.seRcgOff + kRcgCmd) & kRcgCmdUpdate) == 0u) break;
            IODelay(1);
        }
    }

    struct Check { uint32_t off; bool hwcg; };
    const Check checks[5] = {
        {kHaltCore2x, false},
        {kHaltCore, false},
        {kHaltMAhb, true},
        {kHaltSAhb, true},
        {cfg.seHaltOff, false},
    };
    for (unsigned i = 0; i < 5; ++i) {
        uint32_t val = 0;
        if (!waitClockUnhalted(gcc, checks[i].off, checks[i].hwcg, &val)) {
            char line[112];
            snprintf(line, sizeof(line), "tbj-i2c: %s clk timeout off=0x%x val=0x%x vote=0x%x gpll=0x%x",
                     cfg.name, checks[i].off, val, mmioRead(gcc, kGccQup1Vote), mmioRead(gcc, kGccGpll0Mode));
            logMsg(line);
            return false;
        }
    }
    return true;
}

void configPin(MappedWindow &w, uint32_t pin, uint8_t muxFunc) {
    if (!mapDevice(w, kTlmmBase + (uint64_t)pin * 0x1000ULL, 0x1000ULL)) return;
    uint32_t cfg = mmioRead(w.va, 0x0u);
    const uint32_t curFunc = (cfg >> 2) & 0xfu;
    if (curFunc == muxFunc) return;
    // muxFunc (5:2), pull-up (1:0 = 3), 2 mA drive (8:6 = 0), clear OE (9).
    cfg = (cfg & ~(0x1ffu | (1u << 9))) | ((uint32_t)muxFunc << 2) | 3u;
    mmioWrite(w.va, 0x0u, cfg);
    mmioBarrier();
}

// GENI packing for bpw=8, pack_words=4, msb_to_lsb=true (qcom-geni-se.c).
void configurePacking(volatile uint32_t *se) {
    uint32_t cfg[4] = {};
    int idx = 7;
    for (int i = 0; i < 4; ++i) {
        cfg[i] = ((uint32_t)idx << 5) | (1u << 4) | (7u << 1);
        idx += 8;
    }
    cfg[3] |= 1u; // PACKING_STOP_BIT on final vector
    const uint32_t cfg0 = cfg[0] | (cfg[1] << 10);
    const uint32_t cfg1 = cfg[2] | (cfg[3] << 10);
    mmioWrite(se, kSeGeniTxPackCfg0, cfg0);
    mmioWrite(se, kSeGeniTxPackCfg1, cfg1);
    mmioWrite(se, kSeGeniRxPackCfg0, cfg0);
    mmioWrite(se, kSeGeniRxPackCfg1, cfg1);
}

void cancelOrAbort(volatile uint32_t *se) {
    mmioWrite(se, kSeGeniMIrqClear, 0xffffffffu);
    mmioWrite(se, kSeGeniMCmdCtrl, kMCmdCancel);
    for (unsigned i = 0; i < 2000; ++i) {
        if (mmioRead(se, kSeGeniMIrqStatus) & (kMIrqCancelDone | kMIrqDone)) break;
        IODelay(2);
    }
    if (mmioRead(se, kSeGeniStatus) & kMCmdActive) {
        mmioWrite(se, kSeGeniMIrqClear, 0xffffffffu);
        mmioWrite(se, kSeGeniMCmdCtrl, kMCmdAbort);
        for (unsigned i = 0; i < 2000; ++i) {
            if (mmioRead(se, kSeGeniMIrqStatus) & (kMIrqAbortDone | kMIrqDone)) break;
            IODelay(2);
        }
    }
    mmioWrite(se, kSeGeniMIrqClear, 0xffffffffu);
}

int waitIrqDone(volatile uint32_t *se, uint32_t *rxOut, size_t rxLen) {
    size_t got = 0;
    for (unsigned i = 0; i < 20000; ++i) {
        if (rxOut && got < rxLen) {
            uint32_t wc = mmioRead(se, kSeGeniRxFifoStat) & kRxFifoWcMask;
            while (wc > 0 && got < rxLen) {
                const uint32_t word = mmioRead(se, kSeGeniRxFifo0);
                for (unsigned b = 0; b < 4u && got < rxLen; ++b) {
                    reinterpret_cast<uint8_t *>(rxOut)[got++] = (uint8_t)((word >> (8u * b)) & 0xffu);
                }
                --wc;
            }
        }
        const uint32_t st = mmioRead(se, kSeGeniMIrqStatus);
        if (st & kMIrqErrMask) {
            mmioWrite(se, kSeGeniMIrqClear, st);
            if (st & kMIrqAddrNack) return -6; // -ENXIO
            return -5; // -EIO
        }
        if (st & kMIrqDone) {
            // Drain any remaining RX FIFO bytes after DONE.
            if (rxOut && got < rxLen) {
                uint32_t wc = mmioRead(se, kSeGeniRxFifoStat) & kRxFifoWcMask;
                while (wc > 0 && got < rxLen) {
                    const uint32_t word = mmioRead(se, kSeGeniRxFifo0);
                    for (unsigned b = 0; b < 4u && got < rxLen; ++b) {
                        reinterpret_cast<uint8_t *>(rxOut)[got++] = (uint8_t)((word >> (8u * b)) & 0xffu);
                    }
                    --wc;
                }
            }
            mmioWrite(se, kSeGeniMIrqClear, st);
            return (rxOut && got < rxLen) ? -5 : 0;
        }
        IODelay(2);
    }
    cancelOrAbort(se);
    return -60; // -ETIMEDOUT
}

int txLocked(volatile uint32_t *se, uint8_t addr, const uint8_t *buf, size_t len, bool stopStretch) {
    if (mmioRead(se, kSeGeniStatus) & kMCmdActive) {
        cancelOrAbort(se);
        if (mmioRead(se, kSeGeniStatus) & kMCmdActive) return -16; // -EBUSY
    }
    mmioWrite(se, kSeGeniMIrqClear, 0xffffffffu);
    mmioWrite(se, kSeI2cTxTransLen, (uint32_t)len);
    uint32_t mParam = ((uint32_t)addr << kSlvAddrShift);
    if (stopStretch) mParam |= kParamStopStretch;
    mmioWrite(se, kSeGeniMCmd0, (kOpI2cWrite << kOpcodeShift) | mParam);
    for (size_t off = 0; off < len; off += 4u) {
        uint32_t word = 0;
        for (size_t b = 0; b < 4u && (off + b) < len; ++b) {
            word |= ((uint32_t)buf[off + b]) << (8u * b);
        }
        mmioWrite(se, kSeGeniTxFifo0, word);
    }
    return waitIrqDone(se, nullptr, 0);
}

int rxLocked(volatile uint32_t *se, uint8_t addr, uint8_t *out, size_t len) {
    if (mmioRead(se, kSeGeniStatus) & kMCmdActive) {
        cancelOrAbort(se);
        if (mmioRead(se, kSeGeniStatus) & kMCmdActive) return -16;
    }
    mmioWrite(se, kSeGeniMIrqClear, 0xffffffffu);
    mmioWrite(se, kSeI2cRxTransLen, (uint32_t)len);
    const uint32_t mParam = ((uint32_t)addr << kSlvAddrShift);
    mmioWrite(se, kSeGeniMCmd0, (kOpI2cRead << kOpcodeShift) | mParam);
    return waitIrqDone(se, reinterpret_cast<uint32_t *>(out), len);
}

} // namespace

extern "C" int tbj_geni_i2c_init(enum tbj_i2c_bus_id bus) {
    if (bus < 0 || bus >= TBJ_I2C_BUS_COUNT) return -22;
    if (!gGlobalLock) gGlobalLock = IOLockAlloc();
    if (!gGlobalLock) return -12;

    IOLockLock(gGlobalLock);
    BusState &st = gBus[bus];
    if (st.initState != 0) {
        int rc = (st.initState == 1) ? 0 : st.initState;
        IOLockUnlock(gGlobalLock);
        return rc;
    }
    if (!st.lock) st.lock = IOLockAlloc();
    if (!st.lock) {
        st.initState = -12;
        IOLockUnlock(gGlobalLock);
        return -12;
    }
    const BusConfig &cfg = kBuses[bus];
    if (!enableBusClocks(cfg)) {
        char line[80];
        snprintf(line, sizeof(line), "tbj-i2c: %s clock enable failed", cfg.name);
        logMsg(line);
        st.initState = -5;
        IOLockUnlock(gGlobalLock);
        return -5;
    }
    if (!mapDevice(st.se, cfg.seBase, 0x4000ULL)) {
        st.initState = -12;
        IOLockUnlock(gGlobalLock);
        return -12;
    }
    volatile uint32_t *se = st.se.va;
    const uint32_t fwRev = mmioRead(se, kGeniFwRevisionRo);
    const uint32_t ifDis = mmioRead(se, kGeniIfDisableRo);
    if (fwRev == 0u || fwRev == 0xffffffffu || (ifDis & kFifoIfDisable)) {
        char line[96];
        snprintf(line, sizeof(line), "tbj-i2c: %s unavailable fw=0x%x ifdis=0x%x", cfg.name, fwRev, ifDis);
        logMsg(line);
        st.initState = -6;
        IOLockUnlock(gGlobalLock);
        return -6;
    }

    configPin(st.sdaPin, cfg.pinSda, cfg.muxFunc);
    configPin(st.sclPin, cfg.pinScl, cfg.muxFunc);

    if (mmioRead(se, kSeGeniStatus) & kMCmdActive) cancelOrAbort(se);
    mmioWrite(se, kSeGeniMIrqEnClear, 0xffffffffu);
    mmioWrite(se, kSeGeniMIrqClear, 0xffffffffu);
    mmioWrite(se, kSeGeniDmaModeEn, 0u); // FIFO polling mode
    configurePacking(se);
    mmioWrite(se, kGeniSerMClkCfg, ((uint32_t)cfg.clkDiv << 4) | kSerClkEn);
    const uint32_t scl = ((uint32_t)cfg.tHigh << 20) | ((uint32_t)cfg.tLow << 10) | (uint32_t)cfg.tCycle;
    mmioWrite(se, kSeI2cSclCounters, scl);
    mmioBarrier();

    st.initState = 1;
    char line[96];
    snprintf(line, sizeof(line), "tbj-i2c: %s ready fw=0x%x scl=0x%x", cfg.name, fwRev, scl);
    logMsg(line);
    IOLockUnlock(gGlobalLock);
    return 0;
}

extern "C" int tbj_geni_i2c_write_bytes(enum tbj_i2c_bus_id bus, uint8_t addr, const uint8_t *buf, size_t len) {
    if (bus < 0 || bus >= TBJ_I2C_BUS_COUNT || !buf || len == 0 || len > 16) return -22;
    int rc = tbj_geni_i2c_init(bus);
    if (rc != 0) return rc;
    BusState &st = gBus[bus];
    IOLockLock(st.lock);
    rc = txLocked(st.se.va, addr, buf, len, false);
    IOLockUnlock(st.lock);
    return rc;
}

extern "C" int tbj_geni_i2c_write_reg(enum tbj_i2c_bus_id bus, uint8_t addr, uint8_t reg, uint8_t val) {
    const uint8_t buf[2] = {reg, val};
    return tbj_geni_i2c_write_bytes(bus, addr, buf, sizeof(buf));
}

extern "C" int tbj_geni_i2c_read_reg(enum tbj_i2c_bus_id bus, uint8_t addr, uint8_t reg, uint8_t *out, size_t len) {
    if (bus < 0 || bus >= TBJ_I2C_BUS_COUNT || !out || len == 0 || len > 16) return -22;
    int rc = tbj_geni_i2c_init(bus);
    if (rc != 0) return rc;
    BusState &st = gBus[bus];
    IOLockLock(st.lock);
    rc = txLocked(st.se.va, addr, &reg, 1, true);
    if (rc == 0) {
        rc = rxLocked(st.se.va, addr, out, len);
    } else {
        cancelOrAbort(st.se.va);
    }
    IOLockUnlock(st.lock);
    return rc;
}

extern "C" int tbj_geni_i2c_read_u16_le(enum tbj_i2c_bus_id bus, uint8_t addr, uint8_t reg, uint16_t *out) {
    if (!out) return -22;
    uint8_t b[2] = {0, 0};
    const int rc = tbj_geni_i2c_read_reg(bus, addr, reg, b, sizeof(b));
    if (rc == 0) *out = (uint16_t)((uint16_t)b[0] | ((uint16_t)b[1] << 8));
    return rc;
}
