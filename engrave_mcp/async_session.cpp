#include "async_session.h"

#include <cstdlib>
#include <new>
#include <stdexcept>

#include <asio/associated_cancellation_slot.hpp>
#include <asio/associated_executor.hpp>
#include <asio/async_result.hpp>
#include <asio/executor_work_guard.hpp>
#include <asio/io_context.hpp>
#include <asio/post.hpp>
#include <asio/this_coro.hpp>
#include <asio/use_awaitable.hpp>
#include <engrave/fs.h>
#include <loia/algo.h>
#include <loia/arc.h>
#include <loia/atomic.h>
#include <loia/box.h>
#include <loia/charconv.h>
#include <loia/expected.h>
#include <loia/fmt.h>
#include <loia/io.h>
#include <loia/optional.h>
#include <loia/ring.h>
#include <loia/string.h>
#include <loia/sync.h>
#include <loia/thread.h>
#include <loia/time.h>
#include <loia/utility.h>
#include <loia/vec.h>

#include "api_output.h"
#include "export_timing.h"
#include "host_api.h"
#include "json_enum.h"
#include "publication_gate.h"
#include "registry.h"
#include "test_hooks.h"
#include "unique_fn.h"

namespace music {

namespace {
using namespace api;

std::exception_ptr aborted() { return std::make_exception_ptr(asio::system_error(asio::error::operation_aborted)); }

bool is_cancelled(const HostError &error) noexcept { return error.code == HostErrorCode::CANCELLED; }

struct FatalReportFailure {
    const char *reason = nullptr;
};

// One-shot test hook: if the env var names an existing file, remove it and return true.
bool consume_test_trigger(loia::StrView env_name) {
    const auto value = test_env(env_name);
    if (!value || value->empty()) return false;
    if (!engrave::fs::exists(*value)) return false;
    loia::ignore = engrave::fs::remove(*value);
    return true;
}

[[noreturn]] void fatal_audio_post_failure(RequestExecution *execution, const char *reason) noexcept {
    if (execution && execution->abort_transport) execution->abort_transport(reason);
    try {
        loia::eprintln("mcp transport terminal: {}; exit 74", reason ? reason : "unknown");
    } catch (...) {}
    std::_Exit(74);
}

// Commits an export to publication: excludes the watchdog's exit 70,
// cancellation, and a deadline expiring while waiting for the gate. On
// COMMITTED, `publication` owns an active_publications token until the report
// finishes, with no mutex held across disk publication.
PublicationAdmission begin_publication(RequestExecution *execution, PublicationScope &publication, loia::TimePoint deadline,
                                       FnRef<bool()> cancelled, FnRef<bool()> deadline_expired) {
    if (!execution) {
        if (cancelled()) return PublicationAdmission::CANCELLED;
        if (deadline_expired()) return PublicationAdmission::DEADLINE_EXCEEDED;
        return PublicationAdmission::COMMITTED;
    }
    auto check_rejected = [&]() -> loia::Optional<PublicationAdmission> {
        if (publication_gate.closing.load(loia::MemoryOrder::Acquire)) return PublicationAdmission::CANCELLED;
        auto response = execution->response.lock();
        if (response->cancel_before_publication || cancelled()) return PublicationAdmission::CANCELLED;
        if (deadline_expired()) return PublicationAdmission::DEADLINE_EXCEEDED;
        if (execution->state.load(loia::MemoryOrder::Acquire) != ExecutionState::EXECUTING) return PublicationAdmission::CANCELLED;
        return loia::nullopt;
    };

    auto state = publication_gate.state.lock();
    if (auto rejected = check_rejected()) return *rejected;

    bool logged_waiting = false;
    while (state->active_publications > 0 || state->active_stdout_writes > 0) {
        if (!logged_waiting) {
            logged_waiting = true;
            test_marker("PUBLICATION_LOCK_WAITING");
        }
        const auto wake = [&](const PublicationGate::State &s) {
            return publication_gate.closing.load(loia::MemoryOrder::Acquire) ||
                   (s.active_publications == 0 && s.active_stdout_writes == 0) || check_rejected().has_value();
        };
        if (publication_gate.state_cv.wait_until(state, deadline, wake)) {
            if (auto rejected = check_rejected()) return *rejected;
        } else {
            if (auto rejected = check_rejected()) return *rejected;
            return PublicationAdmission::DEADLINE_EXCEEDED;
        }
    }

    if (publication_gate.closing.load(loia::MemoryOrder::Acquire)) return PublicationAdmission::CANCELLED;
    {
        auto response = execution->response.lock();
        if (response->cancel_before_publication || cancelled()) return PublicationAdmission::CANCELLED;
        if (deadline_expired()) return PublicationAdmission::DEADLINE_EXCEEDED;
        auto running = ExecutionState::EXECUTING;
        if (!execution->state.compare_exchange_strong(running, ExecutionState::PUBLISHING, loia::MemoryOrder::AcqRel)) {
            return PublicationAdmission::CANCELLED;
        }
    }
    ++state->active_publications;
    publication.adopt();
    return PublicationAdmission::COMMITTED;
}
} // namespace

struct AsyncSession::Impl {
    // One audio export from admission to completion. The session thread owns
    // its queue position; the owner thread, then the audio lane, run it.
    struct AudioRun {
        ExportRequest request;
        loia::Arc<loia::Atomic<bool>> cancel;
        loia::TimePoint submitted;
        loia::Arc<ExportTiming> timing;
        loia::Optional<loia::Arc<RequestExecution>> execution;
        loia::Arc<RequestExecution> state; // execution, or a private state without one
        UniqueFn<void(std::exception_ptr, Json, bool)> complete;
        UniqueFn<void()> release_lane;
        // Session thread only: prevents double release when complete() falls back after a release_lane() post failure.
        bool lane_released = false;
        loia::Optional<PreparedAudioExport> prepared;
    };

