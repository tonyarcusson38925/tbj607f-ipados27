// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "ApolloTouchHidReport.h"

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/hid/IOHIDDevice.h>

// HID Digitizers usage page, Finger logical collection. Wire format matches
// ApolloTouchHidReport.h: flags, contact ID, then two little-endian axes.
#define APOLLO_FINGER \
    0x09,0x22,0xa1,0x02, \
    0x09,0x42,0x09,0x47,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x02,0x81,0x02, \
    0x75,0x06,0x95,0x01,0x81,0x03, \
    0x09,0x51,0x15,0x00,0x25,0x0a,0x75,0x08,0x95,0x01,0x81,0x02, \
    0x05,0x01,0x09,0x30,0x09,0x31,0x15,0x00,0x26,0xff,0x7f,0x75,0x10,0x95,0x02,0x81,0x02, \
    0x05,0x0d,0xc0,

static constexpr uint8_t descriptor[] = {
    0x05,0x0d,0x09,0x04,0xa1,0x01,0x85,ApolloTouchHidReportId,
    APOLLO_FINGER APOLLO_FINGER APOLLO_FINGER APOLLO_FINGER APOLLO_FINGER
    APOLLO_FINGER APOLLO_FINGER APOLLO_FINGER APOLLO_FINGER APOLLO_FINGER
    0x09,0x54,0x15,0x00,0x25,0x0a,0x75,0x08,0x95,0x01,0x81,0x02,0xc0,
};
#undef APOLLO_FINGER

// gts7xlwifi: the tablet's own keys, a Consumer Control collection. Report 2, one byte: bit 0 Menu, 1 Power, 2 Volume Increment, 3 Volume
// Decrement, as NativeHidInput.cpp sends them on iPadOS 17.
static constexpr uint8_t buttonDescriptor[] = {
    0x05,0x0c,0x09,0x01,0xa1,0x01,0x85,0x02,0x09,0x40,0x09,0x30,0x09,0xe9,0x09,0xea,0x15,0x00,0x25,0x01,
    0x75,0x01,0x95,0x04,0x81,0x02,0x75,0x04,0x95,0x01,0x81,0x03,0xc0,
};

class ApolloTouchHid final : public IOHIDDevice {
    OSDeclareDefaultStructors(ApolloTouchHid)
    // HakiOS Apollo touch measurements found ~8 ms between active reports
    // and no explicit release on some taps. Expire after five missed reports.
    static constexpr UInt32 ContactTimeoutMs = 45;
    IOWorkLoop *inputLoop = nullptr;
    IOTimerEventSource *releaseTimer = nullptr;
    ApolloTouchFrame previous{};
    bool online = false;
    bool buttons = false;   // the key device instead of the touch screen; set before init

    IOReturn deliver(const ApolloTouchFrame &frame)
    {
        uint8_t report[ApolloTouchHidReportBytes];
        if (!apolloTouchEncodeHid(&previous, &frame, report))
            return kIOReturnSuccess;
        auto *buffer = IOBufferMemoryDescriptor::withBytes(report, sizeof(report), kIODirectionNone);
        if (!buffer)
            return kIOReturnNoMemory;
        IOReturn result = handleReport(buffer, kIOHIDReportTypeInput, 0);
        buffer->release();
        if (result == kIOReturnSuccess)
            previous = frame;
        return result;
    }

    static IOReturn send(OSObject *owner, void *arg, void *, void *, void *)
    {
        auto *self = static_cast<ApolloTouchHid *>(owner);
        if (!self->online)
            return kIOReturnNotReady;
        const auto &frame = *static_cast<const ApolloTouchFrame *>(arg);
        IOReturn result = self->deliver(frame);
        // gts7xlwifi: the FTS controller reports changes only and always reports the lift, so a resting finger must not expire. A report
        // the family refused is sent again (releaseExpired) once every finger is up.
        if (!frame.active && self->previous.active)
            self->releaseTimer->setTimeoutMS(ContactTimeoutMs);
        else
            self->releaseTimer->cancelTimeout();
        return result;
    }

    static IOReturn sendButtons(OSObject *owner, void *arg, void *, void *, void *)
    {
        auto *self = static_cast<ApolloTouchHid *>(owner);
        if (!self->online || !self->buttons)
            return kIOReturnNotReady;
        const uint8_t report[2] = {2, uint8_t(uintptr_t(arg) & 0x0f)};
        auto *buffer = IOBufferMemoryDescriptor::withBytes(report, sizeof(report), kIODirectionNone);
        if (!buffer)
            return kIOReturnNoMemory;
        const IOReturn result = self->handleReport(buffer, kIOHIDReportTypeInput, 0);
        buffer->release();
        return result;
    }

