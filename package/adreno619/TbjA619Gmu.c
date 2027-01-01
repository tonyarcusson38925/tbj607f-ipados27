#include "TbjA619Gmu.h"
#include "TbjAdreno619Regs.h"

#include <string.h>

#define GMU_PHYS(reg)           (TBJ_GPU_BASE + ((uint64_t)(reg) << 2))

#define GMU_HFI_READY_BIT       (1u << 0)
#define GMU_HOST2GMU_HFI_BIT    (1u << 0)
#define GMU_GMU2HOST_HFI_BIT    (1u << 0)
#define GMU_GMU2HOST_CM3_FAULT  (1u << 23)
#define GMU_RSCC_WAKE_REQ       (1u << 1)
#define GMU_RSCC_WAKE_ACK       (1u << 1)

/* RPMH_CTRL bits: 0 (IF_EN), 4 (LLC), 8 (DDR), 9 (MX), 10 (CX), 11 (GFX) -> 0x0f11 */
#define GMU_RPMH_ENABLE_ALL     0x00000f11u

/* SPTPRAC_PWR_CLK_STATUS: BIT(3)=GDSC_POWER_ON, BIT(4)=SP_CLOCK_OFF(0), BIT(5)=GMU_UP */
#define GMU_SPTPRAC_ON_MASK     0x00000038u
#define GMU_SPTPRAC_ON_VAL      0x00000028u
#define GMU_SPTPRAC_PWR_ENABLE  0x00778000u

/* Legacy CM3 vector check (initial SP in DTCM 0x40000..0x44000, odd reset handler) */

static inline void
gmu_mb(void)
{
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#else
	__sync_synchronize();
#endif
}

static uint32_t
gmu_rd(const struct tbj_a619_gmu_ops *ops, uint32_t reg)
{
	return ops->rd32(ops->ctx, GMU_PHYS(reg));
}

static void
gmu_wr(const struct tbj_a619_gmu_ops *ops, uint32_t reg, uint32_t val)
{
	ops->wr32(ops->ctx, GMU_PHYS(reg), val);
}

static uint32_t
rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void
gmu_write_bulk(const struct tbj_a619_gmu_ops *ops, uint32_t reg,
    const uint8_t *data, size_t bytes)
{
	size_t words = bytes / 4u;
	for (size_t i = 0; i < words; i++) {
		gmu_wr(ops, reg + (uint32_t)i, rd_le32(data + i * 4u));
	}
}

uint32_t
tbj_a619_gmu_chipid(uint32_t chip_id)
{
	uint32_t out = chip_id & 0xffff0000u;
	out |= (chip_id << 4) & 0x0000f000u;
	out |= (chip_id << 8) & 0x00000f00u;
	return out;
}

void
tbj_a619_gmu_probe(const struct tbj_a619_gmu_ops *ops,
    uint32_t *fw_ver, uint32_t *init_res, uint32_t *hfi_status,
    uint32_t *gmu2host, uint32_t *ao_intr, uint32_t *pwr_status)
{
	if (ops == NULL || ops->rd32 == NULL) {
		return;
	}
	if (fw_ver != NULL)     { *fw_ver     = gmu_rd(ops, TBJ_GMU_CORE_FW_VERSION); }
	if (init_res != NULL)   { *init_res   = gmu_rd(ops, TBJ_GMU_CM3_FW_INIT_RESULT); }
	if (hfi_status != NULL) { *hfi_status = gmu_rd(ops, TBJ_GMU_HFI_CTRL_STATUS); }
	if (gmu2host != NULL)   { *gmu2host   = gmu_rd(ops, TBJ_GMU_GMU2HOST_INTR_INFO); }
	if (ao_intr != NULL)    { *ao_intr    = gmu_rd(ops, TBJ_GMU_AO_HOST_INTR_STATUS); }
	if (pwr_status != NULL) { *pwr_status = gmu_rd(ops, TBJ_GMU_SPTPRAC_PWR_CLK_STATUS); }
}

