#include "TbjA619Power.h"
#include "TbjAdreno619Regs.h"

#include <string.h>

/* GDSC bits (Linux drivers/clk/qcom/gdsc.c) */
#define GDSC_SW_COLLAPSE        (1u << 0)
#define GDSC_HW_CONTROL         (1u << 1)
#define GDSC_PWR_ON             (1u << 31)

/* RCG2 offsets & constants (Linux 7.3.9 clk-rcg2.c / gpucc-sm6350.c) */
#define RCG_CMD_UPDATE          (1u << 0)
#define RCG_CFG_OFFSET          0x04u
/* F(200000000, P_GPLL0_OUT_MAIN_DIV=6, h=1.5 -> 2*h-1=2, 0, 0) */
#define GMU_RCG_CFG_200MHZ      ((6u << 8) | 2u)

static int
configure_gmu_rcg_200mhz(const struct tbj_a619_power_ops *ops)
{
	uint64_t cmd = TBJ_GPUCC_BASE + TBJ_GPUCC_GMU_CMD_RCGR;
	ops->wr32(ops->ctx, cmd + RCG_CFG_OFFSET, GMU_RCG_CFG_200MHZ);
	ops->wr32(ops->ctx, cmd, ops->rd32(ops->ctx, cmd) | RCG_CMD_UPDATE);
	for (uint32_t i = 0; i < 200u; i++) {
		if ((ops->rd32(ops->ctx, cmd) & RCG_CMD_UPDATE) == 0u) {
			return 0;
		}
		ops->delay_us(ops->ctx, 5u);
	}
	return -1;
}

/* Branch hwcg bit & NOC FSM status (Linux clk-branch.h:63-65, gcc-sm6350.c) */
#define CBCR_HWCG_ENABLE        (1u << 1)
#define CBCR_NOC_FSM_MASK       (7u << 28)
#define CBCR_NOC_FSM_ON         (2u << 28)

/* Fabia Alpha PLL offsets & MODE bits (Linux 7.3.9 clk-alpha-pll.c:16-34, 122-133) */
#define FABIA_MODE              0x00u
#define FABIA_L_VAL             0x04u
#define FABIA_USER_CTL          0x0cu
#define FABIA_USER_CTL_U        0x10u
#define FABIA_CONFIG_CTL        0x14u
#define FABIA_CONFIG_CTL_U      0x18u
#define FABIA_TEST_CTL          0x1cu
#define FABIA_TEST_CTL_U        0x20u
#define FABIA_STATUS            0x24u
#define FABIA_OPMODE            0x2cu
#define FABIA_FRAC              0x38u

#define FABIA_MODE_OUTCTRL      (1u << 0)
#define FABIA_MODE_RESET_N      (1u << 2)
#define FABIA_MODE_UPDATE_BYP   (1u << 23)
#define FABIA_MODE_LOCK_DET     (1u << 31)
#define FABIA_OPMODE_STANDBY    0x0u
#define FABIA_OPMODE_RUN        0x1u
#define FABIA_OUT_MASK          0x7u

/* cmd-db binary format (Linux drivers/soc/qcom/cmd-db.c) */
#define CMD_DB_MAX_SLV_ID       8u
#define CMD_DB_ENTRY_ID_LEN     8u

struct tbj_cmddb_entry {
	uint8_t id[CMD_DB_ENTRY_ID_LEN];
	uint32_t priority[2];
	uint32_t addr;
	uint16_t len;
	uint16_t offset;
};

struct tbj_cmddb_rsc_hdr {
	uint16_t slv_id;
	uint16_t header_offset;
	uint16_t data_offset;
	uint16_t cnt;
	uint16_t version;
	uint16_t reserved[3];
};

struct tbj_cmddb_hdr {
	uint32_t version;
	uint8_t magic[4];
	struct tbj_cmddb_rsc_hdr header[CMD_DB_MAX_SLV_ID];
	uint32_t checksum;
	uint32_t reserved;
};

static const uint8_t kCmdDbMagic[4] = { 0xdbu, 0x30u, 0x03u, 0x0cu };

static uint16_t
rd_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t
rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool
tbj_a619_cbcr_is_on(uint32_t cbcr_val)
{
	return (cbcr_val & TBJ_GPUCC_CBCR_CLK_OFF) == 0u;
}