    static void releaseExpired(OSObject *owner, IOTimerEventSource *timer)
    {
        auto *self = static_cast<ApolloTouchHid *>(owner);
        if (self->online && self->previous.active && self->deliver({}) != kIOReturnSuccess)
            timer->setTimeoutMS(ContactTimeoutMs);
    }

    static IOReturn stopReports(OSObject *owner, void *, void *, void *, void *)
    {
        auto *self = static_cast<ApolloTouchHid *>(owner);
        self->releaseTimer->cancelTimeout();
        if (!self->buttons)
            (void)self->deliver({});
        self->online = false;
        self->previous = {};
        return kIOReturnSuccess;
    }

    void removeReleaseTimer()
    {
        if (releaseTimer) {
            releaseTimer->cancelTimeout();
            inputLoop->removeEventSource(releaseTimer);
            OSSafeReleaseNULL(releaseTimer);
        }
    }

public:
    IOWorkLoop *getWorkLoop() const override { return inputLoop; }
    OSString *newTransportString() const override { return OSString::withCString("SPI"); }
    OSString *newProductString() const override { return OSString::withCString(buttons ? "T970 Buttons" : "Apollo Touchscreen"); }
    void setButtons() { buttons = true; }

    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override
    {
        if (!out)
            return kIOReturnBadArgument;
        *out = buttons ? IOBufferMemoryDescriptor::withBytes(buttonDescriptor, sizeof(buttonDescriptor), kIODirectionNone)
                       : IOBufferMemoryDescriptor::withBytes(descriptor, sizeof(descriptor), kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }

    bool start(IOService *provider) override
    {
        if (inputLoop || !(inputLoop = IOWorkLoop::workLoop()))
            return false;
        releaseTimer = IOTimerEventSource::timerEventSource(kIOTimerEventSourceOptionsPriorityWorkLoop,
                                                           this, &ApolloTouchHid::releaseExpired);
        if (!releaseTimer || inputLoop->addEventSource(releaseTimer) != kIOReturnSuccess) {
            OSSafeReleaseNULL(releaseTimer);
            OSSafeReleaseNULL(inputLoop);
            return false;
        }
        if (!setProperty("HIDDefaultBehavior", true) || !setProperty("Built-In", true) ||
            (!buttons && (!setProperty("DisplayIntegrated", true) || !setProperty("DigitizerCollectionDispatch", true))) ||
            !IOHIDDevice::start(provider)) {
            removeReleaseTimer();
            OSSafeReleaseNULL(inputLoop);
            return false;
        }
        online = true;
        return true;
    }

    void stop(IOService *provider) override
    {
        if (releaseTimer)
            (void)inputLoop->runAction(&ApolloTouchHid::stopReports, this);
        IOHIDDevice::stop(provider);
    }

    void free() override
    {
        removeReleaseTimer();
        OSSafeReleaseNULL(inputLoop);
        IOHIDDevice::free();
    }

    IOReturn submitButtons(uint32_t mask)
    {
        return inputLoop ? inputLoop->runAction(&ApolloTouchHid::sendButtons, this, reinterpret_cast<void *>(uintptr_t(mask))) : kIOReturnNotReady;
    }

    // The producer keeps the service retained and submits from a thread.
    IOReturn submit(ApolloTouchFrame frame)
    {
        return inputLoop ? inputLoop->runAction(&ApolloTouchHid::send, this, &frame) : kIOReturnNotReady;
    }
};

OSDefineMetaClassAndStructors(ApolloTouchHid, IOHIDDevice)
extern "C" IOService *apolloTouchHidAllocate(void) { return new ApolloTouchHid; }
extern "C" IOService *t970ButtonsHidAllocate(void)
{
    auto *device = new ApolloTouchHid;
    if (device)
        device->setButtons();
    return device;
}
extern "C" IOReturn t970ButtonsHidSubmit(IOService *service, uint32_t mask)
{
    auto *device = OSDynamicCast(ApolloTouchHid, service);
    return device ? device->submitButtons(mask) : kIOReturnBadArgument;
}
extern "C" IOReturn apolloTouchHidSubmit(IOService *service, const ApolloTouchFrame *frame)
{
    auto *touch = OSDynamicCast(ApolloTouchHid, service);
    return touch && frame ? touch->submit(*frame) : kIOReturnBadArgument;
}