int
tbj_a619_gmu_load_fw(const struct tbj_a619_gmu_ops *ops,
    const void *fw_data, size_t fw_size, uint32_t *fw_version_out)
{
	if (ops == NULL || ops->wr32 == NULL || ops->rd32 == NULL ||
	    fw_data == NULL || fw_size < 16u || fw_size > TBJ_GMU_LEGACY_FW_MAX ||
	    (fw_size & 3u) != 0u) {
		return -1;
	}

	const uint8_t *base = (const uint8_t *)fw_data;
	uint32_t initial_sp = rd_le32(base + 0u);
	uint32_t reset_vec  = rd_le32(base + 4u);
	/* Validate flat legacy CM3 vector table (matches real a619_gmu.bin: SP=0x43f80, rst=0x9). */
	if (initial_sp < TBJ_GMU_DTCM_ADDR ||
	    initial_sp > TBJ_GMU_DTCM_ADDR + TBJ_GMU_TCM_SIZE ||
	    (reset_vec & 1u) == 0u || reset_vec >= fw_size) {
		return -2;
	}

	/* Linux a6xx_gmu.c:905: legacy bulk copy straight into CM3_ITCM_START. */
	gmu_write_bulk(ops, TBJ_GMU_CM3_ITCM_START, base, fw_size);
	gmu_mb();
	if (fw_version_out != NULL) {
		*fw_version_out = gmu_rd(ops, TBJ_GMU_CORE_FW_VERSION);
	}
	return 0;
}

int
tbj_a619_gmu_hfi_init(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops, void *hfi_virt, size_t hfi_bytes,
    uint32_t hfi_iova)
{
	if (st == NULL || hfi_virt == NULL || hfi_bytes < TBJ_A619_HFI_BUF_BYTES ||
	    (hfi_iova & 0xfffu) != 0u) {
		return -1;
	}
	memset(st, 0, sizeof(*st));
	memset(hfi_virt, 0, TBJ_A619_HFI_BUF_BYTES);

	uint8_t *buf = (uint8_t *)hfi_virt;
	struct tbj_hfi_qtbl_hdr *tbl = (struct tbj_hfi_qtbl_hdr *)buf;
	struct tbj_hfi_qhdr *qhdrs = (struct tbj_hfi_qhdr *)(buf + sizeof(*tbl));
	/* Ring data starts at offset 4096 (cmd), 8192 (rsp), 12288 (dbg). */
	const uint32_t cmd_off = 4096u;
	const uint32_t rsp_off = 8192u;
	const uint32_t dbg_off = 12288u;

	/*
	 * Linux a6xx_hfi.c:1074 stores the queue-table size in bytes,
	 * not dwords; qhdr offsets remain dwords.
	 */
	tbl->version = 0u;
	tbl->size = (uint32_t)(sizeof(*tbl) + TBJ_HFI_NUM_QUEUES * sizeof(struct tbj_hfi_qhdr));
	tbl->qhdr0_offset = (uint32_t)(sizeof(*tbl) >> 2);
	tbl->qhdr_size = (uint32_t)(sizeof(struct tbj_hfi_qhdr) >> 2);
	tbl->num_queues = TBJ_HFI_NUM_QUEUES;
	tbl->active_queues = TBJ_HFI_NUM_QUEUES;

	/* Command queue (H2F): legacy GMU ID 0. */
	qhdrs[TBJ_HFI_COMMAND_QUEUE].status = 1u;
	qhdrs[TBJ_HFI_COMMAND_QUEUE].iova = hfi_iova + cmd_off;
	qhdrs[TBJ_HFI_COMMAND_QUEUE].type = (10u << 8) | TBJ_HFI_LEGACY_CMD_ID;
	qhdrs[TBJ_HFI_COMMAND_QUEUE].size = TBJ_HFI_QUEUE_WORDS;
	qhdrs[TBJ_HFI_COMMAND_QUEUE].msg_size = 0u;
	qhdrs[TBJ_HFI_COMMAND_QUEUE].rx_watermark = 1u;
	qhdrs[TBJ_HFI_COMMAND_QUEUE].tx_watermark = 1u;
	qhdrs[TBJ_HFI_COMMAND_QUEUE].rx_request = 1u;
	qhdrs[TBJ_HFI_COMMAND_QUEUE].tx_request = 0u;

	/* Response queue (F2H): legacy GMU ID 4. */
	qhdrs[TBJ_HFI_RESPONSE_QUEUE].status = 1u;
	qhdrs[TBJ_HFI_RESPONSE_QUEUE].iova = hfi_iova + rsp_off;
	qhdrs[TBJ_HFI_RESPONSE_QUEUE].type = (10u << 8) | TBJ_HFI_LEGACY_RSP_ID;
	qhdrs[TBJ_HFI_RESPONSE_QUEUE].size = TBJ_HFI_QUEUE_WORDS;
	qhdrs[TBJ_HFI_RESPONSE_QUEUE].msg_size = 0u;
	qhdrs[TBJ_HFI_RESPONSE_QUEUE].rx_watermark = 1u;
	qhdrs[TBJ_HFI_RESPONSE_QUEUE].tx_watermark = 1u;
	qhdrs[TBJ_HFI_RESPONSE_QUEUE].rx_request = 1u;
	qhdrs[TBJ_HFI_RESPONSE_QUEUE].tx_request = 0u;

	/* Debug queue: legacy GMU ID 5 (required by a6xx_hfi_send_gmu_init). */
	qhdrs[TBJ_HFI_DEBUG_QUEUE].status = 1u;
	qhdrs[TBJ_HFI_DEBUG_QUEUE].iova = hfi_iova + dbg_off;
	qhdrs[TBJ_HFI_DEBUG_QUEUE].type = (10u << 8) | TBJ_HFI_LEGACY_DBG_ID;
	qhdrs[TBJ_HFI_DEBUG_QUEUE].size = TBJ_HFI_QUEUE_WORDS;
	qhdrs[TBJ_HFI_DEBUG_QUEUE].msg_size = 0u;
	qhdrs[TBJ_HFI_DEBUG_QUEUE].rx_watermark = 1u;
	qhdrs[TBJ_HFI_DEBUG_QUEUE].tx_watermark = 1u;
	qhdrs[TBJ_HFI_DEBUG_QUEUE].rx_request = 1u;
	qhdrs[TBJ_HFI_DEBUG_QUEUE].tx_request = 0u;

	st->hfi_virt = hfi_virt;
	st->hfi_iova = hfi_iova;
	st->cmd_hdr = &qhdrs[TBJ_HFI_COMMAND_QUEUE];
	st->rsp_hdr = &qhdrs[TBJ_HFI_RESPONSE_QUEUE];
	st->cmd_ring = (uint32_t *)(buf + cmd_off);
	st->rsp_ring = (uint32_t *)(buf + rsp_off);
	st->hfi_seq = 1u;

	if (ops != NULL && ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, hfi_virt, TBJ_A619_HFI_BUF_BYTES);
	}
	gmu_mb();
	return 0;
}

