/* malum-kext/qcom/adreno_vm.hpp and adreno_packets.hpp: what the GPU may reach, and the packets of the kernel driver. */
#include <cstdio>
#include <deque>
#include <vector>

#include "qcom/adreno_packets.hpp"
#include "qcom/adreno_tables.hpp"
#include "qcom/adreno_vm.hpp"

using namespace ravyn::qcom::adreno;
static int failures = 0;
#define CHECK(x) ((x) ? (void)0 : (void)(++failures, std::printf("line %d: %s\n", __LINE__, #x)))

struct Pages {
    std::deque<std::vector<uint64_t>> pages;
    size_t most = 4096;
    bool page(uint64_t &phys, volatile uint64_t *&cpu) {
        if (pages.size() == most) return false;
        pages.emplace_back(512, 0u);
        phys = pages.size() * 0x1000u;
        cpu = pages.back().data();
        return true;
    }
    /* As the SMMU walks: level 0 to 3. 0: refused. */
    uint64_t walk(uint64_t root, uint64_t at) const {
        uint64_t entry = root | 3u;
        for (int shift = 39; shift >= 12; shift -= 9) {
            if ((entry & 3u) != 3u) return 0u;
            entry = pages[((entry & kAddress) >> 12) - 1u][at >> shift & 511u];
        }
        return (entry & 3u) == 3u ? entry : 0u;
    }
};

static void spaces() {
    Pages pages;
    static Space<Pages> s{};
    CHECK(s.init(pages));
    CHECK(s.map(kKernelBase + 0x20000u, 0x8abcd000u, false) && s.map(kKernelBase + 0x28000u, 0x8abce000u, true));
    const uint64_t fixed = pages.walk(s.root(), kKernelBase + 0x20000u);
    CHECK((fixed & kAddress) == 0x8abcd000u && (fixed & kReadOnly) != 0u);
    CHECK((pages.walk(s.root(), kKernelBase + 0x28000u) & kReadOnly) == 0u);
    CHECK(pages.walk(s.root(), kKernelBase) == 0u && pages.walk(s.root(), 0u) == 0u && pages.walk(s.root(), kWindow) == 0u);

    const uint64_t a = s.reserve(3), b = s.reserve(5), c = s.reserve(2);
    CHECK(a == kWindow && b == a + 3 * kPage && c == b + 5 * kPage);
    CHECK(s.map(b, 0x1234567000u, true) && (pages.walk(s.root(), b) & kAddress) == 0x1234567000u);
    CHECK((pages.walk(s.root(), b) & (3u << 8 | 7u << 2)) == kUncached);
    CHECK(s.map(b, 0x1234567000u, true, true) && (pages.walk(s.root(), b) & (3u << 8 | 7u << 2)) == kCoherent);
    s.unmap(b);
    CHECK(pages.walk(s.root(), b) == 0u);
    CHECK(s.unreserve(b, 5) && s.reserve(6) == c + 2 * kPage && s.reserve(5) == b); /* the gap is used again, by what fits */
    CHECK(s.unreserve(a, 3) && s.unreserve(b, 5) && s.reserve(8) == a);             /* neighbours join */

    /* both gigabytes of the window, and nothing beyond */
    const uint64_t last = kWindow + kWindowSize - kPage;
    CHECK(s.map(last, 0x5000u, true) && (pages.walk(s.root(), last) & kAddress) == 0x5000u);
    CHECK(!s.map(last + kPage, 0x5000u, true) && !s.map(0x5000u, 0x5000u, true) && !s.map(kWindow + 1u, 0x5000u, true));
    CHECK(!s.map(kWindow, 0x5001u, true) && !s.map(kWindow, 1ULL << 50, true));
    CHECK(s.reserve(kWindowPages) == 0u && s.reserve(0) == 0u);

    /* no pages left: refused, and nothing half done */
    static Space<Pages> t{};
    Pages few;
    few.most = 5;
    CHECK(t.init(few) && !t.map(kWindow, 0x1000u, true) && few.walk(t.root(), kWindow) == 0u);
    static Space<Pages> u{};
    few.most = 7;
    CHECK(!u.init(few));
}

static void many_ranges() {
    Pages pages;
    static Space<Pages> s{};
    CHECK(s.init(pages));
    std::vector<uint64_t> at;
    for (int i = 0; i < 2000; ++i) at.push_back(s.reserve(1));
    int lost = 0;
    for (int i = 0; i < 2000; i += 2) lost += !s.unreserve(at[i], 1);
    CHECK(lost > 0); /* the list of gaps is full: told, not overwritten */
    for (int i = 1; i < 2000; i += 2) (void)s.unreserve(at[i], 1);
    CHECK(s.reserve(1000) != 0u);
}

static void packets() {
    /* as tried on the device, 2026-12-26 */
    constexpr auto start = command_processor_start();
    CHECK(start.word[0] == 0x70c80008u && sizeof(start) == 36u && start.word[1] == 0x2fu && start.word[3] == 0x20000000u);
    constexpr auto stamp = time_stamp(0x100028008ULL, 7u);
    CHECK(stamp.word[0] == 0x70460004u && stamp.word[1] == 4u && stamp.word[2] == 0x00028008u && stamp.word[3] == 1u && stamp.word[4] == 7u);
    CHECK(event(kInvalidateCaches).word[0] == 0x70460001u);
    CHECK(indirect({0x200001000ULL, 12u, 0u}).word[0] == 0x70bf8003u && indirect({0x200001000ULL, 12u, 0u}).word[2] == 2u);
    CHECK(sound({kWindow, 4u, 0u}, kWindow, kWindowSize) && sound({kWindow + kWindowSize - 4u, 1u, 0u}, kWindow, kWindowSize));
    CHECK(!sound({kWindow + kWindowSize - 4u, 2u, 0u}, kWindow, kWindowSize) && !sound({kKernelBase, 4u, 0u}, kWindow, kWindowSize));
    CHECK(!sound({kWindow + 2u, 4u, 0u}, kWindow, kWindowSize) && !sound({kWindow, 0u, 0u}, kWindow, kWindowSize));
    CHECK(!sound({kWindow, kMostWords + 1u, 0u}, kWindow, kWindowSize) && !sound({kWindow, 4u, 1u}, kWindow, kWindowSize) && !sound({~3ULL, 4u, 0u}, kWindow, kWindowSize));
    CHECK(sizeof(kProtected) / 4u == 32u && kProtected[31] == 0x80011c00u);
}

int main() {
    spaces();
    many_ranges();
    packets();
    std::puts(failures ? "FAILED" : "ALL PASS");
    return failures != 0;
}
