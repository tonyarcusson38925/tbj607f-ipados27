// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stage 4A live GPU services for the TB-J607F Adreno 619 (SM7225 / lagoon).
//
// Publishes two registry services once the Stage 3 bring-up + IB1 selftest pass:
//   - AGXAccelerator (derives from the original 24A446 IOAcceleratorES base, bound
//     to the audited constructor/destructor/metaclass via generated stubs), so the
//     original Metal discovery (IOServiceMatching("IOAcceleratorES") -> MetalPluginName)
//     sees the GPU; and
//   - NativeAdrenoGpuPublished, a plain IOService for direct unsandboxed clients.
// Both hand out AGXDeviceUserClient, which speaks UniXNU's NativeAdrenoABI v2
// (TbjNativeAdrenoABI.h), tunneled ({'NTNL', method} 8-byte header) or direct.
//
// This object is "late"-staged: its __mod_init_func entry is stripped and the static
// initializer is exported so the board probe runs it only after IOGPUFamily has loaded.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/task.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" {
#include "TbjAdreno619Core.h"
#include "TbjNativeAdrenoABI.h"
extern kmod_info_t g_kernel_kmod_info;
void tbj_accel_static_init(void) __asm__("__GLOBAL__sub_I_TbjAdreno619Accel.cpp");
void bootlog_stage(const char *stage) __attribute__((weak_import));
void proc_selfname(char *buf, int size);
int proc_selfpid(void);
extern volatile int native_gpu_addon_files __attribute__((weak_import));
extern volatile int native_gpu_addon_written __attribute__((weak_import));
extern volatile int native_gpu_addon_same __attribute__((weak_import));
extern volatile int native_gpu_addon_failed __attribute__((weak_import));
extern volatile int native_gpu_addon_error __attribute__((weak_import));
extern volatile int native_gpu_addon_stage __attribute__((weak_import));
extern volatile int native_gpu_addon_status __attribute__((weak_import));
extern volatile int native_gpu_addon2_stage __attribute__((weak_import));
extern volatile int native_gpu_addon2_status __attribute__((weak_import));
}

// Audited 24A446 IOAcceleratorES base class (136 bytes, 168 slots, zero overrides).
class IOAcceleratorES : public IOService {
    OSDeclareAbstractStructors(IOAcceleratorES)
};
static_assert(sizeof(IOService) == 136 && sizeof(IOAcceleratorES) == 136,
    "Qualified 24A446 IOAcceleratorES base extent");

namespace {

static constexpr uint32_t kTunnelMagic = 0x4e544e4cu; // "NTNL"
static constexpr uint32_t kProbeSelector = 0xffffffffu;

static constexpr uint32_t kMaxBos = 4096u;
static constexpr uint32_t kMaxQueues = 64u;
static constexpr uint64_t kWiredBudget = 1536ull << 20; // 1.5 GiB across 6 GiB DRAM
static constexpr uint64_t kMaxBoBytes = 256ull << 20;
static constexpr uint64_t kPaLimit36Bit = 1ull << 36;
static constexpr uint64_t kPaMask36Bit = 0x0000000ffffff000ull;

struct Bo {
    IOMemoryDescriptor *desc;
    uint8_t *kva;
    uint64_t bytes;
    uint64_t iova;
    bool mapped;
    bool imported;
    bool readOnly;
    bool needsFlush;
    uint32_t cpuMapCount;
    uint32_t cpuToken;
    uint32_t lastFence;
    uint32_t metaBytes;
    char meta[NativeAdrenoAbiMetadataBytes];
};

static uint64_t gWiredBytes = 0;
static IOLock *gWiredLock = nullptr;
static volatile uint32_t gOpenCount = 0;
static volatile uint32_t gMarkCount = 0;
static volatile uint32_t gSubmitCount = 0;
static volatile uint32_t gWaitCount = 0;
static volatile uint32_t gImportCount = 0;
static char gStreamBuf[68];
static uint32_t gStreamLen = 0;
static uint32_t gStreamLogged = 0;

static void accelLog(const char *msg) {
    IOLog("%s\n", msg);
    if (bootlog_stage) {
        bootlog_stage(msg);
    }
}

static void flushStreamText() {
    if (gStreamLen > 0 && gStreamLogged < 16u) {
        gStreamBuf[gStreamLen] = '\0';
        char sline[96];
        snprintf(sline, sizeof(sline), "tbj-gpu: s4c txt: %s", gStreamBuf);
        accelLog(sline);
        gStreamLogged++;
    }
    gStreamLen = 0;
}

static bool wiredTake(uint64_t bytes) {
    if (!gWiredLock) {
        IOLock *l = IOLockAlloc();
        if (!l) return false;
        if (!__sync_bool_compare_and_swap(&gWiredLock, nullptr, l)) {
            IOLockFree(l);
        }
    }
    IOLockLock(gWiredLock);
    bool ok = (bytes <= kWiredBudget) && (gWiredBytes <= kWiredBudget - bytes);
    if (ok) gWiredBytes += bytes;
    IOLockUnlock(gWiredLock);
    return ok;
}

static void wiredGive(uint64_t bytes) {
    if (!gWiredLock) return;
    IOLockLock(gWiredLock);
    if (gWiredBytes >= bytes) gWiredBytes -= bytes;
    else gWiredBytes = 0;
    IOLockUnlock(gWiredLock);
}

static bool checkDescPa36(IOMemoryDescriptor *desc, uint64_t bytes) {
    IOByteCount off = 0;
    while (off < static_cast<IOByteCount>(bytes)) {
        IOByteCount segLen = 0;
        addr64_t seg = desc->getPhysicalSegment(off, &segLen);
        if (seg == 0 || seg >= kPaLimit36Bit || segLen == 0) {
            return false;
        }
        off += segLen;
    }
    return true;
}

} // namespace