uint32_t
tbj_a619_cmddb_lookup(const void *cmd_db_base, size_t cmd_db_size,
    const char *name, uint16_t *aux_len)
{
	if (aux_len != NULL) {
		*aux_len = 0;
	}
	if (cmd_db_base == NULL || name == NULL || cmd_db_size < sizeof(struct tbj_cmddb_hdr)) {
		return 0u;
	}

	const uint8_t *raw = (const uint8_t *)cmd_db_base;
	if (memcmp(raw + 4, kCmdDbMagic, sizeof(kCmdDbMagic)) != 0) {
		return 0u;
	}

	uint8_t key[CMD_DB_ENTRY_ID_LEN];
	memset(key, 0, sizeof(key));
	for (size_t i = 0; i < CMD_DB_ENTRY_ID_LEN && name[i] != '\0'; i++) {
		key[i] = (uint8_t)name[i];
	}

	const size_t data_base = sizeof(struct tbj_cmddb_hdr);
	for (size_t r = 0; r < CMD_DB_MAX_SLV_ID; r++) {
		const uint8_t *rh = raw + 8 + r * sizeof(struct tbj_cmddb_rsc_hdr);
		uint16_t slv_id = rd_le16(rh + 0);
		uint16_t hdr_off = rd_le16(rh + 2);
		uint16_t cnt = rd_le16(rh + 6);
		if (slv_id == 0u || cnt == 0u) {
			continue;
		}
		size_t ent_base = data_base + hdr_off;
		size_t ent_bytes = (size_t)cnt * sizeof(struct tbj_cmddb_entry);
		if (ent_base > cmd_db_size || ent_bytes > cmd_db_size - ent_base) {
			continue;
		}
		for (uint16_t i = 0; i < cnt; i++) {
			const uint8_t *e = raw + ent_base + (size_t)i * sizeof(struct tbj_cmddb_entry);
			if (memcmp(e, key, CMD_DB_ENTRY_ID_LEN) == 0) {
				if (aux_len != NULL) {
					*aux_len = rd_le16(e + 20);
				}
				return rd_le32(e + 16);
			}
		}
	}
	return 0u;
}

bool
tbj_a619_power_probe(const struct tbj_a619_power_ops *ops,
    const void *cmd_db_base, size_t cmd_db_size,
    struct tbj_a619_power_snapshot *out)
{
	if (ops == NULL || ops->rd32 == NULL || out == NULL) {
		return false;
	}
	memset(out, 0, sizeof(*out));

	out->gcc_ddrss_gpu_axi    = ops->rd32(ops->ctx, TBJ_GCC_BASE + TBJ_GCC_DDRSS_GPU_AXI_CBCR);
	out->gcc_gpu_cfg_ahb      = ops->rd32(ops->ctx, TBJ_GCC_BASE + TBJ_GCC_GPU_CFG_AHB_CBCR);
	out->gcc_gpu_memnoc_gfx   = ops->rd32(ops->ctx, TBJ_GCC_BASE + TBJ_GCC_GPU_MEMNOC_GFX_CBCR);
	out->gcc_gpu_snoc_dvm_gfx = ops->rd32(ops->ctx, TBJ_GCC_BASE + TBJ_GCC_GPU_SNOC_DVM_GFX_CBCR);
	out->gcc_gpu_gpll0_vote   = ops->rd32(ops->ctx, TBJ_GCC_BASE + TBJ_GCC_GPU_GPLL0_VOTE_REG);

	out->gpucc_cx_gdscr  = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GDSCR);
	out->gpucc_gx_gdscr  = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_GX_GDSCR);
	out->gpucc_cxo_aon   = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_CXO_AON_CBCR);
	out->gpucc_ahb       = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_AHB_CBCR);
	out->gpucc_cx_gmu    = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GMU_CBCR);
	out->gpucc_cxo       = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_CXO_CBCR);
	out->gpucc_gx_cxo    = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_GX_CXO_CBCR);
	out->gpucc_gx_gmu    = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_GX_GMU_CBCR);
	out->gpucc_gx_gfx3d  = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_GX_GFX3D_CBCR);

	if (cmd_db_base != NULL && cmd_db_size >= sizeof(struct tbj_cmddb_hdr)) {
		const uint8_t *raw = (const uint8_t *)cmd_db_base;
		if (memcmp(raw + 4, kCmdDbMagic, sizeof(kCmdDbMagic)) == 0) {
			out->cmd_db_valid = true;
			out->cmd_db_version = rd_le32(raw);
			out->addr_cx_lvl = tbj_a619_cmddb_lookup(cmd_db_base, cmd_db_size, "cx.lvl", NULL);
			out->addr_mx_lvl = tbj_a619_cmddb_lookup(cmd_db_base, cmd_db_size, "mx.lvl", NULL);
			out->addr_gfx_lvl = tbj_a619_cmddb_lookup(cmd_db_base, cmd_db_size, "gfx.lvl", NULL);
		}
	}
	return true;
}

