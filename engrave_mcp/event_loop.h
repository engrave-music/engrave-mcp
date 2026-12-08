#pragma once

#include <loia/fn.h>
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

struct SerialQueueState {
    loia::Ring<UniqueFn<void()>> queue;
    bool closed = false;
    bool waiting = false;
};

struct EventLoopTimerEntry {
    loia::TimePoint deadline;
    u64 id = 0;
    UniqueFn<void()> fn;
};

struct EventLoopState {
    loia::Ring<UniqueFn<void()>> queue;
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

    SerialQueue() = default;
    SerialQueue(const SerialQueue &) = delete;
    SerialQueue &operator=(const SerialQueue &) = delete;

    void post(Task fn);
    void close() noexcept;
    void run();

private:
    using State = detail::SerialQueueState;

    loia::Mutex<State> state_;
    loia::CondVar cv_;
};

// Cooperative, single-threaded cancellation slot owned by the session EventLoop thread.
struct CancelSignal {
    bool cancelled = false;
    UniqueFn<void()> handler;

    void assign(UniqueFn<void()> fn) noexcept {
        handler = loia::move(fn);
        if (cancelled && handler) {
            auto cb = loia::move(handler);
            handler = {};
            cb();
        }
    }

    void clear() noexcept { handler = {}; }

    void emit() noexcept {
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
    using Task = UniqueFn<void()>;

    struct TimerId {
        u64 value = 0;

        explicit operator bool() const noexcept { return value != 0; }

        bool operator==(const TimerId &) const noexcept = default;
    };

    struct WorkGuard {
        WorkGuard() noexcept = default;
        explicit WorkGuard(EventLoop &loop) noexcept;

        WorkGuard(WorkGuard &&other) noexcept : loop_(loia::exchange(other.loop_, nullptr)) {}

        WorkGuard &operator=(WorkGuard &&other) noexcept {
            if (this != &other) {
                reset();
                loop_ = loia::exchange(other.loop_, nullptr);
            }
            return *this;
        }

        WorkGuard(const WorkGuard &) = delete;
        WorkGuard &operator=(const WorkGuard &) = delete;

        ~WorkGuard() noexcept { reset(); }

        void reset() noexcept;

    private:
        EventLoop *loop_ = nullptr;
    };

    EventLoop() = default;
    EventLoop(const EventLoop &) = delete;
    EventLoop &operator=(const EventLoop &) = delete;

    WorkGuard make_work_guard() noexcept { return WorkGuard(*this); }

    void post(Task fn);
    TimerId schedule_after(loia::Duration delay, Task fn);
    bool cancel_timer(TimerId id) noexcept;

    // Runs until the task queue and timer heap are empty and all WorkGuards are released.
    // Exceptions from individual tasks are reported via on_error without dropping remaining tasks.
    void run(loia::FnRef<void(const char *)> on_error);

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
