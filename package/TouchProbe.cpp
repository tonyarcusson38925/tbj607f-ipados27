// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default-off staged bring-up of the TB-J607F touch controller (Himax HX83102E on QUPv3_0 SE2 SPI @ 0x888000),
// ported from UniXNU-tb128fu/package/TouchProbe.cpp with TB-J607F params and patch 0033 safeguards:
//   - CS selectable via TBJ607F_TOUCH_CS (default 1 per vendor live DT; override -DTBJ607F_TOUCH_CS=0 for mainline DT)
//   - SPI_MODE_3, 10 MHz, non-contiguous qup02 pins gpio45/46/56/57
//   - reset gpio21 (ACTIVE_LOW, 20 ms low / 50 ms high), irq gpio22 (EDGE_FALLING)
//   - Zero-flash firmware upload (must be supplied locally as native_touch_firmware; NO proprietary blob in repo)
//   - 180 deg rotation matrix "-1 0 1 0 -1 1" (matching panel@0 rotation = <180>)
//   - Balanced irq_enabled tracking, stale 68-byte event flush before enabling IRQ, 2000 ms ESD watchdog
//     checking 0x900000A8 == 0x05, safe suspend ordering, and 1200 ms resume delay before FW re-upload.
// Boot-arg: `tbj607f-touch=<stage>` (1..5; optional `tbj607f-touch-hz=<rate>`).
// No qfprom0 / icc_osm_l3 access.
#include <IOKit/IOService.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <string.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
extern "C" void bootlog_stage(const char *stage) __attribute__((weak_import));
extern "C" {
#include "GeniSpi.h"
#include "HimaxProtocol.h"
#include "TouchBoard.h"
// Generated locally from the tablet's own Himax_firmware.bin; never committed to git.
extern const uint8_t native_touch_firmware[];
extern const uint32_t native_touch_firmware_size;
extern volatile uint32_t native_touch_seq, native_touch_count;
extern volatile int native_touch_xs[12], native_touch_ys[12], native_touch_ids[12];
void native_touch_published(void);
}

extern "C" {
char native_touch_rows[4][120];
char native_touch_trace[8][120];
volatile uint32_t native_touch_loop_step;
volatile unsigned native_touch_stage_req;
volatile uint32_t native_touch_stage_done, native_touch_step, native_touch_frames, native_touch_valid, native_touch_contacts;
volatile int native_touch_error;
volatile int native_touch_last_x = -1, native_touch_last_y = -1;
volatile int32_t native_touch_strokes[16][7];
volatile uint32_t native_touch_stroke_count;
volatile int32_t native_touch_extent[4] = {0x7fffffff, -1, 0x7fffffff, -1};
}