static void
rscc_wr(const struct tbj_a619_gmu_ops *ops, uint32_t reg, uint32_t val)
{
	ops->wr32(ops->ctx, TBJ_GMU_RSCC_BASE + ((uint64_t)reg << 2), val);
}

static uint32_t
rscc_rd(const struct tbj_a619_gmu_ops *ops, uint32_t reg)
{
	return ops->rd32(ops->ctx, TBJ_GMU_RSCC_BASE + ((uint64_t)reg << 2));
}

static void
pdc_wr(const struct tbj_a619_gmu_ops *ops, uint32_t reg, uint32_t val)
{
	ops->wr32(ops->ctx, TBJ_GMU_PDC_BASE + ((uint64_t)reg << 2), val);
}

static void
pdc_seq_wr(const struct tbj_a619_gmu_ops *ops, uint32_t reg, uint32_t val)
{
	ops->wr32(ops->ctx, TBJ_GMU_PDC_SEQ_BASE + ((uint64_t)reg << 2), val);
}

void
tbj_a619_gmu_rpmh_init(const struct tbj_a619_gmu_ops *ops)
{
	if (ops == NULL || ops->wr32 == NULL) {
		return;
	}
	/* Verbatim A619 path from Linux a6xx_gmu.c:692-776 (pdc_address_offset=0x300a0). */
	rscc_wr(ops, TBJ_RSCC_STATUS0_DRV0, (1u << 24));
	rscc_wr(ops, TBJ_RSCC_PDC_SLAVE_ID_DRV0, 1u);
	rscc_wr(ops, TBJ_RSCC_HIDDEN_TCS_CMD0_DATA, 0u);
	rscc_wr(ops, TBJ_RSCC_HIDDEN_TCS_CMD0_ADDR, 0u);
	rscc_wr(ops, TBJ_RSCC_HIDDEN_TCS_CMD0_DATA + 2u, 0u);
	rscc_wr(ops, TBJ_RSCC_HIDDEN_TCS_CMD0_ADDR + 2u, 0u);
	rscc_wr(ops, TBJ_RSCC_HIDDEN_TCS_CMD0_DATA + 4u, 0x80000000u);
	rscc_wr(ops, TBJ_RSCC_HIDDEN_TCS_CMD0_ADDR + 4u, 0u);
	rscc_wr(ops, TBJ_RSCC_OVERRIDE_START_ADDR, 0u);
	rscc_wr(ops, TBJ_RSCC_PDC_SEQ_START_ADDR, 0x4520u);
	rscc_wr(ops, TBJ_RSCC_PDC_MATCH_VALUE_LO, 0x4510u);
	rscc_wr(ops, TBJ_RSCC_PDC_MATCH_VALUE_HI, 0x4514u);

	/* RSC sequencer uCode for sleep/wake (A619 / non-A650). */
	rscc_wr(ops, TBJ_RSCC_SEQ_MEM_0_DRV0 + 0u, 0xa7a506a0u);
	rscc_wr(ops, TBJ_RSCC_SEQ_MEM_0_DRV0 + 1u, 0xa1e6a6e7u);
	rscc_wr(ops, TBJ_RSCC_SEQ_MEM_0_DRV0 + 2u, 0xa2e081e1u);
	rscc_wr(ops, TBJ_RSCC_SEQ_MEM_0_DRV0 + 3u, 0xe9a982e2u);
	rscc_wr(ops, TBJ_RSCC_SEQ_MEM_0_DRV0 + 4u, 0x0020e8a8u);

	/* PDC sequencer uCode. */
	pdc_seq_wr(ops, TBJ_PDC_GPU_SEQ_MEM_0 + 0u, 0xfebea1e1u);
	pdc_seq_wr(ops, TBJ_PDC_GPU_SEQ_MEM_0 + 1u, 0xa5a4a3a2u);
	pdc_seq_wr(ops, TBJ_PDC_GPU_SEQ_MEM_0 + 2u, 0x8382a6e0u);
	pdc_seq_wr(ops, TBJ_PDC_GPU_SEQ_MEM_0 + 3u, 0xbce3e284u);
	pdc_seq_wr(ops, TBJ_PDC_GPU_SEQ_MEM_0 + 4u, 0x002081fcu);

	/* TCS1 (sleep) */
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD_EN_BANK, 7u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD_WAIT_BANK, 0u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CONTROL, 0u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD0_MSGID, 0x10108u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD0_ADDR, 0x30010u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD0_DATA, 1u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD0_MSGID + 4u, 0x10108u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD0_ADDR + 4u, 0x30000u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD0_DATA + 4u, 0x0u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD0_MSGID + 8u, 0x10108u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD0_ADDR + 8u, 0x300a0u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS1_CMD0_DATA + 8u, 0x0u);

	/* TCS3 (wake) */
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD_EN_BANK, 7u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD_WAIT_BANK, 0u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CONTROL, 0u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD0_MSGID, 0x10108u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD0_ADDR, 0x30010u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD0_DATA, 2u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD0_MSGID + 4u, 0x10108u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD0_ADDR + 4u, 0x30000u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD0_DATA + 4u, 0x2u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD0_MSGID + 8u, 0x10108u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD0_ADDR + 8u, 0x300a0u);
	pdc_wr(ops, TBJ_PDC_GPU_TCS3_CMD0_DATA + 8u, 0x3u);

	pdc_wr(ops, TBJ_PDC_GPU_SEQ_START_ADDR, 0u);
	pdc_wr(ops, TBJ_PDC_GPU_ENABLE_PDC, 0x80000001u);
	gmu_mb();
}