    loia::Weak<Impl> self_;
    ExportLimits limits;
    asio::io_context owner_io{1};
    asio::executor_work_guard<asio::io_context::executor_type> owner_work{asio::make_work_guard(owner_io)};
    // The audio lane runs prepared audio renders one at a time. Only the owner
    // thread posts to it, starts it and joins it, before destroying the Engine.
    asio::io_context audio_io{1};
    asio::executor_work_guard<asio::io_context::executor_type> audio_work{asio::make_work_guard(audio_io)};
    loia::Optional<loia::Box<HostApi>> host;
    loia::Thread audio_thread;
    loia::Thread owner_thread;
    loia::ThreadId session_thread = loia::this_thread::id();
    usize owner_pending = 0;
    bool closing = false;
    // Session thread: set from an audio export's dispatch to the owner until
    // its PreparedAudio is destroyed. Queued audio exports never wait on owner_io.
    bool audio_busy = false;
    loia::Ring<loia::Arc<AudioRun>> audio_queue;
    loia::Atomic<bool> stopping{false};
    loia::Atomic<bool> test_owner_busy{false};

    Impl(loia::Weak<Impl> self, engrave::EngineOptions options) : self_(loia::move(self)) {
        if (const auto bytes = test_env("ENGRAVE_MCP_TEST_OUTPUT_BYTES")) {
            if (const auto parsed = loia::from_chars<u64>(*bytes)) limits.output_bytes = *parsed;
        }
        if (const auto deadline_ms = test_env("ENGRAVE_MCP_TEST_DEADLINE_MS")) {
            if (const auto parsed = loia::from_chars<i64>(*deadline_ms)) limits.deadline = loia::Duration::ms(*parsed);
        }
        validate_registry();

        struct InitState {
            bool done = false;
            std::exception_ptr error;
        };

        struct InitSync {
            loia::Mutex<InitState> state;
            loia::CondVar cv;
        };

        auto init = loia::make_arc<InitSync>();
        auto signal_init = [init](std::exception_ptr err) noexcept {
            {
                auto state = init->state.lock();
                state->error = err;
                state->done = true;
            }
            init->cv.notify_one();
        };
        owner_thread = loia::Thread([this, options = loia::move(options), signal_init = loia::move(signal_init)]() mutable {
            try {
                auto created = HostApi::create(options, limits);
                if (!created) {
                    throw std::runtime_error(loia::format("{}: {}", json_enum_name(created.error().code), created.error().message).c_str());
                }
                host = loia::move(*created);
                audio_thread = loia::Thread([this] { audio_io.run(); });
                signal_init(nullptr);
            } catch (...) {
                audio_work.reset();
                if (audio_thread.joinable()) audio_thread.join();
                host.reset();
                signal_init(std::current_exception());
                return;
            }
            owner_io.run();
            // Only owner handlers post to the lane, so it now drains and stops:
            // every PreparedAudio is destroyed before the Engine.
            audio_work.reset();
            audio_thread.join();
            host.reset(); // Engine and documents always die on their owner thread.
        });
        std::exception_ptr init_error;
        {
            auto state = init->state.lock();
            init->cv.wait(state, [](const InitState &s) { return s.done; });
            init_error = state->error;
        }
        if (init_error) std::rethrow_exception(init_error);
    }

