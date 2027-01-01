#include "TbjA619Cp.h"
#include "TbjAdreno619Regs.h"

#include <string.h>

#define GPU_PHYS(reg)           (TBJ_GPU_BASE + ((uint64_t)(reg) << 2))
#define CP_TYPE7_PKT            0x70000000u

/* BUFSZ = log2(32768 / 8) = 12, BLKSZ = log2(32 / 8) = 2 -> 12 | (2 << 8) */
#define A6XX_RB_CNTL_DEFAULT    (12u | (2u << 8))

/* RBBM_STATUS bit 31 = GPU busy */
#define A6XX_CP_SQE_CNTL_ENABLE (1u << 0)

static inline void
cp_mb(void)
{
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#else
	__sync_synchronize();
#endif
}

static uint32_t
cp_rd(const struct tbj_a619_cp_ops *ops, uint32_t reg)
{
	return ops->rd32(ops->ctx, GPU_PHYS(reg));
}

static void
cp_wr(const struct tbj_a619_cp_ops *ops, uint32_t reg, uint32_t val)
{
	ops->wr32(ops->ctx, GPU_PHYS(reg), val);
}

uint32_t
tbj_a619_pm4_parity(uint32_t val)
{
	uint32_t x = val ^ (val >> 4) ^ (val >> 8) ^ (val >> 12) ^
	    (val >> 16) ^ (val >> 20) ^ (val >> 24) ^ (val >> 28);
	return (0x9669u >> (x & 0xfu)) & 1u;
}

uint32_t
tbj_a619_pm4_pkt7(uint8_t opcode, uint16_t count)
{
	return CP_TYPE7_PKT |
	       ((uint32_t)count & 0x3fffu) |
	       (tbj_a619_pm4_parity(count) << 15) |
	       (((uint32_t)opcode & 0x7fu) << 16) |
	       (tbj_a619_pm4_parity(opcode) << 23);
}

uint64_t
tbj_a619_cp_read_ao_counter(const struct tbj_a619_cp_ops *ops)
{
	if (ops == NULL || ops->rd32 == NULL) {
		return 0u;
	}
	for (uint32_t i = 0; i < 4u; i++) {
		uint32_t hi1 = cp_rd(ops, TBJ_CP_ALWAYS_ON_COUNTER_HI);
		uint32_t lo  = cp_rd(ops, TBJ_CP_ALWAYS_ON_COUNTER_LO);
		uint32_t hi2 = cp_rd(ops, TBJ_CP_ALWAYS_ON_COUNTER_HI);
		if (hi1 == hi2) {
			return ((uint64_t)hi1 << 32) | (uint64_t)lo;
		}
	}
	return 0u;
}

static void
rb_emit(struct tbj_a619_cp_state *st, uint32_t word)
{
	st->rb_virt[st->wptr] = word;
	st->wptr = (st->wptr + 1u) & (TBJ_A619_RB_DWORDS - 1u);
}

