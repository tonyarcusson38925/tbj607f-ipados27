#include "TbjA619Smmu.h"
#include "TbjAdreno619Regs.h"

#include <string.h>

/* ARM SMMU-v2 register offsets (Linux drivers/iommu/arm/arm-smmu/arm-smmu.h) */
#define SMMU_GR0_SCR0           0x000u
#define SMMU_GR0_IDR0           0x020u
#define SMMU_GR0_IDR1           0x024u
#define SMMU_GR0_IDR2           0x028u
#define SMMU_GR0_SGFSR          0x048u
#define SMMU_GR0_SMR(n)         (0x800u + ((uint64_t)(n) << 2))
#define SMMU_GR0_S2CR(n)        (0xc00u + ((uint64_t)(n) << 2))

#define SMMU_GR1_CBAR(n)        (0x000u + ((uint64_t)(n) << 2))
#define SMMU_GR1_CBA2R(n)       (0x800u + ((uint64_t)(n) << 2))

#define SMMU_CB_SCTLR           0x000u
#define SMMU_CB_RESUME          0x008u
#define SMMU_CB_TCR2            0x010u
#define SMMU_CB_TTBR0           0x020u
#define SMMU_CB_TCR             0x030u
#define SMMU_CB_S1_MAIR0        0x038u
#define SMMU_CB_FSR             0x058u
#define SMMU_CB_FAR             0x060u
#define SMMU_CB_FSYNR0          0x068u
#define SMMU_CB_S1_TLBIASID     0x610u
#define SMMU_CB_TLBSYNC         0x7f0u
#define SMMU_CB_TLBSTATUS       0x7f4u

/* Bit definitions */
#define SMMU_SMR_VALID          (1u << 31)
#define SMMU_CBAR_TYPE_S1_S2B   (1u << 16)
#define SMMU_CBAR_MEMATTR_WB    (0xfu << 12)
#define SMMU_CBAR_BPSHCFG_NSH   (3u << 8)
#define SMMU_CBA2R_VA64         (1u << 0)

#define SMMU_SCTLR_M            (1u << 0)
#define SMMU_SCTLR_CFRE         (1u << 5)
#define SMMU_SCTLR_CFIE         (1u << 6)
#define SMMU_SCTLR_CFCFG        (1u << 7)

#define SMMU_TCR_T0SZ_32BIT     32u           /* 64 - 32 = 32-bit (4 GiB VA) */
#define SMMU_TCR_T0SZ_39BIT     25u           /* 64 - 25 = 39-bit (512 GiB VA, 3-lvl L1/L2/L3) */
#define SMMU_TCR_IRGN0_WBWA     (1u << 8)
#define SMMU_TCR_ORGN0_WBWA     (1u << 10)
#define SMMU_TCR_SH0_ISH        (3u << 12)
#define SMMU_TCR_TG0_4K         (0u << 14)
#define SMMU_TCR_EPD1           (1u << 23)
#define SMMU_TCR2_PASIZE_36BIT  1u
#define SMMU_TCR2_ASID16        (1u << 4)
#define SMMU_TCR2_SEP_UPSTREAM  (7u << 15)    /* matches Linux/HakiOS A6xx smmu.h */
#define SMMU_TLBSTATUS_SACTIVE  (1u << 0)

/* MAIR0 (Linux/HakiOS): idx 0 = Normal NC (0x44), idx 1 = Normal WB-RWA (0xff), idx 2 = Device (0x04) */
#define SMMU_MAIR0_VALUE        0xf404ff44u

/* AArch64 4K granule stage-1 descriptors */
#define PTE_VALID               (1ull << 0)
#define PTE_TABLE               (1ull << 1)
#define PTE_PAGE                (1ull << 1)
#define PTE_ATTR_NC             (0ull << 2)
#define PTE_ATTR_NORMAL         (1ull << 2)
#define PTE_ATTR_DEVICE         (2ull << 2)
#define PTE_AP_RW_ALL           (1ull << 6)  /* AP[2:1]=01: EL1/EL0 RW (ARM_LPAE_PTE_AP_UNPRIV) */
#define PTE_AP_RO_ALL           (3ull << 6)  /* AP[2:1]=11: EL1/EL0 RO (UNPRIV | RDONLY) */
#define PTE_SH_ISH              (3ull << 8)
#define PTE_SH_OSH              (2ull << 8)
#define PTE_AF                  (1ull << 10)
#define PTE_PXN                 (1ull << 53)
#define PTE_UXN                 (1ull << 54)
#define PTE_ADDR_MASK           0x0000fffffffff000ull

