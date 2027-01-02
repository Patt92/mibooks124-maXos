#pragma once
/* The Adreno 680 of the SC8180X: power, clocks, address translation, the power controller (GMU) with its messages, and the command ring. Order and
 * values: Linux v6.12 drivers/gpu/drm/msm/adreno (a6xx_gmu.c, a6xx_hfi.c, a6xx_gpu.c), gpucc-sm8150.c, and the registers of this device while Linux
 * ran the GPU (2026-12-26). First tried step by step with malum-kext/tools/adreno/gpu-bringup.pl.
 *
 * Not locked: the caller serializes everything. The driver's own memory is not cached. */

#include "malum_platform.hpp"
#include "qcom/adreno_packets.hpp"
#include "qcom/adreno_tables.hpp"
#include "qcom/adreno_vm.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::qcom::adreno {

struct Firmware {
    const uint8_t *gmu, *sqe;
    uint32_t gmu_size, sqe_size;
};
struct Outcome {
    bool done;            /* the commands ran to their end and no access of theirs was refused */
    uint32_t status, hardware_fault, protection, translation;
    uint64_t address;     /* of the refused access */
    uint32_t microseconds;
};

class Core {
  public:
    /* Maps the registers and makes the driver's memory. Once. */
    bool prepare(const Firmware &fw) noexcept {
        static constexpr struct {
            uint64_t at;
            uint32_t size;
        } kWindows[kBlocks] = {{0x02c00000ULL, 0x40000u}, {0x02c6a000ULL, 0x30000u}, {0x0b290000ULL, 0x10000u}, {0x0b490000ULL, 0x10000u},
                               {0x02c90000ULL, 0x9000u},  {0x02ca0000ULL, 0x10000u}, {0x00171000ULL, 0x1000u},  {0x00152000ULL, 8u}};
        fw_ = fw;
        for (uint32_t i = 0; i < kBlocks; ++i)
            if (!block_[i].map(kWindows[i].at, kWindows[i].size)) return fail("registers");
        if (fw.sqe_size <= 4u + 4u || fw.sqe_size - 4u > kRing - kMicrocode || (fw.sqe_size & 3u)) return fail("microcode size");
        /* older microcode lets a program replace the translation tables (Linux, a6xx_ucode_check_version) */
        if ((word(fw.sqe + 4u) & 0xfffu) < 0x190u) return fail("microcode too old");
        if (!gmu_memory_.alloc(kGmuPages * kPage, 65536u) || !own_.alloc(kOwnPages * kPage, 65536u)) return fail("memory");
        for (uint32_t i = 0; i + 4u <= fw.sqe_size - 4u; i += 4u) own_word(kMicrocode + i) = word(fw.sqe + 4u + i);
        return map_gmu();
    }

    /* From everything off to a GPU that takes commands. false: reason() */
    bool start() noexcept {
        gpu_up_ = false;
        clocks();
        if (reason_) return false; /* the registers below may have no power */
        if (!translation() || !power_sequences() || !gmu_start() || !messages()) return stopped();
        if (!gpu_start()) return stopped();
        running_ = true;
        return true;
    }
    /* After a hang: everything off by force; start() may follow. */
    bool force_off() noexcept {
        running_ = false;
        reason_ = nullptr;
        if (gpu_up_) gpu(0x808u, 3u); /* halts the command processor */
        gmu(0x50c3u, 0u);
        gmu(0x9306u, ~0u);
        gmu(0x5193u, ~0u);
        static constexpr uint32_t kVotes[] = {0x346u, 0x3eeu, 0x496u, 0x53eu};
        for (const uint32_t r : kVotes) (void)wait(kGmu, kRscc + (r << 2), 1u, 1u, 10000u);
        gmu(0x9314u, 7u);
        gmu(0x9310u, 0u);
        gmu(0x5000u, 1u);
        if (gpu_up_) {
            gpu(0x16u, 1u);
            (void)wait(kGpu, 0x17u << 2, 1u, 1u, 10000u);
        }
        gpu_up_ = false;
        halt_bus();
        gpu(0x43u, 1u);
        (void)rd(kGpu, 0x43u << 2);
        udelay(101u);
        return power_off();
    }

