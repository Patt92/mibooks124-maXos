// IOMobileFramebuffer services: the panel with its fixed mode, and an external display that comes and goes and has a list of modes. WindowServer counts displays through
// IOMobileFramebufferLegacy services and stops at "FB Count = 0" without one.
//
// Swaps go through the board's synchronous present::submit. They belong to one task: the first that passed the
// WindowServer/root check and began swapping. WindowServer opens two clients (its main thread and
// the CoreAnimation display thread, which also sends the 60 Hz pointer swaps), so every client of
// that task may swap; 'frames' serialises their submits. Clients of
// other tasks get the read-only answers.
#include "hotplug.hpp"
#include "modes.hpp"
#include "../monitor_control.hpp"
#include "output.hpp"
#include "present_service.hpp"
#include "service_class.hpp"

namespace ravyn::display::mfb {
namespace {
using namespace present;
using Dtor = void (*)(void *);
// Room for IOMobileFramebufferLegacy (26B131 <= 0x2000, 26C62 0x23a0 bytes); start() checks the real size.
constexpr uint32_t kInstance = 0x2800u;
#ifndef MALUM_MFB_CACHED_SIZE
#error "build with build_malum_kext.py: the Legacy width/height offset comes from kernel_builds.py"
#endif
// Legacy caches the display width/height here (26B131 +0x1bf0, 26C62 +0x21b0).
constexpr uint32_t kCachedSize = MALUM_MFB_CACHED_SIZE;
static_assert(kCachedSize + 8u <= kInstance, "cached size outside the instance");
constexpr uint32_t client_bytes = 0x400u;
constexpr uint32_t kGamma = kGammaBytes;
constexpr uint32_t kColor = modes::kColorIdBase;
constexpr char kName[] = "MalumMobileFramebuffer";
// WindowServer's sandbox only opens user clients whose class starts with IOMobileFramebuffer.
constexpr char kClientName[] = "IOMobileFramebufferMalumUserClient";

CustomMetaClass clcd2{}, frame{};
svc::ServiceClass<client_bytes> clients{};
uint64_t *frame_methods = nullptr;
Dtor base_dtor = nullptr;
bool attempted = false, classes_ready = false;

modes::TimingEntry panel_mode() noexcept {
    const HdmiTiming &t = hdmi_timing();
    return {modes::kTimingIdBase, kWidth, kHeight, t.refresh_mhz, t.hfront + kHSync + kHBack, t.hfront, kHSync,
            kVFront + kVSync + kVBack, kVFront, kVSync, kPixelHz, true, true, true, true};
}
Output panel_output{"display0", "4D414C55-4D52-4B33-4144-495350303030", monitor::kMaker, "HDMI Display", monitor::kProduct, monitor::kSerial, 1u, 2026u, kDpi,
                    kImageCmWidth, kImageCmHeight, {}, 0u, submit, restore_console, linked, nullptr, nullptr};
Output *outputs[2] = {&panel_output, nullptr};
/* The output of a framebuffer node; also while it is being started. */
Output &output_of(const void *node) noexcept {
    for (Output *o : outputs)
        if (o && o->state && o->state->node == node) return *o;
    return panel_output;
}
uint32_t rejections = 0u;

struct Session {
    Output *output;
    task_t task;
    IOLock *lock;
    SwapReceipts swaps;
    uint32_t desktop, pointer, color_remap;
    bool closed, submitting, powered;
};
constexpr auto offset = (client_bytes - sizeof(Session)) & ~size_t{7};
Session &session(void *self) noexcept {
    return *reinterpret_cast<Session *>(static_cast<uint8_t *>(self) + offset);
}

bool privileged(task_t task) noexcept {
    if (!task || task != kpi_current_task()) return false;
    const auto uid = kpi_kauth_getuid();
    if (uid == 0) return true;
    if (uid != 88) return false;
    char process[32]{};
    kpi_proc_selfname(process, sizeof(process));
    constexpr char ws[] = "WindowServer";
    for (unsigned i = 0; i < sizeof(ws); ++i)
        if (process[i] != ws[i]) return false;
    return true;
}

// Give the display back to the boot console once the swap owner is gone. Callers ensure that
// no submit of this client is in flight.
void retire(void *self) noexcept {
    if (!session(self).output) return;
    Output &out = *session(self).output;
    auto &[service, owner, owner_task, frames, shared, notify, gamma, gamma_valid, display_id] = *out.state;
    void *expected = self;
    if (!__atomic_compare_exchange_n(&owner, &expected, static_cast<void *>(service), false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE))
        return;
    __atomic_store_n(&owner_task, static_cast<task_t>(nullptr), __ATOMIC_RELEASE);
    kpi_IOLockLock(frames);
    const bool restored = out.restore();
    kpi_IOLockUnlock(frames);
    if (!restored) {
        klog("[MALUM-FB] console restore failed; swaps disabled\n");
        return;
    }
    __atomic_store_n(&owner, static_cast<void *>(nullptr), __ATOMIC_RELEASE);
}

void forget(void *self) noexcept {
    if (!session(self).output) return;
    auto &[service, owner, owner_task, frames, shared, notify, gamma, gamma_valid, display_id] = *session(self).output->state;
    void *drop[hotplug::kNotifyTypes]{};
    uint32_t n = 0u;
    kpi_IOLockLock(shared);
    notify.remove(self, [&](void *port) {
        if (n < hotplug::kNotifyTypes) drop[n++] = port;
    });
    kpi_IOLockUnlock(shared);
    for (uint32_t i = 0; i < n; ++i)
        kpi_ipc_port_release_send(drop[i]);
}

void destroy(void *self) noexcept {
    auto &s = session(self);
    retire(self); // IOKit holds a reference during every call, so nothing is in flight here
    forget(self);
    if (s.lock) kpi_IOLockFree(s.lock);
    if (s.task) kpi_task_deallocate(s.task);
    base_dtor(self);
    kpi_IOFreeData(self, client_bytes);
}

IOReturn close_client(void *self) noexcept {
    auto &s = session(self);
    if (!s.lock) return kIOReturnNotOpen;
    kpi_IOLockLock(s.lock);
    if (s.closed) {
        kpi_IOLockUnlock(s.lock);
        return kIOReturnNotOpen;
    }
    s.closed = true;
    s.swaps.cancel_all();
    const bool busy = s.submitting;
    kpi_IOLockUnlock(s.lock);
    if (!busy) retire(self); // otherwise the submit retires on its way out
    forget(self);            // after 'closed': no port can be registered again
    return kpi_IOService_terminate(static_cast<IOService *>(self), 0) ? kIOReturnSuccess : kIOReturnError;
}

// IOConnectSetNotificationPort. The table owns accepted ports; MIG releases refused ones.
IOReturn register_port(void *self, void *port, uint32_t type, uint32_t) noexcept {
    auto &s = session(self);
    if (!s.lock) return kIOReturnNotOpen;
    IOLock *const shared = s.output->state->shared;
    auto &notify = s.output->state->notify;
    void *old = nullptr;
    kpi_IOLockLock(s.lock);
    kpi_IOLockLock(shared);
    const IOReturn rc = notify.register_port_if_open(s.closed, self, type, port, [&](void *p) { old = p; });
    kpi_IOLockUnlock(shared);
    kpi_IOLockUnlock(s.lock);
    if (old) kpi_ipc_port_release_send(old);
    return rc;
}

// The callout is sent when an external display comes or goes; the panel is always there.
IOReturn set_notify(void *self, task_t task, uint64_t callback, uint64_t refcon, uint32_t type) noexcept {
    IOLock *const shared = session(self).output->state->shared;
    auto &notify = session(self).output->state->notify;
    kpi_IOLockLock(shared);
    const IOReturn rc = notify.set_notify(self, callback, refcon, type,
                                          [&](void *port, uint64_t cb, uint64_t rf, uint64_t ref[8]) {
                                              kpi_IOUserClient_setAsyncReference64(ref, port, cb, rf, task);
                                          });
    kpi_IOLockUnlock(shared);
    return rc;
}

bool scalars(IOExternalMethodArguments &a, uint32_t count) noexcept {
    if (!a.scalarOutput || a.scalarOutputCount < count) return false;
    a.scalarOutputCount = count;
    return true;
}

IOReturn scalar(IOExternalMethodArguments &a, uint64_t value) noexcept {
    if (!scalars(a, 1)) return kIOReturnBadArgument;
    a.scalarOutput[0] = value;
    return kIOReturnSuccess;
}

IOReturn zero_struct(IOExternalMethodArguments &a, uint32_t size) noexcept {
    if (!a.structureOutput || a.structureOutputSize < size) return kIOReturnBadArgument;
    mem_zero(a.structureOutput, size);
    a.structureOutputSize = size;
    return kIOReturnSuccess;
}

uint32_t f32_bits(uint32_t v) noexcept {
    uint32_t msb = 31u;
    while (msb && !((v >> msb) & 1u))
        --msb;
    const uint32_t mant = msb > 23u ? v >> (msb - 23u) : v << (23u - msb);
    return v ? ((msb + 127u) << 23) | (mant & 0x7fffffu) : 0u;
}

// Why a swap was refused outright (WindowServer only logs "swap_end returned error").
void note_refusal(bool task_owns, bool allowed) noexcept {
    static uint32_t refusals = 0u;
    const auto n = __atomic_add_fetch(&refusals, 1u, __ATOMIC_RELAXED);
    if (n <= 4u || !(n & 1023u))
        klog("[MALUM-FB] swap refused: owner task %u, privileged %u (refusal %u)\n", task_owns, allowed, n);
}

void note_rejection(IOReturn rc, uint32_t size) noexcept {
    const auto n = __atomic_add_fetch(&rejections, 1u, __ATOMIC_RELAXED);
    if (n <= 8u || !(n & 255u))
        klog("[MALUM-FB] swap not shown rc=0x%x size=0x%x (rejection %u)\n", static_cast<uint32_t>(rc), size, n);
}

// Diagnostics: the first two swap records of a size this decoder does not know, as words.
void dump_record(const void *data, uint32_t size) noexcept {
    static uint32_t dumps = 0u;
    if (!data || present::record_shift(size) >= 0 || (reinterpret_cast<uintptr_t>(data) & 3u) ||
        __atomic_add_fetch(&dumps, 1u, __ATOMIC_RELAXED) > 2u)
        return;
    const auto *w = static_cast<const uint32_t *>(data);
    for (uint32_t o = 0; o + 32u <= size; o += 32u)
        klog("[MALUM-FB] rec %03x: %08x %08x %08x %08x %08x %08x %08x %08x\n", o, w[o / 4], w[o / 4 + 1],
             w[o / 4 + 2], w[o / 4 + 3], w[o / 4 + 4], w[o / 4 + 5], w[o / 4 + 6], w[o / 4 + 7]);
}

// SwapSubmit. The ticket is claimed and completed even when the record is outside the supported
// subset of a single output: WindowServer keeps running and the log shows why.
IOReturn swap(void *self, Session &s, IOExternalMethodArguments &a) noexcept {
    if (!a.structureInput) return kIOReturnBadArgument;
    Output &out = *s.output;
    task_t &owner_task = out.state->owner_task;
    IOLock *const frames = out.state->frames;
    dump_record(a.structureInput, a.structureInputSize);
    kpi_IOLockLock(s.lock);
    if (s.closed) {
        kpi_IOLockUnlock(s.lock);
        return kIOReturnNotOpen;
    }
    const bool task_owns = __atomic_load_n(&owner_task, __ATOMIC_ACQUIRE) == s.task;
    const bool allowed = privileged(s.task);
    if (!task_owns || !allowed) {
        kpi_IOLockUnlock(s.lock);
        note_refusal(task_owns, allowed);
        return kIOReturnNotPrivileged;
    }
    const int shift = record_shift(a.structureInputSize);
    const bool record = shift >= 0 && !(reinterpret_cast<uintptr_t>(a.structureInput) & 3u);
    const uint32_t ticket = record ? static_cast<const uint32_t *>(a.structureInput)[shift + 0x98 / 4] : s.swaps.issued;
    if (!s.swaps.claim(ticket)) {
        kpi_IOLockUnlock(s.lock);
        return kIOReturnNotReady;
    }
    s.submitting = true;
    kpi_IOLockUnlock(s.lock);

    Request r{};
    IOReturn rc = kIOReturnBadArgument;
    if (decode(a.structureInput, a.structureInputSize, r, out.width(), out.height())) {
        kpi_IOLockLock(frames);
        // Recheck under the lock: a retire may have handed the display back to the console.
        rc = __atomic_load_n(&owner_task, __ATOMIC_ACQUIRE) == s.task ? out.submit(s.task, r) : kIOReturnOffline;
        kpi_IOLockUnlock(frames);
    }

    kpi_IOLockLock(s.lock);
    s.submitting = false;
    if (rc == kIOReturnSuccess) {
        if (r.desktop) s.desktop = r.desktop;
        if (r.cursor_changed) s.pointer = r.pointer.surface;
    }
    s.swaps.complete();
    const bool closed = s.closed;
    kpi_IOLockUnlock(s.lock);
    if (rc != kIOReturnSuccess) note_rejection(rc, a.structureInputSize);
    if (closed) retire(self);
    return kIOReturnSuccess;
}

// The first call of each selector with its result. IOMobileFramebuffer.framework calls new selectors on
// newer macOS releases while it enumerates displays; WindowServer itself only logs a 30 s timeout.
void note_selector(uint32_t selector, const IOExternalMethodArguments &a, IOReturn rc) noexcept {
    static uint64_t seen[4] = {};
    if (selector < 256u) {
        const uint64_t bit = 1ull << (selector & 63u);
        if (__atomic_fetch_or(&seen[selector >> 6], bit, __ATOMIC_RELAXED) & bit) return;
    }
    klog("[MALUM-FB] selector %u rc=0x%x: scalars in %u out %u, struct in 0x%x out 0x%x\n", selector,
         static_cast<uint32_t>(rc), a.scalarInputCount, a.scalarOutputCount, a.structureInputSize,
         a.structureOutputSize);
}

void set_size(Output &o) noexcept;
/* Another mode of an external display. The caller holds its own client's lock only, so no swap of this client is in flight. */
IOReturn set_mode(Output &o, task_t task, uint32_t id) noexcept {
    const modes::TimingEntry *wanted = o.modes.find_by_id(id);
    if (!wanted) return kIOReturnBadArgument;
    const uint32_t index = static_cast<uint32_t>(wanted - o.modes.entries);
    if (index == o.current) return kIOReturnSuccess;
    if (!o.select || !privileged(task)) return o.select ? kIOReturnNotPrivileged : kIOReturnBadArgument;
    kpi_IOLockLock(o.state->frames);
    const bool good = o.select(*wanted);
    if (good) {
        o.current = index;
        set_size(o);
    }
    kpi_IOLockUnlock(o.state->frames);
    if (!good) return kIOReturnError;
    klog("[MALUM-FB] %s: %ux%u at %u mHz\n", o.name, wanted->width, wanted->height, wanted->refresh_mhz);
    return kIOReturnSuccess;
}

IOReturn dispatch(void *self, Session &s, uint32_t selector, IOExternalMethodArguments &a) noexcept {
    Output &o = *s.output;
    auto &[service, owner, owner_task, frames, shared, notify, gamma, gamma_valid, display_id] = *o.state;
    const uint32_t width = o.width(), height = o.height();
    const uint64_t *in = a.scalarInput;
    const uint32_t inputs = in ? a.scalarInputCount : 0u;
    switch (selector) {
    case 4: { // SwapBegin claims the display for this client
        if (!privileged(s.task)) return kIOReturnNotPrivileged;
        void *current = nullptr;
        if (!__atomic_compare_exchange_n(&owner, &current, self, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
            current != self) {
            // Another client of the owner task takes over; a restore ('service') or another task does not.
            if (current == service || __atomic_load_n(&owner_task, __ATOMIC_ACQUIRE) != s.task ||
                !__atomic_compare_exchange_n(&owner, &current, self, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                return kIOReturnExclusiveAccess;
        }
        __atomic_store_n(&owner_task, s.task, __ATOMIC_RELEASE);
        if (s.swaps.open) return kIOReturnBusy;
        if (!a.scalarOutput || !a.scalarOutputCount) return kIOReturnBadArgument;
        return scalar(a, s.swaps.begin());
    }
    case 6: // SwapWait
        if (inputs < 2) return kIOReturnBadArgument;
        return s.swaps.ready(in[0], in[1]) ? kIOReturnSuccess : kIOReturnNotReady;
    case 7: // GetID
        return scalar(a, display_id);
    case 8: // GetDisplaySize
        if (!scalars(a, 2)) return kIOReturnBadArgument;
        a.scalarOutput[0] = width;
        a.scalarOutput[1] = height;
        return kIOReturnSuccess;
    case 12: // RequestPowerChange: no HDMI blanking here, remember the state only
        if (!inputs) return kIOReturnBadArgument;
        s.powered = in[0] != 0;
        return kIOReturnSuccess;
    case 17: // SetGammaTable (stored, not applied: the VOP2 gamma LUT stays off)
        if (!a.structureInput || a.structureInputSize < kGamma) return kIOReturnBadArgument;
        kpi_IOLockLock(shared);
        mem_copy(gamma, a.structureInput, kGamma);
        gamma_valid = true;
        kpi_IOLockUnlock(shared);
        return kIOReturnSuccess;
    case 27: // GetGammaTable
        if (!a.structureOutput || a.structureOutputSize < kGamma) return kIOReturnBadArgument;
        kpi_IOLockLock(shared);
        if (gamma_valid)
            mem_copy(a.structureOutput, gamma, kGamma);
        else
            mem_zero(a.structureOutput, kGamma);
        kpi_IOLockUnlock(shared);
        a.structureOutputSize = kGamma;
        return kIOReturnSuccess;
    case 18: // IsMainDisplay
        return scalar(a, &o == &panel_output);
    case 23: // SetDigitalOutMode(color, timing)
        if (inputs < 2 || in[0] != kColor || in[1] > UINT32_MAX) return kIOReturnBadArgument;
        return set_mode(o, s.task, static_cast<uint32_t>(in[1]));
    case 24: // GetHDCPDownstreamState
        return zero_struct(a, 0x10);
    case 25: // GetDigitalOutState
        return scalar(a, o.linked() ? 1 : 0);
    case 28: // GetDotPitch, 16.16
        return scalar(a, uint64_t{o.dpi} << 16);
    case 90: // GetDotPitchFloat
        return scalar(a, f32_bits(o.dpi));
    case 29: { // GetDisplayArea
        if (!a.structureOutput || a.structureOutputSize < 8) return kIOReturnBadArgument;
        auto *out = static_cast<uint32_t *>(a.structureOutput);
        out[0] = width;
        out[1] = height;
        a.structureOutputSize = 8;
        return kIOReturnSuccess;
    }
    case 42: // GetExternalMirroringCapability
        return zero_struct(a, 0x14);
    case 49: // SurfaceIsReplaceable
        return scalar(a, 0);
    case 51: // SetColorRemapMode
        if (!inputs) return kIOReturnBadArgument;
        s.color_remap = static_cast<uint32_t>(in[0]);
        return kIOReturnSuccess;
    case 57: // GetColorRemapMode
        return scalar(a, s.color_remap);
    case 52: // SwapCancel
        if (!inputs) return kIOReturnBadArgument;
        return s.swaps.claim(in[0]) ? kIOReturnSuccess : kIOReturnNotReady;
    case 53: // SetCanvasSize: the size comes with the mode. Accept and log another one.
        if (inputs >= 2 && (in[0] != width || in[1] != height))
            klog("[MALUM-FB] canvas %llux%llu requested; output stays %ux%u\n",
                 static_cast<unsigned long long>(in[0]), static_cast<unsigned long long>(in[1]), width, height);
        return kIOReturnSuccess;
    case 67: // SPLCGetBrightness, 1.0
        return scalar(a, 0x10000);
    case 72: // SetNotify {callback, refcon, type}
        if (inputs < 3) return kIOReturnBadArgument;
        return set_notify(self, s.task, in[0], in[1], static_cast<uint32_t>(in[2]));
    case 74: // SupportedFrameInfo
        if (a.structureOutput && a.structureOutputSize) mem_zero(a.structureOutput, a.structureOutputSize);
        if (scalars(a, 2)) a.scalarOutput[0] = a.scalarOutput[1] = 0;
        return kIOReturnSuccess;
    case 77: // GetCurrentAbsoluteTime
        return scalar(a, kpi_mach_absolute_time());
    case 78: // SetBlock
        return kIOReturnSuccess;
    case 79: { // GetBlock, only type 0x41 (digital out mode)
        if (!inputs || in[0] != 0x41) return kIOReturnUnsupported;
        if (!a.structureOutput || a.structureOutputSize < 8) return kIOReturnBadArgument;
        mem_zero(a.structureOutput, a.structureOutputSize);
        auto *out = static_cast<uint32_t *>(a.structureOutput);
        out[0] = kColor;
        out[1] = o.mode().timing_id;
        return kIOReturnSuccess;
    }
    case 81: // SwapCancelAll
        s.swaps.cancel_all();
        return kIOReturnSuccess;
    case 83: // DisplayedFbSurface(layer)
        if (!inputs || in[0] > 3) return kIOReturnBadArgument;
        return scalar(a, in[0] == 0 ? s.desktop : in[0] == cursor::layer ? s.pointer : 0);
    case 91: // SwapGetCurrent
    case 92: // SwapCancelAllGetCurrent
        if (selector == 92) s.swaps.cancel_all();
        return scalar(a, s.swaps.accepted);
    case 123: // GetScanoutGeometry: width, height, port, connected
        if (!a.scalarOutput || a.scalarOutputCount < 3) return kIOReturnBadArgument;
        a.scalarOutput[0] = width;
        a.scalarOutput[1] = height;
        a.scalarOutput[2] = 0;
        if (a.scalarOutputCount >= 4) {
            a.scalarOutput[3] = o.linked() ? 1 : 0;
            a.scalarOutputCount = 4;
        } else {
            a.scalarOutputCount = 3;
        }
        return kIOReturnSuccess;
    case 13: case 20: case 22: case 30: case 31: case 33: case 43: case 44: case 50:
    case 55: case 66: case 68: case 69: case 73: case 84: case 87: case 88: case 89:
        return kIOReturnSuccess; // accepted settings without an effect on this output
    case 14: case 15: case 80: case 82:
        if (scalars(a, 1)) a.scalarOutput[0] = 0;
        return kIOReturnSuccess;
    default:
        return kIOReturnUnsupported;
    }
}

IOReturn external(void *self, uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                  OSObject *, void *) noexcept {
    if (!args) return kIOReturnBadArgument;
    auto &s = session(self);
    if (!s.lock) return kIOReturnNotOpen;
    if (selector == 5) return swap(self, s, *args); // never holds the lock over surface work
    kpi_IOLockLock(s.lock);
    const IOReturn rc = s.closed ? kIOReturnNotOpen : dispatch(self, s, selector, *args);
    kpi_IOLockUnlock(s.lock);
    note_selector(selector, *args, rc);
    return rc;
}

IOReturn open5(void *self, task_t task, void *security, uint32_t type, OSDictionary *props,
               IOUserClient **reply) noexcept {
    if (!reply) return kIOReturnBadArgument;
    *reply = nullptr;
    Output &out = output_of(self);
    IOService *const service = out.state->node;
    if (!service || self != service) return kIOReturnUnsupported;
    static uint32_t opens = 0u;
    if (__atomic_add_fetch(&opens, 1u, __ATOMIC_RELAXED) <= 8u) klog("[MALUM-FB] open type %u\n", type);
    return clients.open(service, reply, [&](IOService *object) {
        if (!kpi_IOUserClient_initWithTask4(object, task, security, type, props)) return false;
        auto &s = session(object);
        s.output = &out;
        s.lock = kpi_IOLockAlloc();
        if (!s.lock) return false;
        kpi_task_reference(task);
        s.task = task;
        s.powered = true;
        return true;
    });
}
IOReturn open4(void *self, task_t task, void *security, uint32_t type, IOUserClient **reply) noexcept {
    return open5(self, task, security, type, nullptr, reply);
}

const OSMetaClass *client_meta(const void *) noexcept {
    return clients.type.as_meta();
}
const OSMetaClass *frame_meta(const void *) noexcept {
    return frame.as_meta();
}
OSObject *no_alloc(const OSMetaClass *) noexcept {
    return nullptr;
}
void keep(void *) noexcept {} // the published framebuffer lives for the whole boot
uint32_t width(const void *self) noexcept {
    return output_of(self).width();
}
uint32_t height(const void *self) noexcept {
    return output_of(self).height();
}
void size(const void *self, uint32_t *w, uint32_t *h) noexcept {
    if (w) *w = width(self);
    if (h) *h = height(self);
}
uint32_t framebuffer_id(const void *self) noexcept {
    return output_of(self).state->display_id;
}

void set_u32(OSObject *d, const char *key, uint32_t value) noexcept {
    if (auto *n = kpi_OSNumber_withNumber(value, 32)) {
        kpi_OSDictionary_setObject(d, key, n);
        kpi_OSObject_release(n);
    }
}
void set_str(OSObject *d, const char *key, const char *value) noexcept {
    if (auto *s = kpi_OSString_withCString(value)) {
        kpi_OSDictionary_setObject(d, key, s);
        kpi_OSObject_release(s);
    }
}
void set_bool(OSObject *d, const char *key, bool value) noexcept {
    if (auto *b = kpi_OSBoolean_withBoolean(value)) kpi_OSDictionary_setObject(d, key, b); // singleton
}
void set_sub(OSObject *d, const char *key, OSObject *sub) noexcept {
    if (!sub) return;
    kpi_OSDictionary_setObject(d, key, sub);
    kpi_OSObject_release(sub);
}
OSObject *point(uint32_t x, uint32_t y) noexcept {
    auto *p = kpi_OSDictionary_withCapacity(3);
    if (!p) return nullptr;
    set_u32(p, "X", x);
    set_u32(p, "Y", y);
    set_u32(p, "Gamma", 0x10000u);
    return p;
}
void set_prop(IOService *node, const char *key, OSObject *value) noexcept {
    if (!value) return;
    kpi_IORegistryEntry_setPropObj(node, key, value);
    kpi_OSObject_release(value);
}

void publish_av_elements(IOService *node, const Output &o) noexcept {
    const int rc = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOAVFamily");
    if (rc || !*reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOAVVideoTimingElement) ||
        !*reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOAVVideoColorElement)) {
        klog("[MALUM-FB] IOAVFamily load rc=0x%x; no timing elements\n", rc);
        return;
    }
    auto *colors = kpi_OSArray_withCapacity(1);
    if (colors) {
        // 8-bit RGB, colorimetry 10 = sRGB
        if (auto *c = kpi_IOAVVideoColorElement_withCapabilities(2u, 8u, 0u, 0u, 0u, 10u, false, nullptr, nullptr,
                                                                 nullptr, nullptr)) {
            auto *raw = reinterpret_cast<uint8_t *>(c);
            *reinterpret_cast<uint64_t *>(raw + 0x10) = kColor;
            *reinterpret_cast<uint32_t *>(raw + 0x18) = kColor;
            kpi_OSArray_setObject(colors, c);
            kpi_OSObject_release(c);
        }
        kpi_IORegistryEntry_setPropObj(node, "ColorElements", colors);
    }
    auto *all = kpi_OSArray_withCapacity(o.modes.count), *preferred = kpi_OSArray_withCapacity(1);
    for (uint32_t i = 0; i < o.modes.count && all && preferred; ++i) {
        const modes::TimingEntry &mode = o.modes.entries[i];
        modes::AvTiming td;
        modes::build_av_timing(mode, td);
        auto *t = kpi_IOAVVideoTimingElement_withData(&td, 2u, 4u);
        if (!t) continue;
        auto *raw = reinterpret_cast<uint8_t *>(t);
        *reinterpret_cast<uint64_t *>(raw + 0x10) = mode.timing_id;
        *reinterpret_cast<uint32_t *>(raw + 0x18) = mode.preferred ? 1000u : 500u - i;
        if (mode.preferred) kpi_IOAVVideoTimingElement_setIsPreferred(t, true);
        if (colors) kpi_IOAVVideoTimingElement_setColorElements(t, colors);
        kpi_OSArray_setObject(all, t);
        if (mode.preferred) kpi_OSArray_setObject(preferred, t);
        kpi_OSObject_release(t);
    }
    set_prop(node, "TimingElements", all);
    set_prop(node, "PreferredTimingElements", preferred);
    if (colors) kpi_OSObject_release(colors);
}

void set_size(Output &o) noexcept {
    IOService *const node = o.state->node;
    *reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(node) + kCachedSize) = o.width();
    *reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(node) + kCachedSize + 4) = o.height();
    kpi_IORegistryEntry_setPropU64(node, "DisplayWidth", o.width(), 32);
    kpi_IORegistryEntry_setPropU64(node, "DisplayHeight", o.height(), 32);
    kpi_IORegistryEntry_setPropU64(node, "canvas-width", o.width(), 32);
    kpi_IORegistryEntry_setPropU64(node, "canvas-height", o.height(), 32);
    kpi_IORegistryEntry_setPropU64(node, "DPTimingModeId", o.mode().timing_id, 32);
    kpi_IORegistryEntry_setPropU64(node, "DPColorModeId", kColor, 32);
    kpi_IORegistryEntry_setPropU64(node, "DisplayRefreshMHz", o.mode().refresh_mhz, 32);
}

void publish_properties(Output &o) noexcept {
    IOService *const node = o.state->node;
    const modes::TimingEntry &most = o.modes.entries[0]; // the display's own size
    set_size(o);
    kpi_IORegistryEntry_setName(node, kName, nullptr);
    kpi_IORegistryEntry_setPropStr(node, "IOName", o.name);
    kpi_IORegistryEntry_setPropStr(node, "IOClass", kName);
    kpi_IORegistryEntry_setPropStr(node, "IOUserClientClass", kClientName);
    kpi_IORegistryEntry_setPropStr(node, "IOMFBUUID", o.uuid);
    kpi_IORegistryEntry_setPropStr(node, "DisplayContainerID", o.uuid);
    // A nonzero "primary" selects internal-panel settings on 26B131; HDMI is external.
    kpi_IORegistryEntry_setPropU64(node, "primary", 0, 32);
    kpi_IORegistryEntry_setPropBool(node, "external", true);
    kpi_IORegistryEntry_setPropBool(node, "dfr", false);
    kpi_IORegistryEntry_setPropBool(node, "AppleTV", false);
    kpi_IORegistryEntry_setPropBool(node, "NormalModeActive", true);
    kpi_IORegistryEntry_setPropBool(node, "IOMFBRGBMultiPlaneSupportKey", false);
    kpi_IORegistryEntry_setPropU64(node, "CursorPlane", cursor::layer, 32);
    if (auto *layers = kpi_OSDictionary_withCapacity(2)) {
        set_u32(layers, "FullFrameRequired", 0);
        set_u32(layers, "MaxNumLayers", 2);
        set_prop(node, "IOMFBNumLayers", layers);
    }
    kpi_IORegistryEntry_setPropU64(node, "DisplayCount", 1, 32);
    kpi_IORegistryEntry_setPropBool(node, "MalumDisplayConnected", o.linked());

    if (auto *attributes = kpi_OSDictionary_withCapacity(12)) {
        if (auto *product = kpi_OSDictionary_withCapacity(6)) {
            set_str(product, "ManufacturerID", o.maker);
            set_u32(product, "ProductID", o.product);
            set_u32(product, "SerialNumber", o.serial);
            set_str(product, "ProductName", o.model);
            set_u32(product, "WeekOfManufacture", o.week);
            set_u32(product, "YearOfManufacture", o.year);
            set_sub(attributes, "ProductAttributes", product);
        }
        if (auto *chroma = kpi_OSDictionary_withCapacity(3)) { // sRGB primaries, 16.16
            set_sub(chroma, "Red", point(41943, 21627));
            set_sub(chroma, "Green", point(19661, 39322));
            set_sub(chroma, "Blue", point(9830, 3932));
            set_sub(attributes, "Chromaticity", chroma);
        }
        set_sub(attributes, "DefaultWhitePoint", point(20493, 21561));
        set_bool(attributes, "DefaultColorSpaceIsSRGB", true);
        set_bool(attributes, "SupportsStandby", false); // power requests are not applied
        set_bool(attributes, "SupportsPQEOTF", false);
        set_u32(attributes, "ContinuousFrequencySupport", 0);
        set_u32(attributes, "MaxHorizontalImageSize", o.cm_wide);
        set_u32(attributes, "MaxVerticalImageSize", o.cm_high);
        set_u32(attributes, "NativeFormatHorizontalPixels", most.width);
        set_u32(attributes, "NativeFormatVerticalPixels", most.height);
        set_u32(attributes, "PreciseAspectRatio", (most.width << 16) / most.height);
        set_prop(node, "DisplayAttributes", attributes);
    }
    if (auto *transport = kpi_OSDictionary_withCapacity(2)) {
        set_str(transport, "Upstream", "HDMI");
        set_str(transport, "Downstream", "HDMI");
        set_prop(node, "Transport", transport);
    }
    if (auto *pixels = kpi_OSDictionary_withCapacity(5)) {
        set_u32(pixels, "MaxSrcBufferWidth", most.width);
        set_u32(pixels, "MaxSrcBufferHeight", most.height);
        set_u32(pixels, "MaxSrcRectWidth", most.width);
        set_u32(pixels, "MaxSrcRectTotal", most.width * most.height);
        set_u32(pixels, "IOMFBMaxCompressedSizeInBytes", 0);
        set_prop(node, "IOMFBMaxSrcPixels", pixels);
    }
    // No downscaling: present::decode accepts only full-frame 1920x1080 desktops, so a HiDPI
    // canvas must not be offered. The cursor plane keeps its upscale (Composer).
    if (auto *limits = kpi_OSDictionary_withCapacity(4)) {
        set_u32(limits, "RGBLayer_MinScaleFraction", 1);
        set_u32(limits, "RGBLayer_MaxScale", cursor::max_scale);
        set_u32(limits, "YUVLayer_MinScaleFraction", 1);
        set_u32(limits, "YUVLayer_MaxScale", 1);
        set_prop(node, "IOMFBScalingLimits", limits);
    }
    publish_av_elements(node, o);
}

bool define_classes() noexcept {
    auto *handle = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!handle) return false;
    // AppleCLCD2 in between, so IOObjectConformsTo(entry, "AppleCLCD2") matches (SPDisplaysReporter).
    const bool defined = clients.type.init(kClientName, &kpi_gMetaClass_IOUserClient, client_bytes, no_alloc) &&
                         clcd2.init("AppleCLCD2", &kpi_gMetaClass_IOMobileFramebufferLegacy, kInstance, no_alloc) &&
                         frame.init(kName, clcd2.as_meta(), kInstance, no_alloc);
    return !kpi_OSMetaClass_postModLoad(handle) && defined;
}