int
tbj_a619_gmu_start(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops)
{
	if (st == NULL || ops == NULL || ops->rd32 == NULL ||
	    ops->wr32 == NULL || ops->delay_us == NULL || st->hfi_virt == NULL) {
		return -1;
	}

	/* Enable TCM retention (a6xx_gmu.c:951). */
	gmu_wr(ops, TBJ_GMU_GENERAL_7, 1u);

	/* Release AHB fence.
	 * Per Linux a6xx_gmu.c:612, a6xx_rpmh_start() returns 0 immediately on
	 * cold boot (GMU_STATUS_PDC_SLEEP is only set by a6xx_rpmh_stop()). */
	gmu_wr(ops, TBJ_GMU_AO_AHB_FENCE_CTRL, 0u);
	(void)rscc_rd(ops, TBJ_RSCC_SEQ_BUSY_DRV0);

	/* Configure CM3 boot + HFI table address + A6xx AHB fence range + chip ID + log buf. */
	gmu_wr(ops, TBJ_GMU_CM3_FW_INIT_RESULT, 0u);
	gmu_wr(ops, TBJ_GMU_CM3_BOOT_CONFIG, 0x02u);
	gmu_wr(ops, TBJ_GMU_HFI_QTBL_ADDR, st->hfi_iova);
	gmu_wr(ops, TBJ_GMU_HFI_QTBL_INFO, 1u);
	gmu_wr(ops, TBJ_GMU_AHB_FENCE_RANGE_0, (1u << 31) | (0xau << 18) | 0xa0u);
	gmu_wr(ops, TBJ_GMU_CM3_CFG, 0x4052u);
	gmu_wr(ops, TBJ_GMU_HFI_SFR_ADDR, tbj_a619_gmu_chipid(TBJ_A619_CHIP_ID));
	if (st->log_iova != 0u && st->log_pages > 0u) {
		gmu_wr(ops, TBJ_GMU_PWR_COL_CP_MSG,
		    (st->log_iova & 0xfffff000u) | ((st->log_pages - 1u) & 0xffu));
	}
	gmu_wr(ops, TBJ_GMU_AO_HOST_INTR_CLR, ~0u);
	gmu_wr(ops, TBJ_GMU_GMU2HOST_INTR_CLR, ~0u);

	/* Bus/cache setup + idle ctrl + RPMH enable (a6xx_gmu_power_config). */
	gmu_wr(ops, TBJ_GMU_SYS_BUS_CONFIG, 0x1u);
	gmu_wr(ops, TBJ_GMU_ICACHE_CONFIG, 0x1u);
	gmu_wr(ops, TBJ_GMU_DCACHE_CONFIG, 0x1u);
	gmu_wr(ops, TBJ_GMU_PWR_COL_INTER_FRAME, 0x9c40400u);
	gmu_wr(ops, TBJ_GMU_RPMH_CTRL, GMU_RPMH_ENABLE_ALL);
	gmu_mb();

	/* Select init sentinel per Linux a6xx_gmu.c:298-305. */
	uint32_t dtcm_ver = gmu_rd(ops, TBJ_GMU_CM3_DTCM_START + 0xff8u);
	uint32_t init_mask = (dtcm_ver <= 0x20010004u) ? 0xffffffffu : 0x1ffu;
	uint32_t init_val  = (dtcm_ver <= 0x20010004u) ? 0xbabefaceu : 0x100u;

	/* Assert reset, clear CP_RESP (a6xx_gmu.c:317), then release reset. */
	gmu_wr(ops, TBJ_GMU_CM3_SYSRESET, 1u);
	gmu_wr(ops, TBJ_GMU_PWR_COL_CP_RESP, 0u);
	gmu_mb();
	gmu_wr(ops, TBJ_GMU_CM3_SYSRESET, 0u);
	bool init_ok = false;
	uint32_t init_res = 0u;
	for (uint32_t i = 0; i < 1000u; i++) {
		init_res = gmu_rd(ops, TBJ_GMU_CM3_FW_INIT_RESULT);
		if ((init_res & init_mask) == init_val || (init_res & 0x1ffu) == 0x100u) {
			init_ok = true;
			break;
		}
		ops->delay_us(ops->ctx, 100u);
	}
	st->last_init_res = init_res;
	st->last_intr_info = gmu_rd(ops, TBJ_GMU_GMU2HOST_INTR_INFO);
	if (!init_ok) {
		return -11;
	}
	st->fw_version = gmu_rd(ops, TBJ_GMU_CORE_FW_VERSION);
	return 0;
}

