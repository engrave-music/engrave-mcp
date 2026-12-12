module;

#include <stdlib.h>

module engrave_mcp.host;

import engrave;
import engrave_mcp.json;
import engrave_mcp.registry;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.mem;
import loia.sys;
import loia.text;

namespace music {

namespace {
using namespace api;

bool is_cancelled(const HostError &error) noexcept { return error.code == HostErrorCode::CANCELLED; }

struct FatalReportFailure {
    const char *reason = nullptr;
};

using DispatchResult = loia::Expected<ToolCallOutcome, FatalReportFailure>;

// One-shot test hook: if the env var names an existing file, remove it and return true.
bool consume_test_trigger(loia::StrView env_name) {
    const auto value = test_env(env_name);
    if (!value || value->empty()) return false;
    if (!loia::fs::exists(*value)) return false;
    loia::ignore = loia::fs::remove(*value);
    return true;
}

[[noreturn]] void fatal_post_failure(RequestExecution *execution, const char *reason) noexcept {
    if (execution && execution->abort_transport) execution->abort_transport(reason);
    loia::eprintln("mcp transport terminal: {}; exit 74", reason ? reason : "unknown");
    _Exit(74);
}

// Commits an export to publication: excludes the watchdog's exit 70,
// cancellation, and a deadline expiring while waiting for the gate. On
// COMMITTED, `publication` owns an active_publications token until the report
// finishes, with no mutex held across disk publication.
PublicationAdmission begin_publication(RequestExecution *execution, PublicationScope &publication, loia::TimePoint deadline,
                                       FnRef<bool()> cancelled, FnRef<bool()> deadline_expired, const Json &success_payload,
                                       PublicationReportBounds bounds) {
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

    if (auto rejected = check_rejected()) return *rejected;
    if (execution->prepare_report && !execution->prepare_report(success_payload, bounds)) {
        return PublicationAdmission::PREPARE_FAILED;
    }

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
        UniqueFn<bool(ToolCallOutcome, bool) noexcept> complete;
        UniqueFn<bool() noexcept> release_lane;
        // Session thread only: prevents double release when complete() falls back after a release_lane() post failure.
        bool lane_released = false;
        loia::Optional<PreparedAudioExport> prepared;
    };

    loia::Weak<Impl> self_;
    ExportLimits limits;
    SerialQueue owner_queue;
    // The audio lane runs prepared audio renders one at a time. Only the owner
    // thread posts to it, starts it and joins it, before destroying the Engine.
    SerialQueue audio_lane;
    loia::Optional<loia::Box<HostApi>> host;
    loia::Thread audio_thread;
    loia::Thread owner_thread;
    loia::ThreadId session_thread = loia::this_thread::id();
    usize owner_pending = 0;
    bool closing = false;
    // Session thread: set from an audio export's dispatch to the owner until
    // its PreparedAudio is destroyed. Queued audio exports never wait on owner_queue.
    bool audio_busy = false;
    loia::Ring<loia::Arc<AudioRun>> audio_queue;
    loia::Atomic<bool> stopping{false};
    loia::Atomic<bool> test_owner_busy{false};

    explicit Impl(loia::Weak<Impl> self) noexcept : self_(loia::move(self)) {}