bool prepare_methods() noexcept {
    if (!clients.prepare(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient, [](uint64_t *table) {
            base_dtor = reinterpret_cast<Dtor>(table[kpi::kSlotDtorD1]);
            set_vslot(table, kpi::kSlotDtorD0, destroy);
            set_vslot(table, kpi::kSlotGetMetaClass, client_meta);
            set_vslot(table, kpi::kSlotUCClientClose, close_client);
            set_vslot(table, kpi::kSlotUCExternalMethod, external);
            set_vslot(table, kpi::kSlotUCRegisterNotificationPort, register_port);
        }) ||
        !base_dtor)
        return false;
    frame_methods = clone_vtable(kpi_vtable_IOMobileFramebufferLegacy, kpi::kVtableSlotsIOMobileFramebufferLegacy);
    if (!frame_methods) return false;
    set_vslot(frame_methods, kpi::kSlotDtorD1, keep);
    set_vslot(frame_methods, kpi::kSlotDtorD0, keep);
    set_vslot(frame_methods, kpi::kSlotGetMetaClass, frame_meta);
    set_vslot(frame_methods, kpi::kSlotNewUserClient5, open5);
    set_vslot(frame_methods, kpi::kSlotNewUserClient4, open4);
    set_vslot(frame_methods, kpi::kSlotMfbDisplayWidth, width);
    set_vslot(frame_methods, kpi::kSlotMfbDisplayHeight, height);
    set_vslot(frame_methods, kpi::kSlotMfbGetDisplaySize, size);
    set_vslot(frame_methods, kpi::kSlotMfbGetFramebufferId, framebuffer_id);
    return true;
}

