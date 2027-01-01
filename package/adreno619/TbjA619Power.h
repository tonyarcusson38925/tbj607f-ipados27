#ifndef TBJ_A619_POWER_H
#define TBJ_A619_POWER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Callback-driven power/clock and read-only cmd-db probe for SM7225 / Adreno 619.
 * Safe default: tbj_a619_power_probe() is strictly read-only.
 */
struct tbj_a619_power_ops {
	uint32_t (*rd32)(void *ctx, uint64_t phys);
	void (*wr32)(void *ctx, uint64_t phys, uint32_t val);
	void (*delay_us)(void *ctx, uint32_t us);
	void (*log)(void *ctx, const char *msg);
	void *ctx;
};

struct tbj_a619_power_snapshot {
	/* GCC GPU branches (relative to TBJ_GCC_BASE) */
	uint32_t gcc_ddrss_gpu_axi;
	uint32_t gcc_gpu_cfg_ahb;
	uint32_t gcc_gpu_memnoc_gfx;
	uint32_t gcc_gpu_snoc_dvm_gfx;
	uint32_t gcc_gpu_gpll0_vote;

	/* GPUCC GDSCs & CBCRs (relative to TBJ_GPUCC_BASE) */
	uint32_t gpucc_cx_gdscr;
	uint32_t gpucc_gx_gdscr;
	uint32_t gpucc_cxo_aon;
	uint32_t gpucc_ahb;
	uint32_t gpucc_cx_gmu;
	uint32_t gpucc_cxo;
	uint32_t gpucc_gx_cxo;
	uint32_t gpucc_gx_gmu;
	uint32_t gpucc_gx_gfx3d;

	/* cmd_db@0x80860000 lookup results (0 = missing / invalid magic) */
	bool cmd_db_valid;
	uint32_t cmd_db_version;
	uint32_t addr_cx_lvl;
	uint32_t addr_mx_lvl;
	uint32_t addr_gfx_lvl;
};

/* Strictly read-only hardware handoff snapshot (safe for Run #35 probe). */
bool tbj_a619_power_probe(const struct tbj_a619_power_ops *ops,
    const void *cmd_db_base, size_t cmd_db_size,
    struct tbj_a619_power_snapshot *out);

/* Read-only cmd-db resource address lookup (e.g. "cx.lvl", "mx.lvl", "gfx.lvl"). */
uint32_t tbj_a619_cmddb_lookup(const void *cmd_db_base, size_t cmd_db_size,
    const char *name, uint16_t *aux_len);

/*
 * Enable GCC + GPUCC CX clocks, Fabia PLL0/PLL1, and votable CX GDSC.
 * Leaves GX GDSC to GMU/OOB handshake (matches gpucc-sm6350.c).
 * Caller must confirm CX rail corner is valid before calling on live silicon.
 */
int tbj_a619_power_enable_cx(const struct tbj_a619_power_ops *ops);

/* Read-only check whether a CBCR reports CLK_OFF == 0. */
bool tbj_a619_cbcr_is_on(uint32_t cbcr_val);

#ifdef __cplusplus
}
#endif

#endif /* TBJ_A619_POWER_H */
