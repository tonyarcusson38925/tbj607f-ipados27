// SPDX-License-Identifier: BSD-2-Clause-Patent
// Qualcomm SM7225/SM6350 GCC registers used by UFS, transcribed from Linux
// drivers/clk/qcom/gcc-sm6350.c. Read-only inspection only; NativeUfs reuses
// the controller initialized by ABL/UEFI.
#ifndef NATIVE_UFS_GCC_UFS_H
#define NATIVE_UFS_GCC_UFS_H

// Physical windows from sm6350.dtsi (clock-controller@100000, ufshc@1d84000).
#define GCC_BASE                      0x00100000ULL
#define UFS_HC_BASE                   0x01d84000ULL
#define UFS_HC_SIZE                   0x3000ULL

#define GCC_UFS_PHY_BLOCK_BASE        0x3a000
#define GCC_UFS_PHY_GDSCR             0x3a004
#define GCC_UFS_MEM_PHY_GDSCR         0x3a004

#define GCC_UFS_PHY_AHB_ENABLE        0x3a00c
#define GCC_UFS_PHY_TX_SYMBOL0_ENABLE 0x3a010
#define GCC_UFS_PHY_RX_SYMBOL0_ENABLE 0x3a014
#define GCC_UFS_PHY_RX_SYMBOL1_ENABLE 0x3a018
#define GCC_UFS_PHY_AXI_ENABLE        0x3a034
#define GCC_UFS_PHY_UNIPRO_CORE_ENABLE 0x3a09c
#define GCC_UFS_PHY_ICE_CORE_ENABLE   0x3a0a4
#define GCC_UFS_PHY_PHY_AUX_ENABLE    0x3a0ac
#define GCC_AGGRE_UFS_PHY_AXI_ENABLE  0x3e014
#define GCC_UFS_MEM_CLKREF_ENABLE     0x8c000

#define GCC_UFS_BRANCH_ENABLE_BIT     0x1U

#endif
