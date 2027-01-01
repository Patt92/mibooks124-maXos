/* Host test of malum-kext/hv_ranges.hpp against a plain table with one entry per page. */
#include <cstdio>
#include <map>
#include <random>

#include "hv_ranges.hpp"

using namespace ravyn::hv;

int main() {
    static Ranges<20> ranges{};
    std::map<uint64_t, std::pair<uint64_t, uint64_t>> pages; /* guest page -> program address, rights */
    std::minstd_rand rnd(7);
    int wrong = 0, full = 0;
    const auto described = [&](uint64_t g, uint64_t n) {
        for (uint64_t i = 0; i < n; ++i)
            if (!pages.count(g + i)) return false;
        return true;
    };
    const auto touched = [&](uint64_t g, uint64_t n) {
        const auto it = pages.lower_bound(g);
        return it != pages.end() && it->first < g + n;
    };
    for (int step = 0; step < 200000; ++step) {
        const uint64_t g = rnd() % 300u, n = 1u + rnd() % 24u, user = (1u + rnd() % 100000u) * uint64_t{1024};
        const uint64_t rights = rnd() % 8u;
        switch (rnd() % 4u) {
        case 0:
        case 1: {
            const bool may = !touched(g, n), did = ranges.add({g * kPage, n * kPage, user * kPage, rights});
            if (did && !may) ++wrong;
            if (!did && may) ++full, wrong += ranges.count() != 20u;
            if (did)
                for (uint64_t i = 0; i < n; ++i) pages[g + i] = {user + i, rights};
            break;
        }
        case 2:
            if (ranges.remove(g * kPage, n * kPage))
                for (uint64_t i = 0; i < n; ++i) pages.erase(g + i);
            else wrong += ranges.count() != 20u;
            break;
        default: {
            const bool may = described(g, n), did = ranges.protect(g * kPage, n * kPage, rights);
            if (did != may && !(may && ranges.count() > 18u)) ++wrong;
            if (did)
                for (uint64_t i = 0; i < n; ++i) pages[g + i].second = rights;
        }
        }
        const uint64_t at = rnd() % 330u;
        const Range *r = ranges.find(at * kPage + rnd() % kPage);
        const auto it = pages.find(at);
        if ((r != nullptr) != (it != pages.end())) ++wrong;
        else if (r && (r->user + (at * kPage - r->guest) != it->second.first * kPage || r->rights != it->second.second)) ++wrong;
    }
    wrong += ranges.add({1, kPage, 0, 7}) + ranges.add({kGuestBytes, kPage, 0, 7}) + ranges.add({kGuestBytes - kPage, 2 * kPage, 0, 7}) +
             ranges.add({uint64_t{400} * kPage, 0, 0, 7}) + ranges.add({uint64_t{400} * kPage, kPage, 5, 7}) + ranges.add({uint64_t{400} * kPage, kPage, 0, 8});
    std::printf("%d wrong, %d times full\n", wrong, full);
    return wrong != 0 || full == 0;
}
