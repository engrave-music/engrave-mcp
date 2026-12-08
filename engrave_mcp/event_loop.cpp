#include "event_loop.h"

#include <exception>

namespace music {

void SerialQueue::post(Task fn) {
    bool notify = false;
    {
        auto state = state_.lock();
        state->queue.push_back(loia::move(fn));
        notify = state->waiting;
    }
    if (notify) cv_.notify_one();
}

void SerialQueue::close() noexcept {
    bool notify = false;
    {
        auto state = state_.lock();
        state->closed = true;
        notify = state->waiting;
    }
    if (notify) cv_.notify_one();
}

void SerialQueue::run() {
    loia::Ring<Task> batch;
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
            Task fn = loia::move(batch.front());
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
    bool notify = false;
    {
        auto state = state_.lock();
        if (state->work_count > 0) --state->work_count;
        notify = state->waiting && state->work_count == 0 && state->queue.empty() && state->timers.empty();
    }
    if (notify) cv_.notify_one();
}

void EventLoop::post(Task fn) {
    bool notify = false;
    {
        auto state = state_.lock();
        state->queue.push_back(loia::move(fn));
        notify = state->waiting;
    }
    if (notify) cv_.notify_one();
}

EventLoop::TimerId EventLoop::schedule_after(loia::Duration delay, Task fn) {
    const auto now = loia::SteadyClock::now();
    const auto deadline = delay.as_ns() > 0 ? now + delay : now;
    TimerId id{};
    bool notify = false;
    {
        auto state = state_.lock();
        const u64 assigned = state->next_timer_id++;
        const bool was_empty = state->timers.empty();
        state->timers.push_back(TimerEntry{.deadline = deadline, .id = assigned, .fn = loia::move(fn)});
        sift_up(state->timers, state->timers.size() - 1);
        id.value = assigned;
        notify = state->waiting && (was_empty || state->timers[0].id == assigned);
    }
    if (notify) cv_.notify_one();
    return id;
}

bool EventLoop::cancel_timer(TimerId id) noexcept {
    if (!id) return false;
    Task dropped;
    bool notify = false;
    bool found = false;
    {
        auto state = state_.lock();
        for (usize i = 0; i < state->timers.size(); ++i) {
            if (state->timers[i].id == id.value) {
                dropped = loia::move(state->timers[i].fn);
                remove_timer_at(state->timers, i);
                found = true;
                notify = state->waiting && (i == 0 || state->timers.empty());
                break;
            }
        }
    }
    if (notify) cv_.notify_one();
    // `dropped` is destroyed here, outside the mutex lock.
    return found;
}

void EventLoop::run(loia::FnRef<void(const char *)> on_error) {
    loia::Ring<Task> ready;
    for (;;) {
        {
            auto state = state_.lock();
            for (;;) {
                if (!state->queue.empty()) {
                    loia::swap(ready, state->queue);
                }
                if (!state->timers.empty()) {
                    const auto now = loia::SteadyClock::now();
                    while (!state->timers.empty() && state->timers[0].deadline <= now) {
                        ready.push_back(loia::move(state->timers[0].fn));
                        remove_timer_at(state->timers, 0);
                    }
                }
                if (!ready.empty()) break;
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
        while (!ready.empty()) {
            Task fn = loia::move(ready.front());
            ready.pop_front();
            if (!fn) continue;
            try {
                fn();
            } catch (const std::exception &e) {
                on_error(e.what());
            } catch (...) {
                on_error(nullptr);
            }
        }
    }
}

} // namespace music
