// SPDX-License-Identifier: BSD-2-Clause-Patent
// gts7xlwifi, iPadOS 27: the digitizer. ApolloTouchHid.cpp (UniXNU-apollo-ios27) is the IOHIDDevice; this publishes it as that board's
// ApolloTouchPublish.cpp does and feeds it the finger set of T970FtsTouch.cpp (the native_touch_* seqlock). native-touch=1.
#include <IOKit/IOCatalogue.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/libkern.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include "ApolloTouchReport.h"
#include "ApolloTouchEdge.h"
#include <IOKit/IORegistryEntry.h>

extern "C" void bootlog_stage(const char *stage) __attribute__((weak_import));
extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" IOService *apolloTouchHidAllocate(void);
extern "C" IOReturn apolloTouchHidSubmit(IOService *service, const ApolloTouchFrame *frame);
extern "C" IOService *t970ButtonsHidAllocate(void);
extern "C" IOReturn t970ButtonsHidSubmit(IOService *service, uint32_t mask);
extern "C" __attribute__((weak)) void native_buttons_set_sink(void (*sink)(void *, uint32_t), void *context) {
    (void)sink;
    (void)context;
}
extern "C" void apollo_touch_hid_static_init(void) asm("__GLOBAL__sub_I_ApolloTouchHid.cpp");
extern "C" void native_touch_probe(void);
extern "C" volatile unsigned native_touch_stage_req;
extern "C" {
volatile uint32_t native_touch_seq, native_touch_count;
volatile int native_touch_xs[12], native_touch_ys[12], native_touch_ids[12];
// [0] stage reached (9 = publishing done), [1] frames sent, [2] frames refused, [3] last refusal, [4] torn reads.
volatile uint32_t t970_touch_hid27[5];
// Weak fallback when no local HimaxFirmware.c/HimaxFirmware.o is linked (CI builds without proprietary blobs).
// Supply a local HimaxFirmware.o via device/scripts/gen-local-touch-fw.py to strongly override both symbols.
__attribute__((weak)) extern const uint8_t native_touch_firmware[1] = {0};
__attribute__((weak)) extern const uint32_t native_touch_firmware_size = 0;
}

static void (*volatile gTouchSink)(void *);
static void *volatile gTouchSinkContext;

extern "C" void native_touch_set_sink(void (*sink)(void *), void *context) {
    gTouchSinkContext = context;
    __atomic_store_n(&gTouchSink, sink, __ATOMIC_RELEASE);
}

extern "C" void native_touch_published(void) {
    void (*fn)(void *) = __atomic_load_n(&gTouchSink, __ATOMIC_ACQUIRE);
    if (fn) fn(gTouchSinkContext);
}

static bool touchProbeStart(void) {
    native_touch_probe();
    return native_touch_stage_req != 0;
}

