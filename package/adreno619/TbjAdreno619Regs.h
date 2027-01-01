#ifndef TBJ_ADRENO619_REGS_H
#define TBJ_ADRENO619_REGS_H

#include <stdint.h>

/*
 * Verified hardware map for Lenovo TB-J607F (SM7225 / lagoon, Adreno 619).
 * Sources (read-only cross-check):
 *   - sm7225-lenovo-tb-j607f.all26.hybrid.pp.dts (board DT)
 *   - sm7225-lenovo-tb-j607f.dts (board overrides)
 *   - Linux 7.3.9 drivers/clk/qcom/gpucc-sm6350.c & gcc-sm6350.c
 *   - Linux mainline drivers/gpu/drm/msm/adreno/a6xx_catalog.c (0x06010900)
 *
 * No firmware blobs or restricted hardware blocks are referenced here.
 */

/* --- Adreno 619 identity & catalog properties (ADRENO_6XX_GEN1) --- */
#define TBJ_A619_REVN                    619u
#define TBJ_A619_CHIP_ID                 0x06010900u   /* SM6350 / SM7225 */
#define TBJ_A619_CHIP_ID_SM6375          0x06010901u   /* reference only */
#define TBJ_A619_GMEM_SIZE               (512u * 1024u) /* SZ_512K */
#define TBJ_A619_GMEM_BASE               0x00100000ull  /* verify on live bring-up */
#define TBJ_A619_VA_END                  0x100000000ull /* ADRENO_QUIRK_4GB_VA */
#define TBJ_A619_HIGHEST_BANK_BIT        13u            /* A619 UBWC fix */
#define TBJ_A619_GMU_CGC_MODE            0x00000222u
#define TBJ_A619_PRIM_FIFO_THRESHOLD     0x00018000u

/* Firmware filenames (loaded from runtime storage / local ADT, NEVER committed) */
#define TBJ_A619_FW_SQE                  "qcom/a630_sqe.fw"
#define TBJ_A619_FW_GMU                  "qcom/a619_gmu.bin"
#define TBJ_A619_FW_ZAP_MDT              "qcom/a615_zap.mdt"

/* --- MMIO windows (physical addresses & sizes from board DT) --- */
#define TBJ_GPU_BASE                     0x03d00000ull
#define TBJ_GPU_SIZE                     0x00040000ull  /* kgsl_3d0_reg_memory */

#define TBJ_ADRENO_SMMU_BASE             0x03d40000ull  /* qcom,sm6350-smmu-v2 */
#define TBJ_ADRENO_SMMU_SIZE             0x00010000ull
#define TBJ_ADRENO_SMMU_SID_GPU          0u             /* iommus = <&adreno_smmu 0> */
#define TBJ_ADRENO_SMMU_SID_GMU          5u             /* iommus = <&adreno_smmu 5> */

#define TBJ_GMU_BASE                     0x03d6a000ull
#define TBJ_GMU_SIZE                     0x00031000ull  /* gmu */

#define TBJ_GPUCC_BASE                   0x03d90000ull  /* qcom,sm6350-gpucc */
#define TBJ_GPUCC_SIZE                   0x00009000ull

#define TBJ_GPU_CX_MEM_BASE              0x03d9e000ull  /* cx_mem */
#define TBJ_GPU_CX_MEM_SIZE              0x00001000ull

#define TBJ_GMU_PDC_BASE                 0x0b290000ull  /* gmu_pdc */
#define TBJ_GMU_PDC_SIZE                 0x00010000ull

#define TBJ_GMU_PDC_SEQ_BASE             0x0b490000ull  /* gmu_pdc_seq */
#define TBJ_GMU_PDC_SEQ_SIZE             0x00010000ull

#define TBJ_GCC_BASE                     0x00100000ull  /* qcom,gcc-sm6350 */
#define TBJ_GCC_SIZE                     0x001f0000ull

#define TBJ_APPS_RSC_DRV0_BASE           0x18200000ull  /* qcom,rpmh-rsc drv-0 */
#define TBJ_APPS_RSC_DRV1_BASE           0x18210000ull  /* drv-1 */
#define TBJ_APPS_RSC_DRV2_BASE           0x18220000ull  /* drv-2 */
#define TBJ_APPS_RSC_DRV_SIZE            0x00010000ull

#define TBJ_CMD_DB_BASE                  0x80860000ull  /* no-map */
#define TBJ_CMD_DB_SIZE                  0x00020000ull

#define TBJ_PIL_GPU_MEM_BASE             0xf0d00000ull  /* zap-shader no-map carveout */
#define TBJ_PIL_GPU_MEM_SIZE             0x00001000ull

/* --- GIC SPI numbers (DT <0 SPI level-high>, add +32 for INTID) --- */
#define TBJ_GPU_SPI                      300u
#define TBJ_GMU_HFI_SPI                  304u
#define TBJ_GMU_SPI                      305u
#define TBJ_ADRENO_SMMU_GLOBAL_SPI_0     229u
#define TBJ_ADRENO_SMMU_GLOBAL_SPI_1     231u
#define TBJ_ADRENO_SMMU_CTX_SPI_FIRST    364u
#define TBJ_ADRENO_SMMU_CTX_SPI_LAST     371u