// Unwinding a started IOMobileFramebufferLegacy is not attempted. A failure before start
// leaks the zeroed instance (its destructor slots are no-ops), which is safe.
bool create(Output &o, IOService *provider) noexcept {
    auto *node = static_cast<IOService *>(kpi_IOMallocData(kInstance));
    const auto fail = [&]() noexcept {
        o.state->node = nullptr;
        return false;
    };
    if (!node) return fail();
    mem_zero(node, kInstance);
    kpi_IOMobileFramebufferLegacy_ctor(node, frame.as_meta());
    install_vptr(node, frame_methods);
    kpi_OSMetaClass_instanceConstructed(frame.as_meta());
    if (!kpi_IOService_init(node, nullptr)) return fail();
    o.state->node = node;
    publish_properties(o);
    if (!kpi_IOService_attach(node, provider)) return fail();
    if (!kpi_IOService_start(node, provider)) {
        kpi_IOService_detach(node, provider);
        return fail();
    }
    const auto id = static_cast<uint32_t>(kpi_IORegistryEntry_getRegistryEntryID(node));
    o.state->display_id = id ? id : 1u;
    kpi_IORegistryEntry_setPropU64(node, "DisplayID", o.state->display_id, 32);
    kpi_IOService_registerService(node, 0);
    return true;
}
bool prepare_state(Output &o) noexcept {
    o.state = static_cast<Output::State *>(kpi_IOMallocData(sizeof(Output::State)));
    if (!o.state) return false;
    mem_zero(o.state, sizeof(Output::State));
    o.state->shared = kpi_IOLockAlloc();
    o.state->frames = kpi_IOLockAlloc();
    o.state->display_id = 1u;
    return o.state->shared && o.state->frames;
}
} // namespace

