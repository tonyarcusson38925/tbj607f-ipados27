// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal Stage 4B-1 userspace probe daemon (org.blu-sharky.adrenoprobed).
// Runs outside sandbox as a LaunchDaemon loaded from /private/var/ngpu/daemons.
// Exercises:
//   1. AGXAccelerator (NTNL tunnel) -> Query + GetDeviceInfo + BoAlloc + BoMap + Submit + WaitFence + BoFree
//   2. Turnip (libvulkan_freedreno.dylib) -> vkCreateInstance + vkEnumeratePhysicalDevices + properties
//   3. NativeTurnipSmoke.h -> fill buffer + compute shader + graphics triangle render pass + verify
// Reports concise milestone strings to the kernel via SetMetadata(handle=0), printed on /dev/ttyACM0.
#include <dlfcn.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "NativeAdrenoABI.h"
#include "NativeTurnipSmoke.h"

namespace {

using IOServiceMatchingFn = void *(*)(const char *);
using IOServiceGetMatchingServiceFn = unsigned (*)(unsigned, void *);
using IOServiceOpenFn = int (*)(unsigned, unsigned, uint32_t, unsigned *);
using IOServiceCloseFn = int (*)(unsigned);
using IOConnectCallStructMethodFn = int (*)(unsigned, uint32_t, const void *, size_t, void *, size_t *);

static constexpr uint32_t kTunnelMagic = 0x4e544e4cu; // "NTNL"
static constexpr uint32_t kProbeMethod = 0xffffffffu;

struct IOKitApi {
    IOServiceMatchingFn matching = nullptr;
    IOServiceGetMatchingServiceFn getSvc = nullptr;
    IOServiceOpenFn open = nullptr;
    IOServiceCloseFn close = nullptr;
    IOConnectCallStructMethodFn call = nullptr;
    bool load() {
        void *h = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL);
        if (!h) return false;
        matching = (IOServiceMatchingFn)dlsym(h, "IOServiceMatching");
        getSvc = (IOServiceGetMatchingServiceFn)dlsym(h, "IOServiceGetMatchingService");
        open = (IOServiceOpenFn)dlsym(h, "IOServiceOpen");
        close = (IOServiceCloseFn)dlsym(h, "IOServiceClose");
        call = (IOConnectCallStructMethodFn)dlsym(h, "IOConnectCallStructMethod");
        return matching && getSvc && open && close && call;
    }
};

struct Conn {
    IOKitApi *io = nullptr;
    unsigned port = 0;
    unsigned conn = 0;
    uint32_t selector = 0;
    bool tunnel = true;

    int callAbi(uint32_t method, const void *in, size_t inSz, void *out, size_t outSz) {
        size_t o = outSz;
        if (!tunnel) {
            return io->call(conn, method, in, inSz, outSz ? out : nullptr, outSz ? &o : nullptr);
        }
        uint8_t buf[8 + sizeof(NativeAdrenoAbiSubmit)];
        if (inSz > sizeof(NativeAdrenoAbiSubmit)) return -1;
        uint32_t hdr[2] = { kTunnelMagic, method };
        memcpy(buf, hdr, 8);
        if (inSz) memcpy(buf + 8, in, inSz);
        return io->call(conn, selector, buf, 8 + inSz, outSz ? out : nullptr, outSz ? &o : nullptr);
    }

    void report(const char *msg) {
        NativeAdrenoAbiMetadata m = {};
        size_t n = strlen(msg);
        if (n > NativeAdrenoAbiMetadataBytes) n = NativeAdrenoAbiMetadataBytes;
        m.bytes = (uint32_t)n;
        if (n) memcpy(m.text, msg, n);
        (void)callAbi(NativeAdrenoMethodSetMetadata, &m, sizeof(m), nullptr, 0);
        FILE *f = fopen("/private/var/ngpu/probe.log", "a");
        if (f) { fprintf(f, "%s\n", msg); fclose(f); }
    }
};

static bool findAndOpen(IOKitApi &io, const char *name, uint32_t openType, bool tunnel, Conn &out) {
    unsigned port = 0;
    for (unsigned i = 0; i < 60 && !port; ++i) {
        port = io.getSvc(0, io.matching(name));
        if (!port) usleep(500000);
    }
    if (!port) return false;
    unsigned c = 0;
    if (io.open(port, mach_task_self(), openType, &c) != 0 || !c) return false;
    out.io = &io;
    out.port = port;
    out.conn = c;
    out.tunnel = tunnel;
    if (tunnel) {
        uint32_t probe[2] = { kTunnelMagic, kProbeMethod };
        bool ok = false;
        for (uint32_t s = 0; s < 16; ++s) {
            if (io.call(c, s, probe, sizeof(probe), nullptr, nullptr) == 0) {
                out.selector = s;
                ok = true;
                break;
            }
        }
        if (!ok) {
            io.close(c);
            return false;
        }
    }
    return true;
}

