/* Adreno 680 of the SC8180X, first stage: /dev/malum-gpu (root only, one program) lets a program bring the GPU up step by step. Experimental: whoever
 * may open it controls memory accesses of the GPU, so it exists only with the boot-arg malum_gpu_port=1 and goes away with the finished driver. */

#include "gpu_sc8180x.hpp"
#include "char_device.hpp"
#include "malum_platform.hpp"
#include "qcom/gpu_port.hpp"
#include "vma2_kpi.hpp"

namespace {
using namespace ravyn;
using namespace ravyn::qcom::gpu_port;

constexpr int kEbusy = 16, kEinval = 22, kEnomem = 12, kEtimedout = 60;
constexpr uint32_t kRoom = kCopyMost + kStep;

struct Port {
    IOLock *lock;
    bool open;
    MmioRegion window[kWindowCount];
    platform::UncachedDmaRegion buffer[kBuffers];
    uint32_t buffers;
    uint32_t answer_size;
    uint8_t answer[kRoom], request[kRoom];
};
Port *s_port = nullptr;

void put(uint32_t at, uint32_t v) noexcept {
    for (uint32_t i = 0; i < 4u; ++i)
        s_port->answer[at + i] = static_cast<uint8_t>(v >> (8u * i));
}

int run(Port &p, uint32_t steps) noexcept {
    uint32_t results = 0u, done = 0u;
    int error = 0;
    for (; done < steps && error == 0; ++done) {
        Step s{};
        if (!parse(p.request + done * kStep, s)) return kEinval;
        if (s.operation == kPause) {
            if (s.value >= 1000u) kpi_IOSleep(s.value / 1000u);
            else udelay(s.value);
            continue;
        }
        if (s.operation == kBarrier) {
            platform::dsb_sy();
            continue;
        }
        MmioRegion &w = p.window[s.window];
        if (!w.valid() && !w.map(kWindows[s.window].address, kWindows[s.window].size)) return kEnomem;
        if (s.operation == kWrite) {
            w.wr32(s.offset, s.value);
            continue;
        }
        uint32_t v = w.rd32(s.offset);
        if (s.operation == kWait) {
            for (uint32_t us = 0u; (v & s.mask) != s.value && us < kWaitMost; us += 100u) {
                udelay(100u);
                v = w.rd32(s.offset);
            }
            if ((v & s.mask) != s.value) error = kEtimedout;
        }
        put(8u + 4u * results++, v);
    }
    put(0u, done);
    put(4u, static_cast<uint32_t>(error));
    p.answer_size = 8u + 4u * results;
    return 0; /* a wait that timed out is an answer, not a failed call */
}

int make_buffer(Port &p, uint32_t pages) noexcept {
    if (pages == 0u || pages > kBufferPages) return kEinval;
    if (p.buffers == kBuffers || !p.buffer[p.buffers].alloc(static_cast<size_t>(pages) * 4096u, 65536u)) return kEnomem;
    const uint64_t at = p.buffer[p.buffers].phys;
    put(0u, p.buffers++);
    put(4u, static_cast<uint32_t>(at));
    put(8u, static_cast<uint32_t>(at >> 32));
    p.answer_size = 12u;
    return 0;
}

int copy(Port &p, uint32_t size) noexcept {
    const bool in = word(p.request) == kCopyIn;
    const uint32_t number = word(p.request + 4), offset = word(p.request + 8), bytes = word(p.request + 12);
    if (number >= p.buffers || !copy_fits(offset, bytes, static_cast<uint32_t>(p.buffer[number].size_bytes)) || size != kStep + (in ? bytes : 0u)) return kEinval;
    volatile uint32_t *at = p.buffer[number].as<volatile uint32_t>() + offset / 4u;
    for (uint32_t i = 0; i < bytes; i += 4u)
        if (in) at[i / 4u] = word(p.request + kStep + i);
        else put(i, at[i / 4u]);
    platform::dsb_sy();
    p.answer_size = in ? 0u : bytes;
    return 0;
}

int port_open(int, int, int, void *) {
    platform::ScopedIoLock guard(s_port->lock);
    if (s_port->open) return kEbusy;
    s_port->open = true;
    s_port->answer_size = 0u;
    return 0;
}
/* Buffers stay: the GPU may still use them. The next program finds them by number. */
int port_close(int, int, int, void *) {
    platform::ScopedIoLock guard(s_port->lock);
    s_port->open = false;
    return 0;
}
int port_read(int, uio *u, int) {
    platform::ScopedIoLock guard(s_port->lock);
    const uint32_t size = s_port->answer_size;
    if (kpi_uio_resid(u) < static_cast<int64_t>(size)) return kEinval;
    s_port->answer_size = 0u;
    return size ? kpi_uiomove(s_port->answer, static_cast<int>(size), u) : 0;
}
int port_write(int, uio *u, int) {
    Port &p = *s_port;
    const int64_t left = kpi_uio_resid(u);
    if (left < static_cast<int64_t>(kStep) || left > static_cast<int64_t>(kRoom)) return kEinval;
    const uint32_t size = static_cast<uint32_t>(left);
    platform::ScopedIoLock guard(p.lock);
    p.answer_size = 0u;
    if (const int error = kpi_uiomove(p.request, static_cast<int>(size), u)) return error;
    const uint32_t first = word(p.request);
    if (first == kCopyIn || first == kCopyOut) return copy(p, size);
    if (first == kBuffer) return size == kStep ? make_buffer(p, word(p.request + 4)) : kEinval;
    return size % kStep || size / kStep > kSteps ? kEinval : run(p, size / kStep);
}
} // namespace

namespace ravyn::sc8180x_gpu {
bool publish() noexcept {
    int wanted = 0;
    (void)kpi_PE_parse_boot_argn("malum_gpu_port", &wanted, sizeof(wanted));
    if (wanted != 1) return false;
    auto *p = static_cast<Port *>(kpi_IOMallocData(sizeof(Port)));
    if (!p) return false;
    mem_zero(p, sizeof(*p));
    if (!(p->lock = kpi_IOLockAlloc())) return false;
    s_port = p;
    static CharSwitch sw{};
    return publish_device(sw, {port_open, port_close, port_read, port_write}, "malum-gpu");
}
} // namespace ravyn::sc8180x_gpu