class AGXDeviceUserClient : public IOUserClient {
    OSDeclareDefaultStructors(AGXDeviceUserClient)
public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type,
        OSDictionary *properties) APPLE_KEXT_OVERRIDE;
    bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
    void stop(IOService *provider) APPLE_KEXT_OVERRIDE;
    void free(void) APPLE_KEXT_OVERRIDE;
    IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
    IOReturn clientDied(void) APPLE_KEXT_OVERRIDE;
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
        IOMemoryDescriptor **memory) APPLE_KEXT_OVERRIDE;
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *arguments,
        IOExternalMethodDispatch *dispatch = nullptr, OSObject *target = nullptr,
        void *reference = nullptr) APPLE_KEXT_OVERRIDE;

private:
    task_t fTask;
    UInt32 fType;
    IOLock *fLock;
    void *fVm;
    Bo *fBos;
    bool fQueueBusy[kMaxQueues + 1];
    uint32_t fNextQueue;
    uint32_t fLastSubmitFence;
    uint32_t fLastFlushedFence;
    bool fAlive;

    Bo *boForLocked(uint64_t handle);
    void freeBoLocked(Bo &bo);
    void releaseAllBos();
    IOReturn dispatchMethod(uint32_t method, const void *in, uint32_t inSize,
        void *out, uint32_t outSize);
    IOReturn doQuery(void *out, uint32_t outSize);
    IOReturn doGetDeviceInfo(void *out, uint32_t outSize);
    IOReturn doBoAlloc(const void *in, uint32_t inSize, void *out, uint32_t outSize);
    IOReturn doBoImport(const void *in, uint32_t inSize, void *out, uint32_t outSize);
    IOReturn doBoMap(const void *in, uint32_t inSize, void *out, uint32_t outSize);
    IOReturn doBoFree(const void *in, uint32_t inSize);
    IOReturn doSubmit(const void *in, uint32_t inSize, void *out, uint32_t outSize);
    IOReturn doWaitFence(const void *in, uint32_t inSize);
    IOReturn doGetTimestamp(void *out, uint32_t outSize);
    IOReturn doGetStatus(void *out, uint32_t outSize);
    IOReturn doSetMetadata(const void *in, uint32_t inSize);
    IOReturn doGetMetadata(const void *in, uint32_t inSize, void *out, uint32_t outSize);
    IOReturn doCreateQueue(const void *in, uint32_t inSize, void *out, uint32_t outSize);
    IOReturn doCloseQueue(const void *in, uint32_t inSize);
    IOReturn doBoCpuMap(const void *in, uint32_t inSize, void *out, uint32_t outSize);
    IOReturn doBoCpuUnmap(const void *in, uint32_t inSize);
};
OSDefineMetaClassAndStructors(AGXDeviceUserClient, IOUserClient)

bool AGXDeviceUserClient::initWithTask(task_t owningTask, void *securityID,
    UInt32 type, OSDictionary *properties) {
    if (!IOUserClient::initWithTask(owningTask, securityID, type, properties)) {
        return false;
    }
    fTask = owningTask;
    fType = type;
    fLock = nullptr;
    fVm = nullptr;
    fBos = nullptr;
    memset(fQueueBusy, 0, sizeof(fQueueBusy));
    fNextQueue = 1u;
    fLastSubmitFence = 0u;
    fLastFlushedFence = 0u;
    fAlive = false;
    return true;
}

bool AGXDeviceUserClient::start(IOService *provider) {
    if (!tbj_gpu_core_ready()) {
        return false;
    }
    if (!IOUserClient::start(provider)) {
        return false;
    }
    fLock = IOLockAlloc();
    fBos = static_cast<Bo *>(IOMallocZero(sizeof(Bo) * (kMaxBos + 1u)));
    if (fType != 0x4148u) {
        fVm = tbj_gpu_core_vm_create();
    }
    if (!fLock || !fBos || (fType != 0x4148u && !fVm)) {
        if (fVm) { tbj_gpu_core_vm_destroy(fVm); fVm = nullptr; }
        if (fBos) { IOFree(fBos, sizeof(Bo) * (kMaxBos + 1u)); fBos = nullptr; }
        if (fLock) { IOLockFree(fLock); fLock = nullptr; }
        IOUserClient::stop(provider);
        return false;
    }
    fAlive = true;
    return true;
}

void AGXDeviceUserClient::stop(IOService *provider) {
    fAlive = false;
    releaseAllBos();
    if (fVm) {
        tbj_gpu_core_vm_destroy(fVm);
        fVm = nullptr;
    }
    IOUserClient::stop(provider);
}

void AGXDeviceUserClient::free(void) {
    releaseAllBos();
    if (fVm) {
        tbj_gpu_core_vm_destroy(fVm);
        fVm = nullptr;
    }
    if (fBos) {
        IOFree(fBos, sizeof(Bo) * (kMaxBos + 1u));
        fBos = nullptr;
    }
    if (fLock) {
        IOLockFree(fLock);
        fLock = nullptr;
    }
    IOUserClient::free();
}

Bo *AGXDeviceUserClient::boForLocked(uint64_t handle) {
    if (!fBos || handle == 0 || handle > kMaxBos) return nullptr;
    Bo &bo = fBos[handle];
    return bo.desc ? &bo : nullptr;
}

void AGXDeviceUserClient::freeBoLocked(Bo &bo) {
    if (!bo.desc) return;
    // Wait for GPU retirement BEFORE unmapping or completing pages.
    if (bo.lastFence) {
        uint32_t fence = bo.lastFence;
        bo.lastFence = 0;
        if (fLock) IOLockUnlock(fLock);
        (void)tbj_gpu_core_wait_fence(fence, 1000000000ull);
        if (fLock) IOLockLock(fLock);
        if (!bo.desc) return;
    }
    if (bo.mapped) {
        tbj_gpu_core_vm_unmap_pages(fVm, bo.iova, bo.bytes);
        bo.mapped = false;
    }
    IOMemoryDescriptor *desc = bo.desc;
    uint64_t bytes = bo.bytes;
    memset(&bo, 0, sizeof(bo));
    // Tear down any remaining user mappings before completing/releasing the descriptor.
    if (fLock) IOLockUnlock(fLock);
    while (removeMappingForDescriptor(desc)) {}
    if (fLock) IOLockLock(fLock);
    // Both alloc'd and imported BOs are stored only after prepare() succeeds.
    desc->complete();
    desc->release();
    wiredGive(bytes);
}