namespace {
struct Region { OSSharedPtr<IOMemoryMap> keep; uintptr_t va = 0; };

bool mapRegion(uint64_t phys, uint64_t length, Region &region) {
    IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
    if (!memory) return false;
    region.keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
    memory->release();
    region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
    return region.va != 0;
}
uint32_t rd32(uintptr_t base, uint32_t reg) { return *reinterpret_cast<volatile uint32_t *>(base + reg); }
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ioRd(void *ctx, uint32_t reg) { return rd32(reinterpret_cast<uintptr_t>(ctx), reg); }
void ioWr(void *ctx, uint32_t reg, uint32_t value) { wr32(reinterpret_cast<uintptr_t>(ctx), reg, value); }
void ioDelayUs(void *, unsigned us) { IODelay(us); }

constexpr uint32_t kIntrCfg = 0x8, kIntrStatus = 0xc;
// Raw status latch (bit 4), falling edge (detection 3:2 = 2, polarity bit 1), GIC route off (bit 0 = 0).
constexpr uint32_t kIntrFallingLatch = (1u << 4) | (2u << 2) | (1u << 1);

// Patch 0033: balanced IRQ enable/disable state tracking.
struct IrqState {
    bool enabled = false;
    void enable(uintptr_t irqVa) {
        if (enabled) return;
        wr32(irqVa, kIntrStatus, 0);
        wr32(irqVa, kIntrCfg, (rd32(irqVa, kIntrCfg) & ~0x1fu) | kIntrFallingLatch);
        enabled = true;
    }
    void disable(uintptr_t irqVa) {
        if (!enabled) return;
        wr32(irqVa, kIntrCfg, rd32(irqVa, kIntrCfg) & ~0x1fu);
        wr32(irqVa, kIntrStatus, 0);
        enabled = false;
    }
};

struct Session {
    Region gccLow, gccQup, gccVote;
    Region tlmmSpi0, tlmmSpi1, tlmmSpi2, tlmmSpiCs, tlmmIrq, tlmmRst;
    Region wrapper, se;
    uint32_t vals[24];
    uint64_t levelHz[TB_DFS_LEVELS];
    unsigned levels = 0, level = 0, div = 0;
    int dfs = 0;
    uint64_t actualHz = 0;
    struct geni_spi spi;
    int loopRc = 99;
    uint8_t loopRx[8];
    unsigned traceN = 0, ringN = 0;
    uint32_t traceLen[4], ringLen[4];
    uint8_t traceTx[4][8], traceRx[4][8], ringTx[4][8], ringRx[4][8];
    int lastRc = 0;
    uint32_t lastLen = 0, xIrq = 0, xGeni = 0, xTx = 0, xRx = 0;
    uint8_t *tx = nullptr, *rx = nullptr, *cfg = nullptr;
    uint8_t *fwBuf = nullptr;
    size_t fwBufSize = 0;
    struct hx_bus bus;
    struct hx_chip chip;
    struct hx_fw fw;
    int fwRc = 0;
    IrqState irq;
    volatile bool running = false;
    uint32_t edges = 0, lowSeen = 0, reads = 0, bad = 0, idleReads = 0, nonzero = 0, wdRecoveries = 0;
    uint8_t frame[HX_EVENT_LEN], lastNonzero[HX_EVENT_LEN];
};

int busXfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    Session *s = static_cast<Session *>(ctx);
    int rc = geni_spi_transfer(&s->spi, tx, rx, len, 0);
    unsigned i = s->ringN++ % 4;
    s->ringLen[i] = static_cast<uint32_t>(len);
    for (unsigned k = 0; k < 8; ++k) {
        s->ringTx[i][k] = (tx && k < len) ? tx[k] : 0;
        s->ringRx[i][k] = (rx && k < len && !rc) ? rx[k] : 0;
    }
    if (!rc && s->traceN < 4) {
        unsigned t = s->traceN++;
        s->traceLen[t] = static_cast<uint32_t>(len);
        for (unsigned k = 0; k < 8; ++k) {
            s->traceTx[t][k] = (tx && k < len) ? tx[k] : 0;
            s->traceRx[t][k] = (rx && k < len) ? rx[k] : 0;
        }
    }
    if (rc && !s->lastRc) {
        s->lastRc = rc; s->lastLen = static_cast<uint32_t>(len);
        s->xIrq = s->spi.snap_irq; s->xGeni = s->spi.snap_status; s->xTx = s->spi.snap_txfs; s->xRx = s->spi.snap_rxfs;
    }
    return rc;
}
void busReset(void *ctx, int high) {
    Session *s = static_cast<Session *>(ctx);
    wr32(s->tlmmRst.va, 4, high ? TB_GPIO_OUT : 0);
}
void busSleepMs(void *, unsigned ms) { IOSleep(ms); }

void touchLog(const char *msg) {
    printf("%s\n", msg);
    if (&bootlog_stage) bootlog_stage(msg);
}

void fail(unsigned step, int code) {
    if (!native_touch_error) {
        native_touch_step = step;
        native_touch_error = code ? code : -1;
        char line[80];
        snprintf(line, sizeof(line), "tbj-touch: fail step=%u rc=%d", step, native_touch_error);
        touchLog(line);
    }
}

