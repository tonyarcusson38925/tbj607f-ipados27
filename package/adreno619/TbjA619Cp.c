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

	cp_wr(ops, TBJ_RBBM_INT_CLEAR_CMD, ~0u);
	cp_wr(ops, TBJ_RBBM_INT_0_MASK, 0u);

	cp_wr(ops, TBJ_CP_SQE_INSTR_BASE_LO, (uint32_t)(sqe_iova & 0xffffffffu));
	cp_wr(ops, TBJ_CP_SQE_INSTR_BASE_HI, (uint32_t)(sqe_iova >> 32));

	cp_wr(ops, TBJ_CP_RB_BASE_LO, (uint32_t)(rb_iova & 0xffffffffu));
	cp_wr(ops, TBJ_CP_RB_BASE_HI, (uint32_t)(rb_iova >> 32));
	cp_wr(ops, TBJ_CP_RB_RPTR_ADDR_LO, (uint32_t)(rptr_iova & 0xffffffffu));
	cp_wr(ops, TBJ_CP_RB_RPTR_ADDR_HI, (uint32_t)(rptr_iova >> 32));
	cp_wr(ops, TBJ_CP_RB_CNTL, A6XX_RB_CNTL_DEFAULT);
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
