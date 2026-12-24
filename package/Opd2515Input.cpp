// SPDX-License-Identifier: BSD-2-Clause-Patent
// OPD2515 SPMI v8 geometry from GuangYiDing/OPPO-Pad-Mini-macOS-Release 7b91041,
// board/opd2515/package/Opd2515Buttons.cpp. Only use the APPS observer.
#include <IOKit/hid/IOHIDDevice.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSKext.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/thread.h>
#include <mach/kmod.h>
#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#endif
#include <string.h>
#include <pexpert/pexpert.h>
#include "Opd2515Buttons.h"
#include "Opd2515Goodix.h"
#include "Opd2515TouchEdge.h"

using TouchReport = opd2515::Digitizer::Report;
extern void opd_start_goodix(void *, bool (*)(void *, const TouchReport &));
extern "C" volatile int32_t opd_touch_stats[8];

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" void opdHidInit(void) __asm__("__GLOBAL__sub_I_Opd2515Input.cpp");
extern "C" { volatile int32_t opd_input_stats[10]; }
static_assert(sizeof(IOHIDDevice) == 0xd0, "24A446 IOHIDDevice");

static IOMemoryMap *mapArbiter(uint64_t address, unsigned bytes, bool readOnly) {
    IODeviceMemory *memory = IODeviceMemory::withRange(address, bytes);
    if (!memory) return nullptr;
    IOOptionBits flags = kIOMapAnywhere | kIOMapInhibitCache;
    if (readOnly) flags |= kIOMapReadOnly;
    IOMemoryMap *map = memory->map(flags);
    memory->release();
    if (map && (!map->getVirtualAddress() || map->getLength() < bytes || map->getPhysicalAddress() != address))
        OSSafeReleaseNULL(map);
    return map;
}

// Explicit single accesses for Gunyah MMIO emulation.
static uint32_t read32(uintptr_t address) {
    uint32_t value;
    __asm__ volatile("ldr %w0, [%1]\n\tdsb ld" : "=r"(value) : "r"(address) : "memory");
    return value;
}

static char gOpdDisplayUuid[37] = {};

static void computeDisplayUuid() {
    uint64_t seed = 0;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
        if (id && id->getLength() >= sizeof(seed)) memcpy(&seed, id->getBytesNoCopy(), sizeof(seed));
        chosen->release();
    }
    static const char label[] = "builtin-display-container";
    uint64_t h = 0xcbf29ce484222325ULL;
    uint8_t uuid[16] = {};
    for (unsigned i = 0; i < 8; ++i) h = (h ^ ((seed >> (8 * i)) & 0xffu)) * 0x100000001b3ULL;
    for (unsigned half = 0; half < 2; ++half) {
        for (const char *c = label; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 0x100000001b3ULL;
        h = (h ^ half) * 0x100000001b3ULL;
        for (unsigned i = 0; i < 8; ++i) uuid[half * 8 + i] = static_cast<uint8_t>(h >> (8 * i));
    }
    uuid[6] = static_cast<uint8_t>((uuid[6] & 0x0f) | 0x50);
    uuid[8] = static_cast<uint8_t>((uuid[8] & 0x3f) | 0x80);
    snprintf(gOpdDisplayUuid, sizeof(gOpdDisplayUuid),
             "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
             uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7],
             uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);
}

static IORegistryEntry *findTouchEventDriver(IORegistryEntry *parent, unsigned depth) {
    if (!parent || !depth) return nullptr;
    OSIterator *it = parent->getChildIterator(gIOServicePlane);
    if (!it) return nullptr;
    IORegistryEntry *found = nullptr;
    while (OSObject *child = it->getNextObject()) {
        IORegistryEntry *entry = OSDynamicCast(IORegistryEntry, child);
        if (!entry) continue;
        if (entry->metaCast("IOHIDEventDriver") || entry->metaCast("IOHIDEventService")) {
            found = entry;
            break;
        }
        if ((found = findTouchEventDriver(entry, depth - 1))) break;
    }
    it->release();
    return found;
}