/* --- GPUCC registers (relative to TBJ_GPUCC_BASE = 0x03d90000) --- */
#define TBJ_GPUCC_PLL0_OFF               0x0000u        /* Fabia, 506 MHz cfg */
#define TBJ_GPUCC_PLL1_OFF               0x0100u        /* Fabia, 514 MHz cfg */
#define TBJ_GPUCC_CXO_AON_CBCR           0x1004u        /* BRANCH_HALT_DELAY */
#define TBJ_GPUCC_GX_GDSCR               0x100cu        /* CLAMP_IO | POLL_CFG_GDSCR */
#define TBJ_GPUCC_GX_GFX3D_CMD_RCGR      0x101cu
#define TBJ_GPUCC_GX_GFX3D_CBCR          0x1054u        /* BRANCH_HALT_SKIP */
#define TBJ_GPUCC_GX_VSENSE_CBCR         0x1058u        /* BRANCH_HALT_DELAY */
#define TBJ_GPUCC_GX_CXO_CBCR            0x1060u        /* BRANCH_HALT */
#define TBJ_GPUCC_GX_GMU_CBCR            0x1064u        /* BRANCH_HALT */
#define TBJ_GPUCC_CX_GDSCR               0x106cu        /* VOTABLE */
#define TBJ_GPUCC_AHB_CBCR               0x1078u        /* BRANCH_HALT_DELAY, critical */
#define TBJ_GPUCC_CRC_AHB_CBCR           0x107cu        /* BRANCH_HALT_DELAY */
#define TBJ_GPUCC_CX_SNOC_DVM_CBCR       0x108cu        /* BRANCH_HALT_DELAY */
#define TBJ_GPUCC_CX_GMU_CBCR            0x1098u        /* BRANCH_HALT; wake/sleep=0xf */
#define TBJ_GPUCC_CX_GMU_SLEEP_MASK      0x000000f0u
#define TBJ_GPUCC_CX_GMU_WAKE_MASK       0x00000f00u
#define TBJ_GPUCC_CXO_CBCR               0x109cu        /* BRANCH_HALT */
#define TBJ_GPUCC_CX_GFX3D_CBCR          0x10a4u        /* BRANCH_HALT_DELAY */
#define TBJ_GPUCC_CX_GFX3D_SLV_CBCR      0x10a8u        /* BRANCH_HALT_DELAY */
#define TBJ_GPUCC_GMU_CMD_RCGR           0x1120u
#define TBJ_GPUCC_ACD_CXO_CBCR           0x1164u        /* BRANCH_HALT */
#define TBJ_GPUCC_ACD_AHB_CBCR           0x1168u        /* BRANCH_HALT */
#define TBJ_GPUCC_GX_CLAMP_IO_CTRL       0x1508u
#define TBJ_GPUCC_CX_GDS_HW_CTRL         0x1540u

#define TBJ_GPUCC_CBCR_ENABLE            (1u << 0)
#define TBJ_GPUCC_CBCR_CLK_OFF           (1u << 31)

/* --- GCC GPU registers (relative to TBJ_GCC_BASE = 0x00100000) --- */
#define TBJ_GCC_DDRSS_GPU_AXI_CBCR       0x2d038u       /* BRANCH_VOTED, hwcg bit 1 */
#define TBJ_GCC_GPU_CFG_AHB_CBCR         0x45004u       /* BRANCH_HALT, hwcg bit 1, critical */
#define TBJ_GCC_GPU_MEMNOC_GFX_CBCR      0x4500cu       /* BRANCH_VOTED, hwcg bit 1 */
#define TBJ_GCC_GPU_SNOC_DVM_GFX_CBCR    0x45014u       /* BRANCH_HALT, hwcg bit 1 */
#define TBJ_GCC_GPU_GPLL0_MAIN_DIV       0x4514cu       /* ro div, shift 0, width 2 */
#define TBJ_GCC_GPU_GPLL0_VOTE_REG       0x52008u
#define TBJ_GCC_GPU_GPLL0_ENABLE_BIT     (1u << 7)
#define TBJ_GCC_GPU_GPLL0_DIV_ENABLE_BIT (1u << 8)

/* --- DT OPP tables --- */
#define TBJ_A619_GMU_OPP_HZ              200000000u
#define TBJ_A619_GMU_OPP_LEVEL           48u

struct tbj_a619_opp {
	uint64_t hz;
	uint32_t level;
	uint32_t supported_hw;
};

static const struct tbj_a619_opp tbj_a619_opps[] = {
	{ 253000000ull,  64u, 0x1fu },
	{ 355000000ull, 128u, 0x1fu },
	{ 430000000ull, 192u, 0x1fu },
	{ 565000000ull, 256u, 0x1fu },
	{ 650000000ull, 320u, 0x0fu },
	{ 800000000ull, 384u, 0x07u },
	{ 850000000ull, 416u, 0x03u },
};

#define TBJ_A619_OPP_COUNT (sizeof(tbj_a619_opps) / sizeof(tbj_a619_opps[0]))

#endif /* TBJ_ADRENO619_REGS_H */