    Impl(const Impl &) = delete;
    Impl &operator=(const Impl &) = delete;

    ~Impl() {
        shutdown();
        if (owner_thread.joinable()) owner_thread.join();
    }

    loia::Arc<Impl> arc_from_this() const noexcept { return self_.upgrade().value(); }

    static void erase_audio_run(loia::Ring<loia::Arc<AudioRun>> &queue, const loia::Arc<AudioRun> &target) noexcept {
        const usize n = queue.size();
        for (usize i = 0; i < n; ++i) {
            auto item = loia::move(queue.front());
            queue.pop_front();
            if (item != target) queue.push_back(loia::move(item));
        }
    }

    void shutdown() noexcept {
        if (closing) return;
        closing = true;
        stopping.store(true, loia::MemoryOrder::Release);
        publication_gate.notify_state_change();
        auto queued = loia::move(audio_queue);
        audio_queue.clear();
        for (const auto &run : queued) abort_queued(*run);
        owner_work.reset();
    }

    bool audio_cancelled(const AudioRun &run) const noexcept {
        return run.cancel->load(loia::MemoryOrder::Acquire) || stopping.load(loia::MemoryOrder::Acquire) ||
               publication_gate.closing.load(loia::MemoryOrder::Acquire);
    }

    // Session thread.
    static void abort_queued(AudioRun &run) noexcept {
        auto queued = ExecutionState::QUEUED;
        if (!run.state->state.compare_exchange_strong(queued, ExecutionState::CANCELLED_QUEUED)) return;
        try {
            run.complete(aborted(), Json{}, false);
        } catch (...) {
            fatal_audio_post_failure(run.execution ? run.execution->get() : nullptr, "audio queued abort completion post failed");
        }
    }

    // Session thread: hands the next queued audio export to the owner.
    void start_audio() noexcept {
        while (!audio_busy && !audio_queue.empty()) {
            auto run = loia::move(audio_queue.front());
            audio_queue.pop_front();
            if (closing || publication_gate.closing.load(loia::MemoryOrder::Acquire)) {
                abort_queued(*run);
                continue;
            }
            try {
                asio::post(owner_io, [this, run] { prepare_audio(run); });
            } catch (...) {
                auto queued = ExecutionState::QUEUED;
                if (run->state->state.compare_exchange_strong(queued, ExecutionState::CANCELLED_QUEUED)) {
                    try {
                        run->complete(std::current_exception(), Json{}, false);
                    } catch (...) {
                        fatal_audio_post_failure(run->execution ? run->execution->get() : nullptr,
                                                 "audio dispatch failure completion post failed");
                    }
                }
                continue;
            }
            audio_busy = true;
            test_marker("OWNER_ENQUEUED");
        }
    }

    // Session thread.
    void release_audio_lane() noexcept {
        audio_busy = false;
        start_audio();
    }

    // Ends an audio export's active task on the thread that ran it last. Any
    // PreparedAudio is already destroyed, so the lane may be reused.
    static void finish_audio_task(AudioRun &run, std::exception_ptr error, Json payload) noexcept {
        {
            auto gate = publication_gate.state.lock();
            --gate->active_tasks;
            run.state->state.store(ExecutionState::FINISHED, loia::MemoryOrder::Release);
        }
        publication_gate.state_cv.notify_all();
        bool release_posted = false;
        try {
            run.release_lane();
            release_posted = true;
        } catch (...) {
            // Fall back to releasing the lane inside complete() on the session thread.
        }
        try {
            run.complete(error, loia::move(payload), !release_posted);
        } catch (...) {
            fatal_audio_post_failure(run.execution ? run.execution->get() : nullptr, "audio lane completion post failed");
        }
    }