#define PT_ENTRIES              512u
#define PT_PAGE_SIZE            4096u
#define SMMU_PA_LIMIT           (1ull << 36)  /* matches SMMU_TCR2_PASIZE_36BIT */

static inline void
smmu_mb(void)
{
#if defined(__aarch64__)
	__asm__ volatile("dsb sy" ::: "memory");
#else
	__sync_synchronize();
#endif
}

static uint64_t
gr1_base(const struct tbj_a619_smmu_info *info)
{
	return TBJ_ADRENO_SMMU_BASE + (uint64_t)info->page_size;
}

static uint64_t
cb_base(const struct tbj_a619_smmu_info *info, uint32_t cb_index)
{
	return TBJ_ADRENO_SMMU_BASE +
	       (uint64_t)(info->num_pages + cb_index) * (uint64_t)info->page_size;
}

bool
tbj_a619_smmu_probe(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_info *out)
{
	if (ops == NULL || ops->rd32 == NULL || out == NULL) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	out->idr0  = ops->rd32(ops->ctx, TBJ_ADRENO_SMMU_BASE + SMMU_GR0_IDR0);
	out->idr1  = ops->rd32(ops->ctx, TBJ_ADRENO_SMMU_BASE + SMMU_GR0_IDR1);
	out->idr2  = ops->rd32(ops->ctx, TBJ_ADRENO_SMMU_BASE + SMMU_GR0_IDR2);
	out->scr0  = ops->rd32(ops->ctx, TBJ_ADRENO_SMMU_BASE + SMMU_GR0_SCR0);
	out->sgfsr = ops->rd32(ops->ctx, TBJ_ADRENO_SMMU_BASE + SMMU_GR0_SGFSR);

	out->num_smr   = out->idr0 & 0xffu;
	out->num_cb    = out->idr1 & 0xffu;
	out->page_size = (out->idr1 & (1u << 31)) != 0u ? 65536u : 4096u;
	uint32_t ndxb  = (out->idr1 >> 28) & 0x7u;
	out->num_pages = 1u << (ndxb + 1u);
	return out->num_cb > 0u;
}

int
tbj_a619_smmu_domain_init(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_domain *dom, uint32_t cb_index,
    uint32_t smr_index, uint32_t stream_id)
{
	if (ops == NULL || ops->alloc_pt_page == NULL || dom == NULL) {
		return -1;
	}
	memset(dom, 0, sizeof(*dom));
	uint64_t phys = 0;
	void *virt = ops->alloc_pt_page(ops->ctx, &phys);
	if (virt == NULL || (phys & (PT_PAGE_SIZE - 1u)) != 0u) {
		return -2;
	}
	memset(virt, 0, PT_PAGE_SIZE);
	if (ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, virt, PT_PAGE_SIZE);
	}
	dom->cb_index = cb_index;
	dom->smr_index = smr_index;
	dom->stream_id = stream_id;
	dom->l1_virt = virt;
	dom->l1_phys = phys;
	return 0;
}