int
tbj_a619_gmu_hfi_start(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops)
{
	if (st == NULL || ops == NULL || ops->rd32 == NULL ||
	    ops->wr32 == NULL || ops->delay_us == NULL) {
		return -1;
	}
	gmu_wr(ops, TBJ_GMU_HFI_CTRL_INIT, 1u);
	uint32_t hs = 0u;
	for (uint32_t i = 0; i < 500u; i++) {
		hs = gmu_rd(ops, TBJ_GMU_HFI_CTRL_STATUS);
		if ((hs & GMU_HFI_READY_BIT) != 0u) {
			st->last_hfi_st = hs;
			st->fw_version = gmu_rd(ops, TBJ_GMU_CORE_FW_VERSION);
			return 0;
		}
		ops->delay_us(ops->ctx, 100u);
	}
	st->last_hfi_st = hs;
	return -12;
}

int
tbj_a619_gmu_hfi_send(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops, const uint32_t *msg, uint32_t words)
{
	if (st == NULL || ops == NULL || msg == NULL || words == 0u ||
	    words >= TBJ_HFI_QUEUE_WORDS || st->cmd_hdr == NULL || st->cmd_ring == NULL) {
		return -1;
	}
	if (ops->dcache_inv != NULL) {
		ops->dcache_inv(ops->ctx, st->cmd_hdr, sizeof(*st->cmd_hdr));
	}
	uint32_t ridx = st->cmd_hdr->read_index;
	uint32_t widx = st->cmd_hdr->write_index;
	uint32_t free_words = (ridx > widx) ? (ridx - widx - 1u)
	                                    : (TBJ_HFI_QUEUE_WORDS - widx + ridx - 1u);
	if (free_words < words) {
		return -2;
	}
	for (uint32_t i = 0; i < words; i++) {
		st->cmd_ring[widx] = msg[i];
		widx = (widx + 1u) % TBJ_HFI_QUEUE_WORDS;
	}
	st->cmd_hdr->write_index = widx;
	if (ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, st->cmd_ring, TBJ_HFI_QUEUE_WORDS * sizeof(uint32_t));
		ops->dcache_clean(ops->ctx, st->cmd_hdr, sizeof(*st->cmd_hdr));
	}
	gmu_mb();
	gmu_wr(ops, TBJ_GMU_HOST2GMU_INTR_SET, GMU_HOST2GMU_HFI_BIT);
	return 0;
}

