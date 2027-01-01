#ifndef TBJ_A619_GMU_H
#define TBJ_A619_GMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Adreno 619 (0x06010900, ADRENO_6XX_GEN1) GMU & HFI bring-up core.
 * Verified against Linux drivers/gpu/drm/msm/adreno/{a6xx_gmu.c,a6xx_hfi.h}
 * and registers/adreno/a6xx_gmu.xml.
 *
 * Register offsets are DWORD offsets relative to TBJ_GPU_BASE (0x03d00000),
 * matching Linux a6xx_gmu.xml (phys = TBJ_GPU_BASE + (reg << 2)).
 *
 * Note on gmu_pdc (0x0b290000) / gmu_pdc_seq (0x0b490000):
 *   On SM6350/SM7225, verify live via Run #35 probe whether UEFI/TZ leaves
 *   the PDC/RSCC sequencer initialized; a6xx_gmu.c toggles RSCC_CONTROL_REQ
 *   (0x23b07) rather than reprogramming PDC tables on cold boot.
 */

/* GMU dword offsets relative to TBJ_GPU_BASE (phys = 0x03d00000 + reg * 4) */
#define TBJ_GMU_GX_SPTPRAC_PWR_CTRL     0x1a881u
#define TBJ_GMU_CM3_ITCM_START          0x1b400u
#define TBJ_GMU_CM3_DTCM_START          0x1c400u
#define TBJ_GMU_BOOT_SLUMBER_OPTION     0x1cbf8u
#define TBJ_GMU_GX_VOTE_IDX             0x1cbf9u
#define TBJ_GMU_MX_VOTE_IDX             0x1cbfau
#define TBJ_GMU_CORE_FW_VERSION         0x1d3f8u
#define TBJ_GMU_ICACHE_CONFIG           0x1f400u
#define TBJ_GMU_DCACHE_CONFIG           0x1f401u
#define TBJ_GMU_SYS_BUS_CONFIG          0x1f40fu
#define TBJ_GMU_CM3_SYSRESET            0x1f800u
#define TBJ_GMU_CM3_BOOT_CONFIG         0x1f801u
#define TBJ_GMU_CM3_FW_INIT_RESULT      0x1f81cu
#define TBJ_GMU_CM3_CFG                 0x1f82du
#define TBJ_GMU_PWR_COL_INTER_FRAME     0x1f8c0u
#define TBJ_GMU_PWR_COL_KEEPALIVE       0x1f8c3u
#define TBJ_GMU_SPTPRAC_PWR_CLK_STATUS  0x1f8d0u
#define TBJ_GMU_RPMH_CTRL               0x1f8e8u
#define TBJ_GMU_PWR_COL_CP_MSG          0x1f900u
#define TBJ_GMU_PWR_COL_CP_RESP         0x1f901u
#define TBJ_GMU_HFI_CTRL_STATUS         0x1f980u
#define TBJ_GMU_HFI_SFR_ADDR            0x1f982u
#define TBJ_GMU_HFI_QTBL_INFO           0x1f984u
#define TBJ_GMU_HFI_QTBL_ADDR           0x1f985u
#define TBJ_GMU_HFI_CTRL_INIT           0x1f986u
#define TBJ_GMU_GMU2HOST_INTR_CLR       0x1f991u
#define TBJ_GMU_GMU2HOST_INTR_INFO      0x1f992u
#define TBJ_GMU_GMU2HOST_INTR_MASK      0x1f993u
#define TBJ_GMU_HOST2GMU_INTR_SET       0x1f994u
#define TBJ_GMU_GENERAL_7               0x1f9ccu
#define TBJ_GMU_AO_HOST_INTR_CLR        0x23b04u
#define TBJ_GMU_AO_HOST_INTR_STATUS     0x23b05u
#define TBJ_GMU_AO_HOST_INTR_MASK       0x23b06u
#define TBJ_GMU_RSCC_CONTROL_REQ        0x23b07u
#define TBJ_GMU_RSCC_CONTROL_ACK        0x23b08u
#define TBJ_GMU_AO_AHB_FENCE_CTRL       0x23b10u
#define TBJ_GMU_AHB_FENCE_RANGE_0       0x23b11u