static int
tbj_a619_smmu_map_4k_impl(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_domain *dom, uint64_t iova, uint64_t phys,
    bool read_only, bool device_mem, bool writeback, uint32_t shareability)
{
	if (ops == NULL || ops->alloc_pt_page == NULL || dom == NULL || dom->l1_virt == NULL) {
		return -1;
	}
	if (iova >= TBJ_A619_VA_END || phys >= SMMU_PA_LIMIT ||
	    (iova & 0xfffu) != 0u || (phys & 0xfffu) != 0u) {
		return -2;
	}

	/* 39-bit 3-level walk: L1[38:30], L2[29:21], L3[20:12] */
	uint32_t l1_idx = (uint32_t)((iova >> 30) & 0x1ffu);
	uint32_t l2_idx = (uint32_t)((iova >> 21) & 0x1ffu);
	uint32_t l3_idx = (uint32_t)((iova >> 12) & 0x1ffu);

	uint64_t *l1 = (uint64_t *)dom->l1_virt;
	uint64_t *l2 = NULL;
	if ((l1[l1_idx] & PTE_VALID) == 0u) {
		uint64_t l2_phys = 0;
		l2 = (uint64_t *)ops->alloc_pt_page(ops->ctx, &l2_phys);
		if (l2 == NULL || (l2_phys & 0xfffu) != 0u) {
			return -3;
		}
		memset(l2, 0, PT_PAGE_SIZE);
		if (ops->dcache_clean != NULL) {
			ops->dcache_clean(ops->ctx, l2, PT_PAGE_SIZE);
		}
		smmu_mb();
		l1[l1_idx] = (l2_phys & PTE_ADDR_MASK) | PTE_TABLE | PTE_VALID;
		if (ops->dcache_clean != NULL) {
			ops->dcache_clean(ops->ctx, &l1[l1_idx], sizeof(uint64_t));
		}
	} else {
		if (ops->pt_phys_to_virt == NULL) {
			return -4;
		}
		l2 = (uint64_t *)ops->pt_phys_to_virt(ops->ctx, l1[l1_idx] & PTE_ADDR_MASK);
		if (l2 == NULL) {
			return -4;
		}
	}

	uint64_t *l3 = NULL;
	if ((l2[l2_idx] & PTE_VALID) == 0u) {
		uint64_t l3_phys = 0;
		l3 = (uint64_t *)ops->alloc_pt_page(ops->ctx, &l3_phys);
		if (l3 == NULL || (l3_phys & 0xfffu) != 0u) {
			return -5;
		}
		memset(l3, 0, PT_PAGE_SIZE);
		if (ops->dcache_clean != NULL) {
			ops->dcache_clean(ops->ctx, l3, PT_PAGE_SIZE);
		}
		smmu_mb();
		l2[l2_idx] = (l3_phys & PTE_ADDR_MASK) | PTE_TABLE | PTE_VALID;
		if (ops->dcache_clean != NULL) {
			ops->dcache_clean(ops->ctx, &l2[l2_idx], sizeof(uint64_t));
		}
	} else {
		if (ops->pt_phys_to_virt == NULL) {
			return -6;
		}
		l3 = (uint64_t *)ops->pt_phys_to_virt(ops->ctx, l2[l2_idx] & PTE_ADDR_MASK);
		if (l3 == NULL) {
			return -6;
		}
	}

	uint64_t attr;
	if (device_mem) {
		attr = PTE_ATTR_DEVICE;
	} else if (writeback) {
		attr = PTE_ATTR_NORMAL |
		    ((shareability == 2u) ? PTE_SH_OSH : PTE_SH_ISH);
	} else {
		attr = PTE_ATTR_NC;
	}
	uint64_t ap = read_only ? PTE_AP_RO_ALL : PTE_AP_RW_ALL;
	l3[l3_idx] = (phys & PTE_ADDR_MASK) | attr | ap | PTE_AF | PTE_PXN | PTE_UXN | PTE_PAGE | PTE_VALID;
	if (ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, &l3[l3_idx], sizeof(uint64_t));
	}
	return 0;
}

int
tbj_a619_smmu_map_4k(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_domain *dom, uint64_t iova, uint64_t phys,
    bool read_only, bool device_mem)
{
	return tbj_a619_smmu_map_4k_impl(ops, dom, iova, phys,
	    read_only, device_mem, !device_mem, 3u);
}

int
tbj_a619_smmu_map_4k_attr(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_domain *dom, uint64_t iova, uint64_t phys,
    bool read_only, bool writeback, uint32_t shareability)
{
	return tbj_a619_smmu_map_4k_impl(ops, dom, iova, phys,
	    read_only, false, writeback, shareability);
}