bool publish(IOService *provider) noexcept {
    if (!provider || __atomic_exchange_n(&attempted, true, __ATOMIC_ACQ_REL)) return false;
    const int rc = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOMobileGraphicsFamily");
    const uint32_t base = rc ? 0 : kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOMobileFramebufferLegacy);
    const uint32_t user = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IOUserClient);
    if (!base || base > kInstance || !user || user > offset) {
        klog("[MALUM-FB] unavailable: family rc=0x%x legacy=0x%x client=0x%x\n", rc, base, user);
        return false;
    }
    panel_output.modes.count = 1u;
    panel_output.modes.entries[0] = panel_mode();
    if (!prepare_state(panel_output) || !define_classes() || !prepare_methods()) {
        klog("[MALUM-FB] class setup failed\n");
        return false;
    }
    __atomic_store_n(&classes_ready, true, __ATOMIC_RELEASE);
    if (!create(panel_output, provider)) {
        klog("[MALUM-FB] framebuffer start failed\n");
        return false;
    }
    klog("[MALUM-FB] %s registered %ux%u display-id=%u legacy=0x%x\n", kName, kWidth, kHeight, panel_output.state->display_id,
         base);
    return true;
}

bool publish_external(Output &o, IOService *provider) noexcept {
    if (!provider || outputs[1] || !o.modes.count || !__atomic_load_n(&classes_ready, __ATOMIC_ACQUIRE) || !prepare_state(o)) return false;
    outputs[1] = &o;
    if (create(o, provider)) {
        klog("[MALUM-FB] external %s, %ux%u, %u modes, display-id=%u\n", o.model, o.width(), o.height(), o.modes.count, o.state->display_id);
        return true;
    }
    outputs[1] = nullptr;
    klog("[MALUM-FB] external framebuffer start failed\n");
    return false;
}

void changed(Output &o) noexcept {
    if (!o.state || !o.state->node) return;
    if (o.linked()) publish_properties(o);
    else kpi_IORegistryEntry_setPropBool(o.state->node, "MalumDisplayConnected", false);
    // Exactly two: IOKit passes up to two values themselves to the callout, but the address of more, which macOS would take for "connected".
    const uint64_t args[2] = {o.linked() ? 1u : 0u, 0u};
    kpi_IOLockLock(o.state->shared);
    const uint32_t told = o.state->notify.for_each_hotplug(
        [&](auto &client) { (void)kpi_IOUserClient_sendAsyncResult64WithOptions(client.hotplug_ref, kIOReturnSuccess, const_cast<uint64_t *>(args), 2u, 0u); });
    kpi_IOLockUnlock(o.state->shared);
    klog("[MALUM-FB] %s %s, %u told\n", o.name, o.linked() ? "connected" : "gone", told);
}
} // namespace ravyn::display::mfb
