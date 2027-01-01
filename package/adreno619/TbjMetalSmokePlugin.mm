// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal Stage 4B-2 Metal discovery smoke bundle (NativeAdrenoMetal.bundle).
// Loaded by backboardd via AGXAccelerator's MetalPluginName="NativeAdrenoMetal" /
// MetalPluginClassName="NativeAdrenoMetalPlugin" when boot-args include gpu-addon=1 gpu-plugin=1.
// Runs our NativeAdrenoABI v2 check + Turnip (libvulkan_freedreno.dylib) smoke test
// (fill + compute shader + graphics triangle render pass), reports every milestone to
// /dev/ttyACM0 via SetMetadata(handle=0), and returns nil so backboardd stays on the
// GOP software fallback until full Metal rendering is wired up.
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "NativeAdrenoABI.h"
#include "NativeTurnipSmoke.h"

namespace {

using IOServiceOpenFn = int (*)(unsigned, unsigned, uint32_t, unsigned *);
using IOServiceCloseFn = int (*)(unsigned);
using IOConnectCallStructMethodFn = int (*)(unsigned, uint32_t, const void *, size_t, void *, size_t *);

static constexpr uint32_t kTunnelMagic = 0x4e544e4cu; // "NTNL"
static constexpr uint32_t kProbeMethod = 0xffffffffu;
static volatile int gRan = 0;

struct Conn {
    IOServiceOpenFn open = nullptr;
    IOServiceCloseFn close = nullptr;
    IOConnectCallStructMethodFn call = nullptr;
    unsigned conn = 0;
    uint32_t selector = 0;

    int callAbi(uint32_t method, const void *in, size_t inSz, void *out, size_t outSz) {
        uint8_t buf[8 + sizeof(NativeAdrenoAbiSubmit)];
        if (inSz > sizeof(NativeAdrenoAbiSubmit)) return -1;
        uint32_t hdr[2] = { kTunnelMagic, method };
        memcpy(buf, hdr, 8);
        if (inSz) memcpy(buf + 8, in, inSz);
        size_t o = outSz;
        return call(conn, selector, buf, 8 + inSz, outSz ? out : nullptr, outSz ? &o : nullptr);
    }

    void report(const char *msg) {
        NativeAdrenoAbiMetadata m = {};
        size_t n = strlen(msg);
        if (n > NativeAdrenoAbiMetadataBytes) n = NativeAdrenoAbiMetadataBytes;
        m.bytes = (uint32_t)n;
        if (n) memcpy(m.text, msg, n);
        (void)callAbi(NativeAdrenoMethodSetMetadata, &m, sizeof(m), nullptr, 0);
    }
};

static void runSmoke(unsigned port) {
    char procName[64] = {};
    const char *prog = getprogname();
    snprintf(procName, sizeof(procName), "%s", prog ? prog : "?");

    void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL);
    if (!iokit) return;
    Conn c;
    c.open = (IOServiceOpenFn)dlsym(iokit, "IOServiceOpen");
    c.close = (IOServiceCloseFn)dlsym(iokit, "IOServiceClose");
    c.call = (IOConnectCallStructMethodFn)dlsym(iokit, "IOConnectCallStructMethod");
    if (!c.open || !c.close || !c.call) return;

    uint32_t openType = 0x4147;
    int kr = c.open(port, mach_task_self(), openType, &c.conn);
    if (kr != 0 || !c.conn) {
        openType = 0;
        kr = c.open(port, mach_task_self(), openType, &c.conn);
        if (kr != 0 || !c.conn) return;
    }

    // Find an admitted external-method selector using the NTNL 0xffffffff probe.
    uint32_t probe[2] = { kTunnelMagic, kProbeMethod };
    bool found = false;
    for (uint32_t s = 0; s < 64; ++s) {
        if (c.call(c.conn, s, probe, sizeof(probe), nullptr, nullptr) == 0) {
            c.selector = s;
            found = true;
            break;
        }
    }
    if (!found) { c.close(c.conn); return; }

    char line[64];
    snprintf(line, sizeof(line), "M %s open=%#x sel=%u", procName, openType, c.selector);
    c.report(line);

    NativeAdrenoAbiParams params = {};
    NativeAdrenoAbiDeviceInfo info = {};
    int rcQ = c.callAbi(NativeAdrenoMethodQuery, nullptr, 0, &params, sizeof(params));
    int rcD = c.callAbi(NativeAdrenoMethodGetDeviceInfo, nullptr, 0, &info, sizeof(info));
    snprintf(line, sizeof(line), "ABI q=%d d=%d v=%u chip=%#x hbb=%u",
        rcQ, rcD, params.abi_version, info.chip_id, info.highest_bank_bit);
    c.report(line);