void rows(const Session &s) {
    const uint32_t *v = s.vals;
    const struct hx_chip &c = s.chip;
    snprintf(native_touch_rows[0], sizeof native_touch_rows[0],
        "TCH cs%d s%u/%u st%u e%d vote%08x h%08x %08x %08x %08x %08x rcg%08x/%08x",
        TBJ607F_TOUCH_CS, native_touch_stage_done, native_touch_stage_req, native_touch_step, native_touch_error,
        v[0], v[1], v[2], v[3], v[4], v[5], v[7], v[8]);
    snprintf(native_touch_rows[1], sizeof native_touch_rows[1],
        "TCH pin %03x %03x %03x %03x int%03x/%x/%02x rst%03x/%x fw%08x hw%08x L%u/%u %uHz",
        v[10], v[11], v[12], v[13], v[14], v[15], v[16], v[17], v[18], v[19], v[21], s.level, s.div,
        static_cast<unsigned>(s.actualHz));
    snprintf(native_touch_rows[2], sizeof native_touch_rows[2],
        "TCH id%02x%02x%02x%02x cs%02x stage%u rc%d fw%d wd%u crc%08x/%08x/%08x dn%04x",
        c.id[3], c.id[2], c.id[1], c.id[0], c.state & 0xff, c.stage, c.rc, s.fwRc, s.wdRecoveries,
        c.crc_main, c.crc_cfg, c.crc_ovl, c.done & 0xffff);
    snprintf(native_touch_rows[3], sizeof native_touch_rows[3],
        "TCH ev lp%u edges%u low%u reads%u idle%u bad%u frames%u valid%u c%u %d,%d loop%d",
        native_touch_loop_step, s.edges, s.lowSeen, s.reads, s.idleReads, s.bad,
        native_touch_frames, native_touch_valid, native_touch_contacts, native_touch_last_x, native_touch_last_y, s.loopRc);
}

void mark(const Session &s, unsigned step) { native_touch_step = step; rows(s); }

bool snapshot(Session &s) {
    mark(s, 1);
    if (!mapRegion(TB_GCC_BASE + 0x0000, 0x1000, s.gccLow) ||
        !mapRegion(TB_GCC_BASE + 0x21000, 0x1000, s.gccQup) ||
        !mapRegion(TB_GCC_BASE + 0x52000, 0x1000, s.gccVote) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_SPI_0), 0x1000, s.tlmmSpi0) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_SPI_1), 0x1000, s.tlmmSpi1) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_SPI_2), 0x1000, s.tlmmSpi2) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_SPI_CS), 0x1000, s.tlmmSpiCs) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_IRQ), 0x1000, s.tlmmIrq) ||
        !mapRegion(TB_TLMM_BASE + tb_tlmm_ctl(TB_GPIO_RESET), 0x1000, s.tlmmRst)) {
        fail(1, -12);
        return false;
    }
    uint32_t *v = s.vals;
    v[0] = rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff);
    v[1] = rd32(s.gccQup.va, TB_HALT_M_AHB & 0xfff);
    v[2] = rd32(s.gccQup.va, TB_HALT_S_AHB & 0xfff);
    v[3] = rd32(s.gccQup.va, TB_HALT_CORE & 0xfff);
    v[4] = rd32(s.gccQup.va, TB_HALT_CORE_2X & 0xfff);
    v[5] = rd32(s.gccQup.va, TB_HALT_S2 & 0xfff);
    v[6] = rd32(s.gccLow.va, TB_GCC_GPLL0_MODE);
    v[7] = rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_CMD) & 0xfff);
    v[8] = rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_CFG) & 0xfff);
    v[9] = rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_DFSR_CMD) & 0xfff);
    v[10] = rd32(s.tlmmSpi0.va, 0);
    v[11] = rd32(s.tlmmSpi1.va, 0);
    v[12] = rd32(s.tlmmSpi2.va, 0);
    v[13] = rd32(s.tlmmSpiCs.va, 0);
    v[14] = rd32(s.tlmmIrq.va, 0); v[15] = rd32(s.tlmmIrq.va, 4); v[16] = rd32(s.tlmmIrq.va, kIntrCfg);
    v[17] = rd32(s.tlmmRst.va, 0); v[18] = rd32(s.tlmmRst.va, 4);
    s.dfs = (v[9] & 1) != 0;
    if (s.dfs) {
        s.levels = TB_DFS_LEVELS;
        for (unsigned l = 0; l < TB_DFS_LEVELS; ++l)
            s.levelHz[l] = tb_rcg_hz(rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_PERF_CFG(l)) & 0xfff),
                                     rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_PERF_M(l)) & 0xfff),
                                     rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_PERF_N(l)) & 0xfff));
    } else {
        s.levels = 1;
    }
    return true;
}