static bool touchIdentityMatches(IORegistryEntry *entry) {
    OSObject *pageObj = entry->copyProperty("PrimaryUsagePage");
    OSObject *usageObj = entry->copyProperty("PrimaryUsage");
    OSObject *uuidObj = entry->copyProperty("displayUUID");
    OSNumber *page = OSDynamicCast(OSNumber, pageObj);
    OSNumber *usage = OSDynamicCast(OSNumber, usageObj);
    OSString *uuid = OSDynamicCast(OSString, uuidObj);
    const bool match = page && usage && uuid && page->unsigned32BitValue() == 0x0d &&
                       usage->unsigned32BitValue() == 4 &&
                       strcmp(uuid->getCStringNoCopy(), gOpdDisplayUuid) == 0;
    OSSafeReleaseNULL(uuidObj);
    OSSafeReleaseNULL(usageObj);
    OSSafeReleaseNULL(pageObj);
    return match;
}

static void publishTouchIdentity(IORegistryEntry *entry) {
    if (!entry) return;
    entry->setProperty("Built-In", true);
    entry->setProperty("DisplayIntegrated", true);
    entry->setProperty("displayUUID", gOpdDisplayUuid);
    entry->setProperty("PrimaryUsagePage", static_cast<unsigned long long>(0x0d), 32);
    entry->setProperty("PrimaryUsage", static_cast<unsigned long long>(4), 32);
    if (IORegistryEntry *parent = entry->getParentEntry(gIOServicePlane)) {
        parent->setProperty("Built-In", true);
        parent->setProperty("DisplayIntegrated", true);
        parent->setProperty("displayUUID", gOpdDisplayUuid);
        parent->setProperty("PrimaryUsagePage", static_cast<unsigned long long>(0x0d), 32);
        parent->setProperty("PrimaryUsage", static_cast<unsigned long long>(4), 32);
    }
}

static void touchIdentityGuard(void *context, wait_result_t) {
    auto *device = static_cast<IORegistryEntry *>(context);
    if (!device) return;
    unsigned identity = 0, pacEdge = 0;
    PE_parse_boot_argn("opd-touch-identity", &identity, sizeof(identity));
    PE_parse_boot_argn("opd-edge-pac", &pacEdge, sizeof(pacEdge));
    for (unsigned ms = 0; ms < 120000; ms += 100) {
        if (IORegistryEntry *driver = findTouchEventDriver(device, 4)) {
            if (pacEdge == 1) edge::install(driver);
            if (identity == 1 && !touchIdentityMatches(driver)) {
                publishTouchIdentity(driver);
                IOLog("opd-input: touch event driver identity synced displayUUID=%s\n", gOpdDisplayUuid);
            }
            IOService *service = OSDynamicCast(IOService, driver);
            if (service && (service->getState() & kIOServiceRegisteredState) && ms >= 5000) return;
        }
        IOSleep(100);
    }
}

static int findPon() {
    IOMemoryMap *core = mapArbiter(0xc400000, 0x1000, true);
    if (!core) return -1;
    const uintptr_t base = core->getVirtualAddress();
    const uint32_t version = read32(base), count = read32(base + 4) & 0x1fff;
    core->release();
    if (version != 0x80000001 || !count || count > 4096) return -2;
    IOMemoryMap *channels = mapArbiter(0xc403000, 0x8000, true);
    IOMemoryMap *owners = mapArbiter(0xc42a000, 0x8000, true);
    int found = -3;
    if (channels && owners) {
        for (unsigned i = 0; i < count; ++i) {
            const uint32_t m = read32(channels->getVirtualAddress() + i * 4);
            if ((m & 0xfff) != 0x013 || !opd2515::isPon(m, read32(owners->getVirtualAddress() + i * 4))) continue;
            if (found >= 0) { found = -4; break; }
            found = (int)i;
        }
    }
    OSSafeReleaseNULL(channels);
    OSSafeReleaseNULL(owners);
    return found;
}

class Opd2515Input : public IOHIDDevice {
    OSDeclareDefaultStructors(Opd2515Input)
    bool touch = false;
    IOWorkLoop *loop = nullptr;
    IOTimerEventSource *timer = nullptr;
    IOMemoryMap *observer = nullptr;
    uintptr_t port = 0;
    opd2515::Buttons buttons;
    uint8_t delivered = 0;
    unsigned failures = 0;

