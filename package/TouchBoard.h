// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB-J607F (Lenovo XiaoXin Pad Plus 2021, SM7225 "lagoon" / mainline sm6350) touch controller board facts
// and pure helpers, ported from UniXNU-tb128fu/package/TouchBoard.h.
// Sources (read-only):
//   - docs/TBJ607F-HW-SPEC.md
//   - sm7225-lenovo-tb-j607f.all26.hybrid.pp.dts (spi@888000, qupv3_id_0, gcc@100000, tlmm@f100000)
//   - linux-7.3.9 drivers/clk/qcom/gcc-sm6350.c & drivers/pinctrl/qcom/pinctrl-sm6350.c
// Nothing here touches hardware; TouchProbe.cpp owns MMIO. No qfprom0 / icc_osm_l3 access.
#ifndef TBJ607F_TOUCH_BOARD_H
#define TBJ607F_TOUCH_BOARD_H
#include <stdint.h>

// Chip select discrepancy documented in docs/TBJ607F-HW-SPEC.md §4.2:
//   - Vendor live DT (himax_ts@1) and HARDWARE.md record CS = 1 (default).
//   - Mainline DTS (touch@0) defines reg = <0>.
// Override at compile time with -DTBJ607F_TOUCH_CS=0 if hardware probing requires CS0.
#ifndef TBJ607F_TOUCH_CS
#define TBJ607F_TOUCH_CS 1
#endif

// QUPv3_0 SE2 SPI (spi@888000, size 0x4000) under geniqup@8c0000 (size 0x2000), GIC_SPI 603.
#define TB_QUP_WRAPPER_BASE 0x008c0000ULL
#define TB_SE_BASE          0x00888000ULL
#define TB_SE_SIZE          0x4000ULL
#define TB_SPI_GIC_SPI      603u
// Wrapper SMMU stream: iommus = <&apps_smmu 0x43 0>; apps_smmu@15000000.
#define TB_QUP_SMMU_SID     0x43u
#define TB_APPS_SMMU_BASE   0x15000000ULL

// GCC SM6350 (clock-controller@100000, gcc-sm6350.c).
#define TB_GCC_BASE         0x00100000ULL
#define TB_GCC_VOTE_ENABLE  0x52000u
#define TB_GCC_GPLL0_ENABLE 0x52010u         // gpll0 enable_reg, bit 0
#define TB_GCC_GPLL0_MODE   0x0u             // Fabia PLL MODE, LOCK_DET bit 31
#define TB_VOTE_WRAP0_M_AHB (1u << 6)        // gcc_qupv3_wrap_0_m_ahb_clk, halt 0x21004 (hwcg bit 1)
#define TB_VOTE_WRAP0_S_AHB (1u << 7)        // gcc_qupv3_wrap_0_s_ahb_clk, halt 0x21008 (hwcg bit 1)
#define TB_VOTE_WRAP0_CORE  (1u << 8)        // gcc_qupv3_wrap0_core_clk, halt 0x2100c
#define TB_VOTE_WRAP0_CORE_2X (1u << 9)      // gcc_qupv3_wrap0_core_2x_clk, halt 0x21014
#define TB_VOTE_WRAP0_S2    (1u << 12)       // gcc_qupv3_wrap0_s2_clk, halt 0x213a4
#define TB_VOTE_ALL (TB_VOTE_WRAP0_CORE_2X | TB_VOTE_WRAP0_CORE | TB_VOTE_WRAP0_M_AHB | TB_VOTE_WRAP0_S_AHB | TB_VOTE_WRAP0_S2)
#define TB_HALT_M_AHB       0x21004u
#define TB_HALT_S_AHB       0x21008u
#define TB_HALT_CORE        0x2100cu
#define TB_HALT_CORE_2X     0x21014u
#define TB_HALT_S2          0x213a4u
#define TB_CBCR_CLK_OFF     (1u << 31)
// gcc_qupv3_wrap0_s2_clk_src: cmd_rcgr 0x213a8, mnd_width 16, hid_width 5.
#define TB_S2_RCG           0x213a8u
#define TB_RCG_CMD          0x0u
#define TB_RCG_CFG          0x4u
#define TB_RCG_M            0x8u
#define TB_RCG_N            0xcu
#define TB_RCG_DFSR_CMD     0x14u
#define TB_RCG_PERF_CFG(l)  (0x1cu + 4u * (l))
#define TB_RCG_PERF_M(l)    (0x5cu + 4u * (l))
#define TB_RCG_PERF_N(l)    (0x9cu + 4u * (l))
#define TB_DFS_LEVELS       8u

