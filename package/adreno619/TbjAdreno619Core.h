// SPDX-License-Identifier: BSD-2-Clause-Patent
// Locked core backend API for the TB-J607F Adreno 619 live GPU driver (Stage 4A).
// Implemented by TbjAdreno619Probe.cpp (the Stage 3 bring-up that owns the SMMU, CP and
// GMU state); consumed by TbjAdreno619Accel.cpp (AGXAccelerator / NativeAdrenoGpuPublished).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <IOKit/IOMemoryDescriptor.h>

#ifdef __cplusplus
extern "C" {
#endif

/* True once Stage 3 SELFTEST passed and the CP is live for client submissions. */
bool tbj_gpu_core_ready(void);
/* True if bidirectional hardware IO-coherence (WB-IS SMMU PTEs) passed probe. */
bool tbj_gpu_core_is_coherent(void);

/* NativeAdrenoAbiParams / NativeAdrenoAbiDeviceInfo for the A619 (see TbjNativeAdrenoABI.h). */
void tbj_gpu_core_get_params(void *out);            /* NativeAdrenoAbiParams * */
void tbj_gpu_core_get_device_info(void *out);       /* NativeAdrenoAbiDeviceInfo * */

/* Map [iova, iova+size) of a prepared descriptor into GPU CB0.
 * ro: read-only PTE; wb: write-back (vs non-cacheable); sh: 2 outer / 3 inner. */
int tbj_gpu_core_map_pages(uint64_t iova, IOMemoryDescriptor *mem, uint64_t size,
    bool ro, bool wb, uint32_t sh);
void tbj_gpu_core_unmap_pages(uint64_t iova, uint64_t size);

/* Submit `count` indirect buffers; returns a nonzero fence, or 0 on failure. */
uint32_t tbj_gpu_core_submit(const uint64_t *ib_iovas, const uint32_t *ib_dwords, uint32_t count);

/* Poll the fence until retired or the timeout expires (ns; 0 = poll once). */
bool tbj_gpu_core_wait_fence(uint32_t fence, uint64_t timeout_ns);

/* GPU always-on counter and fault/suspend counters. */
uint64_t tbj_gpu_core_timestamp(void);
void tbj_gpu_core_status(uint64_t *faults, uint64_t *suspends);

/* Clean a descriptor's pages to PoP before GPU use (imported host memory). */
void tbj_gpu_core_flush_desc(IOMemoryDescriptor *mem, uint64_t size);

/* Implemented by TbjAdreno619Accel.cpp; called by the probe after the IB1 selftest. */
void tbj_adreno619_publish_services(void);

#ifdef __cplusplus
}
#endif