int
tbj_a619_smmu_unmap_4k(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_domain *dom, uint64_t iova)
{
	if (ops == NULL || ops->pt_phys_to_virt == NULL || dom == NULL || dom->l1_virt == NULL) {
		return -1;
	}
	if (iova >= TBJ_A619_VA_END || (iova & 0xfffu) != 0u) {
		return -2;
	}

	uint32_t l1_idx = (uint32_t)((iova >> 30) & 0x1ffu);
	uint32_t l2_idx = (uint32_t)((iova >> 21) & 0x1ffu);
	uint32_t l3_idx = (uint32_t)((iova >> 12) & 0x1ffu);

	uint64_t *l1 = (uint64_t *)dom->l1_virt;
	if ((l1[l1_idx] & PTE_VALID) == 0u) return 0;
	uint64_t *l2 = (uint64_t *)ops->pt_phys_to_virt(ops->ctx, l1[l1_idx] & PTE_ADDR_MASK);
	if (l2 == NULL) return -3;
	if ((l2[l2_idx] & PTE_VALID) == 0u) return 0;
	uint64_t *l3 = (uint64_t *)ops->pt_phys_to_virt(ops->ctx, l2[l2_idx] & PTE_ADDR_MASK);
	if (l3 == NULL) return -4;

	l3[l3_idx] = 0ull;
	if (ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, &l3[l3_idx], sizeof(uint64_t));
	}
	return 0;
}

int
tbj_a619_smmu_attach(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info,
    const struct tbj_a619_smmu_domain *dom)
{
	if (ops == NULL || ops->wr32 == NULL || ops->wr64 == NULL || info == NULL || dom == NULL) {
		return -1;
	}
	if (dom->cb_index >= info->num_cb || dom->smr_index >= info->num_smr) {
		return -2;
	}

	uint64_t gr1 = gr1_base(info);
	uint64_t cb = cb_base(info, dom->cb_index);

	/* Program CBAR/CBA2R for stage-1 AArch64 translation, then verify write took. */
	uint32_t cbar = SMMU_CBAR_TYPE_S1_S2B | SMMU_CBAR_MEMATTR_WB |
	    SMMU_CBAR_BPSHCFG_NSH | (dom->cb_index & 0xffu);
	ops->wr32(ops->ctx, gr1 + SMMU_GR1_CBAR(dom->cb_index), cbar);
	if (ops->rd32 != NULL &&
	    (ops->rd32(ops->ctx, gr1 + SMMU_GR1_CBAR(dom->cb_index)) & 0x30000u) != SMMU_CBAR_TYPE_S1_S2B) {
		return -3; /* TZ-locked / read-only context bank */
	}
	ops->wr32(ops->ctx, gr1 + SMMU_GR1_CBA2R(dom->cb_index), SMMU_CBA2R_VA64);

	/* Configure context bank page-table base & attributes (ASID in TTBR0[63:48]). */
	ops->wr32(ops->ctx, cb + SMMU_CB_SCTLR, 0u);
	ops->wr32(ops->ctx, cb + SMMU_CB_S1_MAIR0, SMMU_MAIR0_VALUE);
	ops->wr32(ops->ctx, cb + SMMU_CB_TCR2,
	    SMMU_TCR2_PASIZE_36BIT | SMMU_TCR2_ASID16 | SMMU_TCR2_SEP_UPSTREAM);
	ops->wr32(ops->ctx, cb + SMMU_CB_TCR,
	    SMMU_TCR_T0SZ_39BIT | SMMU_TCR_IRGN0_WBWA | SMMU_TCR_ORGN0_WBWA |
	    SMMU_TCR_SH0_ISH | SMMU_TCR_TG0_4K | SMMU_TCR_EPD1);
	uint64_t ttbr0 = ((uint64_t)dom->asid << 48) | (dom->l1_phys & PTE_ADDR_MASK);
	ops->wr64(ops->ctx, cb + SMMU_CB_TTBR0, ttbr0);
	smmu_mb();

	/* Enable translation with fault reporting and stall-on-fault disabled (CFCFG=0). */
	ops->wr32(ops->ctx, cb + SMMU_CB_SCTLR,
	    SMMU_SCTLR_M | SMMU_SCTLR_CFRE | SMMU_SCTLR_CFIE);
	smmu_mb();

	/* Route exact stream ID (no mask bits) to this context bank. */
	ops->wr32(ops->ctx, TBJ_ADRENO_SMMU_BASE + SMMU_GR0_S2CR(dom->smr_index),
	    dom->cb_index & 0xffu);
	smmu_mb();
	ops->wr32(ops->ctx, TBJ_ADRENO_SMMU_BASE + SMMU_GR0_SMR(dom->smr_index),
	    SMMU_SMR_VALID | (dom->stream_id & 0xffffu));
	smmu_mb();

	return tbj_a619_smmu_tlb_sync_asid(ops, info, dom->cb_index, dom->asid);
}