    loia::Expected<void, loia::String> init(engrave::EngineOptions options) {
        if (const auto bytes = test_env("ENGRAVE_MCP_TEST_OUTPUT_BYTES")) {
            if (const auto parsed = loia::from_chars<u64>(*bytes)) limits.output_bytes = *parsed;
        }
        if (const auto deadline_ms = test_env("ENGRAVE_MCP_TEST_DEADLINE_MS")) {
            if (const auto parsed = loia::from_chars<i64>(*deadline_ms)) limits.deadline = loia::Duration::ms(*parsed);
        }
        if (auto ok = validate_registry(); !ok) {
            return loia::err(loia::String(ok.error()));
        }

        struct InitState {
            bool done = false;
            loia::Optional<loia::String> error;
        };

        struct InitSync {
            loia::Mutex<InitState> state;
            loia::CondVar cv;
        };

        auto init_opt = loia::try_make_arc<InitSync>();
        if (!init_opt) return loia::err(loia::String("out of memory initializing session"));
        auto init_sync = loia::move(*init_opt);
        auto signal_init = [init_sync](loia::Optional<loia::String> err) noexcept {
            {
                auto state = init_sync->state.lock();
                state->error = loia::move(err);
                state->done = true;
            }
            init_sync->cv.notify_one();
        };
        auto spawned = loia::Thread::try_spawn([this, options = loia::move(options), signal_init = loia::move(signal_init)]() mutable {
            auto created = HostApi::create(options, limits);
            if (!created) {
                signal_init(loia::format("{}: {}", json_enum_name(created.error().code), created.error().message));
                return;
            }
            host = loia::move(*created);
            auto audio_spawn = loia::Thread::try_spawn([this] { audio_lane.run(); });
            if (!audio_spawn) {
                audio_lane.close();
                host.reset();
                signal_init(loia::String("cannot start audio lane thread"));
                return;
            }
            audio_thread = loia::move(*audio_spawn);
            signal_init(loia::nullopt);
            owner_queue.run();
            // Only owner handlers post to the lane, so it now drains and stops:
            // every PreparedAudio is destroyed before the Engine.
            audio_lane.close();
            audio_thread.join();
            host.reset(); // Engine and documents always die on their owner thread.
        });
        if (!spawned) return loia::err(loia::String("cannot start engine owner thread"));
        owner_thread = loia::move(*spawned);
        loia::Optional<loia::String> init_error;
        {
            auto state = init_sync->state.lock();
            init_sync->cv.wait(state, [](const InitState &s) { return s.done; });
            init_error = loia::move(state->error);
        }
        if (init_error) return loia::err(loia::move(*init_error));
        return {};
    }

    Impl(const Impl &) = delete;
    Impl &operator=(const Impl &) = delete;

    ~Impl() {
        shutdown();
        if (owner_thread.joinable() && owner_thread.id() != loia::this_thread::id()) {
            owner_thread.join();
        }
    }

    void join() noexcept {
        if (owner_thread.joinable() && owner_thread.id() != loia::this_thread::id()) {
            owner_thread.join();
        }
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
        owner_queue.close();
    }

    bool audio_cancelled(const AudioRun &run) const noexcept {
        return run.cancel->load(loia::MemoryOrder::Acquire) || stopping.load(loia::MemoryOrder::Acquire) ||
               publication_gate.closing.load(loia::MemoryOrder::Acquire);
    }