static int
wait_cbcr(const struct tbj_a619_power_ops *ops, uint64_t phys, bool allow_hwcg, bool halt_delay)
{
	uint32_t v = ops->rd32(ops->ctx, phys);
	ops->wr32(ops->ctx, phys, v | TBJ_GPUCC_CBCR_ENABLE);
	if (halt_delay) {
		ops->delay_us(ops->ctx, 10u);
		return 0;
	}
	for (uint32_t i = 0; i < 200u; i++) {
		v = ops->rd32(ops->ctx, phys);
		if ((v & TBJ_GPUCC_CBCR_CLK_OFF) == 0u ||
		    (v & CBCR_NOC_FSM_MASK) == CBCR_NOC_FSM_ON) {
			return 0;
		}
		if (allow_hwcg && (v & CBCR_HWCG_ENABLE) != 0u) {
			return 0;
		}
		ops->delay_us(ops->ctx, 5u);
	}
	return -1;
}

static int
configure_fabia_pll(const struct tbj_a619_power_ops *ops, uint64_t base,
    uint32_t l_val, uint32_t frac_val)
{
	/* Verbatim clk_fabia_pll_configure() + alpha_pll_fabia_enable() (clk-alpha-pll.c:1325-1416). */
	uint32_t mode = ops->rd32(ops->ctx, base + FABIA_MODE);
	uint32_t opmode = ops->rd32(ops->ctx, base + FABIA_OPMODE);
	if ((opmode & FABIA_OPMODE_RUN) != 0u && (mode & FABIA_MODE_OUTCTRL) != 0u) {
		return 0;
	}

	ops->wr32(ops->ctx, base + FABIA_L_VAL, l_val);
	ops->wr32(ops->ctx, base + FABIA_FRAC, frac_val);
	ops->wr32(ops->ctx, base + FABIA_CONFIG_CTL, 0x20485699u);
	ops->wr32(ops->ctx, base + FABIA_CONFIG_CTL_U, 0x00002067u);
	ops->wr32(ops->ctx, base + FABIA_USER_CTL, 0x00000001u);
	ops->wr32(ops->ctx, base + FABIA_USER_CTL_U, 0x00004805u);
	ops->wr32(ops->ctx, base + FABIA_TEST_CTL, 0x40000000u);
	ops->wr32(ops->ctx, base + FABIA_TEST_CTL_U, 0x00000002u);

	mode = ops->rd32(ops->ctx, base + FABIA_MODE);
	mode |= FABIA_MODE_UPDATE_BYP;
	ops->wr32(ops->ctx, base + FABIA_MODE, mode);
	mode |= FABIA_MODE_RESET_N;
	ops->wr32(ops->ctx, base + FABIA_MODE, mode);

	/* Enable sequence: clear OUTCTRL, STANDBY, RESET_N, RUN, poll MODE.LOCK_DET. */
	mode &= ~FABIA_MODE_OUTCTRL;
	ops->wr32(ops->ctx, base + FABIA_MODE, mode);
	ops->wr32(ops->ctx, base + FABIA_OPMODE, FABIA_OPMODE_STANDBY);
	mode |= FABIA_MODE_RESET_N;
	ops->wr32(ops->ctx, base + FABIA_MODE, mode);
	ops->wr32(ops->ctx, base + FABIA_OPMODE, FABIA_OPMODE_RUN);

	for (uint32_t i = 0; i < 200u; i++) {
		if ((ops->rd32(ops->ctx, base + FABIA_MODE) & FABIA_MODE_LOCK_DET) != 0u) {
			uint32_t uctl = ops->rd32(ops->ctx, base + FABIA_USER_CTL);
			ops->wr32(ops->ctx, base + FABIA_USER_CTL, uctl | FABIA_OUT_MASK);
			ops->wr32(ops->ctx, base + FABIA_MODE,
			    ops->rd32(ops->ctx, base + FABIA_MODE) | FABIA_MODE_OUTCTRL);
			return 0;
		}
		ops->delay_us(ops->ctx, 5u);
	}
	return -2;
}