int
tbj_a619_smmu_switch_ttbr0(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info,
    const struct tbj_a619_smmu_domain *dom)
{
	if (ops == NULL || ops->wr64 == NULL || info == NULL || dom == NULL ||
	    dom->cb_index >= info->num_cb || dom->l1_phys == 0u) {
		return -1;
	}
	uint64_t cb = cb_base(info, dom->cb_index);
	uint64_t ttbr0 = ((uint64_t)dom->asid << 48) | (dom->l1_phys & PTE_ADDR_MASK);
	ops->wr64(ops->ctx, cb + SMMU_CB_TTBR0, ttbr0);
	smmu_mb();
	return tbj_a619_smmu_tlb_sync_asid(ops, info, dom->cb_index, dom->asid);
}

int
tbj_a619_smmu_tlb_sync_asid(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info, uint32_t cb_index, uint16_t asid)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || info == NULL) {
		return -1;
	}
	if (cb_index >= info->num_cb) {
		return -2;
	}
	uint64_t cb = cb_base(info, cb_index);
	ops->wr32(ops->ctx, cb + SMMU_CB_S1_TLBIASID, (uint32_t)asid);
	smmu_mb();
	ops->wr32(ops->ctx, cb + SMMU_CB_TLBSYNC, 0u);
	smmu_mb();
	for (uint32_t i = 0; i < 200u; i++) {
		if ((ops->rd32(ops->ctx, cb + SMMU_CB_TLBSTATUS) & SMMU_TLBSTATUS_SACTIVE) == 0u) {
			return 0;
		}
		if (ops->delay_us != NULL) {
			ops->delay_us(ops->ctx, 2u);
		}
	}
	return -3;
}

int
tbj_a619_smmu_tlb_sync(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info, uint32_t cb_index)
{
	return tbj_a619_smmu_tlb_sync_asid(ops, info, cb_index, 0u);
}

uint32_t
tbj_a619_smmu_read_clear_faults(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info, uint32_t cb_index,
    uint64_t *cb_far_out, uint32_t *cb_fsynr0_out)
{
	if (ops == NULL || ops->rd32 == NULL || ops->wr32 == NULL || info == NULL ||
	    cb_index >= info->num_cb) {
		return 0u;
	}
	uint32_t sgfsr = ops->rd32(ops->ctx, TBJ_ADRENO_SMMU_BASE + SMMU_GR0_SGFSR);
	if (sgfsr != 0u) {
		ops->wr32(ops->ctx, TBJ_ADRENO_SMMU_BASE + SMMU_GR0_SGFSR, sgfsr);
	}
	uint64_t cb = cb_base(info, cb_index);
	uint32_t fsr = ops->rd32(ops->ctx, cb + SMMU_CB_FSR);
	if (cb_far_out != NULL) {
		uint32_t lo = ops->rd32(ops->ctx, cb + SMMU_CB_FAR);
		uint32_t hi = ops->rd32(ops->ctx, cb + SMMU_CB_FAR + 4u);
		*cb_far_out = ((uint64_t)hi << 32) | (uint64_t)lo;
	}
	if (cb_fsynr0_out != NULL) {
		*cb_fsynr0_out = ops->rd32(ops->ctx, cb + SMMU_CB_FSYNR0);
	}
	if (fsr != 0u) {
		ops->wr32(ops->ctx, cb + SMMU_CB_FSR, fsr);
		if ((fsr & (1u << 30)) != 0u) {
			/* Terminate any stalled transaction (CB_RESUME TnR=1). */
			ops->wr32(ops->ctx, cb + SMMU_CB_RESUME, 1u);
		}
		smmu_mb();
	}
	return fsr;
}