    // Owner thread: setup, the only part of an audio export that reads the Document.
    void prepare_audio(const loia::Arc<AudioRun> &run) noexcept {
        auto queued = ExecutionState::QUEUED;
        enum class PrepareGate { PROCEED, DROPPED_CLOSING, ALREADY_CANCELLED };
        PrepareGate gate = PrepareGate::PROCEED;
        bool need_complete = false;
        {
            auto gate_state = publication_gate.state.lock();
            if (publication_gate.closing.load(loia::MemoryOrder::Acquire)) {
                gate = PrepareGate::DROPPED_CLOSING;
                need_complete = run->state->state.compare_exchange_strong(queued, ExecutionState::CANCELLED_QUEUED);
            } else if (!run->state->state.compare_exchange_strong(queued, ExecutionState::EXECUTING)) {
                gate = PrepareGate::ALREADY_CANCELLED;
            } else {
                ++gate_state->active_tasks;
            }
        }
        if (gate == PrepareGate::DROPPED_CLOSING) {
            test_marker("OWNER_DROPPED_CLOSING");
            bool release_posted = false;
            try {
                run->release_lane();
                release_posted = true;
            } catch (...) {}
            if (need_complete) {
                try {
                    run->complete(aborted(), Json{}, !release_posted);
                } catch (...) {}
            }
            return;
        }
        if (gate == PrepareGate::ALREADY_CANCELLED) {
            // Cancelled while queued on owner_io; the session already completed it.
            try {
                run->release_lane();
            } catch (...) {
                fatal_audio_post_failure(run->execution ? run->execution->get() : nullptr, "audio lane release post failed");
            }
            return;
        }
        std::exception_ptr error;
        Json payload{};
        try {
            run->timing->add("owner_dispatch", run->submitted);
            if (stopping.load(loia::MemoryOrder::Acquire)) throw asio::system_error(asio::error::operation_aborted);
            auto runtime = (*host)->runtime_options();
            if (!runtime) {
                payload = error_envelope(runtime.error());
            } else {
                auto cancelled = [&] { return audio_cancelled(*run); };
                auto result = (*host)->with_document(
                    run->request.document, run->request.expected_revision, [&](engrave::Document &document) -> Result<void> {
                        auto prepared =
                            prepare_audio_export(document, run->request, limits, cancelled, run->submitted, *run->timing, *runtime);
                        if (!prepared) return loia::Unexpected(loia::move(prepared.error()));
                        run->prepared.emplace(loia::move(*prepared));
                        return {};
                    });
                if (!result) {
                    if (is_cancelled(result.error())) throw asio::system_error(asio::error::operation_aborted);
                    payload = error_envelope(result.error());
                }
            }
        } catch (...) {
            error = std::current_exception();
        }
        if (run->prepared) {
            try {
                // The active task carries over: active_tasks and EXECUTING stay
                // set until the lane finishes, for exit 74 and the watchdog.
                asio::post(audio_io, [this, run] { finish_audio(run); });
                return;
            } catch (...) {
                run->prepared.reset();
                error = std::current_exception();
            }
        }
        finish_audio_task(*run, error, loia::move(payload));
    }

    // Audio lane: renders into staging, then publishes and reports.
    void finish_audio(const loia::Arc<AudioRun> &run) noexcept {
        std::exception_ptr error;
        Json payload{};
        const char *fatal_report_failure = nullptr;
        loia::Vec<loia::String> visible_paths;
        PublicationScope publication;
        auto *execution = run->execution ? run->execution->get() : nullptr;
        const auto deadline = run->submitted + limits.deadline;
        try {
            auto prepared = loia::move(*run->prepared);
            run->prepared.reset();
            auto cancelled = [&] { return audio_cancelled(*run); };
            auto output = finish_audio_export(
                loia::move(prepared), cancelled, *run->timing,
                [&](FnRef<bool()> deadline_expired) {
                    return begin_publication(execution, publication, deadline, cancelled, deadline_expired);
                },
                &visible_paths);
            if (!output) {
                if (is_cancelled(output.error())) throw asio::system_error(asio::error::operation_aborted);
                if (output.error().published_artifacts.empty()) output.error().published_artifacts = loia::move(visible_paths);
                payload = error_envelope(output.error());
            } else {
                payload = loia::move(*output);
            }
            if (publication.active() && execution && execution->report) {
                fatal_report_failure = execution->report(loia::move(payload));
                if (!fatal_report_failure) {
                    execution->mark_report_sent();
                    payload = Json{};
                }
            }
        } catch (...) {
            error = std::current_exception();
        }
        if (error && publication.active() && execution && execution->state.load() == ExecutionState::PUBLISHING && execution->report) {
            fatal_report_failure = execution->report(Json{}); // terminal: trustworthy report unavailable
        }
        run->prepared.reset();
        publication.release();
        if (fatal_report_failure) {
            {
                auto gate = publication_gate.state.lock();
                --gate->active_tasks;
                run->state->state.store(ExecutionState::FINISHED, loia::MemoryOrder::Release);
            }
            publication_gate.state_cv.notify_all();
            if (execution && execution->abort_transport) execution->abort_transport(fatal_report_failure);
            std::_Exit(74);
        }
        finish_audio_task(*run, error, loia::move(payload));
    }

