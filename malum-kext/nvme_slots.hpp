#pragma once
/* Commands of many threads in one NVMe queue pair without an interrupt. Each command owns a slot; the thread that finds nobody
 * looking for completions does so itself, the others sleep and are woken when theirs arrives. A single command therefore takes
 * the same path as without this file. Host-tested with real threads by tests/nvme_slots_driver.cpp.
 *
 * Host is the driver: lock(), unlock(), sleep(event, us) and wake(event) work on one lock that also guards the queue. With the
 * lock held it is asked for ready(), submit(command, id), next(id, status), taken() after the last next(), check_failed() and
 * recover(); the last one resets the controller and must call abort_all(). Without the lock: arrived() (a completion can be seen), now() and pause(). */

#include <stdint.h>

namespace ravyn::nvme {

enum class Result : uint8_t { Ok, Error, TimedOut, Aborted, Offline };

template <uint32_t Count> class CommandSlots {
    static_assert(Count > 0u && Count <= 64u);
    enum class State : uint8_t { Idle, Waiting, Ok, Error, Aborted };
    /* A sleeping thread looks for completions itself after this time, should the one that does so not get a CPU. */
    static constexpr uint32_t kLookUs = 1000u;

    struct Slot {
        uint8_t state; /* a State; the looking thread reads it without the lock */
        bool taken;
        uint16_t turn, id;
        uint64_t order;
    } slots_[Count];
    uint64_t order_;
    /* Threads waiting for a slot, oldest first. A freed slot goes to the first one directly: were it only marked free, the thread
     * that just gave it back would mostly take it again and the others would wait for seconds. */
    struct Waiter {
        Waiter *next;
        uint32_t slot;
    } *first_, *last_;
    bool looking_;

    static State seen(const Slot &s) noexcept { return static_cast<State>(__atomic_load_n(&s.state, __ATOMIC_ACQUIRE)); }
    static void put(Slot &s, State state) noexcept {
        __atomic_store_n(&s.state, static_cast<uint8_t>(state), __ATOMIC_RELEASE);
    }

    template <class Host> void collect(Host &h) noexcept {
        uint16_t id = 0u, status = 0u;
        bool any = false;
        for (; h.next(id, status); any = true) {
            const uint32_t i = id & 63u;
            if (i >= Count || seen(slots_[i]) != State::Waiting || slots_[i].id != id) {
                h.recover(); /* the queues are out of step */
                return;
            }
            put(slots_[i], status ? State::Error : State::Ok);
            h.wake(&slots_[i]);
        }
        if (any) h.taken();
    }

    template <class Host> void hand_over(Host &h) noexcept {
        if (looking_) return;
        Slot *oldest = nullptr;
        for (Slot &s : slots_)
            if (seen(s) == State::Waiting && (!oldest || s.order < oldest->order)) oldest = &s;
        if (oldest) h.wake(oldest);
    }

  public:
    /* Waits until a slot is free. Its memory (PRP list) belongs to the caller until give(). */
    template <class Host> uint32_t take(Host &h) noexcept {
        h.lock();
        uint32_t mine = Count;
        for (uint32_t i = 0; i < Count && !first_; ++i)
            if (!slots_[i].taken) {
                slots_[i].taken = true;
                mine = i;
                break;
            }
        if (mine == Count) {
            Waiter w{nullptr, Count};
            (first_ ? last_->next : first_) = &w;
            last_ = &w;
            while (w.slot == Count)
                h.sleep(&w, 0u);
            mine = w.slot;
        }
        h.unlock();
        return mine;
    }

    template <class Host> void give(Host &h, uint32_t index) noexcept {
        h.lock();
        if (Waiter *w = first_) {
            first_ = w->next;
            w->slot = index;
            h.wake(w);
        } else {
            slots_[index].taken = false;
        }
        h.unlock();
    }

    template <class Host, class Command>
    Result run(Host &h, uint32_t index, const Command &command, uint64_t timeout_us) noexcept {
        Slot &s = slots_[index];
        h.lock();
        if (!h.ready()) {
            h.unlock();
            return Result::Offline;
        }
        s.turn = static_cast<uint16_t>((s.turn + 1u) % 1023u); /* 0xffff is no valid id */
        s.id = static_cast<uint16_t>(s.turn << 6 | index);
        s.order = ++order_;
        put(s, State::Waiting);
        const uint64_t start = h.now();
        h.submit(command, s.id);
        bool late = false;
        for (;;) {
            collect(h);
            if (seen(s) != State::Waiting) break;
            if (h.now() - start >= timeout_us) {
                late = true;
                h.recover(); /* a late completion must not hit a later command */
                break;
            }
            if (looking_) {
                h.sleep(&s, kLookUs);
                continue;
            }
            looking_ = true;
            h.unlock();
            while (!h.arrived() && seen(s) == State::Waiting && h.now() - start < timeout_us)
                h.pause();
            h.lock();
            looking_ = false;
        }
        const State state = seen(s);
        put(s, State::Idle);
        if (state == State::Error) h.check_failed();
        hand_over(h);
        h.unlock();
        return late ? Result::TimedOut : state == State::Ok ? Result::Ok : state == State::Error ? Result::Error : Result::Aborted;
    }

    /* The controller was reset and has forgotten every command. Lock held. */
    template <class Host> void abort_all(Host &h) noexcept {
        for (Slot &s : slots_)
            if (seen(s) == State::Waiting) {
                put(s, State::Aborted);
                h.wake(&s);
            }
    }

    bool idle() const noexcept {
        for (const Slot &s : slots_)
            if (seen(s) == State::Waiting) return false;
        return true;
    }
};

} // namespace ravyn::nvme