// TLMM SM6350 (pinctrl@f100000, size 0x300000): flat 0x1000 stride per GPIO (pinctrl-sm6350.c).
#define TB_TLMM_BASE        0x0f100000ULL
#define TB_GPIO_STRIDE      0x1000u
// Non-contiguous QUP0 SE2 SPI pins (function qup02 = slot 1, drive-strength 6 mA, bias-disable).
#define TB_GPIO_SPI_0       45u
#define TB_GPIO_SPI_1       46u
#define TB_GPIO_SPI_2       56u
#define TB_GPIO_SPI_CS      57u
// Touch control GPIOs (sm7225-lenovo-tb-j607f.dts:496-499).
#define TB_GPIO_RESET       21u              // ACTIVE_LOW (20 ms low / 50 ms high pulse)
#define TB_GPIO_IRQ         22u              // IRQ_TYPE_EDGE_FALLING (wakeup)
#define TB_FUNC_GPIO        0u
#define TB_FUNC_QUP02       1u               // pinctrl-sm6350.c PINGROUP(45,46,56,57, qup02, ...)
#define TB_DRIVE_6MA        2u
#define TB_DRIVE_8MA        3u
#define TB_PULL_NONE        0u
#define TB_PULL_UP          3u
#define TB_GPIO_OE          (1u << 9)
#define TB_GPIO_IN          1u
#define TB_GPIO_OUT         2u

// SPI protocol & timing (docs/TBJ607F-HW-SPEC.md §4.2, patch 0033-himax-irq-driven-watchdog.patch).
#define TB_SPI_MODE         3u               // SPI_MODE_3 (CPOL=1, CPHA=1)
#define TB_SPI_DEFAULT_HZ   10000000u        // 10 MHz
#define TB_SPI_MAX_HZ       10000000u
#define TB_RESET_LOW_MS     20u
#define TB_RESET_HIGH_MS    50u
#define TB_WATCHDOG_MS      2000u            // 2s ESD/stall watchdog checking 0x900000a8 == 0x05
#define TB_RESUME_DELAY_MS  1200u            // 1200ms post-resume delay before zero-flash FW re-upload
#define TB_ROTATION_MATRIX  "-1 0 1 0 -1 1"  // 180 deg panel rotation

static inline uint32_t tb_pin_cfg(unsigned func, unsigned drive_code, unsigned pull) {
    return (pull & 3u) | ((func & 15u) << 2) | ((drive_code & 7u) << 6);
}
static inline uint32_t tb_tlmm_ctl(unsigned gpio) { return gpio * TB_GPIO_STRIDE; }
static inline uint32_t tb_tlmm_io(unsigned gpio)  { return gpio * TB_GPIO_STRIDE + 4u; }

// 180-degree panel rotation matching LIBINPUT_CALIBRATION_MATRIX="-1 0 1 0 -1 1".
static inline void tb_apply_180_rotation(int x, int y, int x_max, int y_max, int *out_x, int *out_y) {
    int rx = x_max - x;
    int ry = y_max - y;
    if (rx < 0) rx = 0; else if (rx > x_max) rx = x_max;
    if (ry < 0) ry = 0; else if (ry > y_max) ry = y_max;
    *out_x = rx;
    *out_y = ry;
}

// gcc-sm6350.c gcc_parent_map_0: 0=BI_TCXO (19.2 MHz), 1=GPLL0_OUT_MAIN (600 MHz),
// 2=GPLL6_OUT_EVEN (384 MHz), 6=GPLL0_OUT_EVEN (300 MHz).
static inline uint64_t tb_src_hz(unsigned sel) {
    return sel == 0 ? 19200000ULL : sel == 1 ? 600000000ULL : sel == 2 ? 384000000ULL : sel == 6 ? 300000000ULL : 0;
}
static inline uint64_t tb_calc_rate(uint64_t prate, uint32_t m, uint32_t n, unsigned mode, unsigned hid) {
    if (hid) { prate *= 2; prate /= hid + 1; }
    if (mode && n) { prate *= m; prate /= n; }
    return prate;
}
static inline uint64_t tb_rcg_hz(uint32_t cfg, uint32_t mreg, uint32_t nreg) {
    unsigned src = (cfg >> 8) & 7u, mode = (cfg >> 12) & 3u, hid = cfg & 0x1fu;
    uint32_t m = 0, n = 0;
    if (mode) { m = mreg & 0xffffu; n = ((~nreg) & 0xffffu) + m; }
    return tb_calc_rate(tb_src_hz(src), m, n, mode, hid);
}
struct tb_clock_choice { unsigned level, div; uint64_t sclk_hz, actual_hz; };
static inline int tb_choose_clock(const uint64_t *level_hz, unsigned n, unsigned os, unsigned target, struct tb_clock_choice *out) {
    int found = 0;
    for (unsigned l = 0; l < n; ++l) {
        uint64_t f = level_hz[l];
        if (!f || !os || !target) continue;
        uint64_t d = (f + (uint64_t)os * target - 1) / ((uint64_t)os * target);
        if (d < 1) d = 1;
        if (d > 0xfff) continue;
        uint64_t actual = f / ((uint64_t)os * d);
        if (actual > target) continue;
        if (!found || actual > out->actual_hz || (actual == out->actual_hz && d < out->div)) {
            out->level = l; out->div = (unsigned)d; out->sclk_hz = f; out->actual_hz = actual; found = 1;
        }
    }
    return found ? 0 : -1;
}
#endif
