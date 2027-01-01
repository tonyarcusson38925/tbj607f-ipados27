// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lenovo TB-J607F (SM7225) real battery driver:
//   - Primary fuel gauge: TI bq27541 @ i2c10 (0x00990000, addr 0x55) via GeniI2c
//   - Optional read-only PM7250B SMB5 USBIN/charger observer via SPMI v5 (0x0c440000 / 0x0e600000)
//   - Gated on boot-arg t970-battery=1 or tbj607f-battery=1.
//   - Falls back loudly to a safe virtual IOPMPowerSource (80%, external=1) ONLY if
//     bq27541 fails to answer, so powerd never triggers a false 0% auto-shutdown.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/IOPMPowerSource.h>
#include <kern/thread.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/libkern.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

#include "GeniI2c.h"

extern "C" {
void tbj_battery_static_init(void) __asm__("__GLOBAL__sub_I_TbjBattery.cpp");
extern kmod_info_t g_kernel_kmod_info;
extern void bootlog_stage(const char *stage) __attribute__((weak_import));
volatile int32_t tbj_battery_stage = 0;
volatile int32_t tbj_battery_soc = -1;
volatile int32_t tbj_battery_mv = -1;
volatile int32_t tbj_battery_ma = 0;
}

namespace {

constexpr uint8_t kBq27541Addr = 0x55u;
constexpr uint8_t kBqRegTemp   = 0x06u; // 0.1 K
constexpr uint8_t kBqRegVolt   = 0x08u; // mV
constexpr uint8_t kBqRegFlags  = 0x0au; // bit0=DSG, bit9=FC
constexpr uint8_t kBqRegRc     = 0x10u; // remaining capacity mAh
constexpr uint8_t kBqRegFcc    = 0x12u; // full charge capacity mAh
constexpr uint8_t kBqRegAi     = 0x14u; // signed average current mA
constexpr uint8_t kBqRegTte    = 0x16u; // minutes (0xffff = unknown)
constexpr uint8_t kBqRegCyct   = 0x2au; // cycle count
constexpr uint8_t kBqRegSoc    = 0x2cu; // 0..100 %
constexpr uint8_t kBqRegDcap   = 0x3cu; // design capacity mAh

// PM7250B SPMI v5 observer (read-only! Zero writes to PMIC).
constexpr uint64_t kSpmiCoreBase  = 0x0c440000ULL;
constexpr uint64_t kSpmiCoreSize  = 0x00001100ULL; // exact DT core window (spmi@c440000)
constexpr uint64_t kSpmiObsBase   = 0x0e600000ULL;
constexpr uint64_t kSpmiObsSize   = 0x00010000ULL; // EE=0 observer window
constexpr uint32_t kSpmiFeatures  = 0x0004u;
constexpr uint32_t kSpmiMapOff    = 0x0900u;
constexpr uint32_t kSpmiCmd       = 0x00u;
constexpr uint32_t kSpmiStatus    = 0x08u;
constexpr uint32_t kSpmiRdata0    = 0x18u;
constexpr uint16_t kPpidChgr      = 0x0210u; // sid=2, periph=0x10 (PM7250B SMB5 CHGR)
constexpr uint16_t kPpidUsbin     = 0x0213u; // sid=2, periph=0x13 (PM7250B SMB5 USBIN)
constexpr uint8_t  kChgrStat1Reg  = 0x06u;
constexpr uint8_t  kUsbinRtStsReg = 0x10u;
constexpr uint8_t  kUsbinPlugin   = 1u << 4;

struct Sample {
    bool real;
    bool spmiValid;
    int soc;          // 0..100
    int mv;
    int ma;           // signed (+charging, -discharging)
    int tempCenti;    // hundredths of degree C
    int rcMah;
    int fccMah;
    int dcapMah;
    int cycles;
    int timeRemMin;   // -1 = unknown
    bool external;
    bool charging;
    bool full;
};

struct SpmiObserver {
    IOMemoryDescriptor *coreDesc = nullptr, *obsDesc = nullptr;
    IOMemoryMap *coreMap = nullptr, *obsMap = nullptr;
    volatile uint32_t *core = nullptr, *obs = nullptr;
    int apidChgr = -1;
    int apidUsbin = -1;
    int state = 0; // 0 = untried, 1 = ready, -1 = unavailable
};

SpmiObserver gSpmi;

void logMsg(const char *msg) {
    printf("%s\n", msg);
    if (&bootlog_stage) bootlog_stage(msg);
}

bool mapRo(IOMemoryDescriptor *&d, IOMemoryMap *&m, volatile uint32_t *&va, uint64_t phys, uint64_t size) {
    d = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(phys),
        static_cast<IOByteCount>(size),
        kIODirectionInOut);
    if (!d) return false;
    m = d->map(kIOMapInhibitCache);
    if (!m) { d->release(); d = nullptr; return false; }
    va = reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress());
    return va != nullptr;
}