void
tbj_a619_cp_hw_init_a619(const struct tbj_a619_cp_ops *ops)
{
	if (ops == NULL || ops->wr32 == NULL) {
		return;
	}
	/* Linux a6xx_gpu.c:1210-1420 (A619 = ADRENO_6XX_GEN1, non-A610 family). */
	cp_wr(ops, 0xf803u, 0u);          /* RBBM_SECVID_TSB_CNTL */
	cp_wr(ops, 0xf800u, 0u);          /* RBBM_SECVID_TSB_TRUSTED_BASE_LO */
	cp_wr(ops, 0xf801u, 0u);          /* RBBM_SECVID_TSB_TRUSTED_BASE_HI */
	cp_wr(ops, 0xf802u, 0u);          /* RBBM_SECVID_TSB_TRUSTED_SIZE */

	/* 64-bit addressing mode across all blocks. */
	static const uint32_t addr_mode_regs[] = {
		0x0842u, 0x0c01u, 0x8601u, 0x8e05u, 0x9e01u, 0xbe05u,
		0xa601u, 0x9601u, 0x0e00u, 0xae01u, 0xb601u, 0xf810u,
	};
	for (size_t i = 0; i < sizeof(addr_mode_regs) / sizeof(addr_mode_regs[0]); i++) {
		cp_wr(ops, addr_mode_regs[i], 1u);
	}

	cp_wr(ops, 0x0010u, 0x3u);        /* RBBM_VBIF_CLIENT_QOS_CNTL */
	cp_wr(ops, 0x050bu, 0xffffffffu); /* RBBM_PERFCTR_GPU_BUSY_MASKED */

	/* UCHE trap base (Linux a6xx_gpu.c:1274-1276, uche_trap_base for A619). */
	cp_wr(ops, 0x0e05u, 0xffffffc0u); /* UCHE_WRITE_RANGE_MAX_LO */
	cp_wr(ops, 0x0e06u, 0x0001ffffu);
	cp_wr(ops, 0x0e07u, 0xfffff000u); /* UCHE_WRITE_THRU_BASE_LO */
	cp_wr(ops, 0x0e08u, 0x0001ffffu);
	cp_wr(ops, 0x0e09u, 0xfffff000u); /* UCHE_TRAP_BASE_LO */
	cp_wr(ops, 0x0e0au, 0x0001ffffu);

	/* GMEM 512 KiB @ [0x100000, 0x17ffff]. */
	cp_wr(ops, 0x0e0bu, 0x00100000u); /* UCHE_GMEM_RANGE_MIN_LO */
	cp_wr(ops, 0x0e0cu, 0x0u);
	cp_wr(ops, 0x0e0du, 0x0017ffffu); /* UCHE_GMEM_RANGE_MAX_LO */
	cp_wr(ops, 0x0e0eu, 0x0u);
	cp_wr(ops, 0x0e18u, 0x804u);      /* UCHE_FILTER_CNTL */
	cp_wr(ops, 0x0e17u, 0x4u);        /* UCHE_CACHE_WAYS */

	/* A619 ROQ & mem pool (else branch in a6xx_gpu.c:1305-1325). */
	cp_wr(ops, 0x08c2u, 0x010000c0u); /* CP_ROQ_THRESHOLDS_2 */
	cp_wr(ops, 0x08c1u, 0x8040362cu); /* CP_ROQ_THRESHOLDS_1 */
	cp_wr(ops, 0x08c3u, 128u);        /* CP_MEM_POOL_SIZE */

	cp_wr(ops, 0x9e00u, TBJ_A619_PRIM_FIFO_THRESHOLD); /* PC_DBG_ECO_CNTL */
	cp_wr(ops, 0x098du, 0x1u);        /* CP_AHB_CNTL */
	cp_wr(ops, 0x0500u, 0x1u);        /* RBBM_PERFCTR_CNTL */
	cp_wr(ops, 0x08d0u, 0x0u);        /* CP_PERFCTR_CP_SEL(0) */
	/* A619 UBWC 2.0 HBB=14 (linux-7.3.9 ubwc_config.c ubwc_2_0_hbb14). */
	cp_wr(ops, 0x8e08u, 0x2u);        /* RB_NC_MODE_CNTL   (hbb_lo << 1) */
	cp_wr(ops, 0xb604u, 0x2u);        /* TPL1_NC_MODE_CNTL (hbb_lo << 1) */
	cp_wr(ops, 0xae02u, 0x2u);        /* SP_NC_MODE_CNTL   (hbb_lo << 1) */
	cp_wr(ops, 0x0e01u, 0x00200000u); /* UCHE_MODE_CNTL    (hbb_lo << 21) */
	cp_wr(ops, 0x001fu, (1u << 30) | 0x3fffffu); /* RBBM_INTERFACE_HANG_INT_CNTL */
	cp_wr(ops, 0x0e19u, (1u << 7) | 0x1u);       /* UCHE_CLIENT_PF */
	cp_mb();
}