    const char *reason() const noexcept { return reason_ ? reason_ : "none"; }
    bool running() const noexcept { return running_; }
    uint32_t gmu_version() const noexcept { return gmu_version_; }

    /* The driver's pages, which every address space needs (Space::map). */
    template <class S> bool map_own(S &space) const noexcept {
        for (uint32_t offset = kMicrocode; offset < kOwnPages * kPage; offset += kPage)
            if (!space.map(kKernelBase + offset, own_.phys + offset, offset >= kResults)) return false;
        return true;
    }

    /* Runs command buffers of one address space and waits for their end. stale: entries of it were removed since the last run. */
    Outcome run(uint64_t root, bool stale, const Commands *list, uint32_t count) noexcept {
        Outcome o{};
        if (!running_ || count == 0u || count > kMostCommands) return o;
        if (root != root_ || stale) {
            smmu(0x8020u, static_cast<uint32_t>(root));
            smmu(0x8024u, static_cast<uint32_t>(root >> 32));
            root_ = root;
            if (!invalidate()) return o;
        }
        smmu(0x8058u, ~0u);
        const uint32_t serial = ++serial_;
        put(event(kInvalidateDepth));
        put(event(kInvalidateColor));
        put(event(kInvalidateCaches));
        for (uint32_t i = 0; i < count; ++i) put(indirect(list[i]));
        put(time_stamp(kKernelBase + kResults, serial));
        if (rd(kGpu, kInterrupts) & kStandsStill) gpu(0x37u, kStandsStill);
        uint64_t still = 0u; /* since when the GPU says so */
        const uint64_t begin = now_usec();
        kick();
        /* Most passes take well under a millisecond: watching for that long is cheaper than sleeping. After it, naps of a tenth: IOSleep(1)
         * overslept the end of every longer pass by a millisecond or more, and all programs wait in one line. */
        for (;;) {
            if (own_word(kResults) == serial) {
                o.done = true;
                break;
            }
            const uint64_t passed = now_usec() - begin;
            if (passed > kMostMicroseconds) break;
            if (passed < 400u) {
                udelay(5u);
                continue;
            }
            /* The GPU notices when nothing in it moves any more (register 0x1f sets the time). It gets a little longer to prove that wrong. */
            if (!still && (rd(kGpu, kInterrupts) & kStandsStill)) still = passed;
            if (still && passed - still > kStillMicroseconds) break;
            nap(100u);
        }
        o.microseconds = static_cast<uint32_t>(now_usec() - begin);
        o.status = rd(kGpu, 0x210u << 2);
        o.hardware_fault = rd(kGpu, 0x821u << 2);
        o.protection = rd(kGpu, 0x824u << 2);
        o.translation = rd(kSmmu, 0x8058u) & kFaults;
        if (o.translation) {
            o.address = rd(kSmmu, 0x8060u) | static_cast<uint64_t>(rd(kSmmu, 0x8064u)) << 32;
            o.done = false;
        }
        return o;
    }
    /* Sleeps that long and no longer: the timer is critical, so XNU does not put it off to join others. */
    void nap(uint32_t us) const noexcept {
        uint64_t length = 0u;
        kpi_nanoseconds_to_absolutetime(static_cast<uint64_t>(us) * 1000u, &length);
        constexpr uint32_t kUninterruptible = 0u, kSystemCritical = 1u; /* THREAD_UNINT, TIMEOUT_URGENCY_SYS_CRITICAL */
        (void)kpi_assert_wait_deadline_with_leeway(const_cast<uint32_t *>(&serial_), kUninterruptible, kSystemCritical, kpi_mach_absolute_time() + length, 0u);
        (void)kpi_thread_block(nullptr);
    }
    /* After run() failed without a translation fault, or the fault left it hanging: does it still take commands? */
    bool alive() const noexcept { return own_word(kResults) == serial_; }
    /* MHz of the level, 0 if the GMU refused. */
    uint32_t speed(uint32_t level) noexcept {
        const uint32_t w[] = {1u, level, 0u};
        return level < sizeof(kLevels) / sizeof(kLevels[0]) && message(30u, w, 3u) ? kLevels[level].khz / 1000u : 0u;
    }
    /* A space whose tables go away must not be taken for current when its root address is used again. */
    void forget(uint64_t root) noexcept {
        if (root == root_) root_ = 0u;
    }

