#include "TbjA619Zap.h"
#include "TbjAdreno619Regs.h"

#include <string.h>

/* QCOM_SCM_ARGS encoding (Linux drivers/firmware/qcom/qcom_scm.h) */
#define SCM_ARG_VAL             0u
#define SCM_ARG_RW              2u
#define SCM_ARGS_1              1u
#define SCM_ARGS_2_VAL_RW       (2u | (SCM_ARG_VAL << 4) | (SCM_ARG_RW << 6))
#define SCM_ARGS_3              3u

/* Minimal ELF constants (avoids pulling host <elf.h> into XNU freestanding builds) */
#define ELFCLASS32              1u
#define ELFCLASS64              2u
#define ELFDATA2LSB             1u
#define PT_LOAD                 1u
#define QCOM_MDT_TYPE_HASH      (2u << 24)
#define QCOM_MDT_FLAG_MASK      (7u << 24)

static uint16_t
le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t
le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t
le64(const uint8_t *p)
{
	return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

int
tbj_a619_zap_parse_mdt(const void *mdt, size_t mdt_len,
    struct tbj_a619_mdt_info *out)
{
	if (mdt == NULL || out == NULL || mdt_len < 52u) {
		return -1;
	}
	memset(out, 0, sizeof(*out));
	const uint8_t *b = (const uint8_t *)mdt;
	if (b[0] != 0x7fu || b[1] != 'E' || b[2] != 'L' || b[3] != 'F') {
		return -2;
	}
	if (b[5] != ELFDATA2LSB) {
		return -3;
	}

	uint8_t cls = b[4];
	uint64_t phoff = 0;
	uint16_t phentsize = 0;
	uint16_t phnum = 0;
	if (cls == ELFCLASS32) {
		if (mdt_len < 52u) {
			return -4;
		}
		phoff = le32(b + 28);
		phentsize = le16(b + 42);
		phnum = le16(b + 44);
		if (phentsize < 32u) {
			return -5;
		}
	} else if (cls == ELFCLASS64) {
		if (mdt_len < 64u) {
			return -4;
		}
		phoff = le64(b + 32);
		phentsize = le16(b + 54);
		phnum = le16(b + 56);
		if (phentsize < 56u) {
			return -5;
		}
	} else {
		return -6;
	}

	if (phnum == 0u || phoff > mdt_len ||
	    (size_t)phnum > (mdt_len - (size_t)phoff) / phentsize) {
		return -7;
	}

	uint64_t min_pa = UINT64_MAX;
	uint64_t max_pa = 0u;
	uint32_t loadable = 0u;
	for (uint16_t i = 0; i < phnum; i++) {
		const uint8_t *ph = b + (size_t)phoff + (size_t)i * phentsize;
		uint32_t p_type = le32(ph + 0);
		uint32_t p_flags = (cls == ELFCLASS32) ? le32(ph + 24) : le32(ph + 4);
		uint64_t p_paddr = (cls == ELFCLASS32) ? (uint64_t)le32(ph + 12) : le64(ph + 24);
		uint64_t p_memsz = (cls == ELFCLASS32) ? (uint64_t)le32(ph + 20) : le64(ph + 40);

		if (p_type != PT_LOAD || p_memsz == 0u ||
		    (p_flags & QCOM_MDT_FLAG_MASK) == QCOM_MDT_TYPE_HASH) {
			continue;
		}
		if (p_paddr < min_pa) {
			min_pa = p_paddr;
		}
		if (p_paddr + p_memsz < p_paddr) {
			return -8;
		}
		if (p_paddr + p_memsz > max_pa) {
			max_pa = p_paddr + p_memsz;
		}
		loadable++;
	}

	if (loadable == 0u || max_pa <= min_pa) {
		return -9;
	}

	out->phnum = phnum;
	out->min_paddr = min_pa;
	out->max_paddr = max_pa;
	out->span_bytes = ((max_pa - min_pa) + 0xfffu) & ~0xfffu;
	out->loadable_count = loadable;
	return 0;
}

bool
tbj_a619_zap_pas_supported(const struct tbj_a619_zap_ops *ops)
{
	if (ops == NULL || ops->smc == NULL) {
		return false;
	}
	uint64_t res0 = 0;
	int rc = ops->smc(ops->ctx,
	    TBJ_SCM_SIP_FNID64(TBJ_SCM_SVC_PIL, TBJ_SCM_PIL_PAS_IS_SUPPORTED),
	    SCM_ARGS_1, TBJ_A619_GPU_PAS_ID, 0u, 0u, &res0);
	return rc == 0 && res0 != 0u;
}

int
tbj_a619_zap_load_and_auth(const struct tbj_a619_zap_ops *ops,
    uint64_t meta_phys, const void *mdt, size_t mdt_len,
    const void *seg_b02, size_t seg_b02_len,
    struct tbj_a619_zap_result *diag)
{
	if (diag != NULL) {
		memset(diag, 0, sizeof(*diag));
		diag->step = 1;
	}
	if (ops == NULL || ops->smc == NULL || ops->copy_to_phys == NULL ||
	    ops->zero_phys == NULL || mdt == NULL || seg_b02 == NULL) {
		return -1;
	}
	if ((meta_phys & 0xfffu) != 0u) {
		return -2;
	}

	struct tbj_a619_mdt_info info;
	int rc = tbj_a619_zap_parse_mdt(mdt, mdt_len, &info);
	if (rc != 0) {
		if (diag != NULL) {
			diag->step = 2;
		}
		return -10 + rc;
	}
	if (diag != NULL) {
		diag->loadable = info.loadable_count;
		diag->span_bytes = info.span_bytes;
	}
	if (info.span_bytes > TBJ_PIL_GPU_MEM_SIZE || seg_b02_len > TBJ_PIL_GPU_MEM_SIZE) {
		if (diag != NULL) {
			diag->step = 2;
		}
		return -20;
	}

	/* 1. PAS_INIT_IMAGE with 4K-aligned non-cacheable metadata copy.
	 *    Proceed directly even if PAS_IS_SUPPORTED reports 0 (TZ quirk). */
	if (diag != NULL) {
		diag->step = 3;
	}
	ops->copy_to_phys(ops->ctx, meta_phys, mdt, mdt_len);
	uint64_t res0 = 0;
	rc = ops->smc(ops->ctx,
	    TBJ_SCM_SIP_FNID64(TBJ_SCM_SVC_PIL, TBJ_SCM_PIL_PAS_INIT_IMAGE),
	    SCM_ARGS_2_VAL_RW, TBJ_A619_GPU_PAS_ID, meta_phys, 0u, &res0);
	if (diag != NULL) {
		diag->smc_rc = rc;
		diag->tz_res0 = res0;
	}
	if (rc != 0 || res0 != 0u) {
		return -30;
	}

	/* 2. PAS_MEM_SETUP for pil_gpu_mem@0xf0d00000 (0x1000 bytes). */
	if (diag != NULL) {
		diag->step = 4;
	}
	res0 = 0;
	rc = ops->smc(ops->ctx,
	    TBJ_SCM_SIP_FNID64(TBJ_SCM_SVC_PIL, TBJ_SCM_PIL_PAS_MEM_SETUP),
	    SCM_ARGS_3, TBJ_A619_GPU_PAS_ID, TBJ_PIL_GPU_MEM_BASE, TBJ_PIL_GPU_MEM_SIZE, &res0);
	if (diag != NULL) {
		diag->smc_rc = rc;
		diag->tz_res0 = res0;
	}
	if (rc != 0 || res0 != 0u) {
		return -31;
	}

	/* 3. Copy loadable zap payload (.b02) into zeroed carveout. */
	ops->zero_phys(ops->ctx, TBJ_PIL_GPU_MEM_BASE, TBJ_PIL_GPU_MEM_SIZE);
	ops->copy_to_phys(ops->ctx, TBJ_PIL_GPU_MEM_BASE, seg_b02, seg_b02_len);

	/* 4. PAS_AUTH_AND_RESET. */
	if (diag != NULL) {
		diag->step = 5;
	}
	res0 = 0;
	rc = ops->smc(ops->ctx,
	    TBJ_SCM_SIP_FNID64(TBJ_SCM_SVC_PIL, TBJ_SCM_PIL_PAS_AUTH_AND_RESET),
	    SCM_ARGS_1, TBJ_A619_GPU_PAS_ID, 0u, 0u, &res0);
	if (diag != NULL) {
		diag->smc_rc = rc;
		diag->tz_res0 = res0;
	}
	if (rc != 0 || res0 != 0u) {
		return -32;
	}
	if (diag != NULL) {
		diag->step = 0;
	}
	return 0;
}
