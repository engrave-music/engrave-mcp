#pragma once

#include <loia/ring.h>
#include <loia/sync.h>
#include <loia/time.h>
#include <loia/types.h>
#include <loia/utility.h>
#include <loia/vec.h>

#include "types.h"
#include "unique_fn.h"

namespace music {

namespace detail {

struct SerialQueueEntry {
    u64 id = 0;
    UniqueFn<void()> fn;
};

struct SerialQueueState {
    loia::Ring<SerialQueueEntry> queue;
    u64 next_id = 1;
    bool closed = false;
    bool waiting = false;
};

struct EventLoopTimerEntry {
    loia::TimePoint deadline;
    u64 id = 0;
    loia::UniqueFn<void(), 48> fn;
};

struct EventLoopState {
    loia::Ring<loia::UniqueFn<void(), 48>> queue;
    loia::Vec<EventLoopTimerEntry> timers; // binary min-heap ordered by (deadline, id)
    u64 next_timer_id = 1;
    usize work_count = 0;
    bool waiting = false;
};

} // namespace detail

// Single-threaded FIFO work queue for dedicated worker threads (e.g. Engine owner, audio lane).
// Consumers batch-swap the pending ring under one lock acquisition so uncontended posts avoid
// per-item lock churn and never call notify_one while the consumer is already draining.
struct SerialQueue {
    using Task = UniqueFn<void()>;

    struct TaskId {
        u64 value = 0;

        inline explicit operator bool() const noexcept { return value != 0; }

        bool operator==(const TaskId &) const noexcept = default;
    };

    SerialQueue() = default;
    SerialQueue(const SerialQueue &) = delete;
    SerialQueue &operator=(const SerialQueue &) = delete;

    // Fallible enqueue returning TaskId (value 0 on allocation failure); does not trap on OOM.
    [[nodiscard]] TaskId try_post(Task fn) noexcept;
    TaskId post(Task fn);

    // Physically evicts a queued task before the consumer dequeues it and destroys its
    // closure outside the mutex. Returns true if the task was still pending and removed.
    bool cancel(TaskId id) noexcept;

    void close() noexcept;
    void run();

private:
    using Entry = detail::SerialQueueEntry;
    using State = detail::SerialQueueState;

    loia::Mutex<State> state_;
    loia::CondVar cv_;
};

// Cooperative, single-threaded cancellation slot owned by the session EventLoop thread.
struct CancelSignal {
    bool cancelled = false;
    UniqueFn<void()> handler;

    inline void assign(UniqueFn<void()> fn) noexcept {
        handler = loia::move(fn);
        if (cancelled && handler) {
            auto cb = loia::move(handler);
            handler = {};
            cb();
        }
    }

    inline void clear() noexcept { handler = {}; }

    inline void emit() noexcept {
        cancelled = true;
        if (handler) {
            auto cb = loia::move(handler);
            handler = {};
            cb();
        }
    }
};

// Single-threaded event loop with FIFO cross-thread posting, monotonic timers, and RAII work guards.
// Handles no OS file descriptors directly; I/O threads post events into it so wakeups stay in
// userspace whenever the loop is already active.
struct EventLoop {
    using Task = loia::UniqueFn<void(), 48>;

    struct TimerId {
        u64 value = 0;

        inline explicit operator bool() const noexcept { return value != 0; }

        bool operator==(const TimerId &) const noexcept = default;
    };

    struct WorkGuard {
        WorkGuard() noexcept = default;
        explicit WorkGuard(EventLoop &loop) noexcept;

        inline WorkGuard(WorkGuard &&other) noexcept : loop_(loia::exchange(other.loop_, nullptr)) {}

        inline WorkGuard &operator=(WorkGuard &&other) noexcept {
            if (this != &other) {
                reset();
                loop_ = loia::exchange(other.loop_, nullptr);
            }
            return *this;
        }

        WorkGuard(const WorkGuard &) = delete;
        WorkGuard &operator=(const WorkGuard &) = delete;

        inline ~WorkGuard() noexcept { reset(); }

        void reset() noexcept;

    private:
        EventLoop *loop_ = nullptr;
    };

    EventLoop() = default;
    EventLoop(const EventLoop &) = delete;
    EventLoop &operator=(const EventLoop &) = delete;

    inline WorkGuard make_work_guard() noexcept { return WorkGuard(*this); }

    // Pre-allocates timer heap capacity to avoid runtime allocation on cancellation watchdogs.
    [[nodiscard]] bool try_reserve_timers(usize min_cap) noexcept;
    void reserve_timers(usize min_cap);

    // Fallible enqueue returning false on allocation failure without trapping.
    [[nodiscard]] bool try_post(Task fn) noexcept;
    void post(Task fn);

    // Fallible timer scheduling returning TimerId (value 0 on allocation failure) without trapping.
    [[nodiscard]] TimerId try_schedule_after(loia::Duration delay, Task fn) noexcept;
    TimerId schedule_after(loia::Duration delay, Task fn);
    bool cancel_timer(TimerId id) noexcept;

    // Runs until the task queue and timer heap are empty and all WorkGuards are released.
    void run() noexcept;

private:
    using TimerEntry = detail::EventLoopTimerEntry;
    using State = detail::EventLoopState;

    static bool timer_earlier(const TimerEntry &a, const TimerEntry &b) noexcept;
    static void sift_up(loia::Vec<TimerEntry> &heap, usize idx) noexcept;
    static void sift_down(loia::Vec<TimerEntry> &heap, usize idx) noexcept;
    static void remove_timer_at(loia::Vec<TimerEntry> &heap, usize idx) noexcept;

    void add_work() noexcept;
    void release_work() noexcept;

    loia::Mutex<State> state_;
    loia::CondVar cv_;
};

} // namespace music