  private:
    enum Block : uint32_t { kGpu, kGmu, kPdc, kPdcSequence, kGpuCc, kSmmu, kGcc, kVotes, kBlocks };
    using List = const uint32_t[];
    using Lists = const uint32_t *const[];
    static constexpr uint32_t kRscc = 0x23000u, kGmuPages = 256u, kOwnPages = 64u;
    static constexpr uint32_t kMicrocode = 0x10000u, kRing = 0x20000u, kRingWords = 8192u, kResults = 0x28000u;
    static constexpr uint32_t kFaults = 0x1feu | 1u << 31, kMostMicroseconds = 2000000u, kStillMicroseconds = 50000u;
    static constexpr uint32_t kInterrupts = 0x201u << 2, kStandsStill = 1u << 23;
    static constexpr uint32_t kQueues = 0x8d000u; /* message area in the GMU's memory */
    struct Part {
        uint32_t offset, size, address;
    };
    static constexpr Part kParts[] = {{0x10000u, 0x3c000u, 0x4000u}, {0x4c000u, 0x3c000u, 0x44000u}, {0x88000u, 0x1000u, 0x60000000u},
                                      {0x89000u, 0x4000u, 0x60001000u}, {kQueues, 0x4000u, 0x60005000u}};
    struct Level {
        uint32_t vote, khz;
    };
    static constexpr Level kLevels[] = {{0u, 0u}, {0x400203u, 235000u}, {0x800204u, 315000u}, {0xc00305u, 392000u}, {0x1000406u, 530000u},
                                        {0x1400507u, 595000u}, {0x1800608u, 625000u}, {0x1a00709u, 670000u}};

    static uint32_t word(const uint8_t *p) noexcept {
        return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24;
    }
    uint32_t rd(Block b, uint32_t at) const noexcept { return block_[b].rd32(at); }
    void wr(Block b, uint32_t at, uint32_t v) const noexcept { block_[b].wr32(at, v); }
    void set(Block b, uint32_t at, uint32_t bits) const noexcept { wr(b, at, rd(b, at) | bits); }
    void clear(Block b, uint32_t at, uint32_t bits) const noexcept { wr(b, at, rd(b, at) & ~bits); }
    void gmu(uint32_t r, uint32_t v) const noexcept { wr(kGmu, r << 2, v); }
    void rscc(uint32_t r, uint32_t v) const noexcept { wr(kGmu, kRscc + (r << 2), v); }
    void gpu(uint32_t r, uint32_t v) const noexcept { wr(kGpu, r << 2, v); }
    void gpu64(uint32_t r, uint64_t v) const noexcept {
        gpu(r, static_cast<uint32_t>(v));
        gpu(r + 1u, static_cast<uint32_t>(v >> 32));
    }
    void smmu(uint32_t at, uint32_t v) const noexcept { wr(kSmmu, at, v); }
    bool wait(Block b, uint32_t at, uint32_t value, uint32_t mask, uint32_t most_us = 1000000u) const noexcept {
        const uint64_t begin = now_usec();
        while ((rd(b, at) & mask) != value) {
            if (now_usec() - begin > most_us) return (rd(b, at) & mask) == value;
            udelay(20u);
        }
        return true;
    }
    bool fail(const char *why) noexcept {
        reason_ = why;
        return false;
    }
    bool need(bool good, const char *why) noexcept { return good || fail(why); }
    bool stopped() noexcept {
        const char *why = reason_;
        (void)force_off();
        reason_ = why;
        return false;
    }
    volatile uint32_t &own_word(uint32_t offset) const noexcept { return own_.as<volatile uint32_t>()[offset / 4u]; }
    volatile uint32_t &gmu_word(uint32_t offset) const noexcept { return gmu_memory_.as<volatile uint32_t>()[offset / 4u]; }

