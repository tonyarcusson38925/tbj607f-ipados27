// SPDX-License-Identifier: BSD-2-Clause-Patent
// gts7xlwifi GOP integration for iPadOS 27 (xnu-12377.121.6), from darwin-apollo package/display/Startup.cpp (2026-12-25).
// The board services (touch, USB log) start from SourceStorage.cpp on this tablet, so nothing of the phone is started here.
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSArray.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/OSKextLib.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <mach/kmod.h>
#include <sys/proc.h>
extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void bootlog_stage(const char *);
extern "C" void proc_name(int, char *, int);
extern "C" void (*sheng_user_exit_hook)(int, int, uint32_t, uint64_t, const char *, const char *) __attribute__((weak_import));
extern "C" void (*sheng_user_fault_hook)(int, const int64_t *, unsigned) __attribute__((weak_import));
extern "C" uint64_t sheng_sb_wait_tid __attribute__((weak_import));
extern "C" void (*sheng_sb_wait_hook)(unsigned, uint64_t, unsigned, int, uint32_t) __attribute__((weak_import));
extern "C" volatile uint32_t armcpu_smp_requested __attribute__((weak_import));
extern "C" volatile uint32_t armcpu_smp_running __attribute__((weak_import));
extern "C" volatile uint32_t armcpu_smp_conduit __attribute__((weak_import));
extern "C" volatile uint32_t armcpu_smp_step[8] __attribute__((weak_import));
extern "C" volatile uint32_t armcpu_smp_fail[8] __attribute__((weak_import));
extern "C" volatile int32_t armcpu_smp_psci_rc[8] __attribute__((weak_import));
extern "C" unsigned armcpu_stats_row(unsigned, char *, unsigned) __attribute__((weak_import));
extern "C" void apollo_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");
extern "C" IOService *native_gop_presenter_create(void);
extern "C" bool native_gop_gpu_offer(IOService *, void *display, IOMemoryDescriptor *, uint64_t stride, uint32_t width, uint32_t height, uint32_t format);
extern "C" void native_gop_presenter_set_source(IOService *presenter, IOService *nub);
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *), native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *), native_legacy_surface_allocation(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *), native_legacy_surface_planes(OSObject *);
extern "C" volatile uint32_t native_legacy_formats[10];
extern "C" volatile uint64_t native_legacy_center_half[2];
extern "C" volatile uint32_t native_legacy_swapstat[16];
extern "C" volatile uint64_t native_gop_gpu_offers;
static IOService *pending, *activeDisplay, *activeNub, *gpuHandoffPresenter;
static IORegistryEntry *unitScaleChosen;
static bool unitScaleAdded, unitRotationAdded;
static bool mapped;
static vm_address_t gopVaddr;
static uint64_t gopStride;
static uint32_t gopHeight;
static unsigned frames, validations, clients, gpuFallbacks;
static uint64_t lastGpuOffers;
static void stage(const char *name, int result) {
    char line[160];snprintf(line,sizeof(line),"Apollo display: %s result=%d",name,result);bootlog_stage(line);
}
static void smpDiagThread(void *, wait_result_t) {
    const unsigned delays[] = {2000, 8000, 20000};
    for (unsigned round = 0; round < 3; ++round) {
        IOSleep(delays[round]);
        char line[224];
        if (&armcpu_smp_running) {
            snprintf(line, sizeof(line),
                "Apollo SMP[%u]: req=%u run=%u cond=%u step=%u,%u,%u,%u,%u,%u,%u,%u fail=%u,%u,%u,%u,%u,%u,%u,%u psci=%d,%d,%d,%d,%d,%d,%d,%d",
                round,
                &armcpu_smp_requested ? armcpu_smp_requested : 0u,
                armcpu_smp_running,
                &armcpu_smp_conduit ? armcpu_smp_conduit : 0u,
                armcpu_smp_step[0], armcpu_smp_step[1], armcpu_smp_step[2], armcpu_smp_step[3],
                armcpu_smp_step[4], armcpu_smp_step[5], armcpu_smp_step[6], armcpu_smp_step[7],
                armcpu_smp_fail[0], armcpu_smp_fail[1], armcpu_smp_fail[2], armcpu_smp_fail[3],
                armcpu_smp_fail[4], armcpu_smp_fail[5], armcpu_smp_fail[6], armcpu_smp_fail[7],
                armcpu_smp_psci_rc[0], armcpu_smp_psci_rc[1], armcpu_smp_psci_rc[2], armcpu_smp_psci_rc[3],
                armcpu_smp_psci_rc[4], armcpu_smp_psci_rc[5], armcpu_smp_psci_rc[6], armcpu_smp_psci_rc[7]);
            bootlog_stage(line);
        }
        if (&armcpu_stats_row) {
            for (unsigned r = 0; r < 24; ++r) {
                char row[224] = {};
                if (!armcpu_stats_row(r, row, sizeof(row))) break;
                bootlog_stage(row);
            }
        }
    }
    thread_terminate(current_thread());
}
static struct {
    volatile uint64_t tid, start;
    volatile uint32_t seq, phase, kind, msgid;
    volatile int32_t peer;
} sbPending;
static bool uiKeyDaemon(const char *name) {
    return name && (!strcmp(name, "SpringBoard") || !strcmp(name, "backboardd") ||
        !strcmp(name, "lsd") || !strcmp(name, "securityd") ||
        !strcmp(name, "mobileactivationd") || !strcmp(name, "lockdownd") ||
        !strcmp(name, "PurpleBuddy") || !strcmp(name, "PosterBoard"));
}
static void uiUserExit(int pid, int rv, uint32_t ns, uint64_t code, const char *name, const char *desc) {
    static unsigned count, keyCount;
    const bool key = uiKeyDaemon(name);
    if (key) {
        if (__atomic_fetch_add(&keyCount, 1u, __ATOMIC_RELAXED) >= 64u) return;
    } else if (__atomic_fetch_add(&count, 1u, __ATOMIC_RELAXED) >= 48u) {
        return;
    }
    char d[97] = {};
    if (desc && desc[0]) {
        for (unsigned i = 0; i < 96u && desc[i]; ++i) {
            const unsigned char c = static_cast<unsigned char>(desc[i]);
            d[i] = (c >= 32u && c <= 126u) ? char(c) : ' ';
        }
    } else {
        strlcpy(d, "<none>", sizeof(d));
    }
    char line[224];
    snprintf(line, sizeof(line), "Apollo proc exit: %.20s[%d] rv=0x%x reason=%u/0x%llx desc=%.96s",
        name ? name : "?", pid, unsigned(rv), ns, (unsigned long long)code, d);
    bootlog_stage(line);
}
static void uiUserFault(int exception, const int64_t *codes, unsigned count) {
    static unsigned seen, keySeen;
    char name[20] = {};
    proc_selfname(name, sizeof(name));
    if (uiKeyDaemon(name)) {
        if (__atomic_fetch_add(&keySeen, 1u, __ATOMIC_RELAXED) >= 64u) return;
    } else if (__atomic_fetch_add(&seen, 1u, __ATOMIC_RELAXED) >= 32u) {
        return;
    }
    char line[192];
    snprintf(line, sizeof(line), "Apollo proc fault: %.20s[%d] exc=%d c0=0x%llx c1=0x%llx",
        name, proc_selfpid(), exception,
        count > 0u ? (unsigned long long)codes[0] : 0ULL,
        count > 1u ? (unsigned long long)codes[1] : 0ULL);
    bootlog_stage(line);
}
static void uiSbWaitHook(unsigned phase, uint64_t tid, unsigned kind, int peer, uint32_t value) {
    const uint64_t now = mach_absolute_time();
    if (phase == 1u) {
        __atomic_store_n(&sbPending.start, now, __ATOMIC_RELAXED);
        __atomic_store_n(&sbPending.kind, kind, __ATOMIC_RELAXED);
        __atomic_store_n(&sbPending.peer, peer, __ATOMIC_RELAXED);
        __atomic_store_n(&sbPending.msgid, value, __ATOMIC_RELAXED);
        __atomic_store_n(&sbPending.phase, phase, __ATOMIC_RELAXED);
        __atomic_fetch_add(&sbPending.seq, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&sbPending.tid, tid, __ATOMIC_RELEASE);
    } else if (phase == 2u && __atomic_load_n(&sbPending.tid, __ATOMIC_ACQUIRE) == tid) {
        __atomic_store_n(&sbPending.phase, phase, __ATOMIC_RELEASE);
    } else if (phase == 3u && __atomic_load_n(&sbPending.tid, __ATOMIC_ACQUIRE) == tid) {
        const uint64_t start = sbPending.start;
        const int32_t dest = sbPending.peer;
        const uint32_t k = sbPending.kind, msgid = sbPending.msgid;
        __atomic_store_n(&sbPending.tid, 0ULL, __ATOMIC_RELEASE);
        uint64_t ns = 0;
        if (now > start) absolutetime_to_nanoseconds(now - start, &ns);
        if (ns >= UINT64_C(250000000)) {
            static unsigned doneCount;
            if (__atomic_fetch_add(&doneCount, 1u, __ATOMIC_RELAXED) < 48u) {
                char pName[20] = {};
                if (dest > 0) proc_name(dest, pName, sizeof(pName));
                else strlcpy(pName, dest == 0 ? "kernel" : "-", sizeof(pName));
                char line[192];
                snprintf(line, sizeof(line), "Apollo SB wait done: peer=%d(%.20s) kind=%u msgid=0x%x ms=%llu mr=0x%x",
                    dest, pName, k, msgid, (unsigned long long)(ns / 1000000ULL), value);
                bootlog_stage(line);
            }
        }
    }
}
static void uiWatchThread(void *, wait_result_t) {
    uint32_t lastSeq = 0, repeats = 0;
    for (;;) {
        IOSleep(15000);
        const uint64_t tid = __atomic_load_n(&sbPending.tid, __ATOMIC_ACQUIRE);
        if (!tid) continue;
        const uint64_t start = __atomic_load_n(&sbPending.start, __ATOMIC_ACQUIRE);
        const uint32_t seq = __atomic_load_n(&sbPending.seq, __ATOMIC_ACQUIRE);
        const uint32_t phase = __atomic_load_n(&sbPending.phase, __ATOMIC_RELAXED);
        const uint32_t kind = __atomic_load_n(&sbPending.kind, __ATOMIC_RELAXED);
        const uint32_t msgid = __atomic_load_n(&sbPending.msgid, __ATOMIC_RELAXED);
        const int32_t dest = __atomic_load_n(&sbPending.peer, __ATOMIC_RELAXED);
        const uint64_t now = mach_absolute_time();
        uint64_t ns = 0;
        if (now > start) absolutetime_to_nanoseconds(now - start, &ns);
        if (ns < UINT64_C(10000000000)) continue;
        if (seq == lastSeq && ++repeats > 4u) continue;
        if (seq != lastSeq) { lastSeq = seq; repeats = 1u; }
        char pName[20] = {};
        if (dest > 0) proc_name(dest, pName, sizeof(pName));
        else strlcpy(pName, dest == 0 ? "kernel" : "-", sizeof(pName));
        char line[192];
        snprintf(line, sizeof(line), "Apollo SB STILL WAITING: peer=%d(%.20s) phase=%u kind=%u msgid=0x%x sec=%llu",
            dest, pName, phase, kind, msgid, (unsigned long long)(ns / 1000000000ULL));
        bootlog_stage(line);
    }
}
static void finishUnitScalePolicy(bool keep) {
    if(unitScaleChosen && !keep) {
        if(unitScaleAdded)unitScaleChosen->removeProperty("display-scale");
        if(unitRotationAdded)unitScaleChosen->removeProperty("display-rotation");
    }
    OSSafeReleaseNULL(unitScaleChosen);unitScaleAdded=false;unitRotationAdded=false;
}
static bool publishOrMatchWord(IORegistryEntry *entry, const char *key, uint32_t value, bool &added) {
    OSObject *previous=entry->getProperty(key);
    if(previous) {
        OSData *data=OSDynamicCast(OSData,previous);uint32_t word=0;
        if(!data || data->getLength()!=sizeof(word))return false;
        memcpy(&word,data->getBytesNoCopy(),sizeof(word));return word==value;
    }
    OSData *data=OSData::withBytes(&value,sizeof(value));
    bool result=data && entry->setProperty(key,data);OSSafeReleaseNULL(data);added=result;return result;
}
extern "C" void native_legacy_display_probe(void) {
    static bool attempted;
    if (__atomic_exchange_n(&attempted,true,__ATOMIC_ACQ_REL)) return;
    PE_Video video={};
    if(PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height ||
        video.v_depth!=32 || video.v_rotate || video.v_width>16384 || video.v_height>16384 ||
        video.v_rowBytes<video.v_width*4 || video.v_rowBytes>UINT64_MAX/video.v_height) {
        stage("firmware geometry refused",-1);return;
    }
    const OSSymbol *name=OSSymbol::withCString("IOMobileFramebufferLegacy");
    const OSMetaClass *base=name?OSMetaClass::getMetaClassWithName(name):nullptr;
    if(name)name->release();
    if(!base){stage("original family class absent",-1);return;}
    void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if(!handle){stage("class registration unavailable",-1);return;}
    apollo_display_static_init();native_gop_presenter_static_init();OSReturn status=OSMetaClass::postModLoad(handle);
    stage("class registration",status);if(status)return;
    IOService *display=native_legacy_display_allocate();
    if(!display){stage("allocation refused",-1);return;}
    if(display->getMetaClass()->getSuperClass()!=base){stage("parent identity refused",-1);display->release();return;}
    bool initialized=display->init();stage("original lifecycle init",initialized);
    unsigned phase=1;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
    if(initialized && phase==4){pending=display;return;}
    display->release();stage("registration-only test complete",0);
}
extern "C" void native_adreno_publish_metal(void) __attribute__((weak_import));
extern "C" void native_gpu_probe(void) __attribute__((weak_import));
extern "C" void tbj_adreno619_probe(void) __attribute__((weak_import));
extern "C" void native_backlight_probe(void) __attribute__((weak_import));
extern "C" volatile uint32_t t970_qud_inherited[24] __attribute__((weak_import));
extern "C" volatile int32_t t970_qud_phy[15] __attribute__((weak_import));
extern "C" void qcom_usb_debug_peek_status(void *status) __attribute__((weak_import));
#define TBJ_STUB __attribute__((weak, visibility("hidden")))
extern "C" TBJ_STUB void t970_touch_hid27_start(void) {}
extern "C" TBJ_STUB void alioth_buttons_probe(void) {}
extern "C" TBJ_STUB void alioth_backlight_probe(void) { if (native_backlight_probe) native_backlight_probe(); }
extern "C" TBJ_STUB void t970_adsp_start(void) {}
extern "C" TBJ_STUB void t970_bluetooth_start(void) {}
extern "C" TBJ_STUB void t970_audio_start(void) {}
extern "C" TBJ_STUB void t970_battery_start(void) {}
extern "C" TBJ_STUB void tbj_battery_start(void) {}
extern "C" TBJ_STUB void sheng_cpufreq_probe(void) {}
extern "C" TBJ_STUB void sheng_cpufreq_poll(void) {}
// CpuFreqProbe's votes and its temperature limit: BootProgress.c called this once a second on iPadOS 17.
static void boardPoll(void *,wait_result_t){for(;;){IOSleep(1000);sheng_cpufreq_poll();}}
// Emulator test of the shutdown path only: t970-restart-test=SECONDS asks for a restart, as launchd does.
extern "C" int reboot_kernel(int howto,char *message);
static void restartTest(void *seconds,wait_result_t){
    IOSleep(1000*unsigned(reinterpret_cast<uintptr_t>(seconds)));
    static char why[]="t970-restart-test";printf("t970-restart-test: asking for a restart\n");
    printf("t970-restart-test: result %d\n",reboot_kernel(0,why));
}
// The key store stand-in (package/KeyStoreProbe.cpp): without it SpringBoard asks for a passcode that does not exist.
extern "C" void native_keystore_probe(void);
extern "C" volatile uint32_t native_keyevents_stage;extern "C" volatile int native_keyevents_status;
// Without -v the console never reaches the USB log, and BootProgress.c, which wrote to it on iPadOS 17, is not in this kernel:
// this thread copies the new bytes of the message buffer (bsd/sys/msgbuf.h) to the USB log.
extern "C" TBJ_STUB size_t qcom_usb_debug_write(const void *,size_t) { return 0; }
struct T970Msgbuf{int magic,size,at,read;char *bytes;};
extern "C" T970Msgbuf *msgbufp;
static void usbLog(void *,wait_result_t){
    static char piece[512];int from=-1;
    for(;;){
        T970Msgbuf *m=msgbufp;
        if(m && m->bytes && m->size>0){
            const int size=m->size;int to=m->at;if(to<0||to>=size)to=0;
            if(from<0)from=m->bytes[to]?(to+1)%size:0;   // the oldest byte
            while(from!=to){
                size_t n=0;while(from!=to && n<sizeof(piece)){char c=m->bytes[from];from=(from+1)%size;if(c)piece[n++]=c;}
                size_t sent=0;for(unsigned tries=0;sent<n && tries<30;++tries){sent+=qcom_usb_debug_write(piece+sent,n-sent);if(sent<n)IOSleep(tries<10?10:50);}   // nobody reads: 20 wakeups a second, not 100
            }
        }
        IOSleep(100);
    }
}
extern "C" uintptr_t native_ufs_smmu_base(void);
extern "C" int native_ufs_dpu_window_build(uintptr_t);
extern "C" volatile uint32_t native_ufs_dpu_state;
extern "C" volatile uint32_t native_t970_direct[11];
extern "C" void native_legacy_display_late_probe(void) {
    native_keystore_probe();
    {
        char ks_line[64];
        snprintf(ks_line, sizeof(ks_line), "T970 key store: stage %u status 0x%x",
                 native_keyevents_stage, native_keyevents_status);
        printf("%s\n", ks_line);
        bootlog_stage(ks_line);
    }
    unsigned verbose=0,usb=0;char v[2];
    verbose=PE_parse_boot_argn("-v",v,sizeof(v));
    if(!verbose && PE_parse_boot_argn("qcom-usb-debug",&usb,sizeof(usb)) && usb==1){
        thread_t t=nullptr;if(kernel_thread_start(usbLog,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);
    }
    if(native_adreno_publish_metal)native_adreno_publish_metal();
    t970_touch_hid27_start();   // package/touch27 (tbj607f-touch=1..5)
    tbj_battery_start();        // package/TbjBattery.cpp (real bq27541 + SPMI observer; t970-battery=1 or tbj607f-battery=1)
    if (native_backlight_probe) native_backlight_probe(); // package/BacklightProbe.cpp (SGM37603 @ i2c7; tbj607f-bl=0..4096)
    if (tbj_adreno619_probe) tbj_adreno619_probe();       // package/adreno619/TbjAdreno619Probe.cpp (default-off; tbj-gpu=1|2|3)
    if (PE_parse_boot_argn("qcom-usb-debug", &usb, sizeof(usb)) && usb == 1) {
        char qline[160];
        if (qcom_usb_debug_peek_status) {
            union { uint32_t w[80]; uint64_t q[40]; } raw = {};
            qcom_usb_debug_peek_status(raw.w);
            snprintf(qline, sizeof(qline),
                     "tbj-qud: ph=%u err=%u core=%d q=%u hw0=%#x poll=%u lt=%u ta=%#x tb=%#x tr=%u",
                     raw.w[0], raw.w[1], static_cast<int32_t>(raw.w[2]), raw.w[3],
                     raw.w[15], raw.w[20], raw.w[16], raw.w[17], raw.w[18], raw.w[19]);
            bootlog_stage(qline);
        }
        if (t970_qud_inherited) {
            snprintf(qline, sizeof(qline),
                     "tbj-qud: inh=%#x cb=%#x/%#x/%#x bcr=%#x gdsc=%#x gctl=%#x dsts=%#x",
                     t970_qud_inherited[0], t970_qud_inherited[1], t970_qud_inherited[2],
                     t970_qud_inherited[3], t970_qud_inherited[6], t970_qud_inherited[7],
                     t970_qud_inherited[9], t970_qud_inherited[11]);
            bootlog_stage(qline);
        }
        if (t970_qud_phy) {
            snprintf(qline, sizeof(qline),
                     "tbj-qud: phy=%#x pll=%#x pd=%#x cfg=%#x hs=%#x",
                     static_cast<uint32_t>(t970_qud_phy[0]), static_cast<uint32_t>(t970_qud_phy[1]),
                     static_cast<uint32_t>(t970_qud_phy[2]), static_cast<uint32_t>(t970_qud_phy[12]),
                     static_cast<uint32_t>(t970_qud_phy[13]));
            bootlog_stage(qline);
        }
    }
    unsigned restart=0;
    if(PE_parse_boot_argn("t970-restart-test",&restart,sizeof(restart)) && restart){
        thread_t t=nullptr;
        if(kernel_thread_start(restartTest,reinterpret_cast<void *>(uintptr_t(restart)),&t)==KERN_SUCCESS)thread_deallocate(t);
    }
    // The panel, charger and CPU clock drivers write to this tablet's hardware: t970-board=1 (the emulator has none of it).
    unsigned board=0;
    if(PE_parse_boot_argn("t970-board",&board,sizeof(board)) && board==1){
        alioth_backlight_probe();
        t970_battery_start();
        sheng_cpufreq_probe();
        t970_adsp_start();
        t970_audio_start();
        t970_bluetooth_start();
        alioth_buttons_probe();   // package/ButtonProbe.cpp: power and volume, on unless alioth-bt=0
        thread_t poll=nullptr;
        if(kernel_thread_start(boardPoll,nullptr,&poll)==KERN_SUCCESS)thread_deallocate(poll);
    }
    if(native_gpu_probe)native_gpu_probe();   // package/GpuProbe.cpp: starts the A650 when pipa-gpu=<mode> asks for it
    if(activeDisplay || activeNub)return;
    IOService *display=pending;if(!display)return;pending=nullptr;
    OSReturn status=OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
    stage("IOSurface load",status);
    OSDictionary *match=IOService::serviceMatching("IOSurfaceRoot");
    IOService *surface=match?IOService::waitForMatchingService(match,5000000000ULL):nullptr;
    if(match)match->release();
    if(!surface){stage("IOSurface root absent",-1);display->release();return;}
    surface->release();
    PE_Video video={};
    if(PE_current_console(&video) || !video.v_baseAddr || video.v_depth!=32 || video.v_rotate ||
       !video.v_width || !video.v_height || video.v_width>16384 || video.v_height>16384 ||
       video.v_rowBytes<video.v_width*4 || video.v_rowBytes>UINT64_MAX/video.v_height){display->release();return;}
    IOService *nub=new IOService;
    IOService *parent=IOService::getResourceService();
    IORegistryEntry *dt=IORegistryEntry::fromPath("/arm-io",gIODTPlane);
    IODeviceMemory *memory=IODeviceMemory::withRange(video.v_baseAddr,video.v_rowBytes*video.v_height);
    OSArray *ranges=OSArray::withCapacity(1);
    bool attached=false,started=false,dtAttached=false,displayAttached=false,displayStarted=false;
    if(nub && parent && dt && memory && ranges && nub->init()) {
        ranges->setObject(memory);nub->setDeviceMemory(ranges);nub->setName("NativeGOPFramebuffer");
        const char type[]="display-subsystem";OSData *data=OSData::withBytes(type,sizeof(type));
        bool typed=data && nub->setProperty("device_type",data);if(data)data->release();
        attached=nub->attach(parent);if(attached)started=nub->start(parent);
        if(typed && started){nub->setName("gop-display",gIODTPlane);dtAttached=nub->attachToParent(dt,gIODTPlane);}
        if(dtAttached && display->probe(nub,nullptr)==display) {
            displayAttached=display->attach(nub);
            // dpu-scanout=2: the display's own address window, so the panel reads the compositor's surfaces without a copy
            // (LegacyDisplayProbe.cpp did this on iPadOS 17). Before start, which checks the window once; without it the copy stays.
            unsigned direct=0;PE_parse_boot_argn("dpu-scanout",&direct,sizeof(direct));
            if(displayAttached && direct>=2){
                const uintptr_t smmu=native_ufs_smmu_base();
                const int built=smmu?native_ufs_dpu_window_build(smmu):0;
                printf("T970 direct scanout: smmu %d window %d state 0x%x\n",smmu!=0,built,native_ufs_dpu_state);
            }
            if(displayAttached)displayStarted=display->start(nub);
        }
    }
    stage("display start",displayStarted);
    printf("T970 direct scanout: st %u pipes 0x%x ctl %u flush 0x%x stride 0x%x\n",native_t970_direct[0],native_t970_direct[1],
        native_t970_direct[2],native_t970_direct[3],native_t970_direct[5]);
    if(ranges)ranges->release();if(memory)memory->release();
    if(displayStarted){
        activeDisplay=display;activeNub=nub;
        unsigned gpu=0;PE_parse_boot_argn("fb-gpu",&gpu,sizeof(gpu));
        if(gpu==1) {
            IOService *handoff=native_gop_presenter_create();
            bool handoffAttached=false;
            if(handoff && parent)native_gop_presenter_set_source(handoff,nub);
            if(handoff && parent && handoff->init() && (handoffAttached=handoff->attach(parent)) && handoff->start(parent)) {
                gpuHandoffPresenter=handoff;
                stage("published GOP handoff presenter",0);
            } else {
                if(handoffAttached)handoff->detach(parent);
                OSSafeReleaseNULL(handoff);
                stage("GOP handoff presenter failed",-1);
            }
        }
        finishUnitScalePolicy(true);
        unsigned armDiag=0;
        if(PE_parse_boot_argn("armcpu-diagnostics",&armDiag,sizeof(armDiag)) && armDiag==1){
            thread_t th=nullptr;
            if(kernel_thread_start(smpDiagThread,nullptr,&th)==KERN_SUCCESS)thread_deallocate(th);
        }
        unsigned uiTrace=0;
        if(PE_parse_boot_argn("apollo-ui-trace",&uiTrace,sizeof(uiTrace)) && uiTrace==1){
            if(&sheng_user_exit_hook)sheng_user_exit_hook=uiUserExit;
            if(&sheng_user_fault_hook)sheng_user_fault_hook=uiUserFault;
            if(&sheng_sb_wait_hook)sheng_sb_wait_hook=uiSbWaitHook;
            thread_t uth=nullptr;
            if(kernel_thread_start(uiWatchThread,nullptr,&uth)==KERN_SUCCESS)thread_deallocate(uth);
            stage("enabled UI wait/exit trace",0);
        }
        if(dt)dt->release();stage("published GOP display",0);return;
    }
    finishUnitScalePolicy(false);
    mapped=false;
    if(displayAttached)display->detach(nub);
    if(dtAttached)nub->detachFromParent(dt,gIODTPlane);
    if(started)nub->stop(parent);if(attached)nub->detach(parent);
    if(dt)dt->release();if(nub)nub->release();display->release();
}
extern "C" __attribute__((noreturn)) void native_legacy_backend_guard(unsigned slot,void *,void *caller) {
    panic("Apollo display: unsupported family leaf %u caller %p",slot,caller);
}
extern "C" bool native_legacy_gop_mapping_observed(IOService *,IOMemoryMap *map,uint32_t width,uint32_t height) {
    PE_Video v={};
    if(!map || PE_current_console(&v) || v.v_baseAddr!=map->getPhysicalAddress() ||
       width!=v.v_width || height!=v.v_height || !width || !height || width>16384 || height>16384 ||
       v.v_rowBytes<uint64_t(width)*4 || v.v_rowBytes>UINT64_MAX/height || v.v_depth!=32 || v.v_rotate ||
       map->getLength()!=v.v_rowBytes*v.v_height || !map->getVirtualAddress())return false;
    mapped=true;PE_initialize_console(nullptr,kPEDisableScreen);
    gopVaddr=map->getVirtualAddress();gopStride=v.v_rowBytes;gopHeight=height;
    char line[160];snprintf(line,sizeof(line),"Apollo display: mapped GOP %ux%u stride=%lu bytes=%llu",width,height,
        (unsigned long)v.v_rowBytes,(unsigned long long)map->getLength());bootlog_stage(line);
    unsigned pattern=0;PE_parse_boot_argn("apollo-display-pattern",&pattern,sizeof(pattern));
    if(pattern==1) {
        const uint32_t colors[]={0x00ff0000,0x0000ff00,0x000000ff};
        for(uint32_t y=0;y<height;++y) {
            volatile uint32_t *row=reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()+y*v.v_rowBytes);
            for(uint32_t x=0;x<width;++x)row[x]=colors[(uint64_t(y)*3)/height];
        }
        __asm__ volatile("dsb sy":::"memory");stage("diagnostic RGB bars stored",0);
    }
    unsigned scale=0;PE_parse_boot_argn("offline-legacy-unit-scale",&scale,sizeof(scale));
    if(scale) {
        unsigned phase=0;PE_parse_boot_argn("offline-legacy-phase",&phase,sizeof(phase));
        if(scale<1 || scale>3 || phase!=4 || unitScaleChosen) {
            stage("unit scale policy refused",-1);return false;
        }
        unitScaleChosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
        if(!unitScaleChosen || !publishOrMatchWord(unitScaleChosen,"display-scale",scale,unitScaleAdded) ||
           !publishOrMatchWord(unitScaleChosen,"display-rotation",v.v_rotate,unitRotationAdded)) {
            finishUnitScalePolicy(false);stage("unit scale publish failed",-1);return false;
        }
        stage("published chosen display-scale",int(scale));
    }
    return true;
}
extern "C" bool tbj_gpu_core_wait_idle(uint64_t timeout_ns) __attribute__((weak_import));
extern "C" void tbj_gpu_core_flush_desc(IOMemoryDescriptor *mem, uint64_t size) __attribute__((weak_import));
extern "C" bool native_legacy_prepare_scanout(void){
    if(mapped && &tbj_gpu_core_wait_idle){
        (void)tbj_gpu_core_wait_idle(500000000ull);
    }
    return mapped;
}
extern "C" void native_legacy_registration_observed(IOService *){stage("family service registered",0);}
extern "C" void native_legacy_client_enter(task_t,uint32_t type){
    if(clients++<16){
        char name[17]={},line[128];proc_selfname(name,sizeof(name));
        snprintf(line,sizeof(line),"Apollo display: user client requested by %s[%d] type=%u",name,proc_selfpid(),type);
        bootlog_stage(line);
    }
}
extern "C" void native_legacy_client_observed(IOReturn result,IOUserClient *){if(clients<17)stage("user client creation",result);}
extern "C" void native_legacy_pm_observed(unsigned stageID,IOReturn result,unsigned long){if(stageID<5)stage("logical PM callback",result);}
extern "C" void native_legacy_swap_validation_observed(bool ok,unsigned reason,const void *,const void *surface){
    if(validations++<16){
        stage(ok?"swap accepted":"swap refused",reason);
        if(surface){
            OSObject *obj=const_cast<OSObject *>(reinterpret_cast<const OSObject *>(surface));
            const uint64_t w=native_legacy_surface_width(obj),h=native_legacy_surface_height(obj);
            const uint64_t stride=native_legacy_surface_stride(obj),alloc=native_legacy_surface_allocation(obj);
            const uint32_t fmt=native_legacy_surface_format(obj),planes=native_legacy_surface_planes(obj);
            IOMemoryDescriptor *desc=native_legacy_surface_descriptor(obj);
            uint32_t px[4]={};
            if(&tbj_gpu_core_wait_idle)(void)tbj_gpu_core_wait_idle(500000000ull);
            if(desc && stride && h && (h/2)*stride+16<=desc->getLength() && desc->prepare()==kIOReturnSuccess){
                if(&tbj_gpu_core_flush_desc)tbj_gpu_core_flush_desc(desc,desc->getLength());
                desc->readBytes((h/2)*stride,px,sizeof(px));
                desc->complete();
            }
            char line[192];
            snprintf(line,sizeof(line),
                "Apollo display: surface %llux%llu fmt=0x%08x planes=%u stride=%llu alloc=%llu desc=%llu mid=%08x/%08x/%08x/%08x",
                (unsigned long long)w,(unsigned long long)h,fmt,planes,(unsigned long long)stride,
                (unsigned long long)alloc,(unsigned long long)(desc?desc->getLength():0),
                px[0],px[1],px[2],px[3]);
            bootlog_stage(line);
        }
    }
}
extern "C" void native_legacy_transfer_observed(IOReturn result,const void *,uint64_t){
    const uint64_t f=frames++;
    if(f<16 || (f<=128 && (f%8)==0)){
        const uint64_t offers=native_gop_gpu_offers;
        const bool usedGpu=(offers!=lastGpuOffers);
        lastGpuOffers=offers;
        stage(usedGpu?"GPU handoff presentation":"CPU copy presentation",result);
        char line[192];
        uint32_t gpx[4]={};
        if(gopVaddr && gopHeight && gopStride>=16){
            volatile uint32_t *row=reinterpret_cast<volatile uint32_t *>(gopVaddr+(gopHeight/2)*gopStride);
            for(unsigned i=0;i<4;++i)gpx[i]=row[i];
        }
        snprintf(line,sizeof(line),
            "Apollo display: fmts=%u/%u/%u/bad=%u:%x cpu=%u/%u chalf=0x%llx(%llu) gop_mid=%08x/%08x/%08x/%08x stats=v%u/k%u/c%u/r%u",
            native_legacy_formats[0],native_legacy_formats[1],native_legacy_formats[2],
            native_legacy_formats[3],native_legacy_formats[4],native_legacy_formats[8],native_legacy_formats[9],
            (unsigned long long)native_legacy_center_half[0],(unsigned long long)native_legacy_center_half[1],
            gpx[0],gpx[1],gpx[2],gpx[3],
            native_legacy_swapstat[0],native_legacy_swapstat[1],native_legacy_swapstat[7],native_legacy_swapstat[11]);
        bootlog_stage(line);
    }
}
extern "C" void native_legacy_copy_timing_observed(uint64_t,uint64_t){}
extern "C" void native_legacy_frame_observed(unsigned,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t){}
extern "C" void native_legacy_frame_colors_observed(const uint32_t *,const uint64_t *,uint64_t){}
extern "C" void native_legacy_surface_rejected(uint64_t,uint64_t,uint32_t,uint32_t,uint64_t,uint64_t,uint64_t){stage("surface format/geometry refused",-1);}
extern "C" void native_legacy_retirement_observed(IOService *){}
extern "C" void native_legacy_swap_stage(unsigned){}
extern "C" void native_legacy_vsync_observed(unsigned event,unsigned hz){
    static unsigned seenMask;
    if(event==4)stage("software vsync requested Hz",hz);
    else if(event<4 && !(seenMask&(1u<<event))){seenMask|=1u<<event;stage("software vsync event",event);}
}
extern "C" bool native_legacy_gpu_offer(void *display,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height,uint32_t format){
    return gpuHandoffPresenter && native_gop_gpu_offer(gpuHandoffPresenter,display,memory,stride,width,height,format);
}
extern "C" void native_legacy_gpu_fallback_observed(int status){if(gpuFallbacks++<8)stage("GPU handoff fallback",status);}
// Unsupported optional transports stay unavailable; no GPU/DPU completion is claimed.
extern "C" __attribute__((weak,visibility("hidden"))) bool native_adreno_fences(uint32_t *,uint32_t *){return false;}
extern "C" __attribute__((weak,visibility("hidden"))) bool native_adreno_fences_detail(uint32_t *,uint32_t *,uint32_t *){return false;}
extern "C" __attribute__((weak,visibility("hidden"))) int native_gpu_trace_enabled(void){return 0;}
#include "GpuProblemText.h"
extern "C" __attribute__((weak,visibility("hidden"))) void native_gpu_trace_record(uint32_t,uint32_t,const uint64_t *,uint32_t){}
extern "C" void native_gpu_trace_problem_observed(uint32_t event,uint32_t pid,const uint64_t *values,uint32_t count){
    static unsigned generalCount,criticalCount;
    char line[200];bool critical=false;
    if(!apolloGpuProblemText(event,pid,values,count,line,sizeof(line),&critical))return;
    // Separate reserved capacity keeps common initial notices from consuming fatal-error evidence.
    if(apolloGpuProblemClaim(critical?&criticalCount:&generalCount,critical?128u:384u))bootlog_stage(line);
}
