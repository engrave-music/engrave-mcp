export module engrave_mcp.host:api;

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

export namespace music {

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

enum struct ExecutionState : i32 {
    QUEUED = 0,
    EXECUTING = 1,
    CANCELLED_QUEUED = 2,
    FINISHED = 3,
    PUBLISHING = 4,
    WATCHDOG_TERMINATING = 5,
};

struct RequestResponseState {
    bool report_handled = false;
    bool cancel_requested = false;
};

struct PublishedReport {
    enum struct Kind { SUCCESS, ERROR, UNAVAILABLE };

    Kind kind = Kind::UNAVAILABLE;
    loia::StrView error_code;
    loia::StrView error_message;
    loia::Span<const loia::String> published_artifacts;
};

struct RequestExecution {
    using ResponseState = RequestResponseState;

    loia::Atomic<ExecutionState> state{ExecutionState::QUEUED};
    PublicationFrame publication_frame;
    UniqueFn<bool(const Json &, PublicationReportBounds) noexcept> prepare_report;
    UniqueFn<const char *(const PublishedReport &) noexcept> report;
    UniqueFn<void(const char *)> abort_transport;
    loia::Mutex<ResponseState> response;

    inline void mark_report_handled() {
        auto guard = response.lock();
        guard->report_handled = true;
    }

    inline bool report_handled() {
        auto guard = response.lock();
        return guard->report_handled;
    }
};

namespace api {

// One batch resolves all references against the live score.
struct BatchContext {
    const ValueCatalogue &catalogue;
    loia::Optional<engrave::ScoreSel> scope{};
};

Result<engrave::Batch> decode_batch(loia::Span<const Json> ops, const BatchContext &context);
Result<engrave::Ref> decode_ref(const Json &);
Result<u64> decode_revision(const Json &);

Json encode(const engrave::Outline &, bool include_ids = false);
Json encode(const engrave::QueryResult &);
// Counts of what the batch created, removed and replaced; their IDs and each operation's items with ids.
Json encode(const engrave::EditResult &, bool ids);
Json encode(engrave::AudioTracks);
Json encode(const engrave::DocumentMix &, const engrave::AudioTracks &);
Json encode(const engrave::Position &);
Json encode(const engrave::LintFinding &);
Json encode(const engrave::LayoutDrift &);

Json encode(const engrave::Value &);
Json encode(const engrave::PropertyRead &);
Json encode(const engrave::StyleRead &);
Json encode(const engrave::TypeInfo &);
Json encode(const engrave::StyleInfo &);
Json encode(const engrave::Capabilities &);
Json encode(const engrave::TemplateInfo &);
Json encode(const engrave::Diagnostic &);

Json error_envelope(const HostError &);
Json encode(const loia::Vec<engrave::ExportWarning> &);
HostError api_error(const engrave::Error &);

// The score_read(music) events: staves, bars with their voices and marks, tuplets, lines and voltas.
Json music_events(const engrave::MusicWindow &, bool ids, engrave::ReadPitchMode pitch_mode = engrave::ReadPitchMode::CONCERT);

Result<engrave::Phrase> decode_phrase(loia::Span<const PhraseLaneWire> lanes, loia::StrView path, engrave::ScoreSel score, usize op_index);

namespace detail {

Result<engrave::Value> value(loia::JsonRef j, engrave::ValueKind kind, loia::StrView path);
loia::String path_text(loia::StrView value);

engrave::Query query_from_wire(QueryFilterWire &&wire);
engrave::SegmentAddress segment_from_wire(SegmentAddressWire &&wire);
engrave::Address address_from_wire(AddressWire &&wire);
engrave::AuthoredTargetRef authored_from_wire(AuthoredTargetWire &&wire);

// Why a pitch or drum token is refused, worded for "<path>: <reason>; expected <expected>".
using TokenError = engrave::TokenError;

// A MIDI number from 0 to 127, or a spelled pitch that the engine resolves at the note's position.
loia::Expected<engrave::Pitch, TokenError> pitch_from_wire(const PitchWire &wire);
// Converts the 1-based ordinals and records which of staff and offset the caller gave. Only the pitch can fail.
loia::Expected<engrave::Ref, TokenError> selector_from_wire(ElementAtWire &&wire);

Result<args_wire::ScoreOpenArgs> decode_score_open(const Json &j);
Result<args_wire::ScoreCreateArgs> decode_score_create(const Json &j);
Result<args_wire::ScoreCloseArgs> decode_score_close(const Json &j);
Result<args_wire::ScoreReadArgs> decode_score_read(const Json &j);
Result<args_wire::ScoreLayoutArgs> decode_score_layout(const Json &j);
Result<args_wire::ScoreEditArgs> decode_score_edit(const Json &j);
Result<args_wire::RuntimeArgs> decode_runtime(const Json &j);
Result<args_wire::CheckpointArgs> decode_checkpoint(const Json &j);

} // namespace detail

// Engine render returns encoded bytes: engine_call includes draw + encode.
// response runs through the synchronous report callback (including transport
// serialization/write) and session resume.
struct ExportTiming {
    using Clock = loia::SteadyClock;
    loia::JsonObject phases = loia::JsonObject::sorted();
    loia::String mode;
    loia::String destination;
    loia::TimePoint last = Clock::now();