    /* The GMU's tables: the first pages of its memory. */
    bool map_gmu() noexcept {
        uint32_t used = 1u;
        const auto next = [&](volatile uint64_t *table, uint32_t index) noexcept -> volatile uint64_t * {
            if (!(table[index] & 1u)) {
                if (used * kPage >= kParts[0].offset) return nullptr;
                table[index] = (gmu_memory_.phys + kPage * used++) | kTable;
            }
            return gmu_memory_.as<volatile uint64_t>() + ((table[index] & kAddress) - gmu_memory_.phys) / 8u;
        };
        for (const Part &p : kParts)
            for (uint32_t offset = 0; offset < p.size; offset += kPage) {
                const uint64_t at = p.address + offset;
                volatile uint64_t *table = gmu_memory_.as<volatile uint64_t>();
                for (const uint32_t shift : List{39u, 30u, 21u})
                    if (!(table = next(table, static_cast<uint32_t>(at >> shift) & 511u))) return fail("GMU tables");
                table[at >> 12 & 511u] = (gmu_memory_.phys + p.offset + offset) | (kLeaf & ~(1ULL << 6));
            }
        return true;
    }

    bool power_off() noexcept {
        set(kGpuCc, 0x100cu, 1u);
        const bool gx = wait(kGpuCc, 0x100cu, 0u, 1u << 31);
        set(kGpuCc, 0x1508u, 1u);
        gmu(0x5000u, 1u);
        clear(kGpuCc, 0x1098u, 1u);
        set(kGpuCc, 0x106cu, 1u);
        return need(wait(kGpuCc, 0x106cu, 0u, 1u << 31) && gx, "power domains stay on");
    }
    void halt_bus() noexcept {
        for (const uint32_t mask : List{1u, 2u}) {
            gpu(0x3c45u, mask);
            (void)wait(kGpu, 0x3c46u << 2, mask, mask, 10000u);
        }
        gpu(0x3c45u, 0u);
    }

    void clocks() noexcept {
        reason_ = nullptr;
        set(kGcc, 0x004u, 1u);
        set(kVotes, 4u, 3u << 15); /* GPLL0 and half of it for the GPU */
        set(kGcc, 0x028u, 3u);
        set(kGpuCc, 0x1078u, 1u);
        clear(kGpuCc, 0x106cu, 1u);
        if (!need(wait(kGpuCc, 0x106cu, 1u << 31, 1u << 31), "CX power domain")) return;
        for (const uint32_t at : List{0x00cu, 0x018u, 0x154u}) set(kGcc, at, 1u);
        wr(kGpuCc, 0x1124u, 0x602u); /* GMU at 200 MHz */
        wr(kGpuCc, 0x1120u, 1u);
        if (!need(wait(kGpuCc, 0x1120u, 0u, 1u), "GMU clock source")) return;
        set(kGpuCc, 0x109cu, 1u);
        wr(kGpuCc, 0x1098u, 0x6221u);
        if (!need(wait(kGpuCc, 0x1098u, 0u, 1u << 31), "GMU clock")) return;
        gmu(0x5000u, 1u);
    }

