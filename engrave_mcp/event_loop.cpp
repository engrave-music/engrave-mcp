module engrave_mcp.host;

import engrave_mcp.types;
import loia.alloc;
import loia.containers.seq;
import loia.core;
import loia.mem;
import loia.sys;

namespace music {

SerialQueue::TaskId SerialQueue::try_post(Task fn) noexcept {
    // Construct `entry` outside the lock so a failed push destroys `fn` after unlocking.
    Entry entry{.id = 0, .fn = loia::move(fn)};
    {
        auto state = state_.lock();
        const u64 id = state->next_id;
        entry.id = id;
        if (!state->queue.try_push_back(loia::move(entry))) {
            return {};
        }
        state->next_id = id + 1;
        // Notify under lock so a waking consumer cannot finish draining and destroy `this` before notify_one runs.
        if (state->waiting) cv_.notify_one();
        return TaskId{id};
    }
}

SerialQueue::TaskId SerialQueue::post(Task fn) {
    const auto id = try_post(loia::move(fn));
    if (!id) loia::oom_abort();
    return id;
}

bool SerialQueue::cancel(TaskId id) noexcept {
    if (!id) return false;
    Task dropped;
    bool found = false;
    {
        auto state = state_.lock();
        const usize n = state->queue.size();
        for (usize i = 0; i < n; ++i) {
            Entry entry = loia::move(state->queue.front());
            state->queue.pop_front();
            if (!found && entry.id == id.value) {
                dropped = loia::move(entry.fn);
                found = true;
            } else {
                // Capacity is already sufficient because we popped before pushing back.
                loia::ignore = state->queue.try_push_back(loia::move(entry));
            }
        }
    }
    // `dropped` is destroyed here, outside the mutex lock.
    return found;
}

void SerialQueue::close() noexcept {
    auto state = state_.lock();
    state->closed = true;
    // Hold `state` across notify_one so run() cannot return and let the caller destroy `this` mid-notify.
    if (state->waiting) cv_.notify_one();
}

void SerialQueue::run() {
    loia::Ring<Entry> batch;
    for (;;) {
        {
            auto state = state_.lock();
            while (state->queue.empty() && !state->closed) {
                state->waiting = true;
                cv_.wait(state, [](const State &s) { return !s.queue.empty() || s.closed; });
                state->waiting = false;
            }
            if (state->queue.empty()) return;
            loia::swap(batch, state->queue);
        }
        while (!batch.empty()) {
            Task fn = loia::move(batch.front().fn);
            batch.pop_front();
            if (fn) fn();
        }
    }
}

EventLoop::WorkGuard::WorkGuard(EventLoop &loop) noexcept : loop_(&loop) { loop_->add_work(); }

void EventLoop::WorkGuard::reset() noexcept {
    if (EventLoop *loop = loia::exchange(loop_, nullptr)) {
        loop->release_work();
    }
}

bool EventLoop::timer_earlier(const TimerEntry &a, const TimerEntry &b) noexcept {
    if (a.deadline != b.deadline) return a.deadline < b.deadline;
    return a.id < b.id;
}

void EventLoop::sift_up(loia::Vec<TimerEntry> &heap, usize idx) noexcept {
    while (idx > 0) {
        const usize parent = (idx - 1) / 2;
        if (!timer_earlier(heap[idx], heap[parent])) break;
        loia::swap(heap[idx], heap[parent]);
        idx = parent;
    }
}

void EventLoop::sift_down(loia::Vec<TimerEntry> &heap, usize idx) noexcept {
    const usize n = heap.size();
    for (;;) {
        const usize left = 2 * idx + 1;
        if (left >= n) break;
        usize smallest = left;
        const usize right = left + 1;
        if (right < n && timer_earlier(heap[right], heap[left])) {
            smallest = right;
        }
        if (!timer_earlier(heap[smallest], heap[idx])) break;
        loia::swap(heap[idx], heap[smallest]);
        idx = smallest;
    }
}

void EventLoop::remove_timer_at(loia::Vec<TimerEntry> &heap, usize idx) noexcept {
    const usize last = heap.size() - 1;
    if (idx != last) {
        heap[idx] = loia::move(heap[last]);
        heap.pop_back();
        if (idx > 0 && timer_earlier(heap[idx], heap[(idx - 1) / 2])) {
            sift_up(heap, idx);
        } else {
            sift_down(heap, idx);
        }
    } else {
        heap.pop_back();
    }
}

void EventLoop::add_work() noexcept {
    auto state = state_.lock();
    ++state->work_count;
}

void EventLoop::release_work() noexcept {
    auto state = state_.lock();
    if (state->work_count > 0) --state->work_count;
    // Hold `state` across notify_one so a waking run() cannot observe work_count == 0,
    // return, and destroy `this` before notify_one finishes accessing `cv_`.
    if (state->waiting && state->work_count == 0 && state->queue.empty() && state->timers.empty()) {
        cv_.notify_one();
    }
}

bool EventLoop::try_reserve_timers(usize min_cap) noexcept {
    auto state = state_.lock();
    return state->timers.try_reserve(min_cap);
}

void EventLoop::reserve_timers(usize min_cap) {
    if (!try_reserve_timers(min_cap)) loia::oom_abort();
}

bool EventLoop::try_post(Task fn) noexcept {
    auto state = state_.lock();
    if (!state->queue.try_push_back(loia::move(fn))) {
        return false;
    }
    if (state->waiting) cv_.notify_one();
    return true;
}

void EventLoop::post(Task fn) {
    if (!try_post(loia::move(fn))) loia::oom_abort();
}

EventLoop::TimerId EventLoop::try_schedule_after(loia::Duration delay, Task fn) noexcept {
    const auto now = loia::SteadyClock::now();
    const i64 now_ns = now.since_epoch().as_ns();
    const i64 delay_ns = delay.as_ns();
    loia::TimePoint deadline = now;
    if (delay_ns > 0) {
        const i64 max_ns = loia::max_value<i64>();
        deadline = (now_ns > max_ns - delay_ns) ? loia::TimePoint(max_ns) : now + delay;
    }
    // Construct `entry` before acquiring `state_` so failed push destroys `fn` outside the lock.
    TimerEntry entry{.deadline = deadline, .id = 0, .fn = loia::move(fn)};
    u64 assigned = 0;
    bool pushed = false;
    {
        auto state = state_.lock();
        assigned = state->next_timer_id;
        entry.id = assigned;
        const bool was_empty = state->timers.empty();
        if (state->timers.try_push_back(loia::move(entry))) {
            pushed = true;
            state->next_timer_id = assigned + 1;
            sift_up(state->timers, state->timers.size() - 1);
            if (state->waiting && (was_empty || state->timers[0].id == assigned)) {
                cv_.notify_one();
            }
        }
    }
    return pushed ? TimerId{assigned} : TimerId{};
}

EventLoop::TimerId EventLoop::schedule_after(loia::Duration delay, Task fn) {
    const auto id = try_schedule_after(delay, loia::move(fn));
    if (!id) loia::oom_abort();
    return id;
}

bool EventLoop::cancel_timer(TimerId id) noexcept {
    if (!id) return false;
    Task dropped;
    bool found = false;
    {
        auto state = state_.lock();
        for (usize i = 0; i < state->timers.size(); ++i) {
            if (state->timers[i].id == id.value) {
                dropped = loia::move(state->timers[i].fn);
                remove_timer_at(state->timers, i);
                found = true;
                // Hold `state` across notify_one while keeping `dropped` destroyed after unlock.
                if (state->waiting && (i == 0 || state->timers.empty())) {
                    cv_.notify_one();
                }
                break;
            }
        }
    }
    return found;
}

void EventLoop::run() noexcept {
    loia::Ring<Task> ready;
    for (;;) {
        Task inline_timer;
        {
            auto state = state_.lock();
            for (;;) {
                if (!state->queue.empty()) {
                    loia::swap(ready, state->queue);
                }
                if (!state->timers.empty()) {
                    const auto now = loia::SteadyClock::now();
                    while (!state->timers.empty() && state->timers[0].deadline <= now) {
                        if (ready.empty()) {
                            inline_timer = loia::move(state->timers[0].fn);
                            remove_timer_at(state->timers, 0);
                            break;
                        }
                        if (!ready.try_reserve(ready.size() + 1)) {
                            break;
                        }
                        loia::ignore = ready.try_push_back(loia::move(state->timers[0].fn));
                        remove_timer_at(state->timers, 0);
                    }
                }
                if (inline_timer || !ready.empty()) break;
                if (state->timers.empty() && state->work_count == 0) {
                    return;
                }
                state->waiting = true;
                if (state->timers.empty()) {
                    cv_.wait(state, [](const State &s) { return !s.queue.empty() || !s.timers.empty() || s.work_count == 0; });
                } else {
                    const auto deadline = state->timers[0].deadline;
                    const u64 head_id = state->timers[0].id;
                    loia::ignore = cv_.wait_until(state, deadline, [head_id](const State &s) {
                        if (!s.queue.empty() || s.timers.empty()) return true;
                        return s.timers[0].id != head_id;
                    });
                }
                state->waiting = false;
            }
        }
        if (inline_timer) {
            inline_timer();
        }
        while (!ready.empty()) {
            Task fn = loia::move(ready.front());
            ready.pop_front();
            if (fn) fn();
        }
    }
}

} // namespace music