    // Session thread, before an export or tool call joins the owner queue: a closing
    // session aborts the call, and a full queue answers with a ResourceLimit envelope.
    loia::Optional<Json> admit() {
        if (closing) throw asio::system_error(asio::error::operation_aborted);
        if (publication_gate.closing.load(loia::MemoryOrder::Acquire)) {
            test_marker("ADMISSION_REFUSED_CLOSING");
            throw asio::system_error(asio::error::operation_aborted);
        }
        if (owner_pending >= owner_queue_limit) {
            return error_envelope(HostError{.code = HostErrorCode::RESOURCE_LIMIT,
                                            .message = loia::format("Engine queue full (limit {})", owner_queue_limit)});
        }
        return loia::nullopt;
    }

    // While the lane is busy the export waits in audio_queue, so cancelling it
    // never touches the owner or the lane.
    asio::awaitable<Json> audio_export(ExportRequest request, loia::Arc<loia::Atomic<bool>> request_cancel, loia::TimePoint submitted,
                                       loia::Arc<ExportTiming> timing, loia::Optional<loia::Arc<RequestExecution>> execution) {
        if (auto refused = admit()) co_return loia::move(*refused);
        auto state = execution ? *execution : loia::make_arc<RequestExecution>();
        auto run = loia::make_arc<AudioRun>(AudioRun{
            .request = loia::move(request),
            .cancel = loia::move(request_cancel),
            .submitted = submitted,
            .timing = loia::move(timing),
            .execution = loia::move(execution),
            .state = loia::move(state),
        });
        auto self = arc_from_this();
        auto token = asio::use_awaitable;
        co_return co_await asio::async_initiate<decltype(token), void(std::exception_ptr, Json)>(
            [self, run](auto handler) mutable {
                auto executor = asio::get_associated_executor(handler);
                auto guard = loia::make_arc<decltype(asio::make_work_guard(executor))>(asio::make_work_guard(executor));
                auto slot = asio::get_associated_cancellation_slot(handler);
                auto completion_handler = loia::make_arc<decltype(handler)>(loia::move(handler));
                // Weak: the owner or lane thread may drop the last AudioRun, and
                // ~Impl must never run there (it joins those threads).
                const loia::Weak<Impl> weak = self;
                const loia::Weak<AudioRun> weak_run = run;
                run->complete = [weak, weak_run, executor, guard, slot, completion_handler](std::exception_ptr error, Json result,
                                                                                            bool release_fallback) mutable {
                    if (consume_test_trigger("ENGRAVE_MCP_TEST_FAIL_AUDIO_COMPLETE_POST")) throw std::bad_alloc();
                    asio::post(executor, [weak, weak_run, guard, slot, completion_handler, error, release_fallback,
                                          result = loia::move(result)]() mutable {
                        if (const auto session = weak.upgrade()) {
                            if (release_fallback) {
                                if (const auto locked_run = weak_run.upgrade(); !locked_run || !(*locked_run)->lane_released) {
                                    if (locked_run) (*locked_run)->lane_released = true;
                                    (*session)->release_audio_lane();
                                }
                            }
                            if (slot.is_connected()) slot.clear();
                            --(*session)->owner_pending;
                        } else if (slot.is_connected()) {
                            slot.clear();
                        }
                        (*completion_handler)(error, loia::move(result));
                    });
                };
                // Posted before the completion, so the lane is free when it resumes.
                run->release_lane = [weak, weak_run, executor] {
                    if (consume_test_trigger("ENGRAVE_MCP_TEST_FAIL_AUDIO_RELEASE_POST")) throw std::bad_alloc();
                    asio::post(executor, [weak, weak_run] {
                        if (const auto session = weak.upgrade()) {
                            if (const auto locked_run = weak_run.upgrade()) {
                                if ((*locked_run)->lane_released) return;
                                (*locked_run)->lane_released = true;
                            }
                            (*session)->release_audio_lane();
                        }
                    });
                };
                struct AudioEnqueueGuard {
                    loia::Arc<Impl> &self;
                    loia::Arc<AudioRun> &run;
                    decltype(slot) &cancel_slot;
                    bool queued = false;
                    bool slot_assigned = false;
                    bool committed = false;

                    ~AudioEnqueueGuard() noexcept {
                        if (!committed) {
                            if (slot_assigned && cancel_slot.is_connected()) cancel_slot.clear();
                            if (queued) erase_audio_run(self->audio_queue, run);
                        }
                    }
                } enqueue_guard{self, run, slot};
                self->audio_queue.push_back(run);
                enqueue_guard.queued = true;
                if (slot.is_connected()) {
                    slot.assign([self, run](asio::cancellation_type type) {
                        if (type == asio::cancellation_type::none) return;
                        run->cancel->store(true, loia::MemoryOrder::Release);
                        auto state = ExecutionState::QUEUED;
                        if (!run->state->state.compare_exchange_strong(state, ExecutionState::CANCELLED_QUEUED)) return;
                        // Still in audio_queue, or queued on owner_io where
                        // prepare_audio observes the cancellation and frees the lane.
                        erase_audio_run(self->audio_queue, run);
                        try {
                            run->complete(aborted(), Json{}, false);
                        } catch (...) {
                            fatal_audio_post_failure(run->execution ? run->execution->get() : nullptr,
                                                     "audio queued cancel completion post failed");
                        }
                    });
                    enqueue_guard.slot_assigned = true;
                }
                ++self->owner_pending;
                enqueue_guard.committed = true;
                if (self->audio_busy) test_marker("AUDIO_LANE_QUEUED");
                self->start_audio();
            },
            token);
    }