void AGXDeviceUserClient::releaseAllBos() {
    if (!fLock || !fBos) return;
    // Drain all submissions from this client before unmapping any non-IB BOs.
    IOLockLock(fLock);
    uint32_t drainFence = fLastSubmitFence;
    fLastSubmitFence = 0u;
    IOLockUnlock(fLock);
    if (drainFence != 0u) {
        (void)tbj_gpu_core_wait_fence(drainFence, 2000000000ull);
    }
    IOLockLock(fLock);
    for (uint32_t i = 1u; i <= kMaxBos; i++) {
        if (fBos[i].desc) {
            freeBoLocked(fBos[i]);
        }
    }
    IOLockUnlock(fLock);
}

IOReturn AGXDeviceUserClient::clientClose(void) {
    fAlive = false;
    releaseAllBos();
    terminate();
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::clientDied(void) {
    return clientClose();
}

IOReturn AGXDeviceUserClient::clientMemoryForType(UInt32 type, IOOptionBits *options,
    IOMemoryDescriptor **memory) {
    if (memory) *memory = nullptr;
    if (!fAlive || !fLock || !fBos) return kIOReturnNotOpen;
    IOLockLock(fLock);
    for (uint32_t i = 1u; i <= kMaxBos; i++) {
        Bo &bo = fBos[i];
        if (bo.desc && !bo.imported && bo.cpuMapCount > 0 && bo.cpuToken == type) {
            if (options) *options = kIOMapAnywhere | kIOMapCopybackCache;
            if (memory) {
                bo.desc->retain();
                *memory = bo.desc;
            }
            IOLockUnlock(fLock);
            return kIOReturnSuccess;
        }
    }
    IOLockUnlock(fLock);
    return kIOReturnBadArgument;
}

IOReturn AGXDeviceUserClient::externalMethod(uint32_t selector,
    IOExternalMethodArguments *arguments, IOExternalMethodDispatch *,
    OSObject *, void *) {
    if (!fAlive || !arguments) return kIOReturnBadArgument;
    if (arguments->structureInput && arguments->structureInputSize >= 8u) {
        uint32_t magic = 0, method = 0;
        __builtin_memcpy(&magic, arguments->structureInput, 4u);
        __builtin_memcpy(&method,
            static_cast<const uint8_t *>(arguments->structureInput) + 4u, 4u);
        if (magic == kTunnelMagic) {
            if (method == kProbeSelector) return kIOReturnSuccess;
            return dispatchMethod(method,
                static_cast<const uint8_t *>(arguments->structureInput) + 8u,
                arguments->structureInputSize - 8u,
                arguments->structureOutput, arguments->structureOutputSize);
        }
    }
    return dispatchMethod(selector,
        arguments->structureInput, arguments->structureInputSize,
        arguments->structureOutput, arguments->structureOutputSize);
}

IOReturn AGXDeviceUserClient::dispatchMethod(uint32_t method, const void *in,
    uint32_t inSize, void *out, uint32_t outSize) {
    switch (method) {
    case NativeAdrenoMethodQuery:         return doQuery(out, outSize);
    case NativeAdrenoMethodBoAlloc:       return doBoAlloc(in, inSize, out, outSize);
    case NativeAdrenoMethodBoMap:         return doBoMap(in, inSize, out, outSize);
    case NativeAdrenoMethodBoFree:        return doBoFree(in, inSize);
    case NativeAdrenoMethodSubmit:        return doSubmit(in, inSize, out, outSize);
    case NativeAdrenoMethodWaitFence:     return doWaitFence(in, inSize);
    case NativeAdrenoMethodGetTimestamp:  return doGetTimestamp(out, outSize);
    case NativeAdrenoMethodGetStatus:     return doGetStatus(out, outSize);
    case NativeAdrenoMethodSetMetadata:   return doSetMetadata(in, inSize);
    case NativeAdrenoMethodGetMetadata:   return doGetMetadata(in, inSize, out, outSize);
    case NativeAdrenoMethodCreateQueue:   return doCreateQueue(in, inSize, out, outSize);
    case NativeAdrenoMethodCloseQueue:    return doCloseQueue(in, inSize);
    case NativeAdrenoMethodBoCpuMap:      return doBoCpuMap(in, inSize, out, outSize);
    case NativeAdrenoMethodBoCpuUnmap:    return doBoCpuUnmap(in, inSize);
    case NativeAdrenoMethodGetDeviceInfo: return doGetDeviceInfo(out, outSize);
    case NativeAdrenoMethodBoImport:      return doBoImport(in, inSize, out, outSize);
    case NativeAdrenoMethodSetPriority:
    case NativeAdrenoMethodNote:          return kIOReturnSuccess;
    default:                              return kIOReturnUnsupported;
    }
}

IOReturn AGXDeviceUserClient::doQuery(void *out, uint32_t outSize) {
    if (!out || outSize < sizeof(NativeAdrenoAbiParams)) return kIOReturnBadArgument;
    tbj_gpu_core_get_params(out);
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doGetDeviceInfo(void *out, uint32_t outSize) {
    if (!out || outSize < sizeof(NativeAdrenoAbiDeviceInfo)) return kIOReturnBadArgument;
    tbj_gpu_core_get_device_info(out);
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoAlloc(const void *in, uint32_t inSize,
    void *out, uint32_t outSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiBoAlloc) ||
        !out || outSize < sizeof(NativeAdrenoAbiBoAllocReply)) {
        return kIOReturnBadArgument;
    }
    NativeAdrenoAbiBoAlloc req;
    __builtin_memcpy(&req, in, sizeof(req));
    if (req.bytes == 0 || req.bytes > kMaxBoBytes || (req.bytes & 0xfffull) != 0) {
        return kIOReturnBadArgument;
    }
    if (req.align_log2 < 12u || req.align_log2 > 24u) {
        return kIOReturnBadArgument;
    }
    if (!wiredTake(req.bytes)) return kIOReturnNoMemory;

    IOOptionBits opts = static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryKernelUserShared) |
        static_cast<IOOptionBits>(kIOMapCopybackCache);
    if (req.contiguous == 1u) {
        opts |= static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous);
    }
    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
        kernel_task, opts, static_cast<mach_vm_size_t>(req.bytes), kPaMask36Bit);
    if (!desc) {
        wiredGive(req.bytes);
        return kIOReturnNoMemory;
    }
    if (desc->prepare() != kIOReturnSuccess) {
        desc->release();
        wiredGive(req.bytes);
        return kIOReturnNoMemory;
    }
    if (!checkDescPa36(desc, req.bytes)) {
        desc->complete();
        desc->release();
        wiredGive(req.bytes);
        return kIOReturnNoMemory;
    }

    uint8_t *kva = static_cast<uint8_t *>(desc->getBytesNoCopy());
    // Turnip internal BOs rely on fresh allocations being zero-filled.
    if (kva) {
        memset(kva, 0, static_cast<size_t>(req.bytes));
        if (!tbj_gpu_core_is_coherent()) {
            tbj_gpu_core_flush_desc(desc, req.bytes);
        }
    }

    IOLockLock(fLock);
    uint64_t handle = 0;
    for (uint32_t i = 1u; i <= kMaxBos; i++) {
        if (!fBos[i].desc) { handle = i; break; }
    }
    if (!handle) {
        IOLockUnlock(fLock);
        desc->complete();
        desc->release();
        wiredGive(req.bytes);
        return kIOReturnNoResources;
    }
    Bo &bo = fBos[handle];
    memset(&bo, 0, sizeof(bo));
    bo.desc = desc;
    bo.kva = kva;
    bo.bytes = req.bytes;
    IOLockUnlock(fLock);

    NativeAdrenoAbiBoAllocReply reply = { handle };
    __builtin_memcpy(out, &reply, sizeof(reply));
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoImport(const void *in, uint32_t inSize,
    void *out, uint32_t outSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiBoImport) ||
        !out || outSize < sizeof(NativeAdrenoAbiBoAllocReply)) {
        return kIOReturnBadArgument;
    }
    NativeAdrenoAbiBoImport req;
    __builtin_memcpy(&req, in, sizeof(req));
    if (req.bytes == 0 || req.bytes > kMaxBoBytes ||
        (req.bytes & 0xfffull) != 0 || (req.address & 0xfffull) != 0) {
        return kIOReturnBadArgument;
    }
    if (!wiredTake(req.bytes)) return kIOReturnNoMemory;

    task_t task = fTask ? fTask : current_task();
    bool readOnly = false;
    IOOptionBits rwOpts = static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryMapperNone);
    IOMemoryDescriptor *desc = IOMemoryDescriptor::withAddressRange(
        static_cast<mach_vm_address_t>(req.address),
        static_cast<mach_vm_size_t>(req.bytes),
        rwOpts | static_cast<IOOptionBits>(kIOMemoryPersistent), task);
    if (!desc) {
        desc = IOMemoryDescriptor::withAddressRange(
            static_cast<mach_vm_address_t>(req.address),
            static_cast<mach_vm_size_t>(req.bytes), rwOpts, task);
    }
    bool prepared = (desc && desc->prepare() == kIOReturnSuccess);
    if (!prepared) {
        if (desc) desc->release();
        IOOptionBits roOpts = static_cast<IOOptionBits>(kIODirectionOut) |
            static_cast<IOOptionBits>(kIOMemoryMapperNone);
        desc = IOMemoryDescriptor::withAddressRange(
            static_cast<mach_vm_address_t>(req.address),
            static_cast<mach_vm_size_t>(req.bytes),
            roOpts | static_cast<IOOptionBits>(kIOMemoryPersistent), task);
        if (!desc) {
            desc = IOMemoryDescriptor::withAddressRange(
                static_cast<mach_vm_address_t>(req.address),
                static_cast<mach_vm_size_t>(req.bytes), roOpts, task);
        }
        prepared = (desc && desc->prepare() == kIOReturnSuccess);
        if (!prepared) {
            if (desc) desc->release();
            wiredGive(req.bytes);
            return kIOReturnBadArgument;
        }
        readOnly = true;
    }
    if (!checkDescPa36(desc, req.bytes)) {
        desc->complete();
        desc->release();
        wiredGive(req.bytes);
        return kIOReturnNoMemory;
    }

    IOLockLock(fLock);
    uint64_t handle = 0;
    for (uint32_t i = 1u; i <= kMaxBos; i++) {
        if (!fBos[i].desc) { handle = i; break; }
    }
    if (!handle) {
        IOLockUnlock(fLock);
        desc->complete();
        desc->release();
        wiredGive(req.bytes);
        return kIOReturnNoResources;
    }
    Bo &bo = fBos[handle];
    memset(&bo, 0, sizeof(bo));
    bo.desc = desc;
    bo.bytes = req.bytes;
    bo.imported = true;
    bo.readOnly = readOnly;
    IOLockUnlock(fLock);

    uint32_t impN = __atomic_add_fetch(&gImportCount, 1u, __ATOMIC_RELAXED);
    if (impN <= 4u || impN == 10u || impN == 25u) {
        char iline[96];
        snprintf(iline, sizeof(iline), "tbj-gpu: s4c import #%u h=%llu bytes=%llu",
            impN, static_cast<unsigned long long>(handle),
            static_cast<unsigned long long>(req.bytes));
        accelLog(iline);
    }

    NativeAdrenoAbiBoAllocReply reply = { handle };
    __builtin_memcpy(out, &reply, sizeof(reply));
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoMap(const void *in, uint32_t inSize,
    void *out, uint32_t outSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiBoMap) ||
        !out || outSize < sizeof(NativeAdrenoAbiBoMapReply)) {
        return kIOReturnBadArgument;
    }
    NativeAdrenoAbiBoMap req;
    __builtin_memcpy(&req, in, sizeof(req));
    if (req.reserved != 0) return kIOReturnUnsupported;
    if ((req.permissions & 1u) == 0) return kIOReturnBadArgument;

    NativeAdrenoAbiDeviceInfo info;
    tbj_gpu_core_get_device_info(&info);

    IOLockLock(fLock);
    Bo *bo = boForLocked(req.handle);
    if (!bo) { IOLockUnlock(fLock); return kIOReturnBadArgument; }
    if (bo->mapped) { IOLockUnlock(fLock); return kIOReturnBusy; }
    if ((req.iova & 0xfffull) != 0 || req.iova < info.va_start ||
        req.iova - info.va_start + bo->bytes > info.va_size) {
        IOLockUnlock(fLock);
        return kIOReturnBadArgument;
    }
    // Reject overlapping GPU VA mappings within the same client address space.
    uint64_t reqEnd = req.iova + bo->bytes;
    for (uint32_t i = 1u; i <= kMaxBos; i++) {
        const Bo &other = fBos[i];
        if (other.desc && other.mapped) {
            uint64_t oEnd = other.iova + other.bytes;
            if (req.iova < oEnd && other.iova < reqEnd) {
                IOLockUnlock(fLock);
                return kIOReturnBusy;
            }
        }
    }
    // Match upstream NativeAdrenoUserClient::mapBo: owned BOs and read-only imports
    // use WB-IS IO-coherent PTEs; writable imported IOSurfaces use NC (wb=0, sh=2)
    // with explicit CPU cache maintenance around submit/wait to avoid sysmem WB-IS
    // cache-clean hangs and ensure GOP CPU copy observes fresh DRAM pixels.
    uint32_t perms = bo->readOnly ? (req.permissions & ~2u) : req.permissions;
    bool writableImport = bo->imported && ((perms & 2u) != 0);
    bool hwCoh = tbj_gpu_core_is_coherent();
    bool wb = writableImport ? false : (hwCoh ? true : false);
    uint32_t sh = writableImport ? 2u : (hwCoh ? 3u : 2u);
    int rc = tbj_gpu_core_vm_map_pages(fVm, req.iova, bo->desc, bo->bytes,
        (perms & 2u) == 0, wb, sh);
    if (rc != 0) {
        IOLockUnlock(fLock);
        return kIOReturnError;
    }
    bo->iova = req.iova;
    bo->mapped = true;
    bo->needsFlush = writableImport || !hwCoh;
    IOLockUnlock(fLock);

    NativeAdrenoAbiBoMapReply reply = { req.iova };
    __builtin_memcpy(out, &reply, sizeof(reply));
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoFree(const void *in, uint32_t inSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiBoFree)) return kIOReturnBadArgument;
    NativeAdrenoAbiBoFree req;
    __builtin_memcpy(&req, in, sizeof(req));
    IOLockLock(fLock);
    Bo *bo = boForLocked(req.handle);
    if (!bo) { IOLockUnlock(fLock); return kIOReturnBadArgument; }
    freeBoLocked(*bo);
    IOLockUnlock(fLock);
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doSubmit(const void *in, uint32_t inSize,
    void *out, uint32_t outSize) {
    if (!in || inSize < 32u || !out || outSize < sizeof(NativeAdrenoAbiSubmitReply)) {
        return kIOReturnBadArgument;
    }
    const uint8_t *raw = static_cast<const uint8_t *>(in);
    uint32_t bufferCount = 0, reserved = 0;
    uint64_t queue = 0, waitFence = 0, waitTimeoutNs = 0;
    __builtin_memcpy(&bufferCount, raw + 0u, 4u);
    __builtin_memcpy(&reserved, raw + 4u, 4u);
    __builtin_memcpy(&queue, raw + 8u, 8u);
    __builtin_memcpy(&waitFence, raw + 16u, 8u);
    __builtin_memcpy(&waitTimeoutNs, raw + 24u, 8u);
    (void)queue;

    if (bufferCount == 0 || bufferCount > NativeAdrenoAbiMaxBuffers) {
        return kIOReturnBadArgument;
    }
    uint32_t importCount = 0;
    if ((reserved & NativeAdrenoSubmitScopedImports) != 0) {
        importCount = reserved & NativeAdrenoSubmitScopedImportMask;
        if (bufferCount + importCount > NativeAdrenoAbiScopedMaxBuffers) {
            return kIOReturnBadArgument;
        }
    } else if (reserved != 0) {
        return kIOReturnBadArgument;
    }
    size_t need = 32u + 24u * static_cast<size_t>(bufferCount + importCount);
    if (inSize < need) return kIOReturnBadArgument;

    if (waitFence != 0 &&
        !tbj_gpu_core_wait_fence(static_cast<uint32_t>(waitFence), waitTimeoutNs)) {
        return kIOReturnTimeout;
    }

    const uint8_t *bufs = raw + 32u;
    uint64_t ibIovas[NativeAdrenoAbiMaxBuffers];
    uint32_t ibDwords[NativeAdrenoAbiMaxBuffers];

    IOLockLock(fLock);
    for (uint32_t i = 0; i < bufferCount; i++) {
        uint64_t handle = 0, iova = 0, bytes = 0;
        __builtin_memcpy(&handle, bufs + 24u * i + 0u, 8u);
        __builtin_memcpy(&iova, bufs + 24u * i + 8u, 8u);
        __builtin_memcpy(&bytes, bufs + 24u * i + 16u, 8u);
        Bo *bo = boForLocked(handle);
        if (!bo || !bo->mapped || bytes == 0 || (bytes & 3ull) != 0 ||
            iova < bo->iova || iova - bo->iova + bytes > bo->bytes) {
            IOLockUnlock(fLock);
            return kIOReturnBadArgument;
        }
        if (bo->imported && !bo->needsFlush && !tbj_gpu_core_is_coherent()) {
            tbj_gpu_core_flush_desc(bo->desc, bo->bytes);
        }
        ibIovas[i] = iova;
        ibDwords[i] = static_cast<uint32_t>(bytes >> 2);
    }
    for (uint32_t i = 0; i < importCount; i++) {
        const uint8_t *ent = bufs + 24u * (bufferCount + i);
        uint64_t handle = 0, mode = 0;
        __builtin_memcpy(&handle, ent + 0u, 8u);
        __builtin_memcpy(&mode, ent + 16u, 8u);
        Bo *bo = boForLocked(handle);
        if (!bo) {
            IOLockUnlock(fLock);
            return kIOReturnBadArgument;
        }
        if (bo->imported && !bo->needsFlush && !tbj_gpu_core_is_coherent() &&
            (mode == NativeAdrenoScopedImportRead || mode == NativeAdrenoScopedImportReadWrite)) {
            tbj_gpu_core_flush_desc(bo->desc, bo->bytes);
        }
    }

    // Maintain CPU caches for any non-coherent mapped BOs (writable imported IOSurfaces,
    // or all BOs if IO-coherence was not proven) before submission.
    for (uint32_t i = 1u; i <= kMaxBos; i++) {
        if (fBos[i].desc && fBos[i].mapped && fBos[i].needsFlush) {
            tbj_gpu_core_flush_desc(fBos[i].desc, fBos[i].bytes);
        }
    }

    uint32_t fence = tbj_gpu_core_vm_submit(fVm, ibIovas, ibDwords, bufferCount);
    if (fence == 0) {
        IOLockUnlock(fLock);
        return kIOReturnError;
    }
    fLastSubmitFence = fence;
    for (uint32_t i = 0; i < bufferCount + importCount; i++) {
        uint64_t handle = 0;
        __builtin_memcpy(&handle, bufs + 24u * i, 8u);
        Bo *bo = boForLocked(handle);
        if (bo) bo->lastFence = fence;
    }
    IOLockUnlock(fLock);

    uint32_t subN = __atomic_add_fetch(&gSubmitCount, 1u, __ATOMIC_RELAXED);
    if (subN <= 10u || subN == 25u || subN == 50u || subN == 100u || subN == 200u || subN == 500u) {
        char sline[96];
        snprintf(sline, sizeof(sline), "tbj-gpu: s4c sub #%u fence=%u ibs=%u imp=%u",
            subN, fence, bufferCount, importCount);
        accelLog(sline);
    }

    NativeAdrenoAbiSubmitReply reply = { fence };
    __builtin_memcpy(out, &reply, sizeof(reply));
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doWaitFence(const void *in, uint32_t inSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiWaitFence)) return kIOReturnBadArgument;
    NativeAdrenoAbiWaitFence req;
    __builtin_memcpy(&req, in, sizeof(req));
    if (req.fence == 0) return kIOReturnSuccess;
    uint32_t reqFence = static_cast<uint32_t>(req.fence);
    bool done = tbj_gpu_core_wait_fence(reqFence, req.timeout_ns);
    if (done && fLock && fBos) {
        IOLockLock(fLock);
        if (static_cast<int32_t>(reqFence - fLastFlushedFence) > 0) {
            fLastFlushedFence = reqFence;
            for (uint32_t i = 1u; i <= kMaxBos; i++) {
                if (fBos[i].desc && fBos[i].mapped && fBos[i].needsFlush) {
                    tbj_gpu_core_flush_desc(fBos[i].desc, fBos[i].bytes);
                }
            }
        }
        IOLockUnlock(fLock);
    }
    uint32_t waitN = __atomic_add_fetch(&gWaitCount, 1u, __ATOMIC_RELAXED);
    if (waitN <= 3u || waitN == 10u || waitN == 50u) {
        char wline[80];
        snprintf(wline, sizeof(wline), "tbj-gpu: s4c wait #%u fence=%u done=%d",
            waitN, static_cast<uint32_t>(req.fence), done ? 1 : 0);
        accelLog(wline);
    }
    return done ? kIOReturnSuccess : kIOReturnTimeout;
}