    inline ExportTiming(loia::String m, loia::String p) : mode(loia::move(m)), destination(loia::move(p)) {}

    inline void add(const char *name, loia::TimePoint start) {
        const auto now = Clock::now();
        const Json *existing = phases.find_value(name);
        const f64 prev = existing ? existing->f64_or(0.0) : 0.0;
        phases.set(name, prev + static_cast<double>((now - start).as_ns()) * 1e-6);
        last = now;
    }

    inline void finish() {
        add("response", last);
        if (loia::env::has("ENGRAVE_MCP_PROFILE_EXPORT")) {
            auto line = music::dump_json(
                json_obj({{"mode", mode}, {"destination", loia::path::to_generic(destination)}, {"phases_ms", Json(phases)}}));
            loia::eprintln("EXPORT_TIMING {}", line);
        }
    }
};

enum struct ExportKind { SCORE, RENDER, AUDIO, POSITIONS };

struct Destination {
    loia::String path;
    bool directory = false;
    bool single_page_file = false;
    bool explicit_page_range = false;
    loia::String requested_path;
};

struct ExportRequest {
    PublicationFrame publication_frame;
    loia::String document;
    loia::Optional<u64> expected_revision;
    loia::String format_name;
    ExportKind kind = ExportKind::SCORE;
    Destination destination;
    engrave::ExportOptions score_options;
    engrave::RenderOptions render_options;
    engrave::AudioOptions audio_options;
    // Score, render and audio selections live in their public options above.
    // Positions use Document::positions(position_kind, position_score).
    engrave::ScoreSel position_score;
    engrave::PositionKind position_kind = engrave::PositionKind::MEASURE;
};

struct ExportBatchRequest {
    PublicationFrame publication_frame;
    loia::String document;
    loia::Optional<u64> expected_revision;
    bool batch = false;
    loia::Vec<ExportRequest> items;

    bool has_audio() const noexcept {
        for (const auto &item : items) {
            if (item.kind == ExportKind::AUDIO) return true;
        }
        return false;
    }
};

struct Artifact {
    loia::String mime;
    loia::String path;
    u64 size = 0;
};

struct RuntimeOptions {
    int audio_sample_rate = engrave::EngineOptions{}.audio_sample_rate;
    loia::Vec<loia::String> fonts;
    loia::Vec<engrave::SoundFontInfo> soundfonts;
};

// Strict full decode, including option/format and destination compatibility.
Result<ExportRequest> decode_export(const Json &);
Result<ExportBatchRequest> decode_export_batch(const Json &);
Json encode(const Artifact &);

enum struct PublicationAdmission { COMMITTED, CANCELLED, DEADLINE_EXCEEDED, PREPARE_FAILED };
using BeginPublication =
    FnRef<PublicationAdmission(FnRef<bool()> deadline_expired, const Json &success_payload, PublicationReportBounds bounds)>;

// Audio requests run prepare_audio_export and finish_audio_export back to back.
Result<Json> live_export(engrave::Document &, const ExportRequest &, const ExportLimits &, FnRef<bool()> cancelled,
                         loia::TimePoint submitted, ExportTiming &, const RuntimeOptions &runtime = {},
                         loia::Optional<BeginPublication> begin_publication = loia::nullopt,
                         loia::Vec<loia::String> *visible_paths = nullptr);

Result<Json> live_export_batch(engrave::Document &, const ExportBatchRequest &, const ExportLimits &, FnRef<bool()> cancelled,
                               loia::TimePoint submitted, ExportTiming &, const RuntimeOptions &runtime = {},
                               loia::Optional<BeginPublication> begin_publication = loia::nullopt,
                               loia::Vec<loia::String> *visible_paths = nullptr);

// An audio export between its owner-thread setup and its render: the staging
// directory, the report inputs and an engrave::PreparedAudio, which holds the
// Engine's single audio render. It refers to no Document, so the owner may
// edit or close the source meanwhile. Destroy it before the Engine.
struct PreparedAudioExport {
    struct State;
    explicit PreparedAudioExport(loia::Box<State>) noexcept;
    PreparedAudioExport(PreparedAudioExport &&) noexcept;
    PreparedAudioExport &operator=(PreparedAudioExport &&) noexcept;
    ~PreparedAudioExport();