int
tbj_a619_gmu_hfi_poll_ack(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops, uint32_t expected_hdr,
    uint32_t timeout_us, uint32_t *error_out)
{
	if (st == NULL || ops == NULL || st->rsp_hdr == NULL || st->rsp_ring == NULL) {
		return -1;
	}
	if (error_out != NULL) {
		*error_out = 0u;
	}
	uint32_t waited = 0u;
	while (waited <= timeout_us) {
		uint32_t info = gmu_rd(ops, TBJ_GMU_GMU2HOST_INTR_INFO);
		if ((info & GMU_GMU2HOST_CM3_FAULT) != 0u) {
			gmu_wr(ops, TBJ_GMU_GMU2HOST_INTR_CLR, info);
			return -20;
		}
		if ((info & GMU_GMU2HOST_HFI_BIT) != 0u) {
			gmu_wr(ops, TBJ_GMU_GMU2HOST_INTR_CLR, GMU_GMU2HOST_HFI_BIT);
		}
		if (ops->dcache_inv != NULL) {
			ops->dcache_inv(ops->ctx, st->rsp_hdr, sizeof(*st->rsp_hdr));
			ops->dcache_inv(ops->ctx, st->rsp_ring, TBJ_HFI_QUEUE_WORDS * sizeof(uint32_t));
		}
		uint32_t ridx = st->rsp_hdr->read_index;
		uint32_t widx = st->rsp_hdr->write_index;
		while (ridx != widx) {
			uint32_t hdr = st->rsp_ring[ridx];
			uint32_t sz = (hdr >> 8) & 0xffu;
			uint32_t id = hdr & 0xffu;
			if (sz == 0u || sz >= TBJ_HFI_QUEUE_WORDS) {
				return -21;
			}
			uint32_t ret_hdr = st->rsp_ring[(ridx + 1u) % TBJ_HFI_QUEUE_WORDS];
			uint32_t err = (sz >= 3u) ? st->rsp_ring[(ridx + 2u) % TBJ_HFI_QUEUE_WORDS] : 0u;
			ridx = (ridx + sz) % TBJ_HFI_QUEUE_WORDS;
			st->rsp_hdr->read_index = ridx;
			if (ops->dcache_clean != NULL) {
				ops->dcache_clean(ops->ctx, st->rsp_hdr, sizeof(*st->rsp_hdr));
			}
			if (id == TBJ_HFI_F2H_MSG_ERROR) {
				if (error_out != NULL) {
					*error_out = ret_hdr;
				}
				return -22;
			}
			/* Match seqnum per Linux a6xx_hfi.c:189 (ret_header[31:20]). */
			if (id == TBJ_HFI_F2H_MSG_ACK &&
			    ((ret_hdr >> 20) & 0xfffu) == ((expected_hdr >> 20) & 0xfffu)) {
				if (error_out != NULL) {
					*error_out = err;
				}
				return (err == 0u) ? 0 : -23;
			}
		}
		ops->delay_us(ops->ctx, 50u);
		waited += 50u;
	}
	return -24;
}