namespace {
constexpr int kLongSide = 30480, kShortSide = 20320;   // T970FtsTouch.cpp's coordinates, frame buffer orientation

uint16_t scaled(int v, int full) {
    if (v < 0) v = 0;
    if (v > full) v = full;
    return uint16_t(uint64_t(v) * UINT16_MAX / full);
}

// On the touch worker, right after it closed the seqlock: the one writer is this thread, so a torn read means a bug and is only counted.
void sink(void *context) {
    ApolloTouchFrame frame{};
    const uint32_t before = native_touch_seq;
    __asm__ volatile("dmb ishld" ::: "memory");
    const uint32_t count = native_touch_count;
    for (uint32_t i = 0; i < count && i < 12; ++i) {
        const unsigned slot = unsigned(native_touch_ids[i]) % ApolloTouchSlots;
        frame.active |= uint16_t(1u << slot);
        frame.contacts[slot] = {scaled(native_touch_xs[i], kLongSide), scaled(native_touch_ys[i], kShortSide)};
    }
    __asm__ volatile("dmb ishld" ::: "memory");
    if ((before & 1) || before != native_touch_seq) {t970_touch_hid27[4] = t970_touch_hid27[4] + 1; return;}
    const IOReturn status = apolloTouchHidSubmit(static_cast<IOService *>(context), &frame);
    if (status) {t970_touch_hid27[2] = t970_touch_hid27[2] + 1; t970_touch_hid27[3] = uint32_t(status);}
    else t970_touch_hid27[1] = t970_touch_hid27[1] + 1;
}

// Edge marks for the home and dock swipes, from UniXNU-apollo-ios27 package/touch/ApolloTouchProducer.cpp (BSD-2-Clause-Patent): the
// events of this touch screen's own IOHIDEventDriver go through a private copy of its vtable. Slots of 24A446 (IOHIDFamily-2360.2.2).
namespace edge {
enum { DriverSlots = 220, DispatchEvent = 198, GetType = 18, GetInteger = 23, SetInteger = 24, GetFixed = 25, ChildrenOffset = 24 };
enum : uint32_t { TypeDigitizer = 11, FieldX = 0xb0000, FieldY = 0xb0001, FieldIndex = 0xb0005, FieldMask = 0xb0007, FieldTouch = 0xb0009 };

ApolloTouchEdge state;
uintptr_t originalDispatch;

template <typename R, typename... A> R call(OSObject *object, unsigned slot, A... args)
{
    return reinterpret_cast<R (*)(OSObject *, A...)>((*reinterpret_cast<uintptr_t **>(object))[slot])(object, args...);
}

uint32_t integer(OSObject *event, uint32_t field)
{
    return static_cast<uint32_t>(call<int32_t, uint32_t, IOOptionBits>(event, GetInteger, field, 0));
}

bool mark(OSObject *event)
{
    if (call<uint32_t>(event, GetType) != TypeDigitizer)
        return false;
    const uint32_t mask = integer(event, FieldMask);
    const uint32_t marked = apolloTouchEdgeMask(&state, integer(event, FieldIndex), mask, integer(event, FieldTouch) != 0,
                                                call<int32_t, uint32_t, IOOptionBits>(event, GetFixed, FieldX, 0),
                                                call<int32_t, uint32_t, IOOptionBits>(event, GetFixed, FieldY, 0));
    if (marked != mask)
        call<void, uint32_t, int32_t, IOOptionBits>(event, SetInteger, FieldMask, static_cast<int32_t>(marked), 0);
    return (marked & ApolloTouchEventMaskFromEdgeTip) != 0;
}

void dispatch(OSObject *driver, OSObject *event, IOOptionBits options)
{
    if (event && call<uint32_t>(event, GetType) == TypeDigitizer) {
        OSArray *children = *reinterpret_cast<OSArray **>(reinterpret_cast<uint8_t *>(event) + ChildrenOffset);
        bool any = false;
        for (unsigned i = 0; children && i < children->getCount(); ++i) {
            OSObject *child = children->getObject(i);
            if (child && child->metaCast("IOHIDEvent"))
                any |= mark(child);
        }
        // The collection's mask is the union of its fingers' masks.
        if (any)
            call<void, uint32_t, int32_t, IOOptionBits>(event, SetInteger, FieldMask,
                static_cast<int32_t>(integer(event, FieldMask) | ApolloTouchEventMaskFromEdgeTip), 0);
    }
    reinterpret_cast<void (*)(OSObject *, OSObject *, IOOptionBits)>(originalDispatch)(driver, event, options);
}

bool install(IORegistryEntry *driver)
{
    if (originalDispatch || strcmp(driver->getMetaClass()->getClassName(), "IOHIDEventDriver"))
        return false;
    uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(DriverSlots * sizeof(uintptr_t)));
    if (!copy)
        return false;
    memcpy(copy, *reinterpret_cast<uintptr_t **>(driver), DriverSlots * sizeof(uintptr_t));
    originalDispatch = copy[DispatchEvent];
    copy[DispatchEvent] = reinterpret_cast<uintptr_t>(&dispatch);
    __atomic_store_n(reinterpret_cast<uintptr_t **>(driver), copy, __ATOMIC_RELEASE);
    return true;
}
} // namespace edge

IOService *testKeys;
void buttonSink(void *context, uint32_t mask);

[[noreturn]] void testSwipes(IOService *device) {
    for (unsigned round = 0;; ++round) {
        IOSleep(5000);
        // The emulator has no keys either: volume up after about 2 minutes, then power (screen off) and power again (screen on).
        if (testKeys && (round == 24 || round == 34 || round == 36)) {
            const uint32_t mask = round == 24 ? 4 : 2;
            buttonSink(testKeys, mask); IOSleep(120); buttonSink(testKeys, 0);
        }
        IOReturn status = 0;
        for (unsigned i = 0; i <= 20; ++i) {
            ApolloTouchFrame frame{};
            if (i < 20) {frame.active = 1; frame.contacts[0] = {32768, uint16_t(65000 - i * 2500)};}
            const IOReturn one = apolloTouchHidSubmit(device, &frame);
            if (one && !status) status = one;
            IOSleep(16);
        }
        if (round < 40) IOLog("T970 touch HID: test swipe %u result %x edges %u\n", round, status, edge::state.marked);
    }
}