/* RSCC dword offsets relative to TBJ_GMU_RSCC_BASE (TBJ_GMU_BASE + 0x23000) */
#define TBJ_GMU_RSCC_BASE               (TBJ_GMU_BASE + 0x23000ull)
#define TBJ_RSCC_STATUS0_DRV0           0x0004u
#define TBJ_RSCC_PDC_SEQ_START_ADDR     0x0008u
#define TBJ_RSCC_PDC_MATCH_VALUE_LO     0x0009u
#define TBJ_RSCC_PDC_MATCH_VALUE_HI     0x000au
#define TBJ_RSCC_PDC_SLAVE_ID_DRV0      0x000bu
#define TBJ_RSCC_HIDDEN_TCS_CMD0_ADDR   0x000du
#define TBJ_RSCC_HIDDEN_TCS_CMD0_DATA   0x000eu
#define TBJ_RSCC_OVERRIDE_START_ADDR    0x0100u
#define TBJ_RSCC_SEQ_BUSY_DRV0          0x0101u
#define TBJ_RSCC_SEQ_MEM_0_DRV0         0x0180u

/* PDC dword offsets relative to TBJ_GMU_PDC_BASE (0x0b290000) / PDC_SEQ (0x0b490000) */
#define TBJ_PDC_GPU_ENABLE_PDC          0x1140u
#define TBJ_PDC_GPU_SEQ_START_ADDR      0x1148u
#define TBJ_PDC_GPU_TCS1_CONTROL        0x1572u
#define TBJ_PDC_GPU_TCS1_CMD_EN_BANK    0x1573u
#define TBJ_PDC_GPU_TCS1_CMD_WAIT_BANK  0x1574u
#define TBJ_PDC_GPU_TCS1_CMD0_MSGID     0x1575u
#define TBJ_PDC_GPU_TCS1_CMD0_ADDR      0x1576u
#define TBJ_PDC_GPU_TCS1_CMD0_DATA      0x1577u
#define TBJ_PDC_GPU_TCS3_CONTROL        0x15d6u
#define TBJ_PDC_GPU_TCS3_CMD_EN_BANK    0x15d7u
#define TBJ_PDC_GPU_TCS3_CMD_WAIT_BANK  0x15d8u
#define TBJ_PDC_GPU_TCS3_CMD0_MSGID     0x15d9u
#define TBJ_PDC_GPU_TCS3_CMD0_ADDR      0x15dau
#define TBJ_PDC_GPU_TCS3_CMD0_DATA      0x15dbu
#define TBJ_PDC_GPU_SEQ_MEM_0           0x0000u

/* GMU firmware limits: A619 (ADRENO_6XX_GEN1) uses legacy flat CM3 image <= 32 KiB */
#define TBJ_GMU_ITCM_ADDR               0x00000000u
#define TBJ_GMU_DTCM_ADDR               0x00040000u
#define TBJ_GMU_TCM_SIZE                (16u * 1024u)
#define TBJ_GMU_LEGACY_FW_MAX           (32u * 1024u)

/* Legacy GMU OOB bits (Linux a6xx_gmu.c:390-397) */
#define TBJ_GMU_OOB_BOOT_SLUMBER_SET    (1u << 22)
#define TBJ_GMU_OOB_BOOT_SLUMBER_ACK    (1u << 30)

/* HFI queue constants (Linux drivers/gpu/drm/msm/adreno/a6xx_hfi.h) */
#define TBJ_HFI_COMMAND_QUEUE           0u
#define TBJ_HFI_RESPONSE_QUEUE          1u
#define TBJ_HFI_DEBUG_QUEUE             2u
#define TBJ_HFI_NUM_QUEUES              3u
#define TBJ_HFI_LEGACY_CMD_ID           0u
#define TBJ_HFI_LEGACY_RSP_ID           4u
#define TBJ_HFI_LEGACY_DBG_ID           5u
#define TBJ_HFI_QUEUE_WORDS             1024u   /* 4 KiB ring per queue */

#define TBJ_HFI_MSG_CMD                 0u
#define TBJ_HFI_MSG_ACK                 1u
#define TBJ_HFI_H2F_MSG_INIT            0u
#define TBJ_HFI_H2F_MSG_FW_VERSION      1u
#define TBJ_HFI_H2F_MSG_BW_TABLE        3u
#define TBJ_HFI_H2F_MSG_PERF_TABLE      4u
#define TBJ_HFI_H2F_MSG_TEST            5u
#define TBJ_HFI_F2H_MSG_ERROR           100u
#define TBJ_HFI_F2H_MSG_ACK             126u

#define TBJ_HFI_HDR(id, words, seq) \
	(((uint32_t)(id) & 0xffu) | \
	 (((uint32_t)(words) & 0xffu) << 8) | \
	 (((uint32_t)(seq) & 0xfffu) << 20))

struct tbj_hfi_qtbl_hdr {
	uint32_t version;
	uint32_t size;          /* total table size in dwords */
	uint32_t qhdr0_offset;  /* offset of first queue header in dwords */
	uint32_t qhdr_size;     /* size of one queue header in dwords */
	uint32_t num_queues;
	uint32_t active_queues;
};