bool spmiInit() {
    if (gSpmi.state != 0) return gSpmi.state == 1;
    gSpmi.state = -1;
    if (!mapRo(gSpmi.coreDesc, gSpmi.coreMap, gSpmi.core, kSpmiCoreBase, kSpmiCoreSize)) return false;
    if (!mapRo(gSpmi.obsDesc, gSpmi.obsMap, gSpmi.obs, kSpmiObsBase, kSpmiObsSize)) return false;
    const uint32_t ver = gSpmi.core[0];
    if (ver < 0x50000000u) return false;
    const uint32_t apids = gSpmi.core[kSpmiFeatures / 4u] & 0x7ffu;
    for (uint32_t i = 0; i < apids && (kSpmiMapOff + 4u * i) < kSpmiCoreSize; ++i) {
        const uint32_t reg = gSpmi.core[(kSpmiMapOff + 4u * i) / 4u];
        if (!reg) continue;
        const uint16_t ppid = (uint16_t)((reg >> 8) & 0xfffu);
        if (ppid == kPpidChgr)  gSpmi.apidChgr = (int)i;
        if (ppid == kPpidUsbin) gSpmi.apidUsbin = (int)i;
    }
    if (gSpmi.apidUsbin >= 0 && (uint32_t)(gSpmi.apidUsbin * 0x80 + 0x20) <= kSpmiObsSize) {
        gSpmi.state = 1;
        return true;
    }
    return false;
}

bool spmiReadByte(int apid, uint8_t reg, uint8_t *out) {
    if (apid < 0 || !gSpmi.obs || (uint32_t)(apid * 0x80 + 0x20) > kSpmiObsSize) return false;
    volatile uint32_t *ch = gSpmi.obs + (uint32_t)(apid * 0x80) / 4u;
    // EXT_READL opcode 0x01, byte_count = 0 (1 byte).
    const uint32_t cmd = (0x01u << 27) | ((uint32_t)reg << 4) | 0u;
    __asm__ volatile("dmb st" ::: "memory");
    ch[kSpmiCmd / 4u] = cmd;
    for (unsigned i = 0; i < 1000; ++i) {
        const uint32_t st = ch[kSpmiStatus / 4u];
        if (st & 0x1u) { // DONE
            if (st & 0xeu) return false; // FAILURE/DENIED/DROPPED
            *out = (uint8_t)(ch[kSpmiRdata0 / 4u] & 0xffu);
            return true;
        }
        IODelay(1);
    }
    return false;
}