void step(uint32_t n, const char *what) {
    t970_touch_hid27[0] = n;
    IOLog("T970 touch HID: %s\n", what);
    if (&bootlog_stage) {
        char line[96];
        snprintf(line, sizeof(line), "tbj-hid[%u]: %s", n, what);
        bootlog_stage(line);
    }
}

bool put(OSDictionary *d, const char *key, OSObject *value) {
    const bool ok = value && d->setObject(key, value);
    OSSafeReleaseNULL(value);
    return ok;
}
bool text(OSDictionary *d, const char *key, const char *value) {return put(d, key, OSString::withCString(value));}
bool number(OSDictionary *d, const char *key, uint32_t value) {return put(d, key, OSNumber::withNumber(value, 32));}

// 24A446 has no kernel IOHIDEventDriver personality for a plain touch screen, and the DriverKit one never starts here.
bool addPersonality(void) {
    OSDictionary *p = OSDictionary::withCapacity(16), *pair = OSDictionary::withCapacity(2), *match = OSDictionary::withCapacity(1);
    OSArray *pairs = OSArray::withCapacity(1), *drivers = OSArray::withCapacity(1);
    const bool ok = gIOCatalogue && p && pair && match && pairs && drivers &&
        number(pair, "DeviceUsagePage", 0x0d) && number(pair, "DeviceUsage", 0x04) && pairs->setObject(pair) &&
        text(match, "Product", "Apollo Touchscreen") && text(p, "CFBundleIdentifier", "com.apple.iokit.IOHIDFamily") &&
        text(p, "IOPersonalityPublisher", "com.apple.iokit.IOHIDEventDriver") && text(p, "IOClass", "IOHIDEventDriver") &&
        text(p, "IOProviderClass", "IOHIDInterface") && number(p, "IOProbeScore", 60000) && text(p, "Transport", "SPI") &&
        text(p, "HIDDefaultBehavior", "") && p->setObject("DeviceUsagePairs", pairs) && p->setObject("IOPropertyMatch", match) &&
        p->setObject("Built-In", kOSBooleanTrue) && p->setObject("DisplayIntegrated", kOSBooleanTrue) &&
        number(p, "PrimaryUsagePage", 0x0d) && number(p, "PrimaryUsage", 0x04) && drivers->setObject(p) &&
        gIOCatalogue->addDrivers(drivers, true);
    OSSafeReleaseNULL(drivers); OSSafeReleaseNULL(match); OSSafeReleaseNULL(pairs); OSSafeReleaseNULL(pair); OSSafeReleaseNULL(p);
    return ok;
}

