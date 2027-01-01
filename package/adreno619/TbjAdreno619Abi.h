#ifndef TBJ_ADRENO619_ABI_H
#define TBJ_ADRENO619_ABI_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Exact C dispatch boundary consumed by hackios-xnu-kernel's AnnibaleGPU.cpp
 * (xnu/files/iokit/Kernel/AnnibaleGPU.cpp @ 80ace494a74bba8ea6f76c5cafd75cf1da564b60,
 * mirrored from xnu/files/bsd/dev/annibale/annibale_gpu_dispatch.c).
 *
 * Implementing this ABI in TbjAdreno619 lets AnnibaleGPU.cpp, userland
 * tools/mesa/annibale-drm/, libannibaleair.dylib, and AnnibaleMetalDevice
 * run unmodified above the Adreno 619 backend.
 */

/* Refusal codes returned via *refusal from annibale_gpu_address(). */
#define TBJ_GPU_REFUSE_NOT_READY    1u
#define TBJ_GPU_REFUSE_NO_RANGE     2u
#define TBJ_GPU_REFUSE_NO_TABLE     3u

/* MSM_PARAM_* keys queried by annibale_gpu_parameter(). */
#define TBJ_MSM_PARAM_GPU_ID        0x01u
#define TBJ_MSM_PARAM_GMEM_SIZE     0x02u
#define TBJ_MSM_PARAM_CHIP_ID       0x03u
#define TBJ_MSM_PARAM_MAX_FREQ      0x04u
#define TBJ_MSM_PARAM_GMEM_BASE     0x06u
#define TBJ_MSM_PARAM_PRIORITIES    0x07u
#define TBJ_MSM_PARAM_PP_PGTABLE    0x08u
#define TBJ_MSM_PARAM_FAULTS        0x09u
#define TBJ_MSM_PARAM_SUSPENDS      0x0au
#define TBJ_MSM_PARAM_HIGHEST_BANK  0x10u
#define TBJ_MSM_PARAM_RAYTRACING    0x11u
#define TBJ_MSM_PARAM_UCHE_TRAP     0x14u

/* UserClient externalMethod selectors (low byte of DRM ioctl code). */
enum {
	TBJ_DRM_GEM_CLOSE           = 0x09,
	TBJ_MSM_GET_PARAM           = 0x40,
	TBJ_MSM_SET_PARAM           = 0x41,
	TBJ_MSM_GEM_NEW             = 0x42,
	TBJ_MSM_GEM_INFO            = 0x43,
	TBJ_MSM_GEM_CPU_PREP        = 0x44,
	TBJ_MSM_GEM_CPU_FINI        = 0x45,
	TBJ_MSM_GEM_SUBMIT          = 0x46,
	TBJ_MSM_WAIT_FENCE          = 0x47,
	TBJ_MSM_GEM_MADVISE         = 0x48,
	TBJ_MSM_SUBMITQUEUE_NEW     = 0x4a,
	TBJ_MSM_SUBMITQUEUE_CLOSE   = 0x4b,
	TBJ_MSM_SUBMITQUEUE_QUERY   = 0x4c,
	TBJ_ANNIBALE_MEMORY         = 0x7c,
	TBJ_ANNIBALE_GPU_WORKED     = 0x7d,
	TBJ_ANNIBALE_SURFACE        = 0x7e,
	TBJ_ANNIBALE_SHOW           = 0x7f,
};

extern uint32_t gpu_va;
extern uint32_t gpu_log;

/* Service lifecycle */
bool annibale_gpu_ready(void);
bool annibale_gpu_accepting(void);
bool annibale_gpu_recover(void);
void annibale_gpu_stop(void);
void annibale_gpu_report(const char *why);

/* Device parameters (returns A619 values for TBJ_MSM_PARAM_*) */
bool annibale_gpu_parameter(uint32_t which, uint64_t *value);

/* GPU VA aperture & page-table mapping (adreno_smmu@3d40000 CB0) */
uint64_t annibale_gpu_address(uint64_t size, uint32_t *refusal);
void annibale_gpu_address_free(uint64_t address, uint64_t size);
void annibale_gpu_space(uint64_t *used, uint32_t *live, uint64_t *largest,
    unsigned *holes, unsigned *most, uint64_t *lost, uint32_t *refused);
bool annibale_gpu_map(uint64_t address, uint64_t phys, bool read_only);
bool annibale_gpu_mapped(void);
bool annibale_gpu_unmap(uint64_t address, uint64_t size);
void annibale_gpu_to_memory(void *start, uint64_t size);

/* Context & command submission (Phase 1: single RB0, no HWSCHED needed on A619) */
int32_t annibale_gpu_context_acquire(uint32_t prio);
void annibale_gpu_context_release(int32_t slot);
bool annibale_gpu_context_healthy(int32_t slot);
uint32_t annibale_gpu_context_faults(int32_t slot);
uint32_t annibale_gpu_submit(const uint64_t *addresses, const uint32_t *words, uint32_t count);
uint32_t annibale_gpu_submit_slot(int32_t slot, const uint64_t *addresses,
    const uint32_t *words, uint32_t count);

/* Fence, progress, IRQ wait, and telemetry */
bool annibale_gpu_done(uint32_t fence);
uint32_t annibale_gpu_irqs(void);
void annibale_gpu_pause(uint32_t seen, uint32_t poll_us, uint32_t longest_us);
uint32_t annibale_gpu_retired(void);
uint32_t annibale_gpu_retired_for(uint32_t fence);
uint32_t annibale_gpu_last(void);
uint32_t annibale_gpu_last_for(int32_t slot);
uint32_t annibale_gpu_depth_target(int32_t slot, uint32_t depth);
bool annibale_gpu_progress(uint64_t *sig);
void annibale_gpu_worked(uint64_t *microseconds, uint32_t *submissions, uint32_t by[7]);
void annibale_gpu_speed(uint32_t *mhz, uint32_t *changes);
void annibale_gpu_speed_idle(void);

#ifdef __cplusplus
}
#endif

#endif /* TBJ_ADRENO619_ABI_H */