int
tbj_a619_cp_init(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops,
    uint32_t *rb_virt, uint64_t rb_iova,
    uint32_t *rptr_virt, uint64_t rptr_iova,
    uint64_t sqe_iova)
{
	if (st == NULL || ops == NULL || ops->wr32 == NULL ||
	    rb_virt == NULL || rptr_virt == NULL) {
		return -1;
	}
	if (rb_iova >= TBJ_A619_VA_END || rptr_iova >= TBJ_A619_VA_END ||
	    sqe_iova >= TBJ_A619_VA_END) {
		return -2;
	}
	memset(st, 0, sizeof(*st));
	memset(rb_virt, 0, TBJ_A619_RB_BYTES);
	rptr_virt[0] = 0u;
	rptr_virt[1] = 0u;
	rptr_virt[2] = 0u;

	if (ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, rb_virt, TBJ_A619_RB_BYTES);
		ops->dcache_clean(ops->ctx, rptr_virt, 16u);
	}
	cp_mb();

	st->rb_virt = rb_virt;
	st->rb_iova = rb_iova;
	st->rptr_virt = rptr_virt;
	st->rptr_iova = rptr_iova;
	st->sqe_iova = sqe_iova;
	st->wptr = 0u;
	st->fence = 0u;

	cp_wr(ops, TBJ_RBBM_INT_CLEAR_CMD, ~0u);
	cp_wr(ops, TBJ_RBBM_INT_0_MASK, 0u);

	cp_wr(ops, TBJ_CP_SQE_INSTR_BASE_LO, (uint32_t)(sqe_iova & 0xffffffffu));
	cp_wr(ops, TBJ_CP_SQE_INSTR_BASE_HI, (uint32_t)(sqe_iova >> 32));

	cp_wr(ops, TBJ_CP_RB_BASE_LO, (uint32_t)(rb_iova & 0xffffffffu));
	cp_wr(ops, TBJ_CP_RB_BASE_HI, (uint32_t)(rb_iova >> 32));
	cp_wr(ops, TBJ_CP_RB_RPTR_ADDR_LO, (uint32_t)(rptr_iova & 0xffffffffu));
	cp_wr(ops, TBJ_CP_RB_RPTR_ADDR_HI, (uint32_t)(rptr_iova >> 32));
	/* A619 (ADRENO_6XX_GEN1) has hw_apriv = false -> set NO_UPDATE bit. */
	cp_wr(ops, TBJ_CP_RB_CNTL, A6XX_RB_CNTL_DEFAULT | TBJ_A619_RB_CNTL_NO_UPDATE);
	cp_wr(ops, TBJ_CP_RB_WPTR, 0u);
	cp_mb();

	cp_wr(ops, TBJ_CP_SQE_CNTL, A6XX_CP_SQE_CNTL_ENABLE);
	cp_mb();
	return 0;
}

int
tbj_a619_cp_me_init(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t timeout_us)
{
	if (st == NULL || ops == NULL || ops->rd32 == NULL ||
	    ops->wr32 == NULL || ops->delay_us == NULL ||
	    st->rb_virt == NULL) {
		return -1;
	}

	/* Exact 8-word A6xx CP_ME_INIT payload (Linux a6xx_gpu.c:911-931). */
	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_ME_INIT, 8u));
	rb_emit(st, 0x0000002fu);
	rb_emit(st, 0x00000003u); /* multiple hardware contexts */
	rb_emit(st, 0x20000000u); /* error detection */
	rb_emit(st, 0x00000000u);
	rb_emit(st, 0x00000000u);
	rb_emit(st, 0x00000000u);
	rb_emit(st, 0x00000000u);
	rb_emit(st, 0x00000000u);

	if (ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, st->rb_virt, TBJ_A619_RB_BYTES);
	}
	cp_mb();
	cp_wr(ops, TBJ_CP_RB_WPTR, st->wptr);

	uint32_t waited = 0u;
	while (waited <= timeout_us) {
		if (cp_rd(ops, TBJ_CP_RB_RPTR) == st->wptr) {
			return 0;
		}
		ops->delay_us(ops->ctx, 50u);
		waited += 50u;
	}
	return -10;
}