bool readRealSample(Sample &s) {
    s = {};
    uint16_t soc = 0, volt = 0;
    if (tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegSoc, &soc) != 0) return false;
    if (tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegVolt, &volt) != 0) return false;
    if (soc > 100u || volt < 2000u || volt > 5500u) return false;

    uint16_t temp = 0, flags = 0, rc = 0, fcc = 0, ai = 0, tte = 0xffffu, cyct = 0, dcap = 0;
    (void)tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegTemp, &temp);
    (void)tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegFlags, &flags);
    (void)tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegRc, &rc);
    (void)tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegFcc, &fcc);
    (void)tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegAi, &ai);
    (void)tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegTte, &tte);
    (void)tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegCyct, &cyct);
    (void)tbj_geni_i2c_read_u16_le(TBJ_I2C_BUS_BATTERY, kBq27541Addr, kBqRegDcap, &dcap);

    s.real = true;
    s.soc = (int)soc;
    s.mv = (int)volt;
    s.ma = (int)(int16_t)ai;
    // bq27541 temp is 0.1 K -> convert to centi-C: (temp - 2731) * 10
    s.tempCenti = (temp >= 2000u && temp <= 4000u) ? ((int)temp - 2731) * 10 : 2500;
    s.rcMah = (int)rc;
    s.fccMah = fcc > 0 ? (int)fcc : 7700;
    s.dcapMah = dcap > 0 ? (int)dcap : 7700;
    s.cycles = (int)cyct;
    s.timeRemMin = (tte == 0xffffu || tte > 6000u) ? -1 : (int)tte;
    s.full = (flags & (1u << 9)) != 0;

    // Try read-only PM7250B SMB5 SPMI observer for real USBIN/charging state.
    if (spmiInit()) {
        uint8_t usbin = 0, chgr1 = 0;
        if (spmiReadByte(gSpmi.apidUsbin, kUsbinRtStsReg, &usbin)) {
            s.spmiValid = true;
            s.external = (usbin & kUsbinPlugin) != 0;
            if (spmiReadByte(gSpmi.apidChgr, kChgrStat1Reg, &chgr1)) {
                const uint8_t st = chgr1 & 0x7u;
                s.charging = s.external && (st >= 1u && st <= 5u);
                if (st == 6u) s.full = true;
            } else {
                s.charging = s.external && s.ma > 0;
            }
        }
    }
    if (!s.spmiValid) {
        // Infer from bq27541 current/DSG flag when SPMI observer is not accessible.
        s.charging = s.ma > 50;
        s.external = s.charging || ((flags & 1u) == 0u);
    }
    return true;
}

Sample placeholderSample() {
    Sample s = {};
    s.real = false;
    s.soc = 80;
    s.mv = 4000;
    s.ma = 0;
    s.tempCenti = 2500;
    s.rcMah = 6160;
    s.fccMah = 7700;
    s.dcapMah = 7700;
    s.cycles = 0;
    s.timeRemMin = -1;
    s.external = true;
    s.charging = false;
    s.full = false;
    return s;
}

} // namespace

class TbjBattery : public IOPMPowerSource {
    OSDeclareDefaultStructors(TbjBattery)
    bool published_ = false;

    void setNumber(const char *name, int value) {
        const OSSymbol *key = OSSymbol::withCString(name);
        OSNumber *number = OSNumber::withNumber((unsigned long long)(long long)value, 32);
        if (key && number) setPSProperty(key, number);
        OSSafeReleaseNULL(number);
        OSSafeReleaseNULL(key);
    }

    void setBoolean(const char *name, bool value) {
        const OSSymbol *key = OSSymbol::withCString(name);
        if (key) setPSProperty(key, value ? kOSBooleanTrue : kOSBooleanFalse);
        OSSafeReleaseNULL(key);
    }

public:
    bool init() override {
        if (!IOPMPowerSource::init()) return false;
        setName("TbjBattery");
        setProperty("Built-In", kOSBooleanTrue);
        setProperty("DeviceName", "TI bq27541 (TB-J607F)");
        setTimeRemaining(-1);
        return true;
    }

    void accept(const Sample &s) {
        setProperty("TBJ607FVirtualBattery", s.real ? kOSBooleanFalse : kOSBooleanTrue);
        setBatteryInstalled(true);
        setCurrentCapacity((unsigned)(s.soc < 0 ? 0 : (s.soc > 100 ? 100 : s.soc)));
        setMaxCapacity(100);
        setAtWarnLevel(s.soc <= 15);
        setAtCriticalLevel(s.soc <= 5);
        setVoltage((unsigned)(s.mv > 0 ? s.mv : 4000));
        setAmperage(s.ma);
        setNumber("InstantAmperage", s.ma);
        setExternalConnected(s.external);
        setExternalChargeCapable(s.external);
        setBoolean("AppleRawExternalConnected", s.external);
        setIsCharging(s.charging);
        setBoolean("FullyCharged", s.full);
        setNumber("DesignCapacity", s.dcapMah);
        setNumber("AppleRawMaxCapacity", s.fccMah);
        setNumber("AppleRawCurrentCapacity", s.rcMah);
        setCycleCount((unsigned)(s.cycles > 0 ? s.cycles : 0));
        setNumber("Temperature", s.tempCenti);
        setTimeRemaining(s.timeRemMin);
        updateStatus();
        tbj_battery_soc = s.soc;
        tbj_battery_mv = s.mv;
        tbj_battery_ma = s.ma;
        if (!published_) {
            registerService();
            published_ = true;
            tbj_battery_stage = s.real ? 2 : 3;
        }
    }
};