IOReturn AGXDeviceUserClient::doGetTimestamp(void *out, uint32_t outSize) {
    if (!out || outSize < sizeof(NativeAdrenoAbiTimestamp)) return kIOReturnBadArgument;
    NativeAdrenoAbiTimestamp ts = { tbj_gpu_core_timestamp() };
    __builtin_memcpy(out, &ts, sizeof(ts));
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doGetStatus(void *out, uint32_t outSize) {
    if (!out || outSize < sizeof(NativeAdrenoAbiStatus)) return kIOReturnBadArgument;
    NativeAdrenoAbiStatus st = {};
    tbj_gpu_core_status(&st.faults, &st.suspends);
    __builtin_memcpy(out, &st, sizeof(st));
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doSetMetadata(const void *in, uint32_t inSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiMetadata)) return kIOReturnBadArgument;
    NativeAdrenoAbiMetadata req;
    __builtin_memcpy(&req, in, sizeof(req));
    if (req.reserved != 0 || req.bytes > NativeAdrenoAbiMetadataBytes) {
        return kIOReturnBadArgument;
    }
    if (req.handle == 0) {
        char msg[NativeAdrenoAbiMetadataBytes + 1];
        uint32_t n = req.bytes;
        if (n) memcpy(msg, req.text, n);
        msg[n] = '\0';
        char line[NativeAdrenoAbiMetadataBytes + 32];
        snprintf(line, sizeof(line), "tbj-gpu: s4b %s", msg);
        accelLog(line);
        return kIOReturnSuccess;
    }
    IOLockLock(fLock);
    Bo *bo = boForLocked(req.handle);
    if (!bo) { IOLockUnlock(fLock); return kIOReturnBadArgument; }
    if (req.bytes) memcpy(bo->meta, req.text, req.bytes);
    bo->metaBytes = req.bytes;
    IOLockUnlock(fLock);
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doGetMetadata(const void *in, uint32_t inSize,
    void *out, uint32_t outSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiMetadata) ||
        !out || outSize < sizeof(NativeAdrenoAbiMetadata)) {
        return kIOReturnBadArgument;
    }
    NativeAdrenoAbiMetadata req;
    __builtin_memcpy(&req, in, sizeof(req));
    IOLockLock(fLock);
    Bo *bo = boForLocked(req.handle);
    if (!bo) { IOLockUnlock(fLock); return kIOReturnBadArgument; }
    NativeAdrenoAbiMetadata reply = {};
    reply.handle = req.handle;
    uint32_t n = bo->metaBytes;
    if (n > req.bytes) n = req.bytes;
    if (n) memcpy(reply.text, bo->meta, n);
    reply.bytes = n;
    IOLockUnlock(fLock);
    __builtin_memcpy(out, &reply, sizeof(reply));
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doCreateQueue(const void *in, uint32_t inSize,
    void *out, uint32_t outSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiQueue) ||
        !out || outSize < sizeof(NativeAdrenoAbiQueueReply)) {
        return kIOReturnBadArgument;
    }
    IOLockLock(fLock);
    uint32_t id = 0;
    for (uint32_t tries = 0; tries < kMaxQueues; tries++) {
        uint32_t cand = fNextQueue++;
        if (fNextQueue > kMaxQueues) fNextQueue = 1u;
        if (!fQueueBusy[cand]) {
            fQueueBusy[cand] = true;
            id = cand;
            break;
        }
    }
    IOLockUnlock(fLock);
    if (!id) return kIOReturnNoResources;
    NativeAdrenoAbiQueueReply reply = { id };
    __builtin_memcpy(out, &reply, sizeof(reply));
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doCloseQueue(const void *in, uint32_t inSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiQueue)) return kIOReturnBadArgument;
    NativeAdrenoAbiQueue req;
    __builtin_memcpy(&req, in, sizeof(req));
    IOLockLock(fLock);
    if (req.queue == 0 || req.queue > kMaxQueues || !fQueueBusy[req.queue]) {
        IOLockUnlock(fLock);
        return kIOReturnBadArgument;
    }
    fQueueBusy[req.queue] = false;
    IOLockUnlock(fLock);
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoCpuMap(const void *in, uint32_t inSize,
    void *out, uint32_t outSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiBoCpuMap) ||
        !out || outSize < sizeof(NativeAdrenoAbiBoCpuMapReply)) {
        return kIOReturnBadArgument;
    }
    NativeAdrenoAbiBoCpuMap req;
    __builtin_memcpy(&req, in, sizeof(req));
    IOLockLock(fLock);
    Bo *bo = boForLocked(req.handle);
    if (!bo || bo->imported) {
        IOLockUnlock(fLock);
        return kIOReturnBadArgument;
    }
    if (bo->cpuMapCount == 0) {
        bo->cpuToken = 0x10000u + static_cast<uint32_t>(req.handle);
    }
    bo->cpuMapCount++;
    NativeAdrenoAbiBoCpuMapReply reply = {};
    reply.token = bo->cpuToken;
    reply.bytes = bo->bytes;
    IOLockUnlock(fLock);
    __builtin_memcpy(out, &reply, sizeof(reply));
    return kIOReturnSuccess;
}

