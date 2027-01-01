#ifndef TBJ_A619_CP_H
#define TBJ_A619_CP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Adreno 619 Command Processor (RB0 + a630_sqe.fw) core and Phase 1 selftest.
 * Verified against Linux drivers/gpu/drm/msm/registers/adreno/{a6xx.xml,adreno_pm4.xml}
 * and drivers/gpu/drm/msm/adreno/{a6xx_gpu.c,adreno_gpu.h}.
 *
 * Register offsets are DWORD offsets relative to TBJ_GPU_BASE (0x03d00000).
 */

/* RBBM & CP dword offsets (A6XX) */
#define TBJ_RBBM_INT_CLEAR_CMD          0x0037u
#define TBJ_RBBM_INT_0_MASK             0x0038u
#define TBJ_RBBM_SW_RESET_CMD           0x0043u
#define TBJ_RBBM_INT_0_STATUS           0x0201u
#define TBJ_RBBM_STATUS                 0x0210u

#define TBJ_CP_RB_BASE_LO               0x0800u
#define TBJ_CP_RB_BASE_HI               0x0801u
#define TBJ_CP_RB_CNTL                  0x0802u
#define TBJ_CP_RB_RPTR_ADDR_LO          0x0804u
#define TBJ_CP_RB_RPTR_ADDR_HI          0x0805u
#define TBJ_CP_RB_RPTR                  0x0806u
#define TBJ_CP_RB_WPTR                  0x0807u
#define TBJ_CP_SQE_CNTL                 0x0808u
#define TBJ_CP_SQE_INSTR_BASE_LO        0x0830u
#define TBJ_CP_SQE_INSTR_BASE_HI        0x0831u
#define TBJ_CP_HW_FAULT                 0x0821u
#define TBJ_CP_INTERRUPT_STATUS         0x0823u
#define TBJ_CP_PROTECT_STATUS           0x0824u
#define TBJ_CP_IB1_BASE_LO              0x0928u
#define TBJ_CP_IB1_BASE_HI              0x0929u
#define TBJ_CP_IB1_REM_SIZE             0x092au
#define TBJ_CP_ALWAYS_ON_COUNTER_LO     0x0980u
#define TBJ_CP_ALWAYS_ON_COUNTER_HI     0x0981u

/* PM4 opcodes (adreno_pm4.xml) */
#define TBJ_PM4_CP_NOP                  0x10u
#define TBJ_PM4_CP_WAIT_FOR_IDLE        0x26u
#define TBJ_PM4_CP_MEM_WRITE            0x3du
#define TBJ_PM4_CP_EVENT_WRITE          0x46u
#define TBJ_PM4_CP_ME_INIT              0x48u
#define TBJ_PM4_CP_SET_SECURE_MODE      0x66u
#define TBJ_PM4_CP_INDIRECT_BUFFER      0x3fu
#define TBJ_PM4_EVENT_CACHE_FLUSH_TS    0x04u
#define TBJ_PM4_EVENT_CCU_INVALIDATE_DEPTH  24u
#define TBJ_PM4_EVENT_CCU_INVALIDATE_COLOR  25u
#define TBJ_PM4_EVENT_CACHE_INVALIDATE  0x31u

/* Ringbuffer defaults (32 KiB ring = 8192 dwords, blksize = 32 bytes) */
#define TBJ_A619_RB_BYTES               (32u * 1024u)
#define TBJ_A619_RB_DWORDS              (TBJ_A619_RB_BYTES >> 2)
#define TBJ_A619_RB_CNTL_NO_UPDATE      (1u << 27)   /* set when !hw_apriv */

struct tbj_a619_cp_ops {
	uint32_t (*rd32)(void *ctx, uint64_t phys);
	void (*wr32)(void *ctx, uint64_t phys, uint32_t val);
	void (*delay_us)(void *ctx, uint32_t us);
	void (*dcache_clean)(void *ctx, const void *addr, size_t len);
	void (*dcache_inv)(void *ctx, void *addr, size_t len);
	void *ctx;
};

struct tbj_a619_cp_state {
	uint32_t *rb_virt;      /* 32 KiB RB0 ringbuffer */
	uint64_t rb_iova;
	uint32_t *rptr_virt;    /* 4-byte RPTR shadow (+ sentinel @ +4, ts @ +8) */
	uint64_t rptr_iova;
	uint64_t sqe_iova;      /* GPU-mapped a630_sqe.fw (read-only in CB0) */
	uint32_t wptr;          /* current write index in dwords */
	uint32_t fence;         /* last submitted fence value */
};

/* Compute PM4 odd parity bit (Linux adreno_gpu.h PM4_PARITY). */
uint32_t tbj_a619_pm4_parity(uint32_t val);

/* Build an A6xx Type-7 PM4 packet header. */
uint32_t tbj_a619_pm4_pkt7(uint8_t opcode, uint16_t count);

/* Read CP_ALWAYS_ON_COUNTER (19.2 MHz ticks) safely with hi/lo rollover retry. */
uint64_t tbj_a619_cp_read_ao_counter(const struct tbj_a619_cp_ops *ops);

/* Minimal A619 RBBM/UCHE/CP/ADDR_MODE setup before enabling SQE. */
void tbj_a619_cp_hw_init_a619(const struct tbj_a619_cp_ops *ops);

/* Initialize SQE instruction base, RB0 base/cntl/rptr shadow, and clear RBBM IRQ. */
int tbj_a619_cp_init(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops,
    uint32_t *rb_virt, uint64_t rb_iova,
    uint32_t *rptr_virt, uint64_t rptr_iova,
    uint64_t sqe_iova);

/* Switch out of secure mode via CP_SET_SECURE_MODE(0) after ZAP auth succeeds. */
int tbj_a619_cp_set_secure_mode(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t mode, uint32_t timeout_us);

/*
 * Emit A6xx CP_ME_INIT (a6xx_gpu.c:911-931) and kick WPTR.
 * Required after CP_SQE_CNTL=1 before real draw/compute submits.
 */
int tbj_a619_cp_me_init(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t timeout_us);

/*
 * Phase 1 live selftest: emit CP_MEM_WRITE(sentinel) + CP_WAIT_FOR_IDLE +
 * CP_EVENT_WRITE(CACHE_FLUSH_TS), kick CP_RB_WPTR, and poll until RPTR catches
 * up and sentinel/timestamp match. Returns 0 on success.
 */
int tbj_a619_cp_selftest(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t sentinel, uint32_t timeout_us);

/*
 * Submit one or more indirect buffers with CCU invalidates before and a
 * CACHE_FLUSH_TS fence write after.  Returns fence value, or 0 on ring full.
 */
uint32_t tbj_a619_cp_submit_ibs(struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops,
    const uint64_t *ib_iovas, const uint32_t *ib_dwords, uint32_t count);

/* Read last retired fence value from the RPTR shadow page (dword @ +8). */
uint32_t tbj_a619_cp_retired_fence(const struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops);

/* True when the requested fence has retired (wrap-safe compare). */
bool tbj_a619_cp_fence_done(const struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t fence);

/* Wait until CP_RB_RPTR == wptr and all submitted fences have retired. */
bool tbj_a619_cp_wait_idle(const struct tbj_a619_cp_state *st,
    const struct tbj_a619_cp_ops *ops, uint32_t timeout_us);

#ifdef __cplusplus
}
#endif

#endif /* TBJ_A619_CP_H */