OSDefineMetaClassAndStructors(TbjBattery, IOPMPowerSource)

namespace {

void worker(void *, wait_result_t) {
    thread_set_thread_name(current_thread(), "tbj-battery");
    OSDictionary *matching = IOService::resourceMatching("IOBSD");
    IOService *provider = matching ? IOService::waitForMatchingService(matching, 60000000000ULL) : nullptr;
    OSSafeReleaseNULL(matching);
    if (!provider) {
        tbj_battery_stage = -1;
        logMsg("tbj-battery: timed out waiting for IOBSD");
        return;
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        provider->release();
        tbj_battery_stage = -2;
        logMsg("tbj-battery: preModLoad failed");
        return;
    }
    tbj_battery_static_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) {
        provider->release();
        tbj_battery_stage = -3;
        logMsg("tbj-battery: postModLoad failed");
        return;
    }
    tbj_battery_stage = 1;
    TbjBattery *battery = new TbjBattery;
    const bool attached = battery && battery->init() && battery->attach(provider);
    if (!attached || !battery->start(provider)) {
        if (attached) battery->detach(provider);
        OSSafeReleaseNULL(battery);
        provider->release();
        tbj_battery_stage = -4;
        logMsg("tbj-battery: attach/start failed");
        return;
    }
    provider->release();

    const int i2cRc = tbj_geni_i2c_init(TBJ_I2C_BUS_BATTERY);
    if (i2cRc != 0) {
        char line[96];
        snprintf(line, sizeof(line), "tbj-battery: i2c10 init failed rc=%d (falling back to placeholder)", i2cRc);
        logMsg(line);
    }

    int lastSoc = -1;
    bool lastExt = false, lastChg = false, loggedOnce = false, usingFallback = false;
    for (;;) {
        Sample s;
        if (i2cRc == 0 && readRealSample(s)) {
            usingFallback = false;
            battery->accept(s);
            if (!loggedOnce || s.soc != lastSoc || s.external != lastExt || s.charging != lastChg) {
                char line[128];
                snprintf(line, sizeof(line),
                         "tbj-battery: bq27541 soc=%d%% %dmV %dmA %d.%dC rc=%d/%d ext=%d chg=%d spmi=%d",
                         s.soc, s.mv, s.ma, s.tempCenti / 100, (s.tempCenti < 0 ? -s.tempCenti : s.tempCenti) % 100 / 10,
                         s.rcMah, s.fccMah, s.external ? 1 : 0, s.charging ? 1 : 0, s.spmiValid ? 1 : 0);
                logMsg(line);
                loggedOnce = true;
                lastSoc = s.soc;
                lastExt = s.external;
                lastChg = s.charging;
            }
        } else if (!usingFallback) {
            usingFallback = true;
            logMsg("tbj-battery: bq27541 read failed — publishing safe placeholder (80%, ext=1)");
            battery->accept(placeholderSample());
        }
        IOSleep(5000);
    }
}

} // namespace

extern "C" void tbj_battery_start(void) {
    unsigned enabled = 0;
    const bool want =
        (PE_parse_boot_argn("t970-battery", &enabled, sizeof(enabled)) && enabled == 1) ||
        (PE_parse_boot_argn("tbj607f-battery", &enabled, sizeof(enabled)) && enabled == 1);
    if (!want) return;
    static unsigned started;
    if (__atomic_exchange_n(&started, 1u, __ATOMIC_ACQ_REL)) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
    } else {
        tbj_battery_stage = -7;
        logMsg("tbj-battery: kernel_thread_start failed");
    }
}