IOReturn AGXDeviceUserClient::doBoCpuUnmap(const void *in, uint32_t inSize) {
    if (!in || inSize < sizeof(NativeAdrenoAbiBoCpuUnmap)) return kIOReturnBadArgument;
    NativeAdrenoAbiBoCpuUnmap req;
    __builtin_memcpy(&req, in, sizeof(req));
    IOLockLock(fLock);
    Bo *bo = boForLocked(req.handle);
    if (!bo || bo->cpuMapCount == 0 || bo->cpuToken != req.token) {
        IOLockUnlock(fLock);
        return kIOReturnBadArgument;
    }
    bo->cpuMapCount--;
    if (bo->cpuMapCount == 0) {
        bo->cpuToken = 0;
    }
    IOLockUnlock(fLock);
    return kIOReturnSuccess;
}

static IOReturn openAdrenoUserClient(IOService *provider, task_t owningTask,
    void *securityID, UInt32 type, OSDictionary *properties, IOUserClient **handler,
    const char *tag) {
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    if (!tbj_gpu_core_ready()) return kIOReturnNotReady;
    // Progress markers from NativeAdrenoMetalPlugin (0x4147xxxx, xxxx != 0):
    // log milestone codes (0x68xx, 0x6Axx, 0x6Exx) and return Unsupported without
    // creating a user client. Ignore 0x7000..0xffff character/row stream markers.
    if ((type >> 16) == 0x4147u && (type & 0xffffu) != 0u) {
        uint32_t val = type & 0xffffu;
        if (val == 0x7fffu || val == 0x7ffeu) {
            flushStreamText();
        } else if (val >= 0x7000u && val < 0x7100u) {
            if (gStreamLen < 63u) {
                gStreamBuf[gStreamLen++] = static_cast<char>(val & 0xffu);
                if (gStreamLen == 32u || gStreamLen == 56u) {
                    gStreamBuf[gStreamLen] = '\0';
                    char sline[96];
                    snprintf(sline, sizeof(sline), "tbj-gpu: s4c txt+: %s", gStreamBuf);
                    accelLog(sline);
                }
            }
        } else if (val < 0x7000u) {
            flushStreamText();
            uint32_t m = __atomic_add_fetch(&gMarkCount, 1u, __ATOMIC_RELAXED);
            if (m <= 32u) {
                char mline[64];
                snprintf(mline, sizeof(mline), "tbj-gpu: s4c mark=%#x", val);
                accelLog(mline);
            }
        }
        return kIOReturnUnsupported;
    }
    // On AGXAccelerator, only serve the Adreno Metal plugin (0x4147) and handoff (0x4148);
    // refuse Apple IOGPU's type 1 opens cleanly.
    if (tag[0] == 'A' && type != 0x4147u && type != 0x4148u) {
        return kIOReturnUnsupported;
    }
    uint32_t n = __atomic_add_fetch(&gOpenCount, 1u, __ATOMIC_RELAXED);
    if (n <= 24u) {
        char pname[32] = {};
        proc_selfname(pname, sizeof(pname));
        char line[128];
        snprintf(line, sizeof(line), "tbj-gpu: s4a %s open #%u type=%#x proc=%s[%d]",
            tag, n, type, pname, proc_selfpid());
        accelLog(line);
    }
    AGXDeviceUserClient *uc = OSTypeAlloc(AGXDeviceUserClient);
    if (!uc) return kIOReturnNoMemory;
    if (!uc->initWithTask(owningTask, securityID, type, properties)) {
        uc->release();
        return kIOReturnError;
    }
    uc->setProperty("NativeSandboxGrant", kOSBooleanTrue);
    if (!uc->attach(provider)) {
        uc->release();
        return kIOReturnError;
    }
    if (!uc->start(provider)) {
        uc->detach(provider);
        uc->release();
        return kIOReturnError;
    }
    *handler = uc;
    return kIOReturnSuccess;
}

