#ifndef TBJ_A619_ZAP_H
#define TBJ_A619_ZAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Adreno 619 zap-shader (a615_zap.mdt + .b00..b02) validator & TrustZone PAS
 * SMC wrapper targeting pil_gpu_mem@0xf0d00000 (0x1000 bytes).
 *
 * Verified against Linux upstream:
 *   - GPU_PAS_ID = 13 (drivers/gpu/drm/msm/adreno/a6xx_gpu.c)
 *   - QCOM_SCM_SVC_PIL = 0x02, PAS_{INIT_IMAGE=1, MEM_SETUP=2,
 *     AUTH_AND_RESET=5, SHUTDOWN=6, IS_SUPPORTED=7}
 */
#define TBJ_A619_GPU_PAS_ID             13u

#define TBJ_SCM_SVC_PIL                 0x02u
#define TBJ_SCM_PIL_PAS_INIT_IMAGE      0x01u
#define TBJ_SCM_PIL_PAS_MEM_SETUP       0x02u
#define TBJ_SCM_PIL_PAS_AUTH_AND_RESET  0x05u
#define TBJ_SCM_PIL_PAS_SHUTDOWN        0x06u
#define TBJ_SCM_PIL_PAS_IS_SUPPORTED    0x07u

/* ARM SMCCC 64-bit Standard SIP call ID builder */
#define TBJ_SCM_SIP_FNID64(svc, cmd) \
	(0x42000000u | (((uint32_t)(svc) & 0xffu) << 8) | ((uint32_t)(cmd) & 0xffu))

struct tbj_a619_zap_ops {
	/*
	 * Execute an ARM64 SMC call (x0=fnid, x1=arginfo, x2..x4=args[0..2]).
	 * Return 0 on transport success with TZ result written to *res0.
	 */
	int (*smc)(void *ctx, uint64_t fnid, uint64_t arginfo,
	    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t *res0);
	/*
	 * Copy bytes into non-cacheable / D-cache-cleaned staging memory
	 * (meta_phys and pil_gpu_mem MUST be coherent/cleaned before PAS SMCs).
	 */
	void (*copy_to_phys)(void *ctx, uint64_t dst_phys, const void *src, size_t len);
	void (*zero_phys)(void *ctx, uint64_t dst_phys, size_t len);
	void *ctx;
};

struct tbj_a619_mdt_info {
	uint32_t phnum;
	uint64_t min_paddr;
	uint64_t max_paddr;
	uint64_t span_bytes;     /* aligned total span required in pil_gpu_mem */
	uint32_t loadable_count;
};

/* Parse & validate an ELF32/ELF64 .mdt header against pil_gpu_mem bounds. */
int tbj_a619_zap_parse_mdt(const void *mdt, size_t mdt_len,
    struct tbj_a619_mdt_info *out);

/* Read-only TrustZone capability check (PAS_IS_SUPPORTED for GPU_PAS_ID=13). */
bool tbj_a619_zap_pas_supported(const struct tbj_a619_zap_ops *ops);

struct tbj_a619_zap_result {
	int step;            /* 0=ok, 1=args, 2=mdt, 3=init, 4=mem_setup, 5=auth */
	int smc_rc;          /* raw x0 from TZ SMC */
	uint64_t tz_res0;    /* raw x1 from TZ SMC */
	uint32_t loadable;
	uint64_t span_bytes;
};

/*
 * Authenticate & reset zap shader using caller-supplied contiguous 4K-aligned
 * metadata buffer (meta_phys) and reserved pil_gpu_mem (0xf0d00000, 0x1000).
 * Proceeds even if PAS_IS_SUPPORTED reports 0 (matching TZ quirks on SM7225/SM7325).
 * Never blocks boot: returns negative errno-style code on failure.
 */
int tbj_a619_zap_load_and_auth(const struct tbj_a619_zap_ops *ops,
    uint64_t meta_phys, const void *mdt, size_t mdt_len,
    const void *seg_b02, size_t seg_b02_len,
    struct tbj_a619_zap_result *diag);

#ifdef __cplusplus
}
#endif

#endif /* TBJ_A619_ZAP_H */