    void context(uint32_t bank, uint64_t root, uint32_t asid) const noexcept {
        const uint32_t base = 0x8000u + 0x1000u * bank;
        smmu(base, 0u);
        smmu(0x1800u + 4u * bank, 1u);
        smmu(0x1000u + 4u * bank, 0x0001f300u);
        smmu(base + 0x10u, 0x00038075u);
        smmu(base + 0x30u, 0x00802010u);
        smmu(base + 0x20u, static_cast<uint32_t>(root));
        smmu(base + 0x24u, static_cast<uint32_t>(root >> 32) | asid << 16);
        smmu(base + 0x28u, 0u);
        smmu(base + 0x2cu, asid << 16);
        smmu(base + 0x38u, 0xf404ff44u);
        smmu(base + 0x3cu, ~0u);
        smmu(base + 0x58u, ~0u);
        smmu(base, 0x167u); /* a refused access ends in an error, it does not stall the GPU */
    }
    bool invalidate() noexcept {
        platform::dsb_sy();
        smmu(0x68u, ~0u);
        smmu(0x70u, ~0u);
        return need(wait(kSmmu, 0x74u, 0u, 1u), "SMMU invalidation");
    }
    bool translation() noexcept {
        for (uint32_t i = 0; i < 8u; ++i) { /* nothing passes unless named below */
            smmu(0x800u + 4u * i, 0u);
            smmu(0xc00u + 4u * i, 0x20000u);
        }
        context(1u, gmu_memory_.phys, 1u);
        smmu(0xc04u, 1u);
        smmu(0x804u, 0x8c000005u);
        context(0u, 0u, 0u); /* no table yet: run() names one */
        smmu(0x8000u, 0u);
        root_ = 0u;
        smmu(0x10u, 0x51cu);
        if (!invalidate()) return false;
        smmu(0u, 0x002b1c06u);
        platform::dsb_sy();
        return true;
    }

    bool power_sequences() noexcept {
        static constexpr RegisterValue kController[] = {{4u, 1u << 24}, {0x0bu, 1u}, {0x0eu, 0u}, {0x0du, 0u}, {0x10u, 0u}, {0x0fu, 0u},
            {0x12u, 0x80000000u}, {0x11u, 0u}, {0x100u, 0u}, {8u, 0x4520u}, {9u, 0x4510u}, {0x0au, 0x4514u}, {0x180u, 0xa7a506a0u},
            {0x181u, 0xa1e6a6e7u}, {0x182u, 0xa2e081e1u}, {0x183u, 0xe9a982e2u}, {0x184u, 0x0020e8a8u}};
        for (const auto &r : kController) rscc(r.reg, r.value);
        static constexpr uint32_t kSequence[] = {0xfebea1e1u, 0xa5a4a3a2u, 0x8382a6e0u, 0xbce3e284u, 0x002081fcu};
        for (uint32_t i = 0; i < 5u; ++i) wr(kPdcSequence, 4u * i, kSequence[i]);
        static constexpr uint32_t kSleep[] = {0x1572u, 1u, 0u, 0u}, kWake[] = {0x15d6u, 2u, 3u, 3u}, kResources[] = {0x30010u, 0x30000u, 0x30090u};
        for (const uint32_t *const s : Lists{kSleep, kWake}) {
            const auto pdc = [&](uint32_t r, uint32_t v) noexcept { wr(kPdc, (s[0] + r) << 2, v); };
            pdc(1u, 7u);
            pdc(2u, 0u);
            pdc(0u, 0u);
            for (uint32_t i = 0; i < 3u; ++i) {
                pdc(3u + 4u * i, 0x10108u);
                pdc(4u + 4u * i, kResources[i]);
                pdc(5u + 4u * i, s[1u + i]);
            }
        }
        wr(kPdc, 0x1148u << 2, 0u);
        wr(kPdc, 0x1140u << 2, 0x80000001u);
        platform::dsb_sy();
        gmu(0x9307u, 1u);
        const bool off = wait(kGmu, kRscc + (4u << 2), 1u << 16, 1u << 16);
        gmu(0x9307u, 0u);
        return need(off, "power manager off");
    }