// Registry-visible accelerator deriving from the audited 24A446 IOAcceleratorES base.
class AGXAccelerator : public IOAcceleratorES {
    OSDeclareDefaultStructors(AGXAccelerator)
public:
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
        OSDictionary *properties, IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AGXAccelerator, IOAcceleratorES)

IOReturn AGXAccelerator::newUserClient(task_t owningTask, void *securityID, UInt32 type,
    OSDictionary *properties, IOUserClient **handler) {
    return openAdrenoUserClient(this, owningTask, securityID, type, properties, handler,
        "AGXAccelerator");
}

// Plain IOService for direct unsandboxed clients (no tunnel required).
class NativeAdrenoGpuPublished : public IOService {
    OSDeclareDefaultStructors(NativeAdrenoGpuPublished)
public:
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
        OSDictionary *properties, IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(NativeAdrenoGpuPublished, IOService)

IOReturn NativeAdrenoGpuPublished::newUserClient(task_t owningTask, void *securityID,
    UInt32 type, OSDictionary *properties, IOUserClient **handler) {
    return openAdrenoUserClient(this, owningTask, securityID, type, properties, handler,
        "NativeAdrenoGpuPublished");
}

extern "C" void tbj_adreno619_publish_services(void) {
    static bool published = false;
    if (published) return;

    if (OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily") != kOSReturnSuccess) {
        accelLog("tbj-gpu: s4a IOGPUFamily load failed");
        return;
    }
    const OSSymbol *baseName = OSSymbol::withCString("IOAcceleratorES");
    const OSMetaClass *base = baseName ? OSMetaClass::getMetaClassWithName(baseName) : nullptr;
    OSSafeReleaseNULL(baseName);
    if (!base || base->getClassSize() != 136u) {
        accelLog("tbj-gpu: s4a IOAcceleratorES metaclass missing or bad size");
        return;
    }

    void *modHandle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!modHandle) {
        accelLog("tbj-gpu: s4a preModLoad failed");
        return;
    }
    tbj_accel_static_init();
    if (OSMetaClass::postModLoad(modHandle) != kOSReturnSuccess) {
        accelLog("tbj-gpu: s4a postModLoad failed");
        return;
    }