uint32_t
tbj_a619_cp_submit_ibs(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops,
    const uint64_t *ib_iovas, const uint32_t *ib_dwords, uint32_t count)
{
	if (st == NULL || ops == NULL || ops->rd32 == NULL ||
	    ops->wr32 == NULL || ops->delay_us == NULL ||
	    st->rb_virt == NULL || st->rptr_virt == NULL ||
	    ib_iovas == NULL || ib_dwords == NULL) {
		return 0u;
	}
	if (count == 0u || count > 128u) {
		return 0u;
	}

	uint32_t wanted = 24u + 4u * count;
	uint32_t waited = 0u;
	for (;;) {
		uint32_t rptr = cp_rd(ops, TBJ_CP_RB_RPTR);
		uint32_t free = (rptr + TBJ_A619_RB_DWORDS - st->wptr - 1u) &
		    (TBJ_A619_RB_DWORDS - 1u);
		if (free >= wanted) break;
		if (waited >= 200000u) return 0u;
		ops->delay_us(ops->ctx, 100u);
		waited += 100u;
	}

	/* Skip 0 so the first live fence is 1. */
	if (++st->fence == 0u) st->fence = 1u;

	/* Prologue: invalidate CCU + UCHE and wait for idle before user IBs. */
	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_EVENT_WRITE, 1u));
	rb_emit(st, TBJ_PM4_EVENT_CCU_INVALIDATE_DEPTH);

	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_EVENT_WRITE, 1u));
	rb_emit(st, TBJ_PM4_EVENT_CCU_INVALIDATE_COLOR);

	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_EVENT_WRITE, 1u));
	rb_emit(st, TBJ_PM4_EVENT_CACHE_INVALIDATE);

	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_WAIT_FOR_IDLE, 0u));

	for (uint32_t i = 0; i < count; i++) {
		uint64_t ib = ib_iovas[i];
		rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_INDIRECT_BUFFER, 3u));
		rb_emit(st, (uint32_t)(ib & 0xffffffffu));
		rb_emit(st, (uint32_t)(ib >> 32));
		rb_emit(st, ib_dwords[i]);
	}

	/* Epilogue: drain all IB memory writes before retiring fence timestamp. */
	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_WAIT_FOR_IDLE, 0u));

	uint64_t ts_iova = st->rptr_iova + 8u;
	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_EVENT_WRITE, 4u));
	rb_emit(st, TBJ_PM4_EVENT_CACHE_FLUSH_TS);
	rb_emit(st, (uint32_t)(ts_iova & 0xffffffffu));
	rb_emit(st, (uint32_t)(ts_iova >> 32));
	rb_emit(st, st->fence);

	if (ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, st->rb_virt, TBJ_A619_RB_BYTES);
	}
	cp_mb();
	cp_wr(ops, TBJ_CP_RB_WPTR, st->wptr);
	return st->fence;
}

uint32_t
tbj_a619_cp_retired_fence(const struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops)
{
	if (st == NULL || ops == NULL || st->rptr_virt == NULL) {
		return 0u;
	}
	if (ops->dcache_inv != NULL) {
		ops->dcache_inv(ops->ctx, st->rptr_virt, 16u);
	}
	cp_mb();
	uint32_t val;
	__builtin_memcpy(&val, &st->rptr_virt[2], sizeof(val));
	return val;
}

bool
tbj_a619_cp_fence_done(const struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t fence)
{
	if (fence == 0u) return true;
	int32_t diff = (int32_t)(tbj_a619_cp_retired_fence(st, ops) - fence);
	return diff >= 0;
}