    // Session thread.
    static void abort_queued(AudioRun &run) noexcept {
        auto queued = ExecutionState::QUEUED;
        if (!run.state->state.compare_exchange_strong(queued, ExecutionState::CANCELLED_QUEUED)) return;
        if (!run.complete(ToolCallOutcome::aborted(), false)) {
            fatal_post_failure(run.execution ? run.execution->get() : nullptr, "audio queued abort completion post failed");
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
            if (!owner_queue.try_post([this, run] { prepare_audio(run); })) {
                auto queued = ExecutionState::QUEUED;
                if (run->state->state.compare_exchange_strong(queued, ExecutionState::CANCELLED_QUEUED)) {
                    if (!run->complete(ToolCallOutcome::error("out of memory posting audio prepare"), false)) {
                        fatal_post_failure(run->execution ? run->execution->get() : nullptr,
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
    static void finish_audio_task(AudioRun &run, ToolCallOutcome outcome) noexcept {
        {
            auto gate = publication_gate.state.lock();
            --gate->active_tasks;
            run.state->state.store(ExecutionState::FINISHED, loia::MemoryOrder::Release);
        }
        publication_gate.state_cv.notify_all();
        const bool release_posted = run.release_lane();
        if (!run.complete(loia::move(outcome), !release_posted)) {
            fatal_post_failure(run.execution ? run.execution->get() : nullptr, "audio lane completion post failed");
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
            const bool release_posted = run->release_lane();
            if (need_complete) {
                loia::ignore = run->complete(ToolCallOutcome::aborted(), !release_posted);
            }
            return;
        }
        if (gate == PrepareGate::ALREADY_CANCELLED) {
            // Cancelled while queued on owner_queue; the session already completed it.
            if (!run->release_lane()) {
                fatal_post_failure(run->execution ? run->execution->get() : nullptr, "audio lane release post failed");
            }
            return;
        }
        ToolCallOutcome outcome = ToolCallOutcome::ok(Json{});
        run->timing->add("owner_dispatch", run->submitted);
        if (stopping.load(loia::MemoryOrder::Acquire)) {
            outcome = ToolCallOutcome::aborted();
        } else {
            auto runtime = (*host)->runtime_options();
            if (!runtime) {
                outcome = ToolCallOutcome::ok(error_envelope(runtime.error()));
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
                    if (is_cancelled(result.error())) {
                        outcome = ToolCallOutcome::aborted();
                    } else {
                        outcome = ToolCallOutcome::ok(error_envelope(result.error()));
                    }
                }
            }
        }
        if (run->prepared) {
            // The active task carries over: active_tasks and EXECUTING stay
            // set until the lane finishes, for exit 74 and the watchdog.
            if (audio_lane.try_post([this, run] { finish_audio(run); })) {
                return;
            }
            run->prepared.reset();
            outcome = ToolCallOutcome::error("out of memory posting audio render");
        }
        finish_audio_task(*run, loia::move(outcome));
    }

    // Audio lane: renders into staging, then publishes and reports.
    void finish_audio(const loia::Arc<AudioRun> &run) noexcept {
        ToolCallOutcome outcome = ToolCallOutcome::ok(Json{});
        const char *fatal_report_failure = nullptr;
        loia::Vec<loia::String> visible_paths;
        PublicationScope publication;
        auto *execution = run->execution ? run->execution->get() : nullptr;
        const auto deadline = run->submitted + limits.deadline;
        auto prepared = loia::move(*run->prepared);
        run->prepared.reset();
        auto cancelled = [&] { return audio_cancelled(*run); };
        // PreparedAudio is destroyed before publication, which can block on disk.
        // Queue retirement as soon as we reach that point, or on an earlier error.
        // Shutdown joins this lane before destroying the engine and its files.
        SerialQueue::TaskId drain;
        auto queue_drain = [&] {
            if (!drain && !stopping.load(loia::MemoryOrder::Acquire)) {
                drain = owner_queue.try_post([this] { (*host)->drain_soundfonts(); });
            }
        };
        auto output = finish_audio_export(
            loia::move(prepared), cancelled, *run->timing,
            [&](FnRef<bool()> deadline_expired, const Json &success_payload, PublicationReportBounds bounds) {
                queue_drain();
                return begin_publication(execution, publication, deadline, cancelled, deadline_expired, success_payload, bounds);
            },
            &visible_paths);
        queue_drain();
        if (publication.active() && execution && execution->report) {
            if (output) {
                const PublishedReport report{
                    .kind = PublishedReport::Kind::SUCCESS,
                    .published_artifacts = loia::Span<const loia::String>(visible_paths.data(), visible_paths.size()),
                };
                fatal_report_failure = execution->report(report);
                if (!fatal_report_failure) {
                    execution->mark_report_sent();
                    outcome = ToolCallOutcome::ok(Json{});
                }
            } else if (!is_cancelled(output.error())) {
                const PublishedReport report{
                    .kind = PublishedReport::Kind::ERROR,
                    .error_code = json_enum_name(output.error().code),
                    .error_message = output.error().message,
                    .published_artifacts = loia::Span<const loia::String>(visible_paths.data(), visible_paths.size()),
                };
                fatal_report_failure = execution->report(report);
                if (!fatal_report_failure) {
                    execution->mark_report_sent();
                    outcome = ToolCallOutcome::ok(Json{});
                }
            } else {
                outcome = ToolCallOutcome::aborted();
                if (execution->state.load() == ExecutionState::PUBLISHING) {
                    const PublishedReport report{.kind = PublishedReport::Kind::UNAVAILABLE};
                    fatal_report_failure = execution->report(report); // terminal: trustworthy report unavailable
                }
            }
        } else if (!output) {
            if (is_cancelled(output.error())) {
                outcome = ToolCallOutcome::aborted();
            } else {
                if (output.error().published_artifacts.empty()) output.error().published_artifacts = loia::move(visible_paths);
                outcome = ToolCallOutcome::ok(error_envelope(output.error()));
            }
        } else {
            outcome = ToolCallOutcome::ok(loia::move(*output));
        }
        publication.release();
        if (fatal_report_failure) {
            {
                auto gate = publication_gate.state.lock();
                --gate->active_tasks;
                run->state->state.store(ExecutionState::FINISHED, loia::MemoryOrder::Release);
            }
            publication_gate.state_cv.notify_all();
            if (execution && execution->abort_transport) execution->abort_transport(fatal_report_failure);
            _Exit(74);
        }
        finish_audio_task(*run, loia::move(outcome));
    }

    // Session thread, before an export or tool call joins the owner queue: a closing
    // session aborts the call, and a full queue answers with a ResourceLimit envelope.
    loia::Optional<ToolCallOutcome> admit() {
        if (closing) return ToolCallOutcome::aborted();
        if (publication_gate.closing.load(loia::MemoryOrder::Acquire)) {
            test_marker("ADMISSION_REFUSED_CLOSING");
            return ToolCallOutcome::aborted();
        }
        if (owner_pending >= owner_queue_limit) {
            return ToolCallOutcome::ok(error_envelope(HostError{
                .code = HostErrorCode::RESOURCE_LIMIT, .message = loia::format("Engine queue full (limit {})", owner_queue_limit)}));
        }
        return loia::nullopt;
    }

    // While the lane is busy the export waits in audio_queue, so cancelling it
    // never touches the owner or the lane.
    void audio_export(EventLoop &loop, ExportRequest request, loia::Arc<loia::Atomic<bool>> request_cancel, loia::TimePoint submitted,
                      loia::Arc<ExportTiming> timing, loia::Optional<loia::Arc<RequestExecution>> execution,
                      loia::Optional<loia::Arc<CancelSignal>> cancel, ToolCallCallback callback) {
        if (cancel && (*cancel)->cancelled) {
            callback(ToolCallOutcome::aborted());
            return;
        }
        if (auto refused = admit()) {
            callback(loia::move(*refused));
            return;
        }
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

        // Preallocated completion state so run->complete posts an 8-byte SBO closure without
        // heap allocation on the owner/audio thread; a real queue OOM returns false from try_post.
        struct AudioCompletionState {
            loia::Weak<Impl> weak;
            loia::Weak<AudioRun> weak_run;
            EventLoop::WorkGuard guard;
            loia::Optional<loia::Arc<CancelSignal>> cancel;
            ToolCallCallback callback;
            ToolCallOutcome outcome = ToolCallOutcome::ok(Json{});
            bool release_fallback = false;
        };

        auto comp = loia::make_arc<AudioCompletionState>(AudioCompletionState{
            .weak = self,
            .weak_run = run,
            .guard = loop.make_work_guard(),
            .cancel = cancel,
            .callback = loia::move(callback),
        });
        // Weak inside `comp`: the owner or lane thread may drop the last AudioRun, and
        // ~Impl must never run there (it joins those threads).
        EventLoop *loop_ptr = &loop;
        run->complete = [comp, loop_ptr](ToolCallOutcome outcome, bool release_fallback) mutable noexcept -> bool {
            if (consume_test_trigger("ENGRAVE_MCP_TEST_FAIL_AUDIO_COMPLETE_POST")) return false;
            comp->outcome = loia::move(outcome);
            comp->release_fallback = release_fallback;
            auto deliver = [comp]() mutable {
                if (const auto session = comp->weak.upgrade()) {
                    if (comp->release_fallback) {
                        if (const auto locked_run = comp->weak_run.upgrade(); !locked_run || !(*locked_run)->lane_released) {
                            if (locked_run) (*locked_run)->lane_released = true;
                            (*session)->release_audio_lane();
                        }
                    }
                    if (comp->cancel) (*comp->cancel)->clear();
                    --(*session)->owner_pending;
                } else if (comp->cancel) {
                    (*comp->cancel)->clear();
                }
                if (comp->callback) {
                    auto cb = loia::move(comp->callback);
                    comp->callback = {};
                    cb(loia::move(comp->outcome));
                }
            };
            static_assert(sizeof(deliver) <= EventLoop::Task::k_inline_bytes,
                          "audio completion post closure must stay inline in EventLoop::Task SBO");
            return loop_ptr->try_post(loia::move(deliver));
        };
        // Posted before the completion, so the lane is free when it resumes.
        run->release_lane = [comp, loop_ptr]() noexcept -> bool {
            if (consume_test_trigger("ENGRAVE_MCP_TEST_FAIL_AUDIO_RELEASE_POST")) return false;
            auto release = [comp] {
                if (const auto session = comp->weak.upgrade()) {
                    if (const auto locked_run = comp->weak_run.upgrade()) {
                        if ((*locked_run)->lane_released) return;
                        (*locked_run)->lane_released = true;
                    }
                    (*session)->release_audio_lane();
                }
            };
            static_assert(sizeof(release) <= EventLoop::Task::k_inline_bytes,
                          "audio lane release post closure must stay inline in EventLoop::Task SBO");
            return loop_ptr->try_post(loia::move(release));
        };

        if (!self->audio_queue.try_push_back(run)) {
            if (comp->callback) {
                auto cb = loia::move(comp->callback);
                comp->callback = {};
                cb(ToolCallOutcome::error("out of memory queueing audio export"));
            }
            return;
        }
        if (cancel) {
            (*cancel)->assign([self, run] {
                run->cancel->store(true, loia::MemoryOrder::Release);
                auto state = ExecutionState::QUEUED;
                if (!run->state->state.compare_exchange_strong(state, ExecutionState::CANCELLED_QUEUED)) return;
                // Still in audio_queue, or queued on owner_queue where
                // prepare_audio observes the cancellation and frees the lane.
                erase_audio_run(self->audio_queue, run);
                if (!run->complete(ToolCallOutcome::aborted(), false)) {
                    fatal_post_failure(run->execution ? run->execution->get() : nullptr, "audio queued cancel completion post failed");
                }
            });
        }
        ++self->owner_pending;
        if (self->audio_busy) test_marker("AUDIO_LANE_QUEUED");
        self->start_audio();
    }

    DispatchResult run_live_export(const ExportRequest &request, const loia::Arc<loia::Atomic<bool>> &request_cancel,
                                   const loia::Arc<ExportTiming> &timing, loia::TimePoint submitted,
                                   const loia::Optional<loia::Arc<RequestExecution>> &execution) {
        timing->add("owner_dispatch", submitted);
        Json payload;
        loia::Vec<loia::String> visible_paths;
        PublicationScope publication;
        auto *exec_ptr = execution ? execution->get() : nullptr;
        const auto deadline = submitted + limits.deadline;
        auto runtime = (*host)->runtime_options();
        if (!runtime) return ToolCallOutcome::ok(error_envelope(runtime.error()));
        auto result = (*host)->with_document(request.document, request.expected_revision, [&](engrave::Document &document) -> Result<void> {
            auto cancelled = [&] {
                return request_cancel->load(loia::MemoryOrder::Acquire) || stopping.load(loia::MemoryOrder::Acquire) ||
                       publication_gate.closing.load(loia::MemoryOrder::Acquire);
            };
            auto output = live_export(
                document, request, limits, cancelled, submitted, *timing, *runtime,
                [&](FnRef<bool()> deadline_expired, const Json &success_payload, PublicationReportBounds bounds) {
                    return begin_publication(exec_ptr, publication, deadline, cancelled, deadline_expired, success_payload, bounds);
                },
                &visible_paths);
            if (!visible_paths.empty() && has_test_env("ENGRAVE_MCP_TEST_THROW_DOCUMENT_CALLBACK")) {
                return loia::Unexpected(HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "Injected document callback failure"});
            }
            if (!output) return loia::Unexpected(loia::move(output.error()));
            payload = loia::move(*output);
            return {};
        });
        if (publication.active() && exec_ptr && exec_ptr->report) {
            if (result) {
                const PublishedReport report{
                    .kind = PublishedReport::Kind::SUCCESS,
                    .published_artifacts = loia::Span<const loia::String>(visible_paths.data(), visible_paths.size()),
                };
                if (const char *failure = exec_ptr->report(report)) {
                    return loia::Unexpected(FatalReportFailure{failure});
                }
                exec_ptr->mark_report_sent();
                return ToolCallOutcome::ok(Json{});
            }
            if (!is_cancelled(result.error())) {
                const PublishedReport report{
                    .kind = PublishedReport::Kind::ERROR,
                    .error_code = json_enum_name(result.error().code),
                    .error_message = result.error().message,
                    .published_artifacts = loia::Span<const loia::String>(visible_paths.data(), visible_paths.size()),
                };
                if (const char *failure = exec_ptr->report(report)) {
                    return loia::Unexpected(FatalReportFailure{failure});
                }
                exec_ptr->mark_report_sent();
                return ToolCallOutcome::ok(Json{});
            }
            if (exec_ptr->state.load() == ExecutionState::PUBLISHING) {
                const PublishedReport report{.kind = PublishedReport::Kind::UNAVAILABLE};
                if (const char *failure = exec_ptr->report(report)) {
                    return loia::Unexpected(FatalReportFailure{failure});
                }
            }
            return ToolCallOutcome::aborted();
        }
        if (!result) {
            if (is_cancelled(result.error())) return ToolCallOutcome::aborted();
            if (result.error().published_artifacts.empty()) result.error().published_artifacts = loia::move(visible_paths);
            payload = error_envelope(result.error());
        }
        return ToolCallOutcome::ok(loia::move(payload));
    }

    template <class Function>
    void dispatch(EventLoop &loop, Function function, loia::Optional<loia::Arc<loia::Atomic<bool>>> running_cancel,
                  loia::Optional<loia::Arc<RequestExecution>> execution, loia::Optional<loia::Arc<CancelSignal>> cancel,
                  ToolCallCallback callback) {
        if (cancel && (*cancel)->cancelled) {
            callback(ToolCallOutcome::aborted());
            return;
        }
        if (auto refused = admit()) {
            callback(loia::move(*refused));
            return;
        }
        // Reporting an allocation failure must itself fit in loia::String's inline storage.
        static constexpr char dispatch_oom[] = "dispatch out of memory";
        static_assert(sizeof(dispatch_oom) - 1 <= loia::String::sso_capacity);
        auto self = arc_from_this();
        // Each dispatch owns its cancellation, execution state and completion.
        // The session thread releases queued closures immediately; a stale
        // owner-queue entry can only observe Cancelled and return.
        loia::Optional<loia::Arc<RequestExecution>> state_opt = execution;
        if (!state_opt) state_opt = loia::try_make_arc<RequestExecution>();
        if (!state_opt) {
            callback(ToolCallOutcome::error(dispatch_oom));
            return;
        }

        struct DispatchCompletionState {
            loia::Arc<Impl> session;
            EventLoop::WorkGuard guard;
            loia::Arc<RequestExecution> state;
            loia::Optional<Function> task;
            loia::Optional<loia::Arc<CancelSignal>> cancel;
            loia::Optional<loia::Arc<loia::Atomic<bool>>> running_cancel;
            SerialQueue::TaskId queued_id{};
            ToolCallCallback callback{};
            ToolCallOutcome outcome = ToolCallOutcome::ok(Json{});
        };

        auto comp_opt = consume_test_trigger("ENGRAVE_MCP_TEST_DISPATCH_OOM") ?
                            loia::nullopt :
                            loia::try_make_arc<DispatchCompletionState>(self, loop.make_work_guard(), loia::move(*state_opt),
                                                                        loia::move(function), cancel, running_cancel);
        if (!comp_opt) {
            callback(ToolCallOutcome::error(dispatch_oom));
            return;
        }
        auto comp = loia::move(*comp_opt);
        static constexpr auto deliver_on_session = [](const loia::Arc<DispatchCompletionState> &c) noexcept {
            if (c->cancel) (*c->cancel)->clear();
            --c->session->owner_pending;
            if (c->callback) {
                auto cb = loia::move(c->callback);
                c->callback = {};
                cb(loia::move(c->outcome));
            }
        };
        auto run = [comp, loop_ptr = &loop]() mutable {
            auto &state = comp->state;
            auto complete = [&](ToolCallOutcome outcome, bool allow_drop = false) {
                comp->outcome = loia::move(outcome);
                auto deliver = [comp]() { deliver_on_session(comp); };
                static_assert(sizeof(deliver) <= EventLoop::Task::k_inline_bytes);
                if (!loop_ptr->try_post(loia::move(deliver)) && !allow_drop) {
                    fatal_post_failure(state.get(), "owner completion post failed");
                }
            };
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
                    comp->task.reset();
                    complete(ToolCallOutcome::aborted(), true);
                }
                return;
            }
            if (!proceed) return;
            ToolCallOutcome outcome = ToolCallOutcome::ok(Json{});
            const char *fatal_report_failure = nullptr;
            if (comp->session->stopping.load(loia::MemoryOrder::Acquire)) {
                outcome = ToolCallOutcome::aborted();
            } else {
                auto result = (*comp->task)();
                if (!result) {
                    fatal_report_failure = result.error().reason;
                } else {
                    outcome = loia::move(*result);
                }
            }
            comp->task.reset();

            {
                auto gate = publication_gate.state.lock();
                --gate->active_tasks;
                state->state.store(ExecutionState::FINISHED, loia::MemoryOrder::Release);
            }
            publication_gate.state_cv.notify_all();
            if (fatal_report_failure) {
                if (state->abort_transport) state->abort_transport(fatal_report_failure);
                _Exit(74);
            }
            complete(loia::move(outcome));
        };
        static_assert(sizeof(run) <= SerialQueue::Task::k_inline_bytes);
        comp->queued_id = self->owner_queue.try_post(loia::move(run));
        if (!comp->queued_id) {
            callback(ToolCallOutcome::error(dispatch_oom));
            return;
        }

        // Only the session thread can run the posted completion or emit cancellation.
        // Install both after the last fallible operation, before returning to its loop.
        comp->callback = loia::move(callback);
        ++self->owner_pending;
        if (cancel) {
            auto cancel_queued = [comp] {
                if (comp->running_cancel) (*comp->running_cancel)->store(true, loia::MemoryOrder::Release);
                auto queued = ExecutionState::QUEUED;
                if (comp->state->state.compare_exchange_strong(queued, ExecutionState::CANCELLED_QUEUED)) {
                    loia::ignore = comp->session->owner_queue.cancel(comp->queued_id);
                    comp->task.reset();
                    comp->outcome = ToolCallOutcome::aborted();
                    deliver_on_session(comp);
                }
            };
            static_assert(sizeof(cancel_queued) <= UniqueFn<void()>::k_inline_bytes);
            (*cancel)->assign(loia::move(cancel_queued));
        }
        test_marker("OWNER_ENQUEUED");
    }
};

AsyncSession::AsyncSession(loia::Arc<Impl> impl) noexcept : impl_(loia::move(impl)) {}

loia::Expected<AsyncSession, loia::String> AsyncSession::create(engrave::EngineOptions options) {
    auto impl = loia::try_make_arc_cyclic<Impl>([](loia::Weak<Impl> self) noexcept { return Impl(loia::move(self)); });
    if (!impl) return loia::err(loia::String("out of memory creating AsyncSession"));
    if (auto ok = (*impl)->init(loia::move(options)); !ok) {
        return loia::err(loia::move(ok.error()));
    }
    return AsyncSession(loia::move(*impl));
}

AsyncSession::AsyncSession(AsyncSession &&) noexcept = default;
AsyncSession &AsyncSession::operator=(AsyncSession &&) noexcept = default;

AsyncSession::~AsyncSession() {
    if (impl_) {
        (*impl_)->shutdown();
        (*impl_)->join();
    }
}

void AsyncSession::shutdown() noexcept {
    if (impl_) (*impl_)->shutdown();
}

void AsyncSession::call(EventLoop &loop, loia::String name, Json arguments, loia::Optional<loia::Arc<RequestExecution>> execution,
                        loia::Optional<loia::Arc<CancelSignal>> cancel, ToolCallCallback callback) {
    if (!impl_) loia::panic("AsyncSession called after move");
    auto self = *impl_;
    if (loia::this_thread::id() != self->session_thread) loia::panic("AsyncSession called from non-session thread");
    if (self->closing) {
        callback(ToolCallOutcome::aborted());
        return;
    }
    if (test_hooks_enabled()) {
        if (name == "test_owner_state") {
            callback(ToolCallOutcome::ok(json_obj({{"ok", true}, {"busy", self->test_owner_busy.load()}})));
            return;
        }
        if (name == "test_owner_sleep") {
            loia::String barrier;
            if (const auto *b = arguments["barrier"].try_string()) barrier = *b;
            i64 ms = 2000;
            if (const auto v = arguments["ms"].try_f64()) {
                ms = static_cast<i64>(loia::clamp(*v, 1.0, 60000.0));
            }
            self->dispatch(
                loop,
                [self, ms, barrier = loia::move(barrier)]() -> DispatchResult {
                    struct ClearBusy {
                        loia::Atomic<bool> &busy;
                        ~ClearBusy() { busy.store(false); }
                    };
                    self->test_owner_busy.store(true);
                    const ClearBusy clear_busy{self->test_owner_busy};
                    if (!barrier.empty()) {
                        const auto deadline = loia::SteadyClock::now() + loia::Duration::s(30);
                        while (!loia::fs::exists(barrier)) {
                            if (self->stopping.load(loia::MemoryOrder::Acquire)) {
                                return ToolCallOutcome::aborted();
                            }
                            if (loia::SteadyClock::now() >= deadline) {
                                return ToolCallOutcome::error("test owner barrier timed out");
                            }
                            loia::this_thread::sleep_for(loia::Duration::ms(1));
                        }
                        return ToolCallOutcome::ok(json_obj({{"ok", true}, {"barrier", barrier}}));
                    }
                    loia::this_thread::sleep_for(loia::Duration::ms(ms));
                    return ToolCallOutcome::ok(json_obj({{"ok", true}, {"slept_ms", ms}}));
                },
                loia::nullopt, execution, loia::move(cancel), loia::move(callback));
            return;
        }
    }
    const auto *spec = find_tool(name);
    if (!spec) {
        callback(ToolCallOutcome::ok(error_envelope(HostError{.code = HostErrorCode::INVALID_ARGUMENT, .message = "Unknown tool"})));
        return;
    }
    const auto handler = spec->handler;
    const auto submitted = loia::SteadyClock::now();
    loia::Optional<loia::Arc<loia::Atomic<bool>>> request_cancel;
    if (spec->handler == HandlerId::EXPORT || spec->handler == HandlerId::EDIT || spec->handler == HandlerId::WRITE_PHRASE ||
        spec->handler == HandlerId::CHECKPOINT) {
        request_cancel = loia::make_arc<loia::Atomic<bool>>(false);
    }
    if (spec->handler == HandlerId::EXPORT) {
        auto request = decode_export(arguments);
        if (!request) {
            callback(ToolCallOutcome::ok(error_envelope(request.error())));
            return;
        }
        if (execution) request->publication_frame = (*execution)->publication_frame;
        auto timing = loia::make_arc<ExportTiming>("live", request->destination.path);
        auto req_cancel = *request_cancel;
        auto finish_cb = loia::make_arc<ToolCallCallback>(loia::move(callback));
        ToolCallCallback wrapped = [execution, timing, finish_cb](ToolCallOutcome outcome) mutable {
            if (outcome.kind == ToolCallOutcome::Kind::VALUE && execution && (*execution)->was_reported() &&
                has_test_env("ENGRAVE_MCP_TEST_THROW_AFTER_REPORT")) {
                outcome = ToolCallOutcome::error("Injected post-report completion failure");
            }
            timing->finish();
            if (*finish_cb) {
                auto cb = loia::move(*finish_cb);
                *finish_cb = {};
                cb(loia::move(outcome));
            }
        };
        if (request->kind == ExportKind::AUDIO) {
            self->audio_export(loop, loia::move(*request), loia::move(req_cancel), submitted, timing, execution, loia::move(cancel),
                               loia::move(wrapped));
        } else {
            self->dispatch(
                loop,
                [self, request = loia::move(*request), req_cancel = loia::move(req_cancel), timing, submitted, execution] {
                    return self->run_live_export(request, req_cancel, timing, submitted, execution);
                },
                request_cancel, execution, loia::move(cancel), loia::move(wrapped));
        }
        return;
    }
    self->dispatch(
        loop,
        [self, handler, execution, request_cancel, arguments = loia::move(arguments)]() -> DispatchResult {
            auto result = (*self->host)->call(handler, arguments, request_cancel ? request_cancel->get() : nullptr);
            if (request_cancel && result["error"]["code"].str_or() == json_enum_name(HostErrorCode::CANCELLED)) {
                return ToolCallOutcome::aborted();
            }
            auto outcome = ToolCallOutcome::ok(loia::move(result));
            if ((handler == HandlerId::OPEN || handler == HandlerId::CREATE) && outcome.value["ok"].bool_or()) {
                if (const auto barrier = test_env("ENGRAVE_MCP_TEST_DOCUMENT_BARRIER");
                    barrier && consume_test_trigger("ENGRAVE_MCP_TEST_DOCUMENT_ARM")) {
                    test_marker("DOCUMENT_PUBLISHED");
                    while (!loia::fs::exists(*barrier) && !self->stopping.load(loia::MemoryOrder::Acquire)) {
                        loia::this_thread::sleep_for(loia::Duration::ms(1));
                    }
                }
                if (const auto padding = test_env("ENGRAVE_MCP_TEST_LARGE_DOCUMENT")) {
                    if (const auto bytes = loia::fs::file_size(*padding)) {
                        json_set(outcome.value, "outline",
                                 loia::String::repeated('x', loia::min<u64>(*bytes, api::transport_response_limit)));
                    }
                }
                auto token = loia::String(outcome.value["document"].str_or());
                outcome.discard_document = [self, execution, token = loia::move(token)]() mutable {
                    // shutdown closes the queue and releases the entire document table on its owner.
                    if (self->closing) return;
                    if (!self->owner_queue.try_post([self, token = loia::move(token)] {
                            (*self->host)->close(json_obj({{"document", token}}));
                            test_marker("DOCUMENT_DISCARDED");
                        })) {
                        fatal_post_failure(execution ? execution->get() : nullptr, "cannot release undelivered document");
                    }
                };
            }
            return outcome;
        },
        request_cancel, execution, loia::move(cancel), loia::move(callback));
}

} // namespace music