    IOService *platform = IOService::getPlatform();
    if (!platform) {
        accelLog("tbj-gpu: s4a platform expert missing");
        return;
    }

    bool addon = false;
    unsigned addonVal = 0;
    if (PE_parse_boot_argn("gpu-plugin", &addonVal, sizeof(addonVal)) && addonVal == 1u) {
        addon = true;
    }

    bool accelOk = false;
    AGXAccelerator *accel = new AGXAccelerator;
    if (accel && accel->getMetaClass()->getSuperClass() == base && accel->init()) {
        accel->setProperty(kIOClassKey, "AGXAccelerator");
        accel->setProperty("IOName", "gpu");
        accel->setProperty(kIOUserClientClassKey, "AGXDeviceUserClient");
        // Keep MetalPluginName empty unless gpu-addon=1 so backboardd stays on GOP
        // software fallback safely until Stage 4B installs the Metal bundle.
        accel->setProperty("MetalPluginName", addon ? "NativeAdrenoMetal" : "");
        if (addon) {
            accel->setProperty("MetalPluginClassName", "NativeAdrenoMetalDevice");
            accel->setProperty("NativeSandboxGrantProcess",
                "backboardd,SpringBoard,PosterBoard,AccessibilityUIS,Preferences,Setup,"
                "Spotlight,WidgetRenderer,chronod,iconservicesagen,mediaserverd,cameracaptured,"
                "corebrightnessd,InputUI,kbd,MobileSafari,com.apple.WebKit,Photos,MobileSlideShow,"
                "Files,Siri,ControlCenter,NotificationCent,SharingUIService,UserEventAgent,"
                "WindowServer,ScreenTimeAgent,Wallpaper,SystemAperture,LiveActivities,"
                "PaperBoard,BoardServices,assistantd,PerfPowerService,lsd,AppStore,Calculator,"
                "Calendar,Clock,Contacts,Maps,Messages,MobileMail,MobileNotes,MobileSMS,"
                "MobileTimer,Music,News,Reminders,Safari,Settings,Stocks,Tips,VoiceMemos,"
                "Weather,Health,Home,Books,TV,Freeform,Journal,Passwords,Shortcuts");
        }
        if (accel->attach(platform)) {
            if (accel->start(platform)) {
                accel->registerService();
                accelOk = true;
            } else {
                accel->detach(platform);
            }
        }
    }
    if (accel && !accelOk) accel->release();