bool
tbj_a619_cp_wait_idle(const struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t timeout_us)
{
	if (st == NULL || ops == NULL || ops->rd32 == NULL || ops->delay_us == NULL) {
		return false;
	}
	uint32_t waited = 0u;
	for (;;) {
		bool rptr_ok = (cp_rd(ops, TBJ_CP_RB_RPTR) == st->wptr);
		bool fence_ok = (st->fence == 0u) || tbj_a619_cp_fence_done(st, ops, st->fence);
		if (rptr_ok && fence_ok) {
			return true;
		}
		if (waited >= timeout_us) {
			return false;
		}
		ops->delay_us(ops->ctx, 20u);
		waited += 20u;
	}
}

int
tbj_a619_cp_set_secure_mode(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t mode, uint32_t timeout_us)
{
	if (st == NULL || ops == NULL || ops->rd32 == NULL ||
	    ops->wr32 == NULL || ops->delay_us == NULL || st->rb_virt == NULL) {
		return -1;
	}
	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_SET_SECURE_MODE, 1u));
	rb_emit(st, mode);
	if (ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, st->rb_virt, TBJ_A619_RB_BYTES);
	}
	cp_mb();
	cp_wr(ops, TBJ_CP_RB_WPTR, st->wptr);

	uint32_t waited = 0u;
	while (waited <= timeout_us) {
		if (cp_rd(ops, TBJ_CP_RB_RPTR) == st->wptr) {
			return 0;
		}
		ops->delay_us(ops->ctx, 50u);
		waited += 50u;
	}
	return -10;
}


int
tbj_a619_cp_selftest(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t sentinel, uint32_t timeout_us)
{
	if (st == NULL || ops == NULL || ops->rd32 == NULL ||
	    ops->wr32 == NULL || ops->delay_us == NULL ||
	    st->rb_virt == NULL || st->rptr_virt == NULL) {
		return -1;
	}

	uint64_t sentinel_iova = st->rptr_iova + 4u;
	uint64_t ts_iova = st->rptr_iova + 8u;
	st->rptr_virt[1] = ~sentinel;
	st->rptr_virt[2] = 0u;

	/* CP_NOP */
	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_NOP, 1u));
	rb_emit(st, 0x00000000u);

	/* CP_MEM_WRITE: write sentinel to rptr_iova + 4 */
	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_MEM_WRITE, 3u));
	rb_emit(st, (uint32_t)(sentinel_iova & 0xffffffffu));
	rb_emit(st, (uint32_t)(sentinel_iova >> 32));
	rb_emit(st, sentinel);

	/* CP_WAIT_FOR_IDLE */
	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_WAIT_FOR_IDLE, 0u));

	/* CP_EVENT_WRITE(CACHE_FLUSH_TS): write timestamp to rptr_iova + 8 */
	rb_emit(st, tbj_a619_pm4_pkt7(TBJ_PM4_CP_EVENT_WRITE, 4u));
	rb_emit(st, TBJ_PM4_EVENT_CACHE_FLUSH_TS);
	rb_emit(st, (uint32_t)(ts_iova & 0xffffffffu));
	rb_emit(st, (uint32_t)(ts_iova >> 32));
	rb_emit(st, sentinel);

	if (ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, st->rb_virt, TBJ_A619_RB_BYTES);
		ops->dcache_clean(ops->ctx, st->rptr_virt, 16u);
	}
	cp_mb();

	/* Ring doorbell via CP_RB_WPTR. */
	cp_wr(ops, TBJ_CP_RB_WPTR, st->wptr);

	uint32_t waited = 0u;
	while (waited <= timeout_us) {
		if (ops->dcache_inv != NULL) {
			ops->dcache_inv(ops->ctx, st->rptr_virt, 16u);
		}
		uint32_t rptr = cp_rd(ops, TBJ_CP_RB_RPTR);
		if (rptr == st->wptr && st->rptr_virt[1] == sentinel &&
		    st->rptr_virt[2] == sentinel) {
			return 0;
		}
		ops->delay_us(ops->ctx, 50u);
		waited += 50u;
	}
	return -10;
}