    bool load_gmu() noexcept {
        for (uint32_t at = 0; fw_.gmu_size - at >= 16u;) {
            const uint32_t to = word(fw_.gmu + at), size = word(fw_.gmu + at + 4u);
            at += 16u;
            if ((size & 3u) || size > fw_.gmu_size - at) return fail("GMU firmware is damaged");
            const uint8_t *data = fw_.gmu + at;
            at += size;
            if (size == 0u) continue;
            uint32_t reg = 0u;
            const Part *part = nullptr;
            if (to < 0x4000u && size <= 0x4000u - to) reg = 0xc00u + to / 4u;
            else if (to >= 0x40000u && to < 0x44000u && size <= 0x44000u - to) reg = 0x1c00u + (to - 0x40000u) / 4u;
            else
                for (const Part &p : kParts)
                    if (to >= p.address && to - p.address < p.size && size <= p.size - (to - p.address)) part = &p;
            if (reg == 0u && !part) return fail("GMU firmware block without a place");
            for (uint32_t i = 0; i < size; i += 4u)
                if (reg) gmu(reg + i / 4u, word(data + i));
                else gmu_word(part->offset + (to - part->address) + i) = word(data + i);
        }
        platform::dsb_sy();
        return true;
    }

    bool gmu_start() noexcept {
        gmu(0x9304u, ~0u);
        gmu(0x9306u, ~0u);
        gmu(0x51ccu, 1u);
        gmu(0x9307u, 2u);
        if (!need(wait(kGmu, 0x9308u << 2, 2u, 2u) && wait(kGmu, kRscc + (0x101u << 2), 0u, ~0u), "power manager on")) return false;
        gmu(0x9307u, 0u);
        if (!load_gmu()) return false;
        gmu(0x501cu, 0u);
        gmu(0x5001u, 2u);
        for (uint32_t i = 0; i < 24u + 4096u / 4u; ++i) gmu_word(kQueues + 4u * i) = 0u;
        static constexpr uint32_t kHead[] = {0u, 0x78u, 6u, 12u, 2u, 2u};
        for (uint32_t i = 0; i < 6u; ++i) gmu_word(kQueues + 4u * i) = kHead[i];
        for (uint32_t q = 0; q < 2u; ++q) { /* status, address, type, words, message size ... */
            const uint32_t kQueue[] = {1u, 0x60006000u + 0x1000u * q, 10u << 8 | q, 0x400u, 0u, 0u, 1u, 1u, 1u, 0u, 0u, 0u};
            for (uint32_t i = 0; i < 12u; ++i) gmu_word(queue(q) + 4u * i) = kQueue[i];
        }
        written_ = read_ = sequence_ = 0u;
        platform::dsb_sy();
        gmu(0x5185u, kParts[4].address);
        gmu(0x5184u, 1u);
        gmu(0x9311u, 1u << 31 | 0xau << 18 | 0xa0u);
        gmu(0x502du, 0x4052u);
        gmu(0x5182u, 0x06080100u); /* chip 6.8.0.1 as the GMU writes it */
        gmu(0x5100u, kParts[3].address | 3u);
        gmu(0x4c0fu, 1u);
        gmu(0x4c00u, 1u);
        gmu(0x4c01u, 1u);
        gmu(0x50c0u, 0x09c40400u);
        set(kGmu, 0x50e8u << 2, 0xf11u);
        gmu_version_ = rd(kGmu, (0x1c00u + 0xff8u) << 2);
        gmu(0x5000u, 1u);
        gmu(0x5101u, 0u);
        gmu(0x5000u, 0u);
        const bool old = gmu_version_ <= 0x20010004u;
        if (!need(wait(kGmu, 0x501cu << 2, old ? 0xbabefaceu : 0x100u, old ? ~0u : 0x1ffu), "GMU firmware does not start")) return false;
        gmu(0x5186u, 1u);
        return need(wait(kGmu, 0x5180u << 2, 1u, 1u), "GMU message queues");
    }