    const char *libPath = "/System/Library/Extensions/NativeAdrenoMetal.bundle/libvulkan_freedreno.dylib";
    if (access(libPath, R_OK) != 0) {
        c.report("VK lib missing");
        c.close(c.conn);
        return;
    }

    // Point Turnip at our AGXAccelerator service and open type.
    setenv("TU_DARWIN_SERVICE", "IOAcceleratorES", 1);
    setenv("TU_DARWIN_OPEN_TYPE", openType == 0x4147 ? "0x4147" : "0", 1);

    // Quick device properties check.
    void *lib = dlopen(libPath, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        const char *err = dlerror();
        snprintf(line, sizeof(line), "VK dlopen fail: %.46s", err ? err : "?");
        c.report(line);
        c.close(c.conn);
        return;
    }
    auto gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    if (!gipa) { c.report("VK no gipa"); dlclose(lib); c.close(c.conn); return; }
    auto createInst = (PFN_vkCreateInstance)gipa(nullptr, "vkCreateInstance");
    VkApplicationInfo ai = {};
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;
    VkInstance inst = nullptr;
    VkResult vr = createInst ? createInst(&ici, nullptr, &inst) : VK_ERROR_INITIALIZATION_FAILED;
    if (vr == VK_SUCCESS && inst) {
        auto enumPd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
        auto getProps = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
        auto destroyInst = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
        uint32_t cnt = 1;
        VkPhysicalDevice pd = nullptr;
        vr = enumPd(inst, &cnt, &pd);
        if (vr == VK_SUCCESS && cnt >= 1 && pd && getProps) {
            VkPhysicalDeviceProperties p = {};
            getProps(pd, &p);
            snprintf(line, sizeof(line), "VK %.34s %#x/%#x", p.deviceName, p.vendorID, p.deviceID);
        } else {
            snprintf(line, sizeof(line), "VK enumPd r=%d cnt=%u", (int)vr, cnt);
        }
        c.report(line);
        if (destroyInst) destroyInst(inst, nullptr);
    } else {
        snprintf(line, sizeof(line), "VK inst r=%d", (int)vr);
        c.report(line);
    }
    dlclose(lib);

    // Full Turnip smoke test: fill buffer + compute shader + graphics triangle render pass.
    turnip::Result res = turnip::run([](uint32_t) {}, libPath);
    snprintf(line, sizeof(line), "T s%d r%d v%d c%d g%d/%d",
        res.stage, res.vkResult, res.verified, res.computeWords,
        res.renderTriangle, res.renderOther);
    c.report(line);
    if (turnip::gFirstError[0]) {
        c.report(turnip::gFirstError);
    }

    c.close(c.conn);
}

static void *smokeThread(void *arg) {
    unsigned port = (unsigned)(uintptr_t)arg;
    runSmoke(port);
    return nullptr;
}

} // namespace

@interface _MTLDevice : NSObject
@end

@interface NativeAdrenoMetalPlugin : _MTLDevice
- (id)initWithAcceleratorPort:(unsigned)port;
@end

@implementation NativeAdrenoMetalPlugin
+ (void)load {
    // Immediate proof on /dev/ttyACM0 that backboardd dlopen()'d this bundle.
    void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL);
    if (!iokit) return;
    auto matching = (void *(*)(const char *))dlsym(iokit, "IOServiceMatching");
    auto getSvc = (unsigned (*)(unsigned, void *))dlsym(iokit, "IOServiceGetMatchingService");
    auto openFn = (IOServiceOpenFn)dlsym(iokit, "IOServiceOpen");
    auto closeFn = (IOServiceCloseFn)dlsym(iokit, "IOServiceClose");
    if (!matching || !getSvc || !openFn || !closeFn) return;
    unsigned svc = getSvc(0, matching("IOAcceleratorES"));
    if (!svc) return;
    unsigned c = 0;
    if (openFn(svc, mach_task_self(), 0x4148, &c) == 0 && c) closeFn(c);
}

- (id)initWithAcceleratorPort:(unsigned)port {
    // Never let ARC send -dealloc to an uninitialized _MTLDevice (dereferences NULL).
    static NSMutableArray *gKept = nil;
    @synchronized([NativeAdrenoMetalPlugin class]) {
        if (!gKept) gKept = [[NSMutableArray alloc] init];
        [gKept addObject:self];
    }
    const char *prog = getprogname();
    bool isBackboard = (prog && strcmp(prog, "backboardd") == 0);
    if (isBackboard && port && __sync_bool_compare_and_swap(&gRan, 0, 1)) {
        if (void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL)) {
            if (auto retain = (int (*)(unsigned))dlsym(iokit, "IOObjectRetain")) retain(port);
        }
        pthread_t th;
        if (pthread_create(&th, nullptr, smokeThread, (void *)(uintptr_t)port) == 0) {
            pthread_detach(th);
        }
    }
    return nil;
}
@end