bool enable(Session &s) {
    mark(s, 2);
    wr32(s.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff, rd32(s.gccVote.va, TB_GCC_GPLL0_ENABLE & 0xfff) | 1u);
    for (unsigned i = 0; i < 10000 && !(rd32(s.gccLow.va, TB_GCC_GPLL0_MODE) & (1u << 31)); ++i) IODelay(10);
    s.vals[6] = rd32(s.gccLow.va, TB_GCC_GPLL0_MODE);
    wr32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff, rd32(s.gccVote.va, TB_GCC_VOTE_ENABLE & 0xfff) | TB_VOTE_ALL);
    auto running = [](uint32_t cbcr) { return !(cbcr & TB_CBCR_CLK_OFF) || (cbcr & 2u); };
    bool ok = false;
    for (unsigned i = 0; i < 2000 && !ok; ++i) {
        ok = running(rd32(s.gccQup.va, TB_HALT_M_AHB & 0xfff)) &&
             running(rd32(s.gccQup.va, TB_HALT_S_AHB & 0xfff)) &&
             !(rd32(s.gccQup.va, TB_HALT_CORE & 0xfff) & TB_CBCR_CLK_OFF) &&
             !(rd32(s.gccQup.va, TB_HALT_CORE_2X & 0xfff) & TB_CBCR_CLK_OFF) &&
             !(rd32(s.gccQup.va, TB_HALT_S2 & 0xfff) & TB_CBCR_CLK_OFF);
        if (!ok) IODelay(10);
    }
    if (!ok) { fail(2, -110); return false; }
    const uint32_t spiPin = tb_pin_cfg(TB_FUNC_QUP02, TB_DRIVE_6MA, TB_PULL_NONE);
    wr32(s.tlmmSpi0.va, 0, spiPin);
    wr32(s.tlmmSpi1.va, 0, spiPin);
    wr32(s.tlmmSpi2.va, 0, spiPin);
    wr32(s.tlmmSpiCs.va, 4, TB_GPIO_OUT);
    wr32(s.tlmmSpiCs.va, 0, spiPin | TB_GPIO_OE);
    wr32(s.tlmmIrq.va, 0, tb_pin_cfg(TB_FUNC_GPIO, TB_DRIVE_8MA, TB_PULL_UP));
    wr32(s.tlmmRst.va, 4, TB_GPIO_OUT);
    wr32(s.tlmmRst.va, 0, tb_pin_cfg(TB_FUNC_GPIO, TB_DRIVE_8MA, TB_PULL_UP) | TB_GPIO_OE);
    mark(s, 3);
    if (!mapRegion(TB_QUP_WRAPPER_BASE, 0x2000, s.wrapper) || !mapRegion(TB_SE_BASE, TB_SE_SIZE, s.se)) {
        fail(3, -12);
        return false;
    }
    s.spi.se = (struct geni_io){reinterpret_cast<void *>(s.se.va), ioRd, ioWr, ioDelayUs};
    s.spi.wrapper = (struct geni_io){reinterpret_cast<void *>(s.wrapper.va), ioRd, ioWr, ioDelayUs};
    int r = geni_spi_read_info(&s.spi);
    s.vals[19] = s.spi.info.fw_revision;
    s.vals[20] = s.spi.info.if_disable;
    s.vals[21] = s.spi.info.hw_param0;
    s.vals[22] = s.spi.info.qup_hw_version;
    if (r) { fail(3, r); return false; }
    return true;
}

