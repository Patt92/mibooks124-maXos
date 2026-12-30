/* Host test of malum-kext/nvme_slots.hpp: real threads against a controller that answers late and out of order. */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <map>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#include "nvme_slots.hpp"

using ravyn::nvme::CommandSlots;
using ravyn::nvme::Result;

namespace {
constexpr uint32_t kSlots = 8u, kDepth = 64u;

struct Command {
    uint32_t kind; /* 0 good, 1 fails, 2 never answered, 3 answered with a foreign id */
    uint32_t us;
};

struct Controller {
    CommandSlots<kSlots> slots{};
    std::mutex m;
    std::map<const void *, std::condition_variable> events; /* nodes stay in place */

    std::mutex device;
    std::condition_variable work;
    std::multimap<std::chrono::steady_clock::time_point, std::pair<uint16_t, uint16_t>> pending;
    struct Entry {
        std::atomic<uint32_t> value; /* id << 16 | status << 1 | phase */
    } ring[kDepth]{};
    uint32_t tail = 0, tail_phase = 1;
    std::atomic<uint32_t> head{0}, phase{1};
    std::atomic<bool> online{true}, stop{false};
    uint32_t resets = 0, failures = 0, waiting = 0, most = 0;
    std::thread thread{[this] { serve(); }};

    ~Controller() {
        stop = true;
        work.notify_all();
        thread.join();
    }
    void serve() {
        std::unique_lock<std::mutex> l(device);
        while (!stop) {
            if (pending.empty()) {
                work.wait_for(l, std::chrono::milliseconds(5));
                continue;
            }
            const auto first = pending.begin();
            if (std::chrono::steady_clock::now() < first->first) {
                work.wait_until(l, first->first);
                continue;
            }
            ring[tail].value.store(uint32_t(first->second.first) << 16 | uint32_t(first->second.second) << 1 | tail_phase);
            pending.erase(first);
            if (++tail == kDepth) tail = 0, tail_phase ^= 1u;
        }
    }

    void lock() { m.lock(); }
    void unlock() { m.unlock(); }
    void sleep(const void *event, uint32_t us) {
        std::unique_lock<std::mutex> l(m, std::adopt_lock);
        if (us) (void)events[event].wait_for(l, std::chrono::microseconds(us));
        else events[event].wait(l);
        l.release();
    }
    void wake(const void *event) { events[event].notify_one(); }
    bool ready() { return online; }
    void submit(const Command &c, uint16_t id) {
        std::lock_guard<std::mutex> l(device);
        if (++waiting > most) most = waiting;
        if (c.kind == 2u) return;
        const uint16_t answer = c.kind == 3u ? uint16_t(id ^ 0x40u) : id;
        pending.insert({std::chrono::steady_clock::now() + std::chrono::microseconds(c.us), {answer, uint16_t(c.kind == 1u)}});
        work.notify_all();
    }
    bool arrived() { return (ring[head].value.load() & 1u) == phase; }
    bool next(uint16_t &id, uint16_t &status) {
        if (!arrived()) return false;
        const uint32_t v = ring[head].value.load();
        id = uint16_t(v >> 16);
        status = uint16_t(v >> 1 & 0x7fffu);
        --waiting;
        if (head + 1u == kDepth) phase = phase ^ 1u, head = 0;
        else ++head;
        return true;
    }
    void taken() {}
    void check_failed() { ++failures; }
    void recover() {
        std::lock_guard<std::mutex> l(device);
        ++resets;
        pending.clear();
        for (Entry &e : ring) e.value = 0;
        tail = 0, tail_phase = 1, head = 0, phase = 1, waiting = 0;
        slots.abort_all(*this);
    }
    uint64_t now() {
        return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    void pause() { std::this_thread::yield(); }

    Result one(Command c, uint64_t timeout = 2000000u) {
        const uint32_t slot = slots.take(*this);
        const Result r = slots.run(*this, slot, c, timeout);
        slots.give(*this, slot);
        return r;
    }
};

int wrong = 0;
void check(bool good, const char *what) {
    std::printf("%s: %s\n", good ? "ok" : "FAILED", what);
    wrong += !good;
}

/* More threads than slots; each must get the answer to its own command. */
void many() {
    Controller c;
    std::atomic<int> mixed{0}, done{0};
    std::atomic<int64_t> longest{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 48; ++t)
        threads.emplace_back([&, t] {
            std::minstd_rand rnd(static_cast<unsigned>(t + 1));
            for (int i = 0; i < 150; ++i) {
                const Command command{rnd() % 7u == 0u ? 1u : 0u, uint32_t(rnd() % 400u)};
                const uint64_t from = c.now();
                if (c.one(command) != (command.kind ? Result::Error : Result::Ok)) ++mixed;
                const int64_t took = int64_t(c.now() - from);
                for (int64_t old = longest; took > old && !longest.compare_exchange_weak(old, took);) {
                }
                ++done;
            }
        });
    for (auto &t : threads) t.join();
    std::printf("%d commands, up to %u at once, longest %lld us\n", done.load(), c.most, static_cast<long long>(longest.load()));
    check(mixed == 0 && done == 48 * 150, "each thread gets its own result");
    check(c.most > 4u && c.most <= kSlots, "commands run side by side, never more than slots");
    check(longest < 1000000, "nobody is left waiting");
    check(c.resets == 0u && c.slots.idle(), "no reset, nothing left behind");
}

void lost(uint32_t kind, Result expected, const char *what) {
    Controller c;
    std::atomic<int> aborted{0}, other{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 6; ++t)
        threads.emplace_back([&] {
            const Result r = c.one({0u, 400000u});
            if (r == Result::Aborted) ++aborted;
            else if (r != Result::Ok) ++other;
        });
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const Result r = c.one({kind, 100u}, 100000u);
    for (auto &t : threads) t.join();
    check(r == expected && c.resets == 1u, what);
    check(aborted == 6 && other == 0, "the reset tells the other commands");
    check(c.one({0u, 50u}) == Result::Ok, "the next command works");
}

void offline() {
    Controller c;
    c.online = false;
    check(c.one({0u, 1u}) == Result::Offline, "offline is reported");
    c.online = true;
    bool good = true;
    for (int i = 0; i < 5000; ++i) good &= c.one({0u, 0u}) == Result::Ok;
    check(good, "ids and the ring wrap");
}
} // namespace

int main() {
    many();
    lost(2u, Result::TimedOut, "a command without an answer times out");
    lost(3u, Result::Aborted, "a foreign id resets the queues");
    offline();
    std::puts(wrong ? "FAILED" : "ALL PASS");
    return wrong != 0;
}
