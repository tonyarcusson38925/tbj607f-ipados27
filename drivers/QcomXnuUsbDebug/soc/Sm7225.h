/* SPDX-License-Identifier: MIT
 * Lagoon (SM7225 / mainline SM6350) GCC + QSMMUv500 + DWC3 profile for QcomXnuUsbDebug.
 *
 * Target: Lenovo XiaoXin Pad Plus 2021 (TB-J607F), SM7225 (lagoon), 4 KiB pages.
 *
 * Sources (read-only):
 *   - tbj607f-fedora/build/dts/sm7225-lenovo-tb-j607f.all19.hybrid.pp.dts
 *   - tbj607f-fedora/build/linux-7.3.9/drivers/clk/qcom/gcc-sm6350.c
 *   - Modelled on QcomXnuUsbDebug/soc/Sm8250.h (same QSCRATCH wrapper, clk_branch2
 *     CBCRs, legacy GDSCR.PWR_ON, non-secure QSMMUv500 SMMUv2, high-speed mode).
 */
#ifndef QUD_SM7225_H
#define QUD_SM7225_H
#define QUD_SOC_NAME "sm7225-inherited"

/* Shared development USB IDs so the existing host collector detects TB-J607F. */
#define QUD_USB_VID 0x1209u
#define QUD_USB_PID 0x316du
#define QUD_USB_SERIAL "QcomXnuUsbDebug"
#define QUD_USB_PRODUCT "Qualcomm XNU Debug"

/* GCC: clock-controller@100000, covers 0x1101c (cfg_noc_usb3), 0x1a0xx (USB30_PRIM),
 * 0x1c000 (USB3_PHY_PRIM_BCR), 0x1d000 (QUSB2PHY_PRIM_BCR), and 0x3e010 (aggre_usb3). */
#define QUD_GCC_BASE 0x00100000ULL
#define QUD_GCC_BYTES 0x1f0000u

/* DWC3 core + QSCRATCH wrapper (all19.pp.dts:2133-2175):
 *   usb_1:      usb@a6f8800, reg <0x0a6f8800 0x400>   (QSCRATCH wrapper)
 *   usb_1_dwc3: usb@a600000, reg <0x0a600000 0xcd00>  (DWC3 core, GIC_SPI 133 = INTID 165)
 * One 1 MiB window spans both, matching Sm8250.h / Sm8550.h.
 * HS PHY (for reference; ABL leaves it live in device mode):
 *   usb_1_hsphy: phy@88e3000, reg <0x088e3000 0x400>  (qcom,sm6350-qusb2-phy) */
#define QUD_DWC3_BASE 0x0a600000ULL
#define QUD_DWC3_BYTES 0x100000u

/* Apps SMMU: apps_smmu@15000000, reg <0x15000000 0x100000> (qsmmu-v500). */
#define QUD_SMMU_BASE 0x15000000ULL
#define QUD_SMMU_BYTES 0x100000ULL

/* USB stream ID (all19.pp.dts:2175): iommus = <&apps_smmu 0x540 0x0>.
 * Distinct from SM8250 (0x0) and SM8550 (0x40). */
#define QUD_STREAM_ID 0x540u

/* 2 MiB-aligned 32-bit private DMA arena IOVA (disjoint from cont_splash 0xa0000000).
 * The installer scans SMR/S2CR before writing to confirm no live stream collides. */
#define QUD_DMA_IOVA 0x90000000ULL

/* Five USB30_PRIM CBCRs from gcc-sm6350.c (enable BIT(0), CLK_OFF BIT(31)):
 *   master   (gcc_usb30_prim_master_clk)      0x1a00c  (:2148)
 *   sleep    (gcc_usb30_prim_sleep_clk)       0x1a014  (:2184)
 *   utmi     (gcc_usb30_prim_mock_utmi_clk)   0x1a018  (:2166)
 *   phy-aux  (gcc_usb3_prim_phy_aux_clk)      0x1a050  (:2210)
 *   phy-com  (gcc_usb3_prim_phy_com_aux_clk)  0x1a054  (:2228)
 * Note: gcc_usb3_prim_phy_pipe_clk (0x1a058) is BRANCH_HALT_SKIP (PHY-clocked), omitted.
 * Additional bus clocks (for reference): cfg_noc_usb3_prim_axi = 0x1101c,
 * aggre_usb3_prim_axi = 0x3e010. */
#define QUD_GCC_CBCR_OFFSETS {0x1a00cu, 0x1a014u, 0x1a018u, 0x1a050u, 0x1a054u}

/* High-speed mode (all19.pp.dts:5128 maximum-speed = "high-speed"):
 * only master, sleep, and mock_utmi are strictly required. */
#define QUD_GCC_CBCR_REQUIRED 3u

/* Block resets from gcc-sm6350.c:2507-2513:
 *   GCC_USB30_PRIM_BCR    = 0x1a000
 *   GCC_USB3_PHY_PRIM_BCR = 0x1c000
 *   GCC_QUSB2PHY_PRIM_BCR = 0x1d000 */
#define QUD_GCC_BCR_OFFSET 0x1a000u

/* usb30_prim_gdsc (gcc-sm6350.c:2321-2330): gdscr = 0x1a004, PWRSTS_RET_ON.
 * No POLL_CFG_GDSCR in gcc-sm6350.c -> legacy GDSCR.PWR_ON = BIT(31). */
#define QUD_GCC_GDSCR_OFFSET 0x1a004u
#define QUD_GCC_CFG_GDSCR_OFFSET 0x1a008u
#define QUD_GDSC_POWER_BIT_LEGACY 31u

/* QSCRATCH_HS_PHY_CTRL (0x0a6f8800 + 0x10 - 0x0a600000 = 0xf8810):
 * UTMI_OTG_VBUS_VALID BIT(20) | SW_SESSVLD_SEL BIT(28). */
#define QUD_QSCRATCH_HS_PHY_CTRL_OFFSET 0xf8810u
#define QUD_QSCRATCH_VBUS_MASK ((1u << 20) | (1u << 28))

/* SM7225 mock_utmi clock branch / RCG (gcc-sm6350.c:771,2167; no separate post-div reg). */
#define QUD_MOCK_UTMI_CBCR_OFFSET 0x1a018u
#define QUD_MOCK_UTMI_RCG_OFFSET  0x1a034u
#define QUD_MOCK_UTMI_CFG_OFFSET  0x1a038u

/* SM7225 QUSB2 v2 HS PHY (all19.pp.dts:1941, phy-qcom-qusb2.c; zero qfprom0 reads). */
#define QUD_HAS_QUSB2_V2        1
#define QUD_QUSB2PHY_BASE       0x088e3000ULL
#define QUD_QUSB2PHY_BYTES      0x1000u
#define QUD_QUSB2PHY_BCR_OFFSET 0x1d000u

/* all19.pp.dts:5127 sets dr_mode = "otg"; force DWC3 GCTL.PRTCAPDIR = 2 (device) for debug console. */
#define QUD_FORCE_DEVICE_ROLE 1

/* PSCI SYSTEM_RESET through SMC is qualified on TB-J607F. */
#define QUD_PSCI_SMC_RESET 1

#endif /* QUD_SM7225_H */