bool openBus(Session &s, unsigned hz) {
    mark(s, 4);
    if (s.spi.info.fifo_disabled) { fail(4, GENI_ERR_NOTSUP); return false; }
    s.spi.poll_limit = 400000;
    s.spi.poll_only = 1;
    int r = geni_spi_init(&s.spi);
    if (r) { fail(4, r); return false; }
    mark(s, 5);
    if (!s.dfs) {
        s.vals[7] = rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_CMD) & 0xfff);
        s.vals[8] = rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_CFG) & 0xfff);
        s.levelHz[0] = tb_rcg_hz(s.vals[8], rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_M) & 0xfff),
                                 rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_N) & 0xfff));
        if (!s.levelHz[0]) {
            wr32(s.gccQup.va, (TB_S2_RCG + TB_RCG_CFG) & 0xfff, 1);
            wr32(s.gccQup.va, (TB_S2_RCG + TB_RCG_CMD) & 0xfff, s.vals[7] | 1u);
            for (unsigned i = 0; i < 1000 && (rd32(s.gccQup.va, (TB_S2_RCG + TB_RCG_CMD) & 0xfff) & 1u); ++i) IODelay(10);
            s.levelHz[0] = 19200000ULL;
        }
    }
    struct tb_clock_choice choice = {};
    if (tb_choose_clock(s.levelHz, s.levels, s.spi.oversampling, hz, &choice)) { fail(5, -22); return false; }
    s.level = choice.level; s.div = choice.div; s.actualHz = choice.actual_hz;
    r = geni_spi_set_clock(&s.spi, hz, static_cast<unsigned>(choice.sclk_hz), s.dfs ? choice.level : 0);
    if (r) { fail(5, r); return false; }
    return true;
}

void loopback(Session &s) {
    static const uint8_t pattern[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    geni_spi_setup(&s.spi, GENI_SPI_LOOP, TBJ607F_TOUCH_CS);
    s.loopRc = geni_spi_transfer(&s.spi, pattern, s.loopRx, sizeof pattern, 0);
    if (!s.loopRc && memcmp(pattern, s.loopRx, sizeof pattern)) s.loopRc = 1;
    geni_spi_setup(&s.spi, 0, TBJ607F_TOUCH_CS);
}

uint32_t touchMs() {
    uint64_t f = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return static_cast<uint32_t>(mach_absolute_time() / ((f ? f : 19200000ULL) / 1000ULL));
}

// GOP cont_splash matches raw panel coordinates (no 180 deg rotation; verified live on run33-cs0-6g-smp-gui).
void publish(unsigned count, const hx_point *p) {
    native_touch_seq = native_touch_seq + 1;
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_count = count;
    for (unsigned i = 0; i < count && i < 12; ++i) {
        int rx = p[i].x < 0 ? 0 : (p[i].x > HX_X_MAX ? HX_X_MAX : p[i].x);
        int ry = p[i].y < 0 ? 0 : (p[i].y > HX_Y_MAX ? HX_Y_MAX : p[i].y);
        native_touch_xs[i] = rx * 30480 / HX_X_MAX;
        native_touch_ys[i] = ry * 20320 / HX_Y_MAX;
        native_touch_ids[i] = p[i].slot;
    }
    __asm__ volatile("dmb ish" ::: "memory");
    native_touch_seq = native_touch_seq + 1;
    native_touch_published();
}

// Patch 0033 safe suspend/resume helpers:
//   Suspend: running = false -> disable balanced IRQ before stopping bus activity.
//   Resume:  wait 1200 ms after display/panel reset -> re-upload zero-flash FW -> flush stale event -> enable IRQ.
void flushStaleAndEnableIrq(Session &s) {
    uint8_t stale[HX_EVENT_LEN];
    (void)hx_read_event(&s.chip, stale);
    s.irq.enable(s.tlmmIrq.va);
}

void safeSuspend(Session &s) {
    s.running = false;
    s.irq.disable(s.tlmmIrq.va);
}

int safeResumeReload(Session &s) {
    IOSleep(TB_RESUME_DELAY_MS);
    int r = hx_download(&s.chip, &s.fw, s.cfg);
    if (!r) {
        s.running = true;
        flushStaleAndEnableIrq(s);
    }
    return r;
}
}  // namespace