struct tbj_hfi_qhdr {
	uint32_t status;
	uint32_t iova;
	uint32_t type;
	uint32_t size;          /* ring size in dwords */
	uint32_t msg_size;      /* 0 = variable */
	uint32_t dropped;
	uint32_t rx_watermark;
	uint32_t tx_watermark;
	uint32_t rx_request;
	uint32_t tx_request;
	uint32_t read_index;
	uint32_t write_index;
};

struct tbj_a619_gmu_ops {
	uint32_t (*rd32)(void *ctx, uint64_t phys);
	void (*wr32)(void *ctx, uint64_t phys, uint32_t val);
	void (*delay_us)(void *ctx, uint32_t us);
	void (*dcache_clean)(void *ctx, const void *addr, size_t len);
	void (*dcache_inv)(void *ctx, void *addr, size_t len);
	void *ctx;
};

struct tbj_a619_gmu_state {
	uint32_t fw_version;
	uint32_t hfi_seq;
	uint32_t log_iova;      /* 4K-aligned 32-bit GMU log buffer IOVA in CB1 */
	uint32_t log_pages;     /* size of log buffer in 4K pages (0 = unset) */
	uint32_t last_init_res; /* diagnostic CM3_FW_INIT_RESULT readback */
	uint32_t last_intr_info;/* diagnostic GMU2HOST_INTR_INFO readback */
	uint32_t last_pwr_st;   /* diagnostic SPTPRAC_PWR_CLK_STATUS readback */
	uint32_t last_hfi_st;   /* diagnostic HFI_CTRL_STATUS readback */
	void *hfi_virt;         /* coherent/cleaned buffer >= TBJ_A619_HFI_BUF_BYTES */
	uint32_t hfi_iova;      /* 32-bit GMU IOVA inside adreno_smmu CB1 (SID 5) */
	struct tbj_hfi_qhdr *cmd_hdr;
	struct tbj_hfi_qhdr *rsp_hdr;
	uint32_t *cmd_ring;
	uint32_t *rsp_ring;
};

#define TBJ_A619_HFI_BUF_BYTES  (16u * 1024u)

/* Encode TBJ_A619_CHIP_ID (0x06010900) into the GMU chipid register format (0x06019000). */
uint32_t tbj_a619_gmu_chipid(uint32_t chip_id);

/* Read-only snapshot of GMU init/FW/HFI/interrupt state (safe for Run #35 probe). */
void tbj_a619_gmu_probe(const struct tbj_a619_gmu_ops *ops,
    uint32_t *fw_ver, uint32_t *init_res, uint32_t *hfi_status,
    uint32_t *gmu2host, uint32_t *ao_intr, uint32_t *pwr_status);

/*
 * Load a619_gmu.bin into GMU ITCM (flat legacy CM3 vector image <= 32 KiB,
 * matching Linux gmu->legacy = true for ADRENO_6XX_GEN1 / adreno_is_a630_family).
 */
int tbj_a619_gmu_load_fw(const struct tbj_a619_gmu_ops *ops,
    const void *fw_data, size_t fw_size, uint32_t *fw_version_out);

/* Initialize HFI queue table header + cmd/rsp rings inside hfi_virt/hfi_iova. */
int tbj_a619_gmu_hfi_init(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops, void *hfi_virt, size_t hfi_bytes,
    uint32_t hfi_iova);

/* Initialize A619 RSCC + PDC sequencer tables (Linux a6xx_gmu.c:692-776). */
void tbj_a619_gmu_rpmh_init(const struct tbj_a619_gmu_ops *ops);

/* Cold-boot GMU CM3, wait for FW_INIT_RESULT, power GX/SPTPRAC, then start HFI. */
int tbj_a619_gmu_start(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops);

/* Bring GX rail online via OOB_BOOT_SLUMBER + SPTPRAC (kept active, legacy A619 order). */
int tbj_a619_gmu_gx_power_on(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops, uint32_t gx_vote_idx, uint32_t mx_vote_idx);

/* Start HFI state machine (HFI_CTRL_INIT=1) after GX/SPTPRAC is up. */
int tbj_a619_gmu_hfi_start(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops);

/* Push an HFI message to HFI_COMMAND_QUEUE and ring HOST2GMU_INTR_SET. */
int tbj_a619_gmu_hfi_send(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops, const uint32_t *msg, uint32_t words);

/* Poll F2H response queue / GMU2HOST_INTR_INFO and clear acknowledged bits. */
int tbj_a619_gmu_hfi_poll_ack(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops, uint32_t expected_hdr,
    uint32_t timeout_us, uint32_t *error_out);

#ifdef __cplusplus
}
#endif

#endif /* TBJ_A619_GMU_H */