    bool pubOk = false;
    NativeAdrenoGpuPublished *pub = new NativeAdrenoGpuPublished;
    if (pub && pub->init()) {
        pub->setProperty(kIOClassKey, "NativeAdrenoGpuPublished");
        pub->setProperty(kIOUserClientClassKey, "AGXDeviceUserClient");
        if (pub->attach(platform)) {
            if (pub->start(platform)) {
                pub->registerService();
                pubOk = true;
            } else {
                pub->detach(platform);
            }
        }
    }
    if (pub && !pubOk) pub->release();

    published = accelOk || pubOk;
    char line[128];
    snprintf(line, sizeof(line),
        "tbj-gpu: s4a published accel=%d pub=%d (plugin=%s)",
        accelOk ? 1 : 0, pubOk ? 1 : 0,
        addon ? "NativeAdrenoMetal" : "none");
    accelLog(line);
    if (&native_gpu_addon_files) {
        IOSleep(5000);
        char aline[160];
        snprintf(aline, sizeof(aline),
            "tbj-gpu: addon files=%d wr=%d same=%d fail=%d err=%d m1=%d/%d m2=%d/%d",
            native_gpu_addon_files, native_gpu_addon_written, native_gpu_addon_same,
            native_gpu_addon_failed, native_gpu_addon_error,
            native_gpu_addon_stage, native_gpu_addon_status,
            native_gpu_addon2_stage, native_gpu_addon2_status);
        accelLog(aline);
    }
}