    // Keeps catch (...) limited to std::current_exception() (reporting and
    // rethrow run outside catch$) so Win64 ASan unwinds cleanly alongside
    // -mllvm -asan-stack-dynamic-alloca=0.
    [[gnu::noinline]] Json run_live_export(const ExportRequest &request, const loia::Arc<loia::Atomic<bool>> &request_cancel,
                                           const loia::Arc<ExportTiming> &timing, loia::TimePoint submitted,
                                           const loia::Optional<loia::Arc<RequestExecution>> &execution) {
        timing->add("owner_dispatch", submitted);
        Json payload;
        loia::Vec<loia::String> visible_paths;
        PublicationScope publication;
        auto *exec_ptr = execution ? execution->get() : nullptr;
        const auto deadline = submitted + limits.deadline;
        auto runtime = (*host)->runtime_options();
        if (!runtime) return error_envelope(runtime.error());
        std::exception_ptr caught;
        const char *fatal_failure = nullptr;
        bool cancelled_result = false;
        try {
            auto result =
                (*host)->with_document(request.document, request.expected_revision, [&](engrave::Document &document) -> Result<void> {
                    auto cancelled = [&] {
                        return request_cancel->load(loia::MemoryOrder::Acquire) || stopping.load(loia::MemoryOrder::Acquire) ||
                               publication_gate.closing.load(loia::MemoryOrder::Acquire);
                    };
                    auto output = live_export(
                        document, request, limits, cancelled, submitted, *timing, *runtime,
                        [&](FnRef<bool()> deadline_expired) {
                            return begin_publication(exec_ptr, publication, deadline, cancelled, deadline_expired);
                        },
                        &visible_paths);
                    if (!visible_paths.empty() && has_test_env("ENGRAVE_MCP_TEST_THROW_DOCUMENT_CALLBACK")) {
                        throw 42; // exercise the non-standard exception boundary too
                    }
                    if (!output) return loia::Unexpected(loia::move(output.error()));
                    payload = loia::move(*output);
                    return {};
                });
            if (!result) {
                if (is_cancelled(result.error())) {
                    cancelled_result = true;
                } else {
                    if (result.error().published_artifacts.empty()) result.error().published_artifacts = loia::move(visible_paths);
                    payload = error_envelope(result.error());
                }
            }
            if (!cancelled_result && publication.active() && exec_ptr && exec_ptr->report) {
                if (const char *failure = exec_ptr->report(loia::move(payload))) {
                    fatal_failure = failure;
                } else {
                    exec_ptr->mark_report_sent();
                    return Json{};
                }
            }
        } catch (...) {
            caught = std::current_exception();
        }
        if ((caught || cancelled_result) && publication.active() && exec_ptr && exec_ptr->state.load() == ExecutionState::PUBLISHING &&
            exec_ptr->report) {
            fatal_failure = exec_ptr->report(Json{});
        }
        if (fatal_failure) throw FatalReportFailure{fatal_failure};
        if (caught) std::rethrow_exception(caught);
        if (cancelled_result) throw asio::system_error(asio::error::operation_aborted);
        return payload;
    }