    loia::Optional<loia::Box<State>> state;
};

struct PreparedBatchExport {
    struct State;
    explicit PreparedBatchExport(loia::Box<State>) noexcept;
    PreparedBatchExport(PreparedBatchExport &&) noexcept;
    PreparedBatchExport &operator=(PreparedBatchExport &&) noexcept;
    ~PreparedBatchExport();

    loia::Optional<loia::Box<State>> state;
};

// Owner thread. Validates the destination and mix, creates the staging
// directory and calls Document::prepare_audio, whose revision becomes the
// report's source_revision.
Result<PreparedAudioExport> prepare_audio_export(engrave::Document &, const ExportRequest &, const ExportLimits &, FnRef<bool()> cancelled,
                                                 loia::TimePoint submitted, ExportTiming &, const RuntimeOptions &runtime = {});

// Any one thread; never touches a Document. Renders straight into staging,
// destroys the engrave::PreparedAudio (freeing the Engine's audio render)
// before begin_publication, then publishes and reports like live_export.
// `cancelled` is polled only on the calling thread.
Result<Json> finish_audio_export(PreparedAudioExport, FnRef<bool()> cancelled, ExportTiming &,
                                 loia::Optional<BeginPublication> begin_publication = loia::nullopt,
                                 loia::Vec<loia::String> *visible_paths = nullptr);

Result<PreparedBatchExport> prepare_batch_export(engrave::Document &, const ExportBatchRequest &, const ExportLimits &,
                                                 FnRef<bool()> cancelled, loia::TimePoint submitted, ExportTiming &,
                                                 const RuntimeOptions &runtime = {});

Result<Json> finish_batch_export(PreparedBatchExport, FnRef<bool()> cancelled, ExportTiming &,
                                 loia::Optional<BeginPublication> begin_publication = loia::nullopt,
                                 loia::Vec<loia::String> *visible_paths = nullptr);

// Construct/use/destroy only on Engine's owner thread.
// Impl owns Engine first, then Documents; close all documents before Engine.
// Session nonce + monotonic counter tokens are never reused. No Document escapes
// to I/O threads; with_document is synchronous on the owner thread.
struct HostApi {
private:
    struct PrivateTag {
        explicit PrivateTag() = default;
    };
    struct Impl;

public:
    HostApi(PrivateTag, loia::Box<Impl>);
    static Result<loia::Box<HostApi>> create(const engrave::EngineOptions &, ExportLimits = {});
    ~HostApi();
    HostApi(const HostApi &) = delete;
    HostApi &operator=(const HostApi &) = delete;

    // Routes a registered tool to its handler. score_export runs through live_export
    // on the session's owner queue instead, so HandlerId::EXPORT panics.
    Json call(HandlerId, const Json &arguments, const loia::Atomic<bool> *cancelled = nullptr);

    Json open(const Json &); // Engine::open rejects native scores with mscVersion < 460
    Json create_document(const Json &);
    Json read(const Json &);
    Json layout(const Json &);
    Json edit(const Json &, const loia::Atomic<bool> *cancelled = nullptr);
    Json checkpoint(const Json &, const loia::Atomic<bool> *cancelled = nullptr);
    Json close(const Json &);
    Json runtime(const Json &);

    Result<void> with_document(loia::StrView token, loia::Optional<u64> expected_revision, FnRef<Result<void>(engrave::Document &)> fn);

    // Current private asset paths; valid until the next owner-thread runtime change.
    Result<RuntimeOptions> runtime_options() const;

    // Owner thread, after the audio lane releases its PreparedAudio.
    void drain_soundfonts();

private:
    loia::Box<Impl> impl_;
};

} // namespace api

} // namespace music