static void checkVkDeviceProps(Conn &c, const char *libPath) {
    void *lib = dlopen(libPath, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        char line[64];
        snprintf(line, sizeof(line), "VK dlopen fail");
        c.report(line);
        return;
    }
    auto gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
    if (!gipa) { c.report("VK no gipa"); dlclose(lib); return; }
    auto createInst = (PFN_vkCreateInstance)gipa(nullptr, "vkCreateInstance");
    if (!createInst) { c.report("VK no createInst"); dlclose(lib); return; }
    VkApplicationInfo ai = {};
    ai.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    ai.pApplicationName = "tbj_turnip_probe";
    ai.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ici = {};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &ai;
    VkInstance inst = nullptr;
    VkResult r = createInst(&ici, nullptr, &inst);
    if (r != VK_SUCCESS || !inst) {
        char line[64];
        snprintf(line, sizeof(line), "VK createInst r=%d", (int)r);
        c.report(line);
        dlclose(lib);
        return;
    }
    auto enumPd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
    auto getProps = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
    auto destroyInst = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
    uint32_t cnt = 1;
    VkPhysicalDevice pd = nullptr;
    r = enumPd(inst, &cnt, &pd);
    char line[64];
    if (r == VK_SUCCESS && cnt >= 1 && pd && getProps) {
        VkPhysicalDeviceProperties p = {};
        getProps(pd, &p);
        snprintf(line, sizeof(line), "VK %s id=%#x/%#x", p.deviceName, p.vendorID, p.deviceID);
    } else {
        snprintf(line, sizeof(line), "VK enumPd r=%d cnt=%u", (int)r, cnt);
    }
    c.report(line);
    if (destroyInst) destroyInst(inst, nullptr);
    dlclose(lib);
}

} // namespace

int main() {
    IOKitApi io;
    if (!io.load()) return 1;

    Conn c;
    if (!findAndOpen(io, "AGXAccelerator", 0x4147, true, c)) {
        if (!findAndOpen(io, "NativeAdrenoGpuPublished", 0, false, c)) {
            return 2;
        }
    }
    c.report("PROBE start");

    NativeAdrenoAbiParams params = {};
    NativeAdrenoAbiDeviceInfo info = {};
    int rcQ = c.callAbi(NativeAdrenoMethodQuery, nullptr, 0, &params, sizeof(params));
    int rcD = c.callAbi(NativeAdrenoMethodGetDeviceInfo, nullptr, 0, &info, sizeof(info));
    NativeAdrenoAbiTimestamp ts = {};
    (void)c.callAbi(NativeAdrenoMethodGetTimestamp, nullptr, 0, &ts, sizeof(ts));
    NativeAdrenoAbiStatus st = {};
    (void)c.callAbi(NativeAdrenoMethodGetStatus, nullptr, 0, &st, sizeof(st));
    char line[64];
    snprintf(line, sizeof(line), "ABI q=%d d=%d v=%u chip=%#x hbb=%u",
        rcQ, rcD, params.abi_version, info.chip_id, info.highest_bank_bit);
    c.report(line);

    const char *candidates[] = {
        "/System/Library/Extensions/NativeAdrenoMetal.bundle/libvulkan_freedreno.dylib",
        "/private/var/ngpu/addons/NativeAdrenoMetal.bundle/libvulkan_freedreno.dylib",
    };
    const char *libPath = nullptr;
    for (const char *p : candidates) {
        if (access(p, R_OK) == 0) { libPath = p; break; }
    }
    if (!libPath) {
        c.report("VK lib missing");
        io.close(c.conn);
        return 3;
    }

    // Tell Turnip to open our verified accelerator service.
    setenv("TU_DARWIN_SERVICE", c.tunnel ? "AGXAccelerator" : "NativeAdrenoGpuPublished", 1);
    setenv("TU_DARWIN_OPEN_TYPE", c.tunnel ? "0x4147" : "0", 1);

    checkVkDeviceProps(c, libPath);

    turnip::Result res = turnip::run([](uint32_t) {}, libPath);
    snprintf(line, sizeof(line), "T s%d r%d v%d c%d g%d/%d",
        res.stage, res.vkResult, res.verified, res.computeWords,
        res.renderTriangle, res.renderOther);
    c.report(line);
    if (turnip::gFirstError[0]) {
        c.report(turnip::gFirstError);
    }

    io.close(c.conn);
    return res.ok ? 0 : 4;
}