    bool readPon(uint8_t &value) {
        // EXT_READL, offset INT_RT_STS, one byte. No PMIC configuration or IRQ acknowledgements.
        const uint32_t cmd = (1u << 27) | (0x10u << 4);
        __asm__ volatile("dsb st\n\tstr %w0, [%1]\n\tdsb sy" :: "r"(cmd), "r"(port) : "memory");
        for (unsigned i = 0; i < 1000; ++i) {
            const uint32_t status = read32(port + 8);
            if (!(status & 1)) continue;
            if (status & 0x0e) return false;
            value = (uint8_t)read32(port + 0x18);
            return true;
        }
        return false;
    }

    void report(uint8_t mask) {
        if (delivered == mask) return;
        uint8_t bytes[] = {2, mask};
        IOBufferMemoryDescriptor *data = IOBufferMemoryDescriptor::withBytes(bytes, sizeof(bytes), kIODirectionNone);
        IOReturn rc = data ? handleReport(data, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
        OSSafeReleaseNULL(data);
        opd_input_stats[6] = rc;
        if (rc == kIOReturnSuccess) {
            delivered = mask;
            opd_input_stats[4] = opd_input_stats[4] + 1;
        } else opd_input_stats[5] = opd_input_stats[5] + 1;
    }

    static void tick(OSObject *owner, IOTimerEventSource *source) {
        auto *self = static_cast<Opd2515Input *>(owner);
        uint8_t level = 0;
        if (!self->readPon(level)) {
            opd_input_stats[7] = opd_input_stats[7] + 1;
            if (++self->failures >= 3) {
                self->report(0);
                opd_input_stats[0] = -8;
                return;
            }
        } else {
            self->failures = 0;
            opd_input_stats[2] = opd_input_stats[2] + 1;
            if (self->buttons.sample(level)) {
                opd_input_stats[3] = self->buttons.held;
                opd_input_stats[8] = opd_input_stats[8] + 1;
                IOLog("opd-input: keys %u\n", (unsigned)self->buttons.held);
            }
            self->report(self->buttons.held);
        }
        source->setTimeoutMS(12);
    }
public:
    IOWorkLoop *getWorkLoop() const override { return loop; }
    void setDigitizer() { touch = true; }
    static bool sendTouch(void *context, const TouchReport &report) {
        auto *self = static_cast<Opd2515Input *>(context);
        if (self->isInactive()) return false;
        IOBufferMemoryDescriptor *data = IOBufferMemoryDescriptor::withBytes(&report, sizeof(report), kIODirectionNone);
        const IOReturn rc = data ? self->handleReport(data, kIOHIDReportTypeInput, 0) : kIOReturnNoMemory;
        OSSafeReleaseNULL(data);
        opd_touch_stats[6] = rc;
        return rc == kIOReturnSuccess;
    }
    OSString *newTransportString() const override { return OSString::withCString(touch ? "SPI" : "SPMI"); }
    OSString *newProductString() const override { return OSString::withCString(touch ? "GT9966" : "OPD2515 Buttons"); }
    IOReturn newReportDescriptor(IOMemoryDescriptor **out) const override {
        if (!out) return kIOReturnBadArgument;
        static const uint8_t descriptor[] = {
            0x05,0x0c, 0x09,0x01, 0xa1,0x01, 0x85,0x02,
            0x09,0x30, 0x09,0xe9, 0x15,0x00, 0x25,0x01,
            0x75,0x01, 0x95,0x02, 0x81,0x02, 0x75,0x06, 0x95,0x01, 0x81,0x03, 0xc0
        };
        *out = touch ? IOBufferMemoryDescriptor::withBytes(touchDescriptor, sizeof(touchDescriptor), kIODirectionNone)
                     : IOBufferMemoryDescriptor::withBytes(descriptor, sizeof(descriptor), kIODirectionNone);
        return *out ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    bool start(IOService *provider) override {
        loop = IOWorkLoop::workLoop();
        if (!loop || !setProperty("Built-In", true) || !setProperty("HIDDefaultBehavior", true)) return false;
        unsigned identity = 0, pacEdge = 0;
        PE_parse_boot_argn("opd-touch-identity", &identity, sizeof(identity));
        PE_parse_boot_argn("opd-edge-pac", &pacEdge, sizeof(pacEdge));
        if (touch && identity == 1) {
            computeDisplayUuid();
            if (!setProperty("DisplayIntegrated", true) || !setProperty("DigitizerCollectionDispatch", true) ||
                !setProperty("displayUUID", gOpdDisplayUuid) ||
                !setProperty("PrimaryUsagePage", static_cast<unsigned long long>(0x0d), 32) ||
                !setProperty("PrimaryUsage", static_cast<unsigned long long>(4), 32)) return false;
        }
        if (touch) {
            if (!IOHIDDevice::start(provider)) return false;
            thread_t guard = nullptr;
            if ((identity == 1 || pacEdge == 1) && kernel_thread_start(touchIdentityGuard, this, &guard) == KERN_SUCCESS) thread_deallocate(guard);
            return true;
        }
        const int apid = findPon();
        opd_input_stats[1] = apid;
        if (apid < 0) return false;
        observer = mapArbiter(0xc4c0000, 0x20000, false);
        if (!observer) return false;
        port = observer->getVirtualAddress() + (uintptr_t)apid * 0x20;
        if (!IOHIDDevice::start(provider)) return false;
        timer = IOTimerEventSource::timerEventSource(this, tick);
        if (!timer || loop->addEventSource(timer) != kIOReturnSuccess) {
            OSSafeReleaseNULL(timer);
            IOHIDDevice::stop(provider);
            return false;
        }
        opd_input_stats[0] = 3;
        timer->setTimeoutMS(12);
        return true;
    }
    void stop(IOService *provider) override {
        if (timer) {
            timer->cancelTimeout();
            loop->removeEventSource(timer);
            OSSafeReleaseNULL(timer);
        }
        report(0);
        IOHIDDevice::stop(provider);
    }
    void free() override {
        OSSafeReleaseNULL(observer);
        OSSafeReleaseNULL(loop);
        IOHIDDevice::free();
    }
};
OSDefineMetaClassAndStructors(Opd2515Input, IOHIDDevice)

extern "C" void opd_input_start(void) {
    unsigned enabled = 0;
    if (!PE_parse_boot_argn("opd-buttons", &enabled, sizeof(enabled)) || enabled != 1 || opd_input_stats[0]) return;
    opd_input_stats[0] = -1;
    if (OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily")) return;
    opd_input_stats[9] = OSKext::loadKextWithIdentifier("com.apple.iokit.IOHIDEventDriver", true, false,
                                                      kOSKextExcludeNone, kOSKextExcludeNone, nullptr);
    const OSSymbol *name = OSSymbol::withCString("IOHIDDevice");
    const OSMetaClass *meta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    opd_input_stats[0] = -2;
    if (!meta || meta->getClassSize() != sizeof(IOHIDDevice)) return;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return;
    opdHidInit();
    if (OSMetaClass::postModLoad(handle)) return;
    opd_input_stats[0] = -3;
    OSDictionary *match = IOService::serviceMatching("IOHIDResource");
    IOService *resource = match ? IOService::waitForMatchingService(match, 5000000000ULL) : nullptr;
    OSSafeReleaseNULL(match);
    if (!resource) return;
    opd_input_stats[0] = -4;
    IOService *device = new Opd2515Input;
    const bool attached = device && device->init() && device->attach(resource);
    if (!attached || !device->start(resource)) {
        if (attached) device->detach(resource);
        OSSafeReleaseNULL(device);
    }
    unsigned touch = 0;
    if (device && PE_parse_boot_argn("opd-touch", &touch, sizeof(touch)) && touch == 1) {
        auto *digitizer = new Opd2515Input;
        if (digitizer) digitizer->setDigitizer();
        const bool linked = digitizer && digitizer->init() && digitizer->attach(resource);
        if (linked && digitizer->start(resource)) {
            opd_start_goodix(digitizer, Opd2515Input::sendTouch);
        } else {
            if (linked) digitizer->detach(resource);
            OSSafeReleaseNULL(digitizer);
            opd_touch_stats[0] = -9;
        }
    }
    resource->release();
}