    static constexpr uint32_t queue(uint32_t q) noexcept { return kQueues + 24u + 48u * q; }
    /* One message and its answer (a6xx_hfi_send_msg). Queues of 1024 words, filled up to a multiple of four. */
    bool message(uint32_t id, const uint32_t *words, uint32_t count) noexcept {
        const uint32_t serial = ++sequence_ % 0xfffu, length = (1u + count + 3u) & ~3u;
        for (uint32_t i = 0; i < length; ++i) {
            const uint32_t v = i == 0u ? serial << 20 | (1u + count) << 8 | id : i <= count ? words[i - 1u] : 0xfafafafau;
            gmu_word(kQueues + 0x1000u + 4u * ((written_ + i) % 1024u)) = v;
        }
        platform::dsb_sy();
        written_ = (written_ + length) % 1024u;
        gmu_word(queue(0u) + 44u) = written_;
        platform::dsb_sy();
        gmu(0x5194u, 1u);
        const uint64_t begin = now_usec();
        for (;;) {
            if (!wait(kGmu, 0x5192u << 2, 1u, 1u)) return fail("GMU does not answer");
            gmu(0x5191u, 1u);
            while (read_ != gmu_word(queue(1u) + 44u)) {
                uint32_t r[3];
                for (uint32_t i = 0; i < 3u; ++i) r[i] = gmu_word(kQueues + 0x2000u + 4u * ((read_ + i) % 1024u));
                const uint32_t size = ((r[0] >> 8 & 0xffu) + 3u) & ~3u;
                if (size == 0u) return fail("GMU answer without a size");
                read_ = (read_ + size) % 1024u;
                gmu_word(queue(1u) + 40u) = read_;
                if ((r[0] & 0xffu) != 100u && r[1] >> 20 == serial) /* 100: an error report */ return need(r[2] == 0u, "GMU refuses a message");
            }
            if (now_usec() - begin > 1000000u) return fail("GMU answers something else");
        }
    }
    bool messages() noexcept {
        uint32_t w[159] = {8u, 3u}, n = 2u; /* performance levels: 16 of the GPU, 4 of the GMU */
        for (uint32_t i = 0; i < 16u; ++i) {
            w[n++] = i < 8u ? kLevels[i].vote : 0u;
            w[n++] = i < 8u ? ~0u : 0u;
            w[n++] = i < 8u ? kLevels[i].khz : 0u;
        }
        for (const uint32_t v : List{0u, 0u, 0x400202u, 200000u, 0xc00304u, 500000u, 0u, 0u}) w[n++] = v;
        if (!message(4u, w, n)) return false;
        static constexpr uint32_t kBandwidth[] = {1u, 3u, 3u, 1u, 1u, 0x50034u, 0x5007cu, 0x5004cu, 0u, 0u, 0u, 0x40000000u, 0u, 0x40000000u, 0u, 0u, 0u,
            0x60000001u, 0x20000001u, 0x60000001u, 0u, 0u, 0u, 0x50000u, 0x5003cu, 0x5000cu, 0u, 0u, 0u, 0u, 0u, 0x40000000u, 0x40000000u, 0x40000000u};
        for (uint32_t i = 0; i < 159u; ++i) w[i] = i < sizeof(kBandwidth) / 4u ? kBandwidth[i] : 0u;
        if (!message(3u, w, 159u)) return false;
        const uint32_t zero = 0u;
        return message(14u, &zero, 1u) && message(10u, nullptr, 0u) && speed(4u) != 0u;
    }