static void touchThread(void *, wait_result_t) {
    Session *s = static_cast<Session *>(IOMallocType(Session));
    if (!s) { fail(0, -12); return; }
    bzero(s, sizeof *s);
    s->loopRc = 99;
    unsigned stage = native_touch_stage_req, hz = TB_SPI_DEFAULT_HZ;
    PE_parse_boot_argn("tbj607f-touch-hz", &hz, sizeof hz);
    if (hz < 100000 || hz > TB_SPI_MAX_HZ) hz = TB_SPI_DEFAULT_HZ;
    do {
        if (!snapshot(*s)) break;
        native_touch_stage_done = 1;
        rows(*s);
        if (stage < 2) break;
        if (!enable(*s)) break;
        native_touch_stage_done = 2;
        rows(*s);
        if (stage < 3) break;
        if (!openBus(*s, hz)) break;
        loopback(*s);
        rows(*s);
        geni_spi_setup(&s->spi, (TB_SPI_MODE & 1 ? GENI_SPI_CPHA : 0) | (TB_SPI_MODE & 2 ? GENI_SPI_CPOL : 0), TBJ607F_TOUCH_CS);
        s->tx = static_cast<uint8_t *>(IOMalloc(HX_XFER_MAX));
        s->rx = static_cast<uint8_t *>(IOMalloc(HX_XFER_MAX));
        s->cfg = static_cast<uint8_t *>(IOMalloc(HX_CFG_MAX));
        if (!s->tx || !s->rx || !s->cfg) { fail(6, -12); break; }
        s->bus = (struct hx_bus){s, busXfer, busReset, ioDelayUs, busSleepMs};
        s->chip.bus = &s->bus; s->chip.tx = s->tx; s->chip.rx = s->rx;
        mark(*s, 7);
        int r = hx_identify(&s->chip);
        if (r) { fail(7, r); break; }
        native_touch_stage_done = 3;
        rows(*s);
        touchLog(native_touch_rows[2]);
        if (stage < 4) break;
        const uint8_t *fwPtr = native_touch_firmware;
        size_t fwSize = native_touch_firmware_size;
        const char *fwSrc = "linked";
        // Prefer locally injected /chosen/tbj607f-touch-fw in ADT (keeps public CI free of proprietary blobs).
        // Copy into persistent IOMalloc buffer so safeResumeReload() never hits a released OSData.
        IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
        if (chosen) {
            OSData *fwData = OSDynamicCast(OSData, chosen->getProperty("tbj607f-touch-fw"));
            if (fwData && fwData->getLength() > 0 && fwData->getLength() <= HX_FW_MAX) {
                const size_t sz = fwData->getLength();
                s->fwBuf = static_cast<uint8_t *>(IOMalloc(sz));
                if (s->fwBuf) {
                    memcpy(s->fwBuf, fwData->getBytesNoCopy(), sz);
                    s->fwBufSize = sz;
                    fwPtr = s->fwBuf;
                    fwSize = s->fwBufSize;
                    fwSrc = "adt";
                }
            }
            chosen->release();
        }
        {
            char line[80];
            snprintf(line, sizeof(line), "tbj-touch: fw src=%s size=%u", fwSrc, (unsigned)fwSize);
            touchLog(line);
        }
        if (!fwSize) { fail(8, -2); break; }
        mark(*s, 8);
        s->fwRc = hx_fw_parse(&s->fw, fwPtr, fwSize, s->cfg, HX_CFG_MAX);
        if (s->fwRc) { fail(8, s->fwRc); break; }
        mark(*s, 9);
        r = hx_download(&s->chip, &s->fw, s->cfg);
        if (r) { fail(9, r); break; }
        native_touch_stage_done = 4;
        rows(*s);
        touchLog(native_touch_rows[2]);
        touchLog(native_touch_rows[0]);
        if (stage < 5) break;
        mark(*s, 10);
        // Patch 0033: flush one stale 68-byte packet from 0x30 before enabling edge-falling latch.
        s->running = true;
        flushStaleAndEnableIrq(*s);
        uint32_t lastWdMs = touchMs();
        unsigned rowTick = 0, lastCount = 0;
        while (s->running) {
            native_touch_loop_step = 1;
            const uint32_t nowMs = touchMs();
            if ((uint32_t)(nowMs - lastWdMs) >= TB_WATCHDOG_MS) {
                lastWdMs = nowMs;
                uint32_t st = 0;
                if (hx_watchdog_check(&s->chip, &st) != HX_OK) {
                    safeSuspend(*s);
                    ++s->wdRecoveries;
                    if (safeResumeReload(*s) != HX_OK) { fail(12, HX_ERR_START); break; }
                }
            }
            bool edge = (rd32(s->tlmmIrq.va, kIntrStatus) & 1u) != 0;
            bool low = (rd32(s->tlmmIrq.va, 4) & TB_GPIO_IN) == 0;
            if (edge) { wr32(s->tlmmIrq.va, kIntrStatus, 0); ++s->edges; }
            if (low) ++s->lowSeen;
            if (!edge && !low) { IOSleep(2); continue; }
            native_touch_loop_step = 2;
            if (hx_read_event(&s->chip, s->frame)) { fail(11, HX_ERR_BUS); IOSleep(8); continue; }
            native_touch_loop_step = 3;
            ++s->reads;
            struct hx_point pts[HX_MAX_PT];
            int n = hx_parse_event(s->frame, pts, HX_MAX_PT);
            if (n < 0) { ++s->bad; if ((++rowTick & 15) == 0) rows(*s); continue; }
            native_touch_valid = native_touch_valid + 1;
            native_touch_frames = native_touch_frames + 1;
            native_touch_contacts = static_cast<uint32_t>(n);
            if (n > 0) {
                native_touch_last_x = pts[0].x;
                native_touch_last_y = pts[0].y;
                static unsigned loggedPts;
                if (loggedPts < 4) {
                    ++loggedPts;
                    char line[80];
                    snprintf(line, sizeof(line), "tbj-touch: pt n=%d x=%d y=%d id=%d", n, pts[0].x, pts[0].y, pts[0].slot);
                    touchLog(line);
                }
            }
            if (static_cast<unsigned>(n) != lastCount || n > 0) publish(static_cast<unsigned>(n), pts);
            lastCount = static_cast<unsigned>(n);
            if ((++rowTick & 15) == 0) rows(*s);
        }
    } while (0);
    safeSuspend(*s);
    rows(*s);
    if (native_touch_error) {
        touchLog(native_touch_rows[0]);
        touchLog(native_touch_rows[1]);
        touchLog(native_touch_rows[2]);
    }
}

extern "C" void native_touch_probe(void) {
    unsigned value = 0;
    if (!PE_parse_boot_argn("tbj607f-touch", &value, sizeof value) || (value & 0xff) < 1 || native_touch_stage_req) return;
    unsigned stage = value & 0xff;
    if (stage > 5) stage = 5;
    native_touch_stage_req = stage;
    thread_t thread = nullptr;
    if (kernel_thread_start(touchThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else native_touch_error = -12;
}