int
tbj_a619_gmu_gx_power_on(struct tbj_a619_gmu_state *st,
    const struct tbj_a619_gmu_ops *ops, uint32_t gx_vote_idx, uint32_t mx_vote_idx)
{
	if (st == NULL || ops == NULL) {
		return -1;
	}

	/* Legacy A619 path (Linux a6xx_gmu.c:1049-1056):
	 * gfx_rail_on via BOOT_SLUMBER OOB, then manual SPTPRAC enable.
	 * Keep OOB_BOOT_SLUMBER asserted while GPU stays active. */
	gmu_wr(ops, TBJ_GMU_BOOT_SLUMBER_OPTION, 0u);
	gmu_wr(ops, TBJ_GMU_GX_VOTE_IDX, gx_vote_idx & 0xffu);
	gmu_wr(ops, TBJ_GMU_MX_VOTE_IDX, mx_vote_idx & 0xffu);
	gmu_wr(ops, TBJ_GMU_PWR_COL_KEEPALIVE, 1u);
	gmu_mb();

	gmu_wr(ops, TBJ_GMU_HOST2GMU_INTR_SET, TBJ_GMU_OOB_BOOT_SLUMBER_SET);
	bool oob_ok = false;
	uint32_t info = 0u;
	for (uint32_t i = 0; i < 400u; i++) {
		info = gmu_rd(ops, TBJ_GMU_GMU2HOST_INTR_INFO);
		if ((info & TBJ_GMU_OOB_BOOT_SLUMBER_ACK) != 0u) {
			gmu_wr(ops, TBJ_GMU_GMU2HOST_INTR_CLR, TBJ_GMU_OOB_BOOT_SLUMBER_ACK);
			oob_ok = true;
			break;
		}
		ops->delay_us(ops->ctx, 50u);
	}
	st->last_intr_info = info;
	if (!oob_ok) {
		return -29;
	}

	gmu_wr(ops, TBJ_GMU_GX_SPTPRAC_PWR_CTRL, GMU_SPTPRAC_PWR_ENABLE);
	gmu_mb();
	/* Poll (pwr & 0x38) == 0x28: GDSC_POWER_ON | GMU_UP, SP_CLOCK_OFF cleared. */
	uint32_t pwr = 0u;
	for (uint32_t i = 0; i < 400u; i++) {
		pwr = gmu_rd(ops, TBJ_GMU_SPTPRAC_PWR_CLK_STATUS);
		if ((pwr & GMU_SPTPRAC_ON_MASK) == GMU_SPTPRAC_ON_VAL) {
			st->last_pwr_st = pwr;
			return 0;
		}
		ops->delay_us(ops->ctx, 50u);
	}
	st->last_pwr_st = pwr;
	return -30;
}