    bool gpu_start() noexcept {
        gmu(0x5194u, 1u << 30); /* the GMU keeps the GPU on while it is set up */
        if (!need(wait(kGmu, 0x5192u << 2, 1u << 31, 1u << 31), "GPU does not wake")) return false;
        gmu(0x5191u, 1u << 31);
        gpu_up_ = true;
        for (const uint32_t r : List{0x3c45u, 0x16u, 0xf803u, 0xf802u}) gpu(r, 0u);
        gpu64(0xf800u, 0u);
        for (const uint32_t r : List{0x842u, 0xc01u, 0x8601u, 0x8e05u, 0x9e01u, 0xbe05u, 0xa601u, 0x9601u, 0xe00u, 0xae01u, 0xb601u, 0xf810u}) gpu(r, 1u);
        for (const auto &r : kClockGating) gpu(r.reg, r.value);
        gpu(0xaeu, 0x8aa8aa82u);
        for (uint32_t r = 0x3c03u; r <= 0x3c06u; ++r) gpu(r, 0x00071620u);
        gpu(0x11u, 3u);
        gpu(0x50bu, ~0u);
        gpu64(0xe05u, 0x0001ffffffffffc0ULL);
        gpu64(0xe09u, 0x0001fffffffff000ULL);
        gpu64(0xe07u, 0x0001fffffffff000ULL);
        gpu64(0xe0bu, 0x200000u); /* 2 MiB of tile memory */
        gpu64(0xe0du, 0x3fffffu);
        static constexpr RegisterValue kSetup[] = {{0xe18u, 0x804u}, {0xe17u, 4u}, {0x8c2u, 0x02000140u}, {0x8c1u, 0x8040362cu}, {0x8c3u, 128u},
            {0x9e00u, 0x00200200u}, {0x98du, 1u}, {0x500u, 1u}, {0x8d0u, 0u}, {0x8e08u, 0x14u}, {0xb604u, 4u}, {0xae02u, 4u}, {0xe01u, 0x400000u},
            {0x534u, 1u}, {0x1fu, 0x401fffffu}, {0xe19u, 0x81u}, {0x84fu, 0xbu}};
        for (const auto &r : kSetup) gpu(r.reg, r.value);
        for (uint32_t i = 0; i < sizeof(kProtected) / 4u; ++i) gpu(0x850u + i, kProtected[i]);
        gpu(0x38u, kStandsStill); /* run() looks for it; nobody listens to the interrupt itself */
        /* The first commands need the driver's pages: run them in the space the caller has made for that. */
        context(0u, boot_root_, 0u);
        smmu(0xc00u, 0u);
        smmu(0x800u, 0x8c010000u);
        smmu(0x8618u, 0u);
        root_ = boot_root_;
        if (!invalidate()) return false;
        gpu64(0x830u, kKernelBase + kMicrocode);
        gpu64(0x800u, kKernelBase + kRing);
        gpu(0x802u, 0x0800020cu);
        gpu(0x808u, 1u);
        tail_ = 0u;
        serial_ = 0u;
        own_word(kResults) = 0u;
        put(command_processor_start());
        kick();
        if (!need(wait(kGpu, 0x806u << 2, tail_, ~0u) && wait(kGpu, 0x210u << 2, 0u, ~1u), "command processor does not start")) return false;
        gpu(0xf400u, 0u); /* leaves the secure mode; there is no other firmware to do it */
        put(time_stamp(kKernelBase + kResults, ++serial_));
        kick();
        const uint64_t begin = now_usec();
        while (own_word(kResults) != serial_)
            if (now_usec() - begin > 1000000u) return fail("first command does not end");
        gmu(0x5194u, 1u << 31);
        return true;
    }

    template <uint32_t N> void put(const Packet<N> &p) noexcept {
        for (const uint32_t v : p.word) {
            own_word(kRing + 4u * tail_) = v;
            tail_ = (tail_ + 1u) % kRingWords;
        }
    }
    void kick() noexcept {
        platform::dsb_sy();
        gpu(0x807u, tail_);
    }

  public:
    /* A space with the driver's pages, for the first commands. Before start(). */
    void boot_space(uint64_t root) noexcept { boot_root_ = root; }

  private:
    MmioRegion block_[kBlocks];
    platform::UncachedDmaRegion gmu_memory_, own_;
    Firmware fw_;
    const char *reason_;
    uint64_t root_, boot_root_;
    uint32_t written_, read_, sequence_, tail_, serial_, gmu_version_;
    bool running_, gpu_up_;
};

} // namespace ravyn::qcom::adreno