    template <class Function>
    asio::awaitable<Json> dispatch(Function function, loia::Optional<loia::Arc<loia::Atomic<bool>>> running_cancel = {},
                                   bool preserve_completed = false, loia::Optional<loia::Arc<RequestExecution>> execution = {}) {
        if (auto refused = admit()) co_return loia::move(*refused);
        auto self = arc_from_this();
        auto token = asio::use_awaitable;
        co_return co_await asio::async_initiate<decltype(token), void(std::exception_ptr, Json)>(
            [self, function = loia::move(function), running_cancel, preserve_completed, execution](auto handler) mutable {
                auto executor = asio::get_associated_executor(handler);
                auto work = asio::make_work_guard(executor);
                auto slot = asio::get_associated_cancellation_slot(handler);
                // Each dispatch owns its cancellation, execution state and completion.
                // The session thread releases queued closures immediately; a stale
                // owner-queue entry can only observe Cancelled and return.
                auto state = execution ? *execution : loia::make_arc<RequestExecution>();
                auto task = loia::make_arc<loia::Optional<Function>>(loia::move(function));
                auto completion_handler = loia::make_arc<decltype(handler)>(loia::move(handler));
                auto guard = loia::make_arc<decltype(work)>(loia::move(work));
                auto complete = [self, executor, guard, slot, completion_handler, running_cancel,
                                 preserve_completed](std::exception_ptr error, Json result) mutable {
                    asio::post(executor, [self, guard, slot, completion_handler, error, running_cancel, preserve_completed,
                                          result = loia::move(result)]() mutable {
                        if (!preserve_completed && !error && running_cancel && (*running_cancel)->load(loia::MemoryOrder::Acquire)) {
                            error = aborted();
                        }
                        if (slot.is_connected()) slot.clear();
                        --self->owner_pending;
                        (*completion_handler)(error, loia::move(result));
                    });
                };
                if (slot.is_connected()) {
                    slot.assign([state, task, complete, running_cancel](asio::cancellation_type type) mutable {
                        if (type == asio::cancellation_type::none) return;
                        if (running_cancel) (*running_cancel)->store(true, loia::MemoryOrder::Release);
                        auto queued = ExecutionState::QUEUED;
                        if (state->state.compare_exchange_strong(queued, ExecutionState::CANCELLED_QUEUED)) {
                            task->reset();
                            complete(aborted(), Json{});
                        }
                    });
                }
                ++self->owner_pending;
                struct PostGuard {
                    loia::Arc<Impl> &self;
                    decltype(slot) &cancel_slot;
                    bool committed = false;

                    ~PostGuard() noexcept {
                        if (!committed) {
                            --self->owner_pending;
                            if (cancel_slot.is_connected()) cancel_slot.clear();
                        }
                    }
                } post_guard{self, slot};
                asio::post(self->owner_io, [self, task, complete, state, running_cancel, preserve_completed]() mutable {
                    auto queued = ExecutionState::QUEUED;
                    bool dropped_closing = false;
                    bool need_complete = false;
                    bool proceed = false;
                    {
                        auto gate = publication_gate.state.lock();
                        if (publication_gate.closing.load(loia::MemoryOrder::Acquire)) {
                            dropped_closing = true;
                            need_complete = state->state.compare_exchange_strong(queued, ExecutionState::CANCELLED_QUEUED);
                        } else if (state->state.compare_exchange_strong(queued, ExecutionState::EXECUTING)) {
                            ++gate->active_tasks;
                            proceed = true;
                        }
                    }
                    if (dropped_closing) {
                        test_marker("OWNER_DROPPED_CLOSING");
                        if (need_complete) {
                            task->reset();
                            complete(aborted(), Json{});
                        }
                        return;
                    }
                    if (!proceed) return;
                    std::exception_ptr error;
                    Json result{};
                    const char *fatal_report_failure = nullptr;
                    try {
                        if (self->stopping.load(loia::MemoryOrder::Acquire)) throw asio::system_error(asio::error::operation_aborted);
                        result = (**task)();
                        if (!preserve_completed && running_cancel && (*running_cancel)->load(loia::MemoryOrder::Acquire)) {
                            throw asio::system_error(asio::error::operation_aborted);
                        }
                    } catch (const FatalReportFailure &fatal) {
                        fatal_report_failure = fatal.reason;
                    } catch (...) {
                        error = std::current_exception();
                    }
                    task->reset();

                    {
                        auto gate = publication_gate.state.lock();
                        --gate->active_tasks;
                        state->state.store(ExecutionState::FINISHED, loia::MemoryOrder::Release);
                    }
                    publication_gate.state_cv.notify_all();
                    if (fatal_report_failure) {
                        if (state->abort_transport) state->abort_transport(fatal_report_failure);
                        std::_Exit(74);
                    }
                    complete(error, loia::move(result));
                });
                post_guard.committed = true;
                test_marker("OWNER_ENQUEUED");
            },
            token);
    }
};

AsyncSession::AsyncSession(engrave::EngineOptions options)
    : impl_(loia::make_arc_cyclic<Impl>([&](loia::Weak<Impl> self) { return Impl(loia::move(self), loia::move(options)); })) {}

AsyncSession::~AsyncSession() { shutdown(); }

void AsyncSession::shutdown() noexcept { impl_->shutdown(); }

asio::awaitable<Json> AsyncSession::call(loia::String name, Json arguments, loia::Optional<loia::Arc<RequestExecution>> execution) {
    auto self = impl_;
    if (loia::this_thread::id() != self->session_thread) throw std::logic_error("AsyncSession called from non-session thread");
    if (self->closing) throw asio::system_error(asio::error::operation_aborted);
    if (test_hooks_enabled()) {
        if (name == "test_owner_state") co_return json_obj({{"ok", true}, {"busy", self->test_owner_busy.load()}});
        if (name == "test_owner_sleep") {
            loia::String barrier;
            if (const auto *b = arguments["barrier"].try_string()) barrier = *b;
            i64 ms = 2000;
            if (const auto v = arguments["ms"].try_f64()) {
                ms = static_cast<i64>(loia::clamp(*v, 1.0, 60000.0));
            }
            co_return co_await self->dispatch([self, ms, barrier = loia::move(barrier)] {
                struct ClearBusy {
                    loia::Atomic<bool> &busy;
                    ~ClearBusy() { busy.store(false); }
                };
                self->test_owner_busy.store(true);
                const ClearBusy clear_busy{self->test_owner_busy};
                if (!barrier.empty()) {
                    const auto deadline = loia::SteadyClock::now() + loia::Duration::s(30);
                    while (!engrave::fs::exists(barrier)) {
                        if (self->stopping.load(loia::MemoryOrder::Acquire)) {
                            throw asio::system_error(asio::error::operation_aborted);
                        }
                        if (loia::SteadyClock::now() >= deadline) {
                            throw std::runtime_error("test owner barrier timed out");
                        }
                        loia::this_thread::sleep_for(loia::Duration::ms(1));
                    }
                    return json_obj({{"ok", true}, {"barrier", barrier}});
                }
                loia::this_thread::sleep_for(loia::Duration::ms(ms));
                return json_obj({{"ok", true}, {"slept_ms", ms}});
            });
        }
    }
    const auto *spec = find_tool(name);
    if (!spec) co_return error_envelope(HostError{.code = HostErrorCode::INVALID_ARGUMENT, .message = "Unknown tool"});
    const auto handler = spec->handler;
    const auto submitted = loia::SteadyClock::now();
    loia::Optional<loia::Arc<loia::Atomic<bool>>> request_cancel;
    if (spec->handler == HandlerId::EXPORT || spec->handler == HandlerId::EDIT || spec->handler == HandlerId::WRITE_PHRASE ||
        spec->handler == HandlerId::CHECKPOINT) {
        request_cancel = loia::make_arc<loia::Atomic<bool>>(false);
    }
    if (spec->handler == HandlerId::EXPORT) {
        auto request = decode_export(arguments);
        if (!request) co_return error_envelope(request.error());
        auto timing = loia::make_arc<ExportTiming>("live", request->destination.path);
        auto cancel = *request_cancel;
        Json payload;
        if (request->kind == ExportKind::AUDIO) {
            payload = co_await self->audio_export(loia::move(*request), loia::move(cancel), submitted, timing, execution);
        } else {
            payload = co_await self->dispatch([self, request = *request, cancel = loia::move(cancel), timing, submitted,
                                               execution] { return self->run_live_export(request, cancel, timing, submitted, execution); },
                                              request_cancel, true, execution);
        }
        if (execution && (*execution)->was_reported() && has_test_env("ENGRAVE_MCP_TEST_THROW_AFTER_REPORT")) {
            throw std::runtime_error("Injected post-report completion failure");
        }
        timing->finish();
        co_return payload;
    }
    co_return co_await self->dispatch(
        [self, handler, request_cancel, arguments = loia::move(arguments)] {
            auto result = (*self->host)->call(handler, arguments, request_cancel ? request_cancel->get() : nullptr);
            if (request_cancel && result["error"]["code"].str_or() == json_enum_name(HostErrorCode::CANCELLED)) {
                throw asio::system_error(asio::error::operation_aborted);
            }
            return result;
        },
        request_cancel, true);
}
} // namespace music
