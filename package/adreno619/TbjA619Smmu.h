#ifndef TBJ_A619_SMMU_H
#define TBJ_A619_SMMU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ARM SMMU-v2 (qcom,sm6350-smmu-v2) driver core for adreno_smmu@0x03d40000.
 * Dedicated to GPU (SID 0 -> CB 0) and GMU (SID 5 -> CB 1); never touches apps_smmu.
 */
struct tbj_a619_smmu_ops {
	uint32_t (*rd32)(void *ctx, uint64_t phys);
	void (*wr32)(void *ctx, uint64_t phys, uint32_t val);
	void (*wr64)(void *ctx, uint64_t phys, uint64_t val);
	void (*delay_us)(void *ctx, uint32_t us);
	void *(*alloc_pt_page)(void *ctx, uint64_t *phys_out);
	void *(*pt_phys_to_virt)(void *ctx, uint64_t phys);
	void (*dcache_clean)(void *ctx, const void *addr, size_t len);
	void *ctx;
};

struct tbj_a619_smmu_info {
	uint32_t idr0;
	uint32_t idr1;
	uint32_t idr2;
	uint32_t scr0;
	uint32_t sgfsr;
	uint32_t num_smr;
	uint32_t num_cb;
	uint32_t page_size;
	uint32_t num_pages;      /* pages in GR0+GR1 before CB0 */
};

struct tbj_a619_smmu_domain {
	uint32_t cb_index;
	uint32_t smr_index;
	uint32_t stream_id;
	uint16_t asid;           /* 16-bit ASID programmed in TTBR0[63:48] */
	void *l1_virt;           /* 4 KiB L1 table (covers 4 GiB via 4 entries x 1 GiB) */
	uint64_t l1_phys;
};

/* Strictly read-only snapshot of adreno_smmu@0x03d40000 (safe for Run #35 probe). */
bool tbj_a619_smmu_probe(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_info *out);

/* Allocate root 4K-granule 3-level (39-bit / 4 GiB VA) stage-1 table for a CB. */
int tbj_a619_smmu_domain_init(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_domain *dom, uint32_t cb_index,
    uint32_t smr_index, uint32_t stream_id);

/*
 * Map one 4 KiB page inside [0, TBJ_A619_VA_END) (ADRENO_QUIRK_4GB_VA).
 * Protects against out-of-range IOVA and missing table allocation.
 */
int tbj_a619_smmu_map_4k(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_domain *dom, uint64_t iova, uint64_t phys,
    bool read_only, bool device_mem);

/*
 * Map one 4 KiB page with explicit cacheability/shareability.
 * writeback=false -> Normal NC (MAIR idx 0), writeback=true -> Normal WB (MAIR idx 1).
 * shareability=2 -> OSH, else ISH.  device_mem=true overrides to Device.
 */
int tbj_a619_smmu_map_4k_attr(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_domain *dom, uint64_t iova, uint64_t phys,
    bool read_only, bool writeback, uint32_t shareability);

/* Unmap one 4 KiB page (clears L3 descriptor and cleans cache line). */
int tbj_a619_smmu_unmap_4k(const struct tbj_a619_smmu_ops *ops,
    struct tbj_a619_smmu_domain *dom, uint64_t iova);

/* Program SMR/S2CR/CBAR/CBA2R/TTBR0/TCR/MAIR0/SCTLR for one domain (stage-1 4K). */
int tbj_a619_smmu_attach(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info,
    const struct tbj_a619_smmu_domain *dom);

/* Switch CB TTBR0 to `dom` (caller must guarantee GPU is idle) and invalidate its ASID. */
int tbj_a619_smmu_switch_ttbr0(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info,
    const struct tbj_a619_smmu_domain *dom);

/* Issue CB TLB invalidate for a specific ASID + sync and poll TLBSTATUS. */
int tbj_a619_smmu_tlb_sync_asid(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info, uint32_t cb_index, uint16_t asid);

/* Issue CB TLB invalidate (ASID 0) + sync and poll TLBSTATUS. */
int tbj_a619_smmu_tlb_sync(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info, uint32_t cb_index);

/* Read and clear global/context fault registers (returns CB FSR). */
uint32_t tbj_a619_smmu_read_clear_faults(const struct tbj_a619_smmu_ops *ops,
    const struct tbj_a619_smmu_info *info, uint32_t cb_index,
    uint64_t *cb_far_out, uint32_t *cb_fsynr0_out);

#ifdef __cplusplus
}
#endif

#endif /* TBJ_A619_SMMU_H */