int
tbj_a619_power_enable_cx(const struct tbj_a619_power_ops *ops)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || ops->delay_us == NULL) {
		return -1;
	}

	/* 1. Vote GCC GPLL0 feeds for gpucc (both main and div). */
	uint32_t vote = ops->rd32(ops->ctx, TBJ_GCC_BASE + TBJ_GCC_GPU_GPLL0_VOTE_REG);
	ops->wr32(ops->ctx, TBJ_GCC_BASE + TBJ_GCC_GPU_GPLL0_VOTE_REG,
	    vote | TBJ_GCC_GPU_GPLL0_ENABLE_BIT | TBJ_GCC_GPU_GPLL0_DIV_ENABLE_BIT);
	ops->delay_us(ops->ctx, 10u);

	/* 2. Enable pre-CX GCC GPU branches (all carry hwcg_bit = 1 on SM6350/SM7225).
	 * Note: gcc_gpu_snoc_dvm_gfx_clk (0x45014) feeds adreno_smmu iface inside gpu_cx_gdsc,
	 * so enable it in step 3b AFTER gpu_cx_gdsc powers on. */
	if (wait_cbcr(ops, TBJ_GCC_BASE + TBJ_GCC_GPU_CFG_AHB_CBCR, true, false) != 0) {
		return -10;
	}
	if (wait_cbcr(ops, TBJ_GCC_BASE + TBJ_GCC_GPU_MEMNOC_GFX_CBCR, true, true) != 0) {
		return -11;
	}
	if (wait_cbcr(ops, TBJ_GCC_BASE + TBJ_GCC_DDRSS_GPU_AXI_CBCR, true, true) != 0) {
		return -12;
	}

	/* 3. Bring up votable GPU CX GDSC (skip GX; GMU controls GX).
	 * Per gpucc-sm6350.c, gpu_cx_gdsc sets .gds_hw_ctrl = 0x1540, so poll PWR_ON there. */
	uint32_t cx = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GDSCR);
	if ((cx & GDSC_SW_COLLAPSE) != 0u) {
		ops->wr32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GDSCR, cx & ~GDSC_SW_COLLAPSE);
		bool powered = false;
		for (uint32_t i = 0; i < 200u; i++) {
			uint32_t status = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GDS_HW_CTRL);
			if ((status & GDSC_PWR_ON) != 0u) {
				powered = true;
				break;
			}
			ops->delay_us(ops->ctx, 5u);
		}
		if (!powered) {
			return -20;
		}
	}

	/* 3b. Enable gcc_gpu_snoc_dvm_gfx_clk (0x45014, hwcg_bit=1, BRANCH_HALT) post-CX. */
	if (wait_cbcr(ops, TBJ_GCC_BASE + TBJ_GCC_GPU_SNOC_DVM_GFX_CBCR, true, false) != 0) {
		return -13;
	}

	/* 4. Configure Fabia PLL0 (506 MHz) and PLL1 (514 MHz) matching gpucc-sm6350.c. */
	if (configure_fabia_pll(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_PLL0_OFF, 0x1au, 0x5aaau) != 0) {
		return -30;
	}
	if (configure_fabia_pll(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_PLL1_OFF, 0x1au, 0xc555u) != 0) {
		return -31;
	}

	/* 4b. Switch gpu_cc_gmu_clk_src (0x1120) to 200 MHz (GPLL0_MAIN_DIV / 1.5). */
	if (configure_gmu_rcg_200mhz(ops) != 0) {
		return -32;
	}

	/* 5. Recommended sleep/wake values on gpu_cc_cx_gmu_clk (0x1098). */
	uint32_t gmu_cbcr = ops->rd32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GMU_CBCR);
	gmu_cbcr |= TBJ_GPUCC_CX_GMU_SLEEP_MASK | TBJ_GPUCC_CX_GMU_WAKE_MASK;
	ops->wr32(ops->ctx, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GMU_CBCR, gmu_cbcr);

	/* 6. Enable GPUCC CX clocks required before SMMU / GMU register access. */
	if (wait_cbcr(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_CXO_AON_CBCR, false, true) != 0 ||
	    wait_cbcr(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_AHB_CBCR, false, true) != 0 ||
	    wait_cbcr(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_CXO_CBCR, false, false) != 0 ||
	    wait_cbcr(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_GMU_CBCR, false, false) != 0 ||
	    wait_cbcr(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_CX_SNOC_DVM_CBCR, false, true) != 0 ||
	    wait_cbcr(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_CRC_AHB_CBCR, false, true) != 0 ||
	    wait_cbcr(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_ACD_CXO_CBCR, false, false) != 0 ||
	    wait_cbcr(ops, TBJ_GPUCC_BASE + TBJ_GPUCC_ACD_AHB_CBCR, false, false) != 0) {
		return -40;
	}

	return 0;
}
