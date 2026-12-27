/* Host test of malum-kext/fair_lock.hpp with real threads: numbers are served in order, one owner at a time, nobody is forgotten. */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

struct IOLock {
    std::mutex m;
    std::condition_variable c;
};
namespace ravyn::platform {
using ::IOLock;
}
static IOLock *kpi_IOLockAlloc() { return new IOLock; }
static void kpi_IOLockLock(IOLock *l) { l->m.lock(); }
static void kpi_IOLockUnlock(IOLock *l) { l->m.unlock(); }
static int kpi_IOLockSleep(IOLock *l, void *, uint32_t) {
    std::unique_lock<std::mutex> u(l->m, std::adopt_lock);
    l->c.wait(u);
    u.release();
    return 0;
}
static void kpi_IOLockWakeup(IOLock *l, void *, bool) { l->c.notify_all(); }
#include "fair_lock_under_test.hpp"

int main() {
    ravyn::platform::FairLock lock{};
    if (!lock.prepare()) return 1;
    std::atomic<int> inside{0}, wrong{0};
    int rounds[8] = {0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i)
        threads.emplace_back([&, i] {
            while (!stop) {
                ravyn::platform::ScopedFairLock guard(lock);
                if (inside++) ++wrong;
                ++rounds[i];
                std::this_thread::sleep_for(std::chrono::microseconds(50));
                --inside;
            }
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    stop = true;
    for (auto &t : threads) t.join();
    int least = rounds[0], most = rounds[0];
    for (int r : rounds) least = r < least ? r : least, most = r > most ? r : most;
    std::printf("rounds %d to %d, %d overlaps\n", least, most, wrong.load());
    const bool good = wrong == 0 && least > 0 && most - least <= most / 10 + 3;
    std::puts(good ? "ALL PASS" : "FAILED");
    return !good;
}
