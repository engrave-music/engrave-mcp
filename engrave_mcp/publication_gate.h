#pragma once

#include <loia/atomic.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/sync.h>

#include "json.h"
#include "types.h"
#include "unique_fn.h"

namespace music {

// Decouples stdout wire serialization, short-lived task/publication state, and
// lock-free staging cleanup counters under an acyclic lock order:
//   stdout_mutex -> state -> RequestExecution::response.
// state is never held across disk flush, stdout writes, or sleeps.
struct PublicationGateState {
    // Requests running on the owner thread or the audio lane. An audio export
    // counts once, from its owner-thread setup until its lane task ends.
    usize active_tasks = 0;
    // Exports committed from begin_publication() until their report finishes.
    usize active_publications = 0;
    // Threads currently inside write_report_bytes().
    usize active_stdout_writes = 0;
    bool exit74_claimed = false;
};

struct PublicationGate {
    using State = PublicationGateState;

    loia::Mutex<void> stdout_mutex;
    loia::Mutex<State> state;
    loia::CondVar state_cv;
    loia::Atomic<bool> closing{false};
    loia::Atomic<usize> cleanup_failures{0};

    inline void mark_closing() noexcept {
        {
            auto guard = state.lock();
            closing.store(true, loia::MemoryOrder::Release);
        }
        state_cv.notify_all();
    }

    inline void notify_state_change() noexcept {
        { auto guard = state.lock(); }
        state_cv.notify_all();
    }
};

inline PublicationGate publication_gate;

// Releases an admitted publication token when the export's publication and
// synchronous report delivery finish or unwind.
struct PublicationScope {
    PublicationScope() noexcept = default;

    inline ~PublicationScope() noexcept { release(); }

    PublicationScope(const PublicationScope &) = delete;
    PublicationScope &operator=(const PublicationScope &) = delete;

    inline void adopt() noexcept { active_ = true; }

    inline bool active() const noexcept { return active_; }

    inline void release() noexcept {
        if (!active_) return;
        active_ = false;
        {
            auto guard = publication_gate.state.lock();
            --guard->active_publications;
        }
        publication_gate.state_cv.notify_all();
    }

private:
    bool active_ = false;
};

enum class ExecutionState : i32 {
    QUEUED = 0,
    EXECUTING = 1,
    CANCELLED_QUEUED = 2,
    FINISHED = 3,
    PUBLISHING = 4,
    WATCHDOG_TERMINATING = 5,
};

struct RequestResponseState {
    bool report_sent = false;
    bool cancel_before_publication = false;
};

struct PublishedReport {
    enum class Kind { SUCCESS, ERROR, UNAVAILABLE };

    Kind kind = Kind::UNAVAILABLE;
    loia::StrView error_code;
    loia::StrView error_message;
    loia::Span<const loia::String> published_artifacts;
};

struct RequestExecution {
    using ResponseState = RequestResponseState;

    loia::Atomic<ExecutionState> state{ExecutionState::QUEUED};
    UniqueFn<bool(const Json &, usize) noexcept> prepare_report;
    UniqueFn<const char *(const PublishedReport &) noexcept> report;
    UniqueFn<void(const char *)> abort_transport;
    mutable loia::Mutex<ResponseState> response;

    inline void mark_report_sent() {
        auto guard = response.lock();
        guard->report_sent = true;
    }

    inline bool was_reported() const {
        auto guard = response.lock();
        return guard->report_sent;
    }
};

} // namespace music