// Power and volume (package/ButtonProbe.cpp) as a second device of the same class with its own event driver personality.
bool addButtonPersonality(void) {
    OSDictionary *p = OSDictionary::withCapacity(16), *pair = OSDictionary::withCapacity(2), *match = OSDictionary::withCapacity(1);
    OSArray *pairs = OSArray::withCapacity(1), *drivers = OSArray::withCapacity(1);
    const bool ok = gIOCatalogue && p && pair && match && pairs && drivers &&
        number(pair, "DeviceUsagePage", 0x0c) && number(pair, "DeviceUsage", 0x01) && pairs->setObject(pair) &&
        text(match, "Product", "T970 Buttons") && text(p, "CFBundleIdentifier", "com.apple.iokit.IOHIDFamily") &&
        text(p, "IOPersonalityPublisher", "com.apple.iokit.IOHIDEventDriver") && text(p, "IOClass", "IOHIDEventDriver") &&
        text(p, "IOProviderClass", "IOHIDInterface") && number(p, "IOProbeScore", 60000) && text(p, "Transport", "SPI") &&
        text(p, "HIDDefaultBehavior", "") && p->setObject("DeviceUsagePairs", pairs) && p->setObject("IOPropertyMatch", match) &&
        p->setObject("Built-In", kOSBooleanTrue) && number(p, "PrimaryUsagePage", 0x0c) && number(p, "PrimaryUsage", 0x01) &&
        drivers->setObject(p) && gIOCatalogue->addDrivers(drivers, true);
    OSSafeReleaseNULL(drivers); OSSafeReleaseNULL(match); OSSafeReleaseNULL(pairs); OSSafeReleaseNULL(pair); OSSafeReleaseNULL(p);
    return ok;
}
void buttonSink(void *context, uint32_t mask) {
    const IOReturn status = t970ButtonsHidSubmit(static_cast<IOService *>(context), mask);
    static unsigned told;
    if (told < 60) {++told; IOLog("T970 buttons: mask %x result %x\n", mask, status);}
}
void publishButtons(IOService *resource) {
    if (!native_buttons_set_sink) return;
    IOService *device = addButtonPersonality() ? t970ButtonsHidAllocate() : nullptr;
    const bool attached = device && device->init() && device->attach(resource);
    if (attached && device->start(resource)) {
        testKeys = device;
        native_buttons_set_sink(buttonSink, device);   // retained for good
        IOLog("T970 buttons: device published\n");
        return;
    }
    if (attached) device->detach(resource);
    OSSafeReleaseNULL(device);
    IOLog("T970 buttons: device failed\n");
}
// The event driver appears below device -> IOHIDInterface a little after the start.
void installEdges(IOService *device) {
    for (unsigned tries = 0; tries < 100; ++tries, IOSleep(100)) {
        IORegistryIterator *all = IORegistryIterator::iterateOver(device, gIOServicePlane, kIORegistryIterateRecursively);
        bool done = false;
        while (IORegistryEntry *entry = all ? all->getNextObject() : nullptr)
            if (!strcmp(entry->getMetaClass()->getClassName(), "IOHIDEventDriver") && edge::install(entry)) {done = true; break;}
        OSSafeReleaseNULL(all);
        if (done) {IOLog("T970 touch HID: edge marks on after %u ms\n", tries * 100); return;}
    }
    IOLog("T970 touch HID: no event driver, edge marks off\n");
}

void publish(void *, wait_result_t) {
    if (OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily")) {step(1, "IOHIDFamily unavailable"); return;}
    if (!addPersonality()) {step(2, "event driver personality refused"); return;}
    const OSSymbol *name = OSSymbol::withCString("IOHIDDevice");
    const OSMetaClass *base = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!base || base->getClassSize() != 0xd0) {step(3, "unexpected IOHIDDevice size"); return;}
    OSDictionary *match = IOService::serviceMatching("IOHIDResource");
    IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
    OSSafeReleaseNULL(match);
    if (!resource) {step(4, "IOHIDResource unavailable"); return;}
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {resource->release(); step(5, "class registration unavailable"); return;}
    apollo_touch_hid_static_init();
    if (OSMetaClass::postModLoad(handle)) {resource->release(); step(6, "class registration failed"); return;}
    IOService *device = apolloTouchHidAllocate();
    const bool attached = device && device->getMetaClass()->getSuperClass() == base && device->init() && device->attach(resource);
    if (attached && device->start(resource)) {
        native_touch_set_sink(sink, device);   // the device stays retained for good
        publishButtons(resource);
        installEdges(device);
        // t970-touch-test=1 (the emulator, which has no touch controller): one swipe up from the bottom edge every 5 s instead.
        unsigned test = 0;
        if (PE_parse_boot_argn("t970-touch-test", &test, sizeof test) && test == 1) {
            step(8, "digitizer published, test swipes");
            testSwipes(device);
        }
        step(9, touchProbeStart() ? "digitizer published, touch controller started" : "digitizer published, no touch controller");
    } else {
        if (attached) device->detach(resource);
        OSSafeReleaseNULL(device);
        step(7, "digitizer start failed");
    }
    resource->release();
}
}

extern "C" void t970_touch_hid27_start(void) {
    unsigned on = 0;
    static bool scheduled;
    if (!PE_parse_boot_argn("native-touch", &on, sizeof on) || !on || __atomic_exchange_n(&scheduled, true, __ATOMIC_ACQ_REL)) return;
    thread_t worker = nullptr;
    if (kernel_thread_start(publish, nullptr, &worker) == KERN_SUCCESS) thread_deallocate(worker);
}
