#include "mcp_transport.h"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <system_error>

#include <asio.hpp>
#if !defined(ASIO_HAS_THREADS)
#error "Asio thread support (ASIO_HAS_THREADS) must be enabled; ensure _MT is defined on Windows MSVC"
#endif
#include <dyn/dyn.h>
#include <engrave/fs.h>
#include <loia/algo.h>
#include <loia/arc.h>
#include <loia/atomic.h>
#include <loia/charconv.h>
#include <loia/fmt.h>
#include <loia/json.h>
#include <loia/optional.h>
#include <loia/ring.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/sync.h>
#include <loia/thread.h>
#include <loia/time.h>
#include <loia/utility.h>
#include <loia/vec.h>

#if defined(_WIN32)
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <csignal>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

#ifdef ERROR
#undef ERROR
#endif
#ifdef EOF
#undef EOF
#endif

#include "error_code.h"
#include "json_enum.h"
#include "publication_gate.h"
#include "runtime_limits.h"
#include "schema_defs.h"
#include "terminal_diagnostic.h"
#include "test_hooks.h"
#include "tool_result.h"
#include "utf8_text.h"

namespace music {

namespace {

constexpr usize max_line_bytes = api::transport_request_limit;
constexpr usize max_pending_lines = 64u;
constexpr usize max_pending_bytes = 32u * 1024u * 1024u;

constexpr usize max_inflight_calls = 64u;
constexpr usize drain_batch = 64u;

// A single wire response is capped at 16 MiB (including its newline). The
// output budget covers both serialised-but-not-yet-queued responses and
// messages queued for (or being written by) the writer thread, so the total
// response memory held by the transport is bounded independently of how fast
// the client reads stdout.
constexpr usize max_response_bytes = api::transport_response_limit;
constexpr usize output_budget_bytes = 48u * 1024u * 1024u;
constexpr usize max_output_messages = 256u;

constexpr int read_failed = -1;
constexpr int read_eof = 0;
constexpr int read_stopped = -2;

constexpr loia::StrView modern_version = "2026-07-28";
constexpr loia::StrView latest_legacy_version = "2025-11-25";
constexpr loia::StrView oldest_legacy_version = "2025-06-18";
constexpr loia::StrView protocol_version_key = "io.modelcontextprotocol/protocolVersion";
constexpr loia::StrView client_capabilities_key = "io.modelcontextprotocol/clientCapabilities";
constexpr loia::StrView client_info_key = "io.modelcontextprotocol/clientInfo";
constexpr loia::StrView log_level_key = "io.modelcontextprotocol/logLevel";

enum class ServerState { UNINITIALIZED, INITIALIZED_PENDING, READY };

enum class WireStatus { OK, TOO_LARGE, FAILED };

// Lets tests shorten the live-export watchdog; production always uses fallback.
loia::Duration test_hook_ms(const char *name, i64 minimum, loia::Duration fallback) {
    if (!test_hooks_enabled()) return fallback;
    const char *text = std::getenv(name);
    if (!text) return fallback;
    const auto ms = loia::from_chars<i64>(text);
    if (!ms || *ms < minimum) return fallback;
    return loia::Duration::ms(*ms);
}

bool is_valid_id(loia::JsonRef id) noexcept { return id.is_string() || json_is_int(id); }

bool has_modern_meta_key(loia::JsonRef meta) noexcept {
    return meta.contains(protocol_version_key) || meta.contains(client_capabilities_key) || meta.contains(client_info_key) ||
           meta.contains(log_level_key);
}

bool valid_client_info(loia::JsonRef info) noexcept { return info.is_object() && info["name"].is_string() && info["version"].is_string(); }

bool valid_log_level(loia::JsonRef level) noexcept {
    const auto value = level.try_str();
    if (!value) return false;
    return *value == "debug" || *value == "info" || *value == "notice" || *value == "warning" || *value == "error" ||
           *value == "critical" || *value == "alert" || *value == "emergency";
}

Json supported_versions() { return json_array(modern_version, latest_legacy_version, oldest_legacy_version); }

loia::String server_instructions() {
    loia::String instructions =
        "Start with score_create or score_open. Keep the document handle and revision, then inspect the returned outline for "
        "measure lengths, staves, signatures and excerpts. Bars, staves and voices start at 1. Use score_write_phrase for "
        "note entry, then score_read_music to check the result in short windows. Compact positions use exact whole-note offsets "
        "relative to the start of the measure: 0, 1/4 and 3/8 are valid offsets (explicit segment addresses use score-wide tick). "
        "A pickup uses its actual duration. "
        "Pitch defaults to concert. Choose written pitch_mode on a lane when copying a transposed part. ";
    instructions += api::phrase_grammar;
    instructions += " ";
    instructions += api::phrase_grace_defaults;
    instructions += " Echo the last revision as expected_revision to guard writes and reads. Phrase writes and default score_edit "
                    "batches are atomic. Save a named checkpoint before experimenting and use restore_checkpoint to return to it. "
                    "Use runtime_info with scope ops for detailed edit operations or instruments to find instrument IDs. "
                    "score_edit numbers resolve against the live score as each op runs, so a later op sees bars and staves an "
                    "earlier one inserted. Address a position as {measure, staff?, voice?, offset?}; set top-level excerpt to "
                    "scope a whole batch to one excerpt. score_read_music lists dynamics, articulations, lyrics, text and other "
                    "markings on each bar's marks: line. Request include_ids on a music window when an edit needs an element ID. "
                    "Export the finished document with score_export by supplying format and path. Use mscz for an editable score. "
                    "Close the document when finished.";
    return instructions;
}

void add_cache_fields(Json &result) {
    auto *obj = result.try_object();
    if (!obj) return;
    obj->set("ttlMs", 3600000);
    obj->set("cacheScope", "public");
}

struct ReaderEvent {
    enum class Kind { LINE, OVERSIZE, ERROR, EOF };

    Kind kind = Kind::LINE;
    loia::String data;
};

struct CallState {
    CallState(loia::Arc<asio::cancellation_signal> cancel_sig, loia::Arc<RequestExecution> exec) noexcept
        : cancel(loia::move(cancel_sig)), execution(loia::move(exec)) {}

    Json id;
    loia::Arc<asio::cancellation_signal> cancel;
    bool modern = false;
    bool cancel_requested = false;
    bool response_started = false;
    bool live_export = false;
    loia::Arc<RequestExecution> execution;
    bool tool_finished = false;
    loia::Optional<loia::Arc<asio::steady_timer>> watchdog;
};

using CallStatePtr = loia::Arc<CallState>;

struct OutputMessage {
    loia::String wire;
};

using OutputWaiter = dyn::SmallBox<dyn::FnOnce<void() noexcept>, 32>;

struct ArmedWaiter {
    OutputWaiter waiter;
    bool invoked = false;

    explicit ArmedWaiter(OutputWaiter w) noexcept : waiter(loia::move(w)) {}

    ArmedWaiter(ArmedWaiter &&other) noexcept : waiter(loia::move(other.waiter)), invoked(loia::exchange(other.invoked, true)) {}

    ArmedWaiter &operator=(ArmedWaiter &&) = delete;

    ~ArmedWaiter() {
        if (!invoked && waiter.has_value()) (*loia::move(waiter))();
    }

    void operator()() noexcept {
        invoked = true;
        if (waiter.has_value()) (*loia::move(waiter))();
    }
};

bool is_operation_aborted_code(const std::system_error &error) noexcept {
    return error.code().value() == static_cast<int>(asio::error::operation_aborted);
}

bool is_operation_aborted(const std::exception_ptr &error) noexcept {
    if (!error) {
        return false;
    }
    try {
        std::rethrow_exception(error);
    } catch (const std::system_error &e) {
        return is_operation_aborted_code(e);
    } catch (...) {
        return false;
    }
}

struct QueueState {
    loia::Ring<ReaderEvent> queue;
    usize queued_bytes = 0;
    bool drain_scheduled = false;
};

struct OutputState {
    loia::Ring<OutputMessage> messages;
    usize budget_used = 0;
    usize message_slots = 0;
    bool abort = false;
    bool graceful_stop = false;
};

struct Session {
    Session(loia::Weak<Session> self, asio::io_context &ioc, UniqueFn<Json()> list_tools, UniqueFn<bool(loia::StrView)> tool_exists,
            AsyncToolCall call_tool, UniqueFn<void()> shutdown)
        : self_(loia::move(self)), ioc_(ioc), list_tools_(loia::move(list_tools)), tool_exists_(loia::move(tool_exists)),
          call_tool_(loia::move(call_tool)), shutdown_(loia::move(shutdown)), work_(asio::make_work_guard(ioc)) {
        inflight_.reserve(max_inflight_calls);
#if !defined(_WIN32)
        if (::pipe2(reader_wake_, O_CLOEXEC | O_NONBLOCK) != 0) {
            throw std::system_error(errno, std::generic_category(), "stdin wake pipe");
        }
#endif
    }

    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    ~Session() {
        stop_threads();
#if !defined(_WIN32)
        ::close(reader_wake_[0]);
        ::close(reader_wake_[1]);
#endif
    }

    loia::Arc<Session> arc_from_this() const noexcept { return self_.upgrade().value(); }

    void start_threads() {
        auto self = arc_from_this();
        writer_thread_ = loia::Thread([self] { self->writer_main(); });
        reader_thread_ = loia::Thread([self](loia::StopToken stop) { self->reader_main(stop); });
    }

    void stop_threads() noexcept {
        request_reader_stop();
        request_writer_abort();
        if (reader_thread_.joinable()) {
            reader_thread_.request_stop();
#if defined(_WIN32)
            // CancelSynchronousIo can race the reader entering ReadFile. Retry
            // only during teardown until the thread exits; normal reads block
            // without timers or polling. The owned handle stays valid until join().
            if (HANDLE thread = thread_handle(reader_thread_); thread != nullptr) {
                while (::WaitForSingleObject(thread, 1) == WAIT_TIMEOUT) {
                    ::CancelSynchronousIo(thread);
                }
            }
#endif
            reader_thread_.join();
        }
        if (writer_thread_.joinable()) {
            writer_thread_.join();
        }
    }

    void finalize() noexcept {
        if (!shutdown_called_) {
            shutdown_once();
        }
        work_.reset();
    }

    int exit_code() const noexcept { return failed_.load(loia::MemoryOrder::Relaxed) ? 1 : 0; }

    // Called on the session/io thread after io_context::run() itself threw.
    void fatal_from_owner(const char *reason) noexcept {
        fatal_shutdown(reason != nullptr ? loia::String(reason) : loia::String("io_context handler failure"));
    }

private:
#if defined(_WIN32)
    static HANDLE thread_handle(const loia::Thread &thread) noexcept {
        return reinterpret_cast<HANDLE>(static_cast<loia::uptr>(thread.native_handle()));
    }
#endif

    void reader_main(loia::StopToken stop) noexcept {
        try {
            reader_loop(stop);
        } catch (...) {
            stop_reader_.store(true, loia::MemoryOrder::SeqCst);
            queue_cv_.notify_all();
            post_reader_failure("stdin reader exception");
        }
    }

    void request_reader_stop() noexcept {
        {
            // Pair the state change with the mutex so a reader already inside
            // CondVar::wait cannot miss the wake-up.
            auto state = queue_state_.lock();
            stop_reader_.store(true, loia::MemoryOrder::SeqCst);
        }
        queue_cv_.notify_all();
#if defined(_WIN32)
        if (reader_thread_.joinable()) {
            if (HANDLE handle = thread_handle(reader_thread_); handle != nullptr) {
                ::CancelSynchronousIo(handle);
            }
        }
#else
        const char wake = 1;
        while (::write(reader_wake_[1], &wake, 1) < 0 && errno == EINTR) {}
#endif
    }

    void reader_loop(loia::StopToken stop) {
        loia::String current;
        current.reserve(4096);
        bool oversized = false;
        bool saw_eof = false;
        bool saw_error = false;
        loia::String read_error;
        char buffer[65536];

        for (;;) {
            if (stop.stop_requested() || stop_reader_.load(loia::MemoryOrder::SeqCst)) {
                return;
            }

            const int n = read_chunk(buffer, sizeof(buffer), stop, read_error);
            if (n == read_stopped) {
                return;
            }
            if (n < 0) {
                saw_error = true;
                break;
            }
            if (n == 0) {
                saw_eof = true;
                break;
            }
            if (!consume_bytes(buffer, static_cast<usize>(n), current, oversized)) {
                return;
            }
        }

        if (saw_eof) {
            if (oversized) {
                ReaderEvent event;
                event.kind = ReaderEvent::Kind::OVERSIZE;
                if (!enqueue(loia::move(event))) {
                    return;
                }
            } else if (!current.empty()) {
                loia::String line = loia::move(current);
                current.clear();
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                ReaderEvent event;
                event.kind = ReaderEvent::Kind::LINE;
                event.data = loia::move(line);
                if (!enqueue(loia::move(event))) {
                    return;
                }
            }

            ReaderEvent eof;
            eof.kind = ReaderEvent::Kind::EOF;
            loia::ignore = enqueue(loia::move(eof));
        } else if (saw_error) {
            ReaderEvent event;
            event.kind = ReaderEvent::Kind::ERROR;
            event.data = read_error.empty() ? loia::String("unknown stdin read error") : read_error;
            loia::ignore = enqueue(loia::move(event));
        }
    }

    bool consume_bytes(const char *data, usize size, loia::String &current, bool &oversized) {
        usize pos = 0;
        while (pos < size) {
            if (oversized) {
                const void *newline = std::memchr(data + pos, '\n', size - pos);
                if (newline == nullptr) {
                    return true;
                }
                const usize newline_pos = static_cast<usize>(static_cast<const char *>(newline) - data);

                ReaderEvent event;
                event.kind = ReaderEvent::Kind::OVERSIZE;
                if (!enqueue(loia::move(event))) {
                    return false;
                }

                oversized = false;
                current.clear();
                pos = newline_pos + 1;
                continue;
            }

            const void *newline = std::memchr(data + pos, '\n', size - pos);
            const usize segment_end = newline ? static_cast<usize>(static_cast<const char *>(newline) - data) : size;
            const usize segment_size = segment_end - pos;
            const usize room = max_line_bytes - current.size();

            if (segment_size > room) {
                if (room > 0) {
                    current.append(data + pos, room);
                }
                oversized = true;
                current.clear();
                pos += room;
                continue;
            }

            if (segment_size > 0) {
                current.append(data + pos, segment_size);
            }
            pos = segment_end;

            if (newline != nullptr) {
                loia::String line = loia::move(current);
                current.clear();
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }

                ReaderEvent event;
                event.kind = ReaderEvent::Kind::LINE;
                event.data = loia::move(line);
                if (!enqueue(loia::move(event))) {
                    return false;
                }

                current.reserve(4096);
                ++pos;
            }
        }
        return true;
    }

    int read_chunk(char *buffer, usize capacity, const loia::StopToken &stop, loia::String &error) {
#if defined(_WIN32)
        const auto raw = _get_osfhandle(_fileno(stdin));
        if (raw == -1) {
            error = "invalid stdin handle";
            return read_failed;
        }
        if (stop.stop_requested() || stop_reader_.load(loia::MemoryOrder::SeqCst)) {
            return read_stopped;
        }
        DWORD count = 0;
        if (::ReadFile(reinterpret_cast<HANDLE>(raw), buffer, static_cast<DWORD>(capacity), &count, nullptr)) {
            return static_cast<int>(count);
        }
        const DWORD code = ::GetLastError();
        if (stop.stop_requested() || stop_reader_.load(loia::MemoryOrder::SeqCst)) {
            return read_stopped;
        }
        if (code == ERROR_BROKEN_PIPE || code == ERROR_PIPE_NOT_CONNECTED || code == ERROR_HANDLE_EOF) {
            return read_eof;
        }
        error = loia::format("stdin ReadFile failed with error {}", static_cast<u32>(code));
        return read_failed;
#else
        for (;;) {
            if (stop.stop_requested() || stop_reader_.load(loia::MemoryOrder::SeqCst)) {
                return read_stopped;
            }

            struct pollfd descriptors[2] = {{STDIN_FILENO, POLLIN, 0}, {reader_wake_[0], POLLIN, 0}};
            const int ready = ::poll(descriptors, 2, -1);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                error = loia::format("stdin poll failed: {}", std::error_code(errno, std::generic_category()).message());
                return read_failed;
            }
            if (descriptors[1].revents != 0) {
                return read_stopped;
            }
            if ((descriptors[0].revents & (POLLERR | POLLNVAL)) != 0) {
                error = "stdin poll reported an error";
                return read_failed;
            }
            if ((descriptors[0].revents & (POLLIN | POLLHUP)) == 0) {
                continue;
            }

            const ssize_t n = ::read(STDIN_FILENO, buffer, capacity);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;
                }
                error = loia::format("stdin read failed: {}", std::error_code(errno, std::generic_category()).message());
                return read_failed;
            }
            if (n == 0) {
                return read_eof;
            }
            return static_cast<int>(n);
        }
#endif
    }

    bool enqueue(ReaderEvent event) noexcept {
        bool schedule = false;
        try {
            const usize line_bytes = event.kind == ReaderEvent::Kind::LINE ? event.data.size() : 0;

            {
                auto state = queue_state_.lock();
                queue_cv_.wait(state, [&](const QueueState &s) {
                    if (stop_reader_.load(loia::MemoryOrder::Acquire) || fatal_.load(loia::MemoryOrder::Acquire)) {
                        return true;
                    }
                    if (s.queue.size() >= max_pending_lines) {
                        return false;
                    }
                    if (line_bytes != 0 && s.queued_bytes + line_bytes > max_pending_bytes) {
                        return false;
                    }
                    return true;
                });

                if (stop_reader_.load(loia::MemoryOrder::Acquire) || fatal_.load(loia::MemoryOrder::Acquire)) {
                    return false;
                }

                state->queue.push_back(loia::move(event));
                state->queued_bytes += line_bytes;
                if (!state->drain_scheduled) {
                    state->drain_scheduled = true;
                    schedule = true;
                }
            }

            if (schedule) {
                auto self = arc_from_this();
                asio::post(ioc_.get_executor(), [self]() { self->start_drain(); });
            }
            return true;
        } catch (...) {
            stop_reader_.store(true, loia::MemoryOrder::Release);
            queue_cv_.notify_all();
            post_reader_failure("stdin reader queue failure");
            return false;
        }
    }

    void post_reader_failure(const char *reason) noexcept {
        try {
            auto self = arc_from_this();
            const loia::String text = reason != nullptr ? loia::String(reason) : loia::String("stdin reader failure");
            asio::post(ioc_.get_executor(), [self, text]() { self->fatal_shutdown(text); });
        } catch (...) {}
    }

    void writer_main() noexcept {
#if !defined(_WIN32)
        original_stdout_flags_ = ::fcntl(STDOUT_FILENO, F_GETFL, 0);
        if (original_stdout_flags_ >= 0) {
            loia::ignore = ::fcntl(STDOUT_FILENO, F_SETFL, original_stdout_flags_ | O_NONBLOCK);
        }
#endif
        try {
            writer_loop();
        } catch (...) {
            post_writer_failure("stdout writer exception");
        }
#if !defined(_WIN32)
        if (original_stdout_flags_ >= 0) {
            loia::ignore = ::fcntl(STDOUT_FILENO, F_SETFL, original_stdout_flags_);
        }
#endif
        writer_exited_.store(true, loia::MemoryOrder::SeqCst);
        post_writer_exited();
    }

    void request_writer_abort() noexcept {
        writer_abort_.store(true, loia::MemoryOrder::SeqCst);
        {
            auto out = out_state_.lock();
            out->abort = true;
        }
        out_cv_.notify_all();
#if defined(_WIN32)
        if (writer_thread_.joinable()) {
            // CancelSynchronousIo can race the writer entering WriteFile after
            // observing writer_abort_ == false. Retry until the writer leaves
            // writer_loop() so post_writer_exited() cannot stall forever.
            if (HANDLE thread = thread_handle(writer_thread_); thread != nullptr) {
                ::CancelSynchronousIo(thread);
                while (!writer_exited_.load(loia::MemoryOrder::SeqCst) && ::WaitForSingleObject(thread, 1) == WAIT_TIMEOUT) {
                    ::CancelSynchronousIo(thread);
                }
            }
        }
#endif
    }

    // Tracks an in-flight stdout byte write under stdout_mutex without holding
    // publication_gate.state across the OS write call.
    struct StdoutWriteScope {
        bool active = false;
        bool failed = false;

        bool enter() noexcept {
            auto gate = publication_gate.state.lock();
            if (publication_gate.closing.load(loia::MemoryOrder::Acquire)) return false;
            ++gate->active_stdout_writes;
            active = true;
            return true;
        }

        ~StdoutWriteScope() noexcept {
            if (!active) return;
            {
                auto gate = publication_gate.state.lock();
                --gate->active_stdout_writes;
                if (failed) publication_gate.closing.store(true, loia::MemoryOrder::Release);
            }
            publication_gate.state_cv.notify_all();
        }
    };

    void writer_loop() {
        for (;;) {
            OutputMessage output;
            {
                auto out = out_state_.lock();
                out_cv_.wait(out, [&](const OutputState &s) {
                    return writer_abort_.load(loia::MemoryOrder::Acquire) || s.abort || !s.messages.empty() || s.graceful_stop;
                });

                if (writer_abort_.load(loia::MemoryOrder::Acquire) || out->abort) {
                    return;
                }
                if (out->messages.empty()) {
                    if (out->graceful_stop) {
                        return;
                    }
                    continue;
                }

                output = loia::move(out->messages.front());
                out->messages.pop_front();
            }

            const auto &message = output.wire;
            bool written = false;
            {
                auto stdout_lock = publication_gate.stdout_mutex.lock();
                StdoutWriteScope write_scope;
                if (!write_scope.enter()) return;
                written = write_report_bytes(message);
                if (!written && !writer_abort_.load(loia::MemoryOrder::Acquire)) {
                    write_scope.failed = true;
                }
            }

            {
                auto out = out_state_.lock();
                if (out->budget_used >= message.size()) {
                    out->budget_used -= message.size();
                } else {
                    out->budget_used = 0;
                }
                if (out->message_slots > 0) {
                    --out->message_slots;
                }
            }

            if (!written) {
                if (!writer_abort_.load(loia::MemoryOrder::Acquire)) {
                    post_writer_failure("stdout write failed");
                }
                return;
            }

            schedule_output_progress();
        }
    }

    bool write_report_bytes(loia::StrView message) {
        if (test_hooks_enabled()) {
            if (const auto *barrier = std::getenv("ENGRAVE_MCP_TEST_WRITE_BARRIER")) {
                const loia::String arm = loia::String(barrier) + ".arm";
                if (engrave::fs::exists(arm)) {
                    loia::ignore = engrave::fs::remove(arm);
                    std::fprintf(stderr, "WRITE_REGISTERED\n");
                    std::fflush(stderr);
                    while (!engrave::fs::exists(barrier)) loia::this_thread::sleep_for(loia::Duration::ms(1));
                }
            }
        }
        return write_all(message.data(), message.size());
    }

    // Called synchronously on the owner or audio lane while a PublicationScope
    // holds active_publications. Serializes JSON unlocked, then acquires only
    // stdout_mutex for the raw write. On terminal failure, fences closing and
    // returns the reason so the caller can release its publication token and
    // task count before calling post_writer_failure(reason).
    const char *publish_report(const Json &id, Json payload, bool modern) noexcept {
        auto fence_failure = [this](const char *reason) noexcept {
            publication_gate.mark_closing();
            {
                auto out = out_state_.lock();
                out->abort = true;
                out->messages.clear();
            }
            out_cv_.notify_all();
            return reason;
        };
        try {
            if (payload.is_null()) return fence_failure("published report unavailable");
            Json result;
            try {
                result = make_tool_result(payload, true);
            } catch (...) {
                Json paths = make_array();
                if (const auto *artifacts = payload["artifacts"].try_array()) {
                    loia::JsonArray list;
                    list.reserve(artifacts->size());
                    for (const auto &a : *artifacts) list.push_back(json_at(a, "path"));
                    paths = Json(loia::move(list));
                } else {
                    paths = json_value<Json>(json_at(payload, "error"), "published_artifacts", make_array());
                }
                result = make_tool_result(json_obj({{"ok", false},
                                                    {"error", json_obj({{"code", json_enum_name(api::HostErrorCode::ENGINE_FAILURE)},
                                                                        {"message", "Completed export wrapper failed"},
                                                                        {"published_artifacts", loia::move(paths)}})}}));
            }
            if (modern) add_modern_result_fields(result);
            auto wire = music::dump_json(json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(result)}}));
            wire.push_back('\n');
            if (wire.size() > max_response_bytes) return fence_failure("published report exceeds limit");
            bool written = false;
            {
                auto stdout_lock = publication_gate.stdout_mutex.lock();
                StdoutWriteScope write_scope;
                if (write_scope.enter()) {
                    written = write_report_bytes(wire);
                    if (!written) write_scope.failed = true;
                }
            }
            if (!written) return fence_failure("stdout write failed");
            return nullptr;
        } catch (...) {
            return fence_failure("cannot construct published report");
        }
    }

    bool write_all(const char *data, usize size) noexcept {
        usize offset = 0;
#if defined(_WIN32)
        const auto raw = _get_osfhandle(_fileno(stdout));
        if (raw < 0) {
            return false;
        }
        HANDLE handle = reinterpret_cast<HANDLE>(raw);
        while (offset < size) {
            if (writer_abort_.load(loia::MemoryOrder::SeqCst)) {
                return false;
            }
            const usize remaining = size - offset;
            const DWORD chunk = static_cast<DWORD>(remaining < 0x7fffffffu ? remaining : 0x7fffffffu);
            DWORD written = 0;
            if (!::WriteFile(handle, data + offset, chunk, &written, nullptr)) {
                // Broken pipe, closed reader and cancellation are all fatal;
                // the owner decides how to unwind pending work.
                return false;
            }
            if (written == 0) {
                return false;
            }
            offset += written;
        }
        return true;
#else
        while (offset < size) {
            if (writer_abort_.load(loia::MemoryOrder::SeqCst)) {
                return false;
            }
            const usize remaining = size - offset;
            const ssize_t n = ::write(STDOUT_FILENO, data + offset, remaining);
            if (n > 0) {
                offset += static_cast<usize>(n);
                continue;
            }
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    struct pollfd descriptor;
                    descriptor.fd = STDOUT_FILENO;
                    descriptor.events = static_cast<short>(POLLOUT);
                    descriptor.revents = 0;
                    const int ready = ::poll(&descriptor, 1, 5);
                    if (ready < 0 && errno == EINTR) {
                        continue;
                    }
                    if (ready < 0) {
                        return false;
                    }
                    continue;
                }
                return false;
            }
            return false;
        }
        return true;
#endif
    }

    void schedule_output_progress() noexcept {
        if (output_progress_pending_.exchange(true, loia::MemoryOrder::AcqRel)) {
            return;
        }
        try {
            auto self = arc_from_this();
            asio::post(ioc_.get_executor(), [self]() {
                self->output_progress_pending_.store(false, loia::MemoryOrder::Release);
                self->resume_output_waiters();
                self->maybe_finish_graceful();
            });
        } catch (...) {
            output_progress_pending_.store(false, loia::MemoryOrder::Release);
        }
    }

    [[noreturn]] void post_writer_failure(const char *reason) noexcept {
        bool primary = false;
        {
            auto gate = publication_gate.state.lock();
            publication_gate.closing.store(true, loia::MemoryOrder::Release); // fences both admission and queued owner starts
            primary = !gate->exit74_claimed;
            if (primary) gate->exit74_claimed = true;
        }
        publication_gate.state_cv.notify_all();
        if (!primary) {
            auto gate = publication_gate.state.lock();
            publication_gate.state_cv.wait(gate, [] { return false; });
        }
        if (test_hooks_enabled()) {
            if (const auto *barrier = std::getenv("ENGRAVE_MCP_TEST_CLOSING_BARRIER")) {
                std::fprintf(stderr, "CLOSING_REGISTERED\n");
                std::fflush(stderr);
                while (!engrave::fs::exists(barrier)) {
                    loia::this_thread::sleep_for(loia::Duration::ms(1));
                }
            }
        }
        {
            auto out = out_state_.lock();
            out->abort = true;
            out->messages.clear();
        }
        out_cv_.notify_all();
        // Active owner and audio-lane tasks clean up their staging; active exports
        // also cancel on `closing` and finish any already-committed publication.
        // Never wait indefinitely for engine/filesystem work; exit also reports
        // possibly unfinished cleanup.
        bool cleaned = false;
        {
            auto gate = publication_gate.state.lock();
            cleaned = publication_gate.state_cv.wait_for(gate, loia::Duration::ms(500), [](const PublicationGate::State &s) {
                return s.active_tasks == 0 && s.active_publications == 0;
            });
        }
        try {
            terminal_diagnostic(
                loia::format("mcp transport terminal: {}; exit 74 after publication cleanup; cleanup failures={}{}", reason,
                             publication_gate.cleanup_failures.load(loia::MemoryOrder::Acquire),
                             cleaned ? "; owners cleaned; directories may remain\n" : "; cleanup timed out; staging may remain\n"));
        } catch (...) {}
        std::_Exit(74);
    }

    void post_writer_exited() noexcept {
        try {
            auto self = arc_from_this();
            asio::post(ioc_.get_executor(), [self]() {
                self->resume_output_waiters();
                // No response producer can legitimately still be waiting:
                // graceful stop is only requested with no in-flight calls,
                // and fatal stop aborts all waiters. The guard is released
                // only here, after the writer thread can no longer post.
                self->work_.reset();
            });
        } catch (...) {}
    }

    bool output_closed() noexcept {
        auto out = out_state_.lock();
        return out->abort || out->graceful_stop || writer_abort_.load(loia::MemoryOrder::Acquire);
    }

    bool try_reserve_output(usize bytes) noexcept {
        auto out = out_state_.lock();
        if (out->abort || out->graceful_stop || writer_abort_.load(loia::MemoryOrder::Acquire)) {
            return false;
        }
        if (out->message_slots >= max_output_messages) {
            return false;
        }
        if (out->budget_used + bytes > output_budget_bytes) {
            return false;
        }
        out->budget_used += bytes;
        ++out->message_slots;
        return true;
    }

    void release_output_reservation(usize reserved) noexcept {
        {
            auto out = out_state_.lock();
            if (out->budget_used >= reserved) {
                out->budget_used -= reserved;
            } else {
                out->budget_used = 0;
            }
            if (out->message_slots > 0) {
                --out->message_slots;
            }
        }
        resume_output_waiters();
    }

    bool commit_output(usize reserved, loia::String &message) noexcept {
        const usize actual = message.size();
        try {
            auto out = out_state_.lock();
            if (out->abort || writer_abort_.load(loia::MemoryOrder::Acquire)) {
                if (out->budget_used >= reserved) {
                    out->budget_used -= reserved;
                } else {
                    out->budget_used = 0;
                }
                if (out->message_slots > 0) {
                    --out->message_slots;
                }
                return false;
            }
            try {
                out->messages.push_back({loia::move(message)});
            } catch (...) {
                if (out->budget_used >= reserved) {
                    out->budget_used -= reserved;
                } else {
                    out->budget_used = 0;
                }
                if (out->message_slots > 0) {
                    --out->message_slots;
                }
                return false;
            }
            if (out->budget_used >= reserved) {
                out->budget_used -= reserved;
            } else {
                out->budget_used = 0;
            }
            out->budget_used += actual;
        } catch (...) {
            return false;
        }
        out_cv_.notify_one();
        return true;
    }

    asio::awaitable<void> wait_for_output_room() {
        if (fatal_.load(loia::MemoryOrder::Acquire)) {
            co_return;
        }
        auto token = asio::use_awaitable;
        co_await asio::async_initiate<decltype(token), void()>(
            [this](auto handler) {
                output_waiters_.push_back(OutputWaiter::from([h = loia::move(handler)]() mutable noexcept {
                    try {
                        auto fn = loia::move(h);
                        fn();
                    } catch (...) {}
                }));
            },
            token);
    }

    void resume_output_waiters() noexcept {
        while (!output_waiters_.empty()) {
            ArmedWaiter armed(loia::move(output_waiters_.front()));
            output_waiters_.pop_front();
            try {
                asio::post(ioc_.get_executor(), loia::move(armed));
            } catch (...) {
                // ArmedWaiter's destructor resumes the suspended coroutine inline if post threw before moving.
            }
        }
    }

    asio::awaitable<WireStatus> send_wire(const Json &value) {
        if (fatal_.load(loia::MemoryOrder::Acquire)) {
            co_return WireStatus::FAILED;
        }

        for (;;) {
            if (fatal_.load(loia::MemoryOrder::Acquire)) {
                co_return WireStatus::FAILED;
            }
            if (try_reserve_output(max_response_bytes)) {
                break;
            }
            if (output_closed()) {
                co_return WireStatus::FAILED;
            }
            co_await wait_for_output_room();
        }

        loia::String wire;
        try {
            wire = music::dump_json(value);
            wire.push_back('\n');
        } catch (...) {
            release_output_reservation(max_response_bytes);
            fatal_shutdown("cannot serialise MCP response");
            co_return WireStatus::FAILED;
        }

        if (wire.size() > max_response_bytes) {
            release_output_reservation(max_response_bytes);
            co_return WireStatus::TOO_LARGE;
        }

        if (!commit_output(max_response_bytes, wire)) {
            fatal_shutdown("cannot queue MCP response");
            co_return WireStatus::FAILED;
        }
        co_return WireStatus::OK;
    }

    asio::awaitable<WireStatus> send_result_status(const Json &id, Json result, bool modern = false) {
        try {
            if (modern) add_modern_result_fields(result);
            loia::JsonObject response = loia::JsonObject::sorted();
            response.set("jsonrpc", "2.0");
            response.set("id", id);
            response.set("result", loia::move(result));
            co_return co_await send_wire(Json(loia::move(response)));
        } catch (...) {
            fatal_shutdown("cannot build MCP result response");
            co_return WireStatus::FAILED;
        }
    }

    asio::awaitable<bool> send_error(const Json &id, int code, loia::StrView message, Json data = nullptr) {
        try {
            loia::JsonObject err_obj = loia::JsonObject::sorted();
            err_obj.set("code", code);
            err_obj.set("message", message);
            if (!data.is_null()) err_obj.set("data", loia::move(data));

            loia::JsonObject error = loia::JsonObject::sorted();
            error.set("jsonrpc", "2.0");
            error.set("id", is_valid_id(id) ? id : Json(nullptr));
            error.set("error", Json(loia::move(err_obj)));
            const WireStatus status = co_await send_wire(Json(loia::move(error)));
            if (status == WireStatus::TOO_LARGE) {
                fatal_shutdown("MCP error response exceeded the 16 MiB limit");
            }
            co_return status == WireStatus::OK;
        } catch (...) {
            fatal_shutdown("cannot build MCP error response");
            co_return false;
        }
    }

    // Generic protocol results: if the response is over budget, replace it
    // with a bounded protocol resource error rather than silently dropping it.
    asio::awaitable<bool> send_result(const Json &id, Json result) {
        const WireStatus status = co_await send_result_status(id, loia::move(result));
        if (status == WireStatus::OK) {
            co_return true;
        }
        if (status == WireStatus::TOO_LARGE && !fatal_.load(loia::MemoryOrder::Acquire)) {
            co_return co_await send_error(id, -32603, "Internal error: response exceeds the 16 MiB transport limit");
        }
        co_return false;
    }

    void start_drain() noexcept {
        if (fatal_.load(loia::MemoryOrder::Acquire)) {
            auto state = queue_state_.lock();
            state->drain_scheduled = false;
            return;
        }
        try {
            auto self = arc_from_this();
            asio::co_spawn(ioc_.get_executor(), [self]() -> asio::awaitable<void> { co_await self->drain_loop(); }, asio::detached);
        } catch (...) {
            {
                auto state = queue_state_.lock();
                state->drain_scheduled = false;
            }
            fatal_shutdown("cannot start MCP input dispatcher");
        }
    }

    asio::awaitable<void> drain_loop() {
        try {
            usize processed = 0;
            for (;;) {
                ReaderEvent event;
                {
                    auto state = queue_state_.lock();
                    if (fatal_.load(loia::MemoryOrder::Acquire) || state->queue.empty()) {
                        state->drain_scheduled = false;
                        break;
                    }

                    event = loia::move(state->queue.front());
                    state->queue.pop_front();
                    if (event.kind == ReaderEvent::Kind::LINE) {
                        state->queued_bytes -= event.data.size();
                    }
                }
                queue_cv_.notify_all();

                if (!co_await process_event(event)) {
                    {
                        auto state = queue_state_.lock();
                        state->drain_scheduled = false;
                    }
                    break;
                }

                if (++processed >= drain_batch) {
                    processed = 0;
                    // Yield so queued owner completions and timers run even
                    // while input is continuously available.
                    co_await asio::post(ioc_.get_executor(), asio::use_awaitable);
                }
            }
        } catch (...) {
            {
                auto state = queue_state_.lock();
                state->drain_scheduled = false;
            }
            fatal_shutdown("MCP input dispatch failed");
        }

        maybe_finish_graceful();
    }

    asio::awaitable<bool> process_event(ReaderEvent &event) {
        switch (event.kind) {
            case ReaderEvent::Kind::LINE: co_return co_await handle_line(event.data);

            case ReaderEvent::Kind::OVERSIZE: co_return co_await send_error(nullptr, -32700, "Parse error: line exceeds 4 MiB limit");

            case ReaderEvent::Kind::ERROR:
                std::fprintf(stderr, "stdin read error: %s\n", event.data.c_str());
                std::fflush(stderr);
                fatal_shutdown(loia::String("stdin read error: ") + event.data);
                co_return false;

            case ReaderEvent::Kind::EOF:
                eof_ = true;
                // This cancels queued engine work, but running committed
                // operations still complete and their responses are drained.
                shutdown_once();
                co_return false;
        }
        co_return false;
    }

    asio::awaitable<bool> handle_line(loia::StrView line) {
        bool only_ws = true;
        for (unsigned char ch : line) {
            if (!std::isspace(ch)) {
                only_ws = false;
                break;
            }
        }
        if (only_ws) {
            co_return true;
        }
        co_return co_await process_line(line);
    }

    asio::awaitable<bool> process_line(loia::StrView line) {
        auto parsed = loia::parse_json(line, {.max_depth = 64, .sort_keys = true});
        if (!parsed) {
            if (parsed.error().code == loia::JsonErrorCode::DepthExceeded) {
                co_return co_await send_error(nullptr, -32600, "Invalid Request: JSON nesting exceeds 64 levels");
            }
            co_return co_await send_error(nullptr, -32700, "Parse error");
        }
        Json req = loia::move(*parsed);

        if (req.is_array()) {
            co_return co_await send_error(nullptr, -32600, "Batch requests are not supported");
        }
        if (!req.is_object()) {
            co_return co_await send_error(nullptr, -32600, "Invalid Request");
        }

        // Deferred protocol error, delivered after the try/catch because a
        // coroutine handler must not suspend.
        int protocol_error_code = 0;
        loia::String protocol_error_message;
        Json protocol_error_id = nullptr;
        try {
            const loia::JsonRef id_ref = req["id"];
            auto fallback_id = [&]() -> Json { return is_valid_id(id_ref) ? *id_ref.ptr() : Json(nullptr); };

            if (const auto version = req["jsonrpc"].try_str(); !version || *version != "2.0") {
                co_return co_await send_error(fallback_id(), -32600, "Invalid Request: invalid or missing jsonrpc version");
            }

            const auto method_sv = req["method"].try_str();
            if (!method_sv) {
                co_return co_await send_error(fallback_id(), -32600, "Invalid Request: method must be a string");
            }

            loia::String method(*method_sv);

            if (!id_ref) {
                if (method == "notifications/initialized") {
                    if (state_ == ServerState::INITIALIZED_PENDING) {
                        state_ = ServerState::READY;
                    }
                } else if (method == "notifications/cancelled") {
                    handle_cancelled(req);
                }
                co_return true;
            }

            if (!is_valid_id(id_ref)) {
                co_return co_await send_error(nullptr, -32600, "Invalid Request: id must be a string or integer");
            }
            const Json &id = *id_ref.ptr();

            for (const auto &call : inflight_) {
                if (call->id == id) {
                    // The original request still owns this id. Returning the
                    // duplicate with a null id avoids two responses that
                    // claim the same request id.
                    co_return co_await send_error(nullptr, -32600, "Invalid Request: request id is already in flight");
                }
            }

            Json params = make_object();
            if (const loia::JsonRef req_params = req["params"]) {
                if (!req_params.is_object()) {
                    co_return co_await send_error(id, -32602, "Invalid params: must be an object");
                }
                params = *req_params.ptr();
            }

            const loia::JsonRef meta = params["_meta"];
            if (meta && !meta.is_object()) {
                co_return co_await send_error(id, -32602, "Invalid params: _meta must be an object");
            }
            const bool modern = method == "server/discover" || (method != "initialize" && meta && has_modern_meta_key(meta));
            if (modern) {
                if (!meta) {
                    co_return co_await send_error(id, -32602, "Invalid params: _meta object required");
                }
                const auto requested = meta[protocol_version_key].try_str();
                if (!requested) {
                    co_return co_await send_error(id, -32602, "Invalid params: _meta protocol version string required");
                }
                if (*requested != modern_version) {
                    Json data = json_obj({{"supported", supported_versions()}, {"requested", *requested}});
                    co_return co_await send_error(id, -32022, "Unsupported protocol version", loia::move(data));
                }
                if (!meta[client_capabilities_key].is_object()) {
                    co_return co_await send_error(id, -32602, "Invalid params: _meta client capabilities object required");
                }
                if (const loia::JsonRef client_info = meta[client_info_key]; client_info && !valid_client_info(client_info)) {
                    co_return co_await send_error(id, -32602, "Invalid params: _meta client info requires name and version strings");
                }
                if (const loia::JsonRef log_level = meta[log_level_key]; log_level && !valid_log_level(log_level)) {
                    co_return co_await send_error(id, -32602, "Invalid params: _meta logLevel must be a valid logging level");
                }
            }

            if (method == "server/discover") {
                const auto instructions = server_instructions();
                Json result = json_obj({{"supportedVersions", supported_versions()},
                                        {"capabilities", json_obj({{"tools", make_object()}})},
                                        {"instructions", instructions}});
                add_modern_result_fields(result);
                add_cache_fields(result);
                co_return co_await send_result(id, loia::move(result));
            }

            if (method == "initialize") {
                if (state_ != ServerState::UNINITIALIZED) {
                    co_return co_await send_error(id, -32600, "Server already initialized");
                }
                const auto proto_ver = params["protocolVersion"].try_str();
                if (!proto_ver) {
                    co_return co_await send_error(id, -32602, "Invalid params: protocolVersion string required");
                }
                if (!params["capabilities"].is_object()) {
                    co_return co_await send_error(id, -32602, "Invalid params: capabilities object required");
                }
                const loia::JsonRef client_info = params["clientInfo"];
                if (!client_info.is_object()) {
                    co_return co_await send_error(id, -32602, "Invalid params: clientInfo object required");
                }
                if (!valid_client_info(client_info)) {
                    co_return co_await send_error(id, -32602, "Invalid params: clientInfo name and version strings required");
                }

                loia::StrView version = *proto_ver;
                if (version != oldest_legacy_version) version = latest_legacy_version;
                const auto instructions = server_instructions();
                Json result = json_obj({{"protocolVersion", version},
                                        {"capabilities", json_obj({{"tools", make_object()}})},
                                        {"serverInfo", server_info()},
                                        {"instructions", instructions}});
                if (!co_await send_result(id, loia::move(result))) {
                    co_return false;
                }
                state_ = ServerState::INITIALIZED_PENDING;
                co_return true;
            }

            if (method == "ping") {
                Json result = make_object();
                if (modern) add_modern_result_fields(result);
                co_return co_await send_result(id, loia::move(result));
            }

            if (method == "tools/list") {
                if (!modern && state_ != ServerState::READY) {
                    co_return co_await send_error(id, -32600, "Tools available only after initialized notification");
                }

                Json tools_raw;
                bool list_tools_failed = false;
                loia::String list_tools_error;
                try {
                    tools_raw = list_tools_();
                } catch (const std::exception &e) {
                    list_tools_failed = true;
                    list_tools_error = loia::String("Tool list callback error: ") + e.what();
                } catch (...) {
                    list_tools_failed = true;
                    list_tools_error = "Unknown tool list callback error";
                }
                if (list_tools_failed) {
                    co_return co_await send_error(id, -32603, list_tools_error);
                }

                Json tools_list = make_array();
                if (tools_raw.is_array()) {
                    tools_list = loia::move(tools_raw);
                } else if (const loia::JsonRef nested = tools_raw["tools"]; nested.is_array()) {
                    tools_list = *nested.ptr();
                }

                Json result = json_obj({{"tools", loia::move(tools_list)}});
                if (modern) {
                    add_modern_result_fields(result);
                    add_cache_fields(result);
                }
                co_return co_await send_result(id, loia::move(result));
            }

            if (method == "tools/call") {
                if (!modern && state_ != ServerState::READY) {
                    co_return co_await send_error(id, -32600, "Tools available only after initialized notification");
                }
                const auto tool_name_sv = params["name"].try_str();
                if (!tool_name_sv) {
                    co_return co_await send_error(id, -32602, "Invalid params: tool name required and must be a string");
                }

                loia::String tool_name(*tool_name_sv);
                Json arguments = make_object();
                if (const loia::JsonRef args_ref = params["arguments"]) {
                    if (!args_ref.is_object()) {
                        co_return co_await send_error(id, -32602, "Invalid params: arguments must be an object");
                    }
                    arguments = *args_ref.ptr();
                }

                if (inflight_.size() >= max_inflight_calls) {
                    co_return co_await send_error(id, -32000, "Server overload: 64 outstanding tool calls already in flight");
                }

                if (!tool_exists_(tool_name)) {
                    co_return co_await send_error(id, -32602, loia::String("Unknown tool: ") + tool_name);
                }

                co_return co_await start_tool_call(id, loia::move(tool_name), loia::move(arguments), modern);
            }

            co_return co_await send_error(id, -32601, loia::String("Method not found: ") + method);
        } catch (...) {
            protocol_error_code = -32603;
            protocol_error_message = "Internal error";
            if (const loia::JsonRef id_ref = req["id"]; is_valid_id(id_ref)) {
                protocol_error_id = *id_ref.ptr();
            }
        }

        co_return co_await send_error(protocol_error_id, protocol_error_code, protocol_error_message);
    }

    void handle_cancelled(const Json &req) noexcept {
        try {
            const loia::JsonRef request_id_ref = req["params"]["requestId"];
            if (!is_valid_id(request_id_ref)) {
                return;
            }

            // Terminal cancellation is cooperative: it only takes effect
            // before the tool callback yields its result. Once run_tool_call
            // has a payload it disables incoming cancellation, so a late
            // cancellation can neither discard the payload nor replace it
            // with an error.
            const Json &request_id = *request_id_ref.ptr();
            loia::Optional<CallStatePtr> target;
            for (const auto &call : inflight_) {
                if (call->id == request_id) {
                    target = call;
                    break;
                }
            }

            if (target) {
                auto &call = *target;
                const bool first = !call->cancel_requested;
                call->cancel_requested = true;
                {
                    auto response = call->execution->response.lock();
                    response->cancel_before_publication = true;
                }
                publication_gate.notify_state_change();
                call->cancel->emit(asio::cancellation_type::terminal);
                if (first && call->live_export && !call->tool_finished &&
                    call->execution->state.load(loia::MemoryOrder::Acquire) == ExecutionState::EXECUTING) {
                    const auto watchdog_timeout = test_hook_ms("ENGRAVE_MCP_TEST_WATCHDOG_MS", 1, loia::Duration::s(5));
                    auto timer = loia::make_arc<asio::steady_timer>(ioc_, asio::chrono::milliseconds(watchdog_timeout.as_ms()));
                    call->watchdog = timer;
                    auto self = arc_from_this();
                    timer->async_wait([self, target = call, timer](const asio::error_code &error) {
                        if (error || target->tool_finished || target->response_started ||
                            target->execution->state.load(loia::MemoryOrder::Acquire) != ExecutionState::EXECUTING) {
                            return;
                        }
                        auto running = ExecutionState::EXECUTING;
                        if (!target->execution->state.compare_exchange_strong(running, ExecutionState::WATCHDOG_TERMINATING,
                                                                              loia::MemoryOrder::AcqRel)) {
                            return;
                        }
                        publication_gate.notify_state_change();
                        if (test_hooks_enabled()) {
                            std::fprintf(stderr, "WATCHDOG_CLAIMED\n");
                            std::fflush(stderr);
                        }
                        target->response_started = true;
                        // Decoupled exit waits for all committed reports. The
                        // identity check still prevents an old exit killing new work.
                        const char *barrier = test_hooks_enabled() ? std::getenv("ENGRAVE_MCP_TEST_WATCHDOG_BARRIER") : nullptr;
                        const loia::String barrier_path(barrier ? barrier : "");
                        const loia::Duration settle = test_hook_ms("ENGRAVE_MCP_TEST_WATCHDOG_SETTLE_MS", 0, loia::Duration::ms(250));
                        const bool spawned = loia::Thread::spawn_detached([execution = target->execution, barrier_path, settle] {
                            // The barrier replaces the settle delay so tests can order the
                            // fence check after another request's publication starts.
                            if (barrier_path.empty()) {
                                loia::this_thread::sleep_for(settle);
                            } else {
                                while (!engrave::fs::exists(barrier_path)) {
                                    loia::this_thread::sleep_for(loia::Duration::ms(1));
                                }
                            }
                            auto gate = publication_gate.state.lock();
                            if (!publication_gate.closing.load(loia::MemoryOrder::Acquire) &&
                                (gate->active_publications > 0 || gate->active_stdout_writes > 0)) {
                                if (test_hooks_enabled()) {
                                    std::fprintf(stderr, "WATCHDOG_LOCK_WAITING\n");
                                    std::fflush(stderr);
                                }
                                publication_gate.state_cv.wait(gate, [](const PublicationGate::State &s) {
                                    return publication_gate.closing.load(loia::MemoryOrder::Acquire) ||
                                           (s.active_publications == 0 && s.active_stdout_writes == 0);
                                });
                            }
                            if (!publication_gate.closing.load(loia::MemoryOrder::Acquire) &&
                                execution->state.load(loia::MemoryOrder::Acquire) == ExecutionState::WATCHDOG_TERMINATING) {
                                std::_Exit(70);
                            }
                        });
                        if (!spawned) {
                            // Keep the session loop dispatching if the OS rejects thread creation.
                            asio::co_spawn(
                                self->ioc_,
                                [self, execution = target->execution, barrier_path, settle]() -> asio::awaitable<void> {
                                    asio::steady_timer fallback(self->ioc_);
                                    if (barrier_path.empty()) {
                                        fallback.expires_after(asio::chrono::milliseconds(settle.as_ms()));
                                        auto [ec] = co_await fallback.async_wait(asio::as_tuple(asio::use_awaitable));
                                        if (ec) co_return;
                                    } else {
                                        while (!engrave::fs::exists(barrier_path)) {
                                            if (publication_gate.closing.load(loia::MemoryOrder::Acquire) ||
                                                execution->state.load(loia::MemoryOrder::Acquire) != ExecutionState::WATCHDOG_TERMINATING) {
                                                co_return;
                                            }
                                            fallback.expires_after(asio::chrono::milliseconds(1));
                                            auto [ec] = co_await fallback.async_wait(asio::as_tuple(asio::use_awaitable));
                                            if (ec) co_return;
                                        }
                                    }
                                    bool logged_wait = false;
                                    for (;;) {
                                        if (publication_gate.closing.load(loia::MemoryOrder::Acquire) ||
                                            execution->state.load(loia::MemoryOrder::Acquire) != ExecutionState::WATCHDOG_TERMINATING) {
                                            co_return;
                                        }
                                        {
                                            auto gate = publication_gate.state.lock();
                                            if (!publication_gate.closing.load(loia::MemoryOrder::Acquire) &&
                                                gate->active_publications == 0 && gate->active_stdout_writes == 0) {
                                                if (execution->state.load(loia::MemoryOrder::Acquire) ==
                                                    ExecutionState::WATCHDOG_TERMINATING) {
                                                    std::_Exit(70);
                                                }
                                                co_return;
                                            }
                                        }
                                        if (!logged_wait && test_hooks_enabled()) {
                                            logged_wait = true;
                                            std::fprintf(stderr, "WATCHDOG_LOCK_WAITING\n");
                                            std::fflush(stderr);
                                        }
                                        fallback.expires_after(asio::chrono::milliseconds(1));
                                        auto [ec] = co_await fallback.async_wait(asio::as_tuple(asio::use_awaitable));
                                        if (ec) co_return;
                                    }
                                },
                                asio::detached);
                        }
                        if (!target->modern) {
                            asio::co_spawn(
                                self->ioc_,
                                [self, target]() -> asio::awaitable<void> {
                                    loia::ignore =
                                        co_await self->send_error(target->id, -32603,
                                                                  "Live export cancellation watchdog expired after 5 seconds; session "
                                                                  "terminates if export remains blocked");
                                },
                                asio::detached);
                        }
                    });
                }
                if (test_hooks_enabled()) {
                    std::fprintf(stderr, "CANCEL_HANDLED\n");
                    std::fflush(stderr);
                }
            }
        } catch (...) {}
    }

    asio::awaitable<bool> start_tool_call(const Json &id, loia::String name, Json arguments, bool modern) {
        loia::Optional<CallStatePtr> call_slot;
        bool allocation_failed = false;
        try {
            auto cancel_sig = loia::try_make_arc<asio::cancellation_signal>();
            auto exec = loia::try_make_arc<RequestExecution>();
            if (!cancel_sig || !exec) {
                allocation_failed = true;
            } else {
                call_slot = loia::try_make_arc<CallState>(loia::move(*cancel_sig), loia::move(*exec));
                if (!call_slot) {
                    allocation_failed = true;
                } else {
                    auto &call = *call_slot;
                    call->id = id;
                    call->modern = modern;
                    call->live_export = name == "score_export";
                    if (call->live_export) {
                        call->execution->report = [self = arc_from_this(), id, modern](Json payload) -> const char * {
                            return self->publish_report(id, loia::move(payload), modern);
                        };
                        call->execution->abort_transport = [self = arc_from_this()](const char *reason) {
                            self->post_writer_failure(reason);
                        };
                    }
                    inflight_.push_back(call);
                }
            }
        } catch (...) {
            allocation_failed = true;
        }
        if (allocation_failed) {
            co_return co_await send_error(id, -32603, "Internal error: unable to start tool call");
        }

        auto call = *call_slot;
        bool spawn_failed = false;
        try {
            auto self = arc_from_this();
            asio::co_spawn(
                ioc_.get_executor(),
                [self, call, name = loia::move(name), arguments = loia::move(arguments)]() mutable -> asio::awaitable<void> {
                    co_await self->run_tool_call(call, loia::move(name), loia::move(arguments));
                },
                asio::bind_cancellation_slot(
                    call->cancel->slot(), [self, call](std::exception_ptr error) { self->on_call_completion(call, loia::move(error)); }));
        } catch (...) {
            spawn_failed = true;
        }
        if (spawn_failed) {
            erase_inflight(call);
            if (call->response_started || call->execution->was_reported()) {
                co_return true;
            }
            co_return co_await send_error(id, -32603, "Internal error: unable to start tool call");
        }
        co_return true;
    }

    void on_call_completion(CallStatePtr call, std::exception_ptr error) noexcept {
        try {
            auto self = arc_from_this();
            asio::co_spawn(
                ioc_.get_executor(), [self, call, error]() -> asio::awaitable<void> { co_await self->finish_call(call, error); },
                asio::detached);
        } catch (...) {
            erase_inflight(call);
            maybe_finish_graceful();
        }
    }

    asio::awaitable<void> run_tool_call(CallStatePtr call, loia::String name, Json arguments) {
        enum class FailureDelivery { NONE, CANCELLED, TOOL_ERROR, GENERIC };
        FailureDelivery delivery = FailureDelivery::NONE;
        api::HostErrorCode error_code = api::HostErrorCode::ENGINE_FAILURE;
        loia::String error_message;

        try {
            Json payload = co_await call_tool_(loia::move(name), loia::move(arguments), call->execution);
            call->tool_finished = true;
            if (call->watchdog) (*call->watchdog)->cancel();

            // The callback returned success. From here on cancellation must
            // not turn a committed operation into an error; late
            // notifications/cancelled are ignored by this coroutine.
            co_await asio::this_coro::reset_cancellation_state(asio::disable_cancellation());

            if (fatal_.load(loia::MemoryOrder::Acquire)) {
                call->response_started = true;
                erase_inflight(call);
                maybe_finish_graceful();
                co_return;
            }
            if (call->execution->was_reported()) {
                call->response_started = true;
                erase_inflight(call);
                maybe_finish_graceful();
                co_return;
            }
            if (!payload["ok"].is_bool()) {
                co_await deliver_tool_error(call, api::HostErrorCode::ENGINE_FAILURE,
                                            "Tool result must be an envelope with a boolean ok field");
                co_return;
            }

            Json result = make_tool_result(loia::move(payload));
            co_await deliver_tool_result(call, loia::move(result));
            co_return;
        } catch (const std::system_error &error) {
            if (call->cancel_requested && is_operation_aborted_code(error)) {
                delivery = FailureDelivery::CANCELLED;
            } else if (is_operation_aborted_code(error)) {
                delivery = FailureDelivery::TOOL_ERROR;
                error_code = api::HostErrorCode::CANCELLED;
                error_message = "Session is shutting down";
            } else {
                delivery = FailureDelivery::GENERIC;
                error_message = error.what();
            }
        } catch (const std::exception &error) {
            delivery = FailureDelivery::GENERIC;
            error_message = error.what();
        } catch (...) {
            delivery = FailureDelivery::GENERIC;
            error_message = "Unknown application error";
        }

        call->tool_finished = true;
        if (call->watchdog) (*call->watchdog)->cancel();
        co_await asio::this_coro::reset_cancellation_state(asio::disable_cancellation());

        switch (delivery) {
            case FailureDelivery::CANCELLED:
                call->response_started = true; // The completion handler must also leave this request silent.
                erase_inflight(call);
                maybe_finish_graceful();
                break;
            case FailureDelivery::TOOL_ERROR: co_await deliver_tool_error(call, error_code, loia::move(error_message)); break;
            case FailureDelivery::GENERIC: co_await deliver_generic_error(call, loia::move(error_message)); break;
            case FailureDelivery::NONE: break;
        }
        co_return;
    }

    Json make_tool_error_result(api::HostErrorCode code, loia::StrView message) const {
        loia::String bounded_message(message);
        bounded_message.resize(utf8_prefix(bounded_message, api::diagnostic_max_bytes));
        auto result = make_tool_result(
            json_obj({{"ok", false}, {"error", json_obj({{"code", json_enum_name(code)}, {"message", bounded_message}})}}));
        if (auto *content = result.find("content")) {
            if (auto *arr = content->try_array(); arr && !arr->empty()) {
                json_set((*arr)[0], "text", bounded_message);
            }
        }
        return result;
    }

    asio::awaitable<void> deliver_tool_result(CallStatePtr call, Json result) {
        if (call->response_started || call->execution->was_reported() || (call->modern && call->cancel_requested) ||
            fatal_.load(loia::MemoryOrder::Acquire)) {
            call->response_started = true;
            erase_inflight(call);
            maybe_finish_graceful();
            co_return;
        }
        call->response_started = true;

        const WireStatus status = co_await send_result_status(call->id, loia::move(result), call->modern);
        if (status == WireStatus::TOO_LARGE && !fatal_.load(loia::MemoryOrder::Acquire)) {
            Json fallback =
                make_tool_error_result(api::HostErrorCode::RESOURCE_LIMIT, "Tool response exceeds the 16 MiB transport limit; "
                                                                           "the requested operation may already have completed.");
            const WireStatus fallback_status = co_await send_result_status(call->id, loia::move(fallback), call->modern);
            if (fallback_status == WireStatus::TOO_LARGE) {
                fatal_shutdown("tool resource-limit response exceeded 16 MiB");
            }
        } else if (status == WireStatus::FAILED) {
            // The connection is already failing; stop producing output.
        }

        erase_inflight(call);
        maybe_finish_graceful();
        co_return;
    }

    asio::awaitable<void> deliver_tool_error(const CallStatePtr &call, api::HostErrorCode code, loia::String message) {
        if (call->response_started || call->execution->was_reported() || (call->modern && call->cancel_requested) ||
            fatal_.load(loia::MemoryOrder::Acquire)) {
            call->response_started = true;
            erase_inflight(call);
            maybe_finish_graceful();
            co_return;
        }
        call->response_started = true;

        Json result = make_tool_error_result(code, message);
        const WireStatus status = co_await send_result_status(call->id, loia::move(result), call->modern);
        if (status == WireStatus::TOO_LARGE && !fatal_.load(loia::MemoryOrder::Acquire)) {
            // Fall back to a tiny bounded resource error.
            Json fallback = make_tool_error_result(api::HostErrorCode::RESOURCE_LIMIT, "Tool error exceeds the 16 MiB transport limit.");
            if (co_await send_result_status(call->id, loia::move(fallback), call->modern) == WireStatus::TOO_LARGE) {
                fatal_shutdown("tool error response exceeded 16 MiB");
            }
        }

        erase_inflight(call);
        maybe_finish_graceful();
        co_return;
    }

    asio::awaitable<void> deliver_generic_error(const CallStatePtr &call, loia::String message) {
        if (call->response_started || call->execution->was_reported() || (call->modern && call->cancel_requested) ||
            fatal_.load(loia::MemoryOrder::Acquire)) {
            call->response_started = true;
            erase_inflight(call);
            maybe_finish_graceful();
            co_return;
        }
        call->response_started = true;

        if (message.empty()) {
            message = "Unknown application error";
        }
        Json result = make_tool_error_result(api::HostErrorCode::ENGINE_FAILURE, message);
        const WireStatus status = co_await send_result_status(call->id, loia::move(result), call->modern);
        if (status == WireStatus::TOO_LARGE) {
            fatal_shutdown("generic tool error response exceeded 16 MiB");
        }

        erase_inflight(call);
        maybe_finish_graceful();
        co_return;
    }

    asio::awaitable<void> finish_call(CallStatePtr call, std::exception_ptr error) {
        if (call->response_started || call->execution->was_reported() || (call->modern && call->cancel_requested)) {
            erase_inflight(call);
            maybe_finish_graceful();
            co_return;
        }
        call->response_started = true;

        if (fatal_.load(loia::MemoryOrder::Acquire)) {
            erase_inflight(call);
            maybe_finish_graceful();
            co_return;
        }

        if (!(error && call->cancel_requested && is_operation_aborted(error))) {
            loia::ignore = co_await send_error(call->id, -32603, "Internal error");
        }

        erase_inflight(call);
        maybe_finish_graceful();
        co_return;
    }

    void erase_inflight(const CallStatePtr &call) noexcept {
        const auto it = loia::find(inflight_.begin(), inflight_.end(), call);
        if (it != inflight_.end()) {
            inflight_.erase(it);
        }
    }

    void maybe_finish_graceful() noexcept {
        if (fatal_.load(loia::MemoryOrder::Acquire) || !eof_ || !inflight_.empty() || writer_stop_requested_) {
            return;
        }
        {
            auto state = queue_state_.lock();
            if (state->drain_scheduled || !state->queue.empty()) {
                return;
            }
        }

        writer_stop_requested_ = true;
        {
            auto out = out_state_.lock();
            out->graceful_stop = true;
        }
        out_cv_.notify_all();
    }

    void shutdown_once() noexcept {
        if (shutdown_called_) {
            return;
        }
        shutdown_called_ = true;
        if (shutdown_) {
            try {
                shutdown_();
            } catch (...) {}
        }
    }

    void fatal_shutdown(loia::String reason) noexcept {
        if (fatal_.exchange(true, loia::MemoryOrder::AcqRel)) {
            return;
        }
        failed_.store(true, loia::MemoryOrder::Relaxed);
        if (!reason.empty()) {
            try {
                terminal_diagnostic(loia::format("mcp transport failure: {}\n", reason));
            } catch (...) {}
        }

        // Cancel queued engine work and stop both input and output. Crucially
        // do NOT call ioc_.stop(): coroutine frames owned by the separate
        // Engine-owner thread may still post their completion handlers here.
        // Their own work guards keep the io_context alive until those frames
        // have unwound; work_ is released after the writer thread has exited.
        shutdown_once();
        request_reader_stop();
        request_writer_abort();
        resume_output_waiters();
    }

    loia::Weak<Session> self_;
    asio::io_context &ioc_;
    UniqueFn<Json()> list_tools_;
    UniqueFn<bool(loia::StrView)> tool_exists_;
    AsyncToolCall call_tool_;
    UniqueFn<void()> shutdown_;
    asio::executor_work_guard<asio::io_context::executor_type> work_;

    ServerState state_ = ServerState::UNINITIALIZED;
    loia::Vec<CallStatePtr> inflight_;

    // Reader admission queue. Only the reader thread waits on queue_cv_; the
    // io/session thread merely locks briefly to pop or enqueue.
    loia::Mutex<QueueState> queue_state_;
    loia::CondVar queue_cv_;
    loia::Atomic<bool> stop_reader_{false};

    // Output admission and writer exchange. The byte budget covers reserved,
    // queued and currently-writing messages.
    loia::Mutex<OutputState> out_state_;
    loia::CondVar out_cv_;
    bool writer_stop_requested_ = false;
    loia::Atomic<bool> writer_abort_{false};
    loia::Atomic<bool> writer_exited_{false};
    loia::Atomic<bool> output_progress_pending_{false};
    loia::Ring<OutputWaiter> output_waiters_; // session thread only

    loia::Atomic<bool> fatal_{false};
    loia::Atomic<bool> failed_{false};
    bool eof_ = false;
    bool shutdown_called_ = false;

    loia::Thread reader_thread_;
    loia::Thread writer_thread_;
#if !defined(_WIN32)
    int reader_wake_[2] = {-1, -1};
    int original_stdout_flags_ = -1;
#endif
};

} // namespace

int serve_stdio_async(UniqueFn<Json()> list_tools, UniqueFn<bool(loia::StrView)> tool_exists, AsyncToolCall call_tool,
                      UniqueFn<void()> shutdown) {
#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN);
#endif

    try {
        asio::io_context ioc;
        loia::Optional<loia::Arc<Session>> session;
        try {
            session = loia::make_arc_cyclic<Session>([&](loia::Weak<Session> self) {
                return Session(loia::move(self), ioc, loia::move(list_tools), loia::move(tool_exists), loia::move(call_tool),
                               loia::move(shutdown));
            });
            (*session)->start_threads();
        } catch (...) {
            if (session) {
                (*session)->fatal_from_owner("cannot start MCP transport threads");
                // Join any thread that did start and release the work guard
                // before the io_context (and the handler storage it owns)
                // goes out of scope.
                (*session)->stop_threads();
                (*session)->finalize();
            }
            return 1;
        }

        for (;;) {
            try {
                ioc.run();
                break;
            } catch (const std::exception &error) {
                // A handler exception must not abandon completion handlers
                // posted later by the Engine-owner thread. Fail the
                // connection and keep running the context until it drains.
                (*session)->fatal_from_owner(error.what());
            } catch (...) {
                (*session)->fatal_from_owner("unknown io_context handler failure");
            }
        }

        (*session)->stop_threads();
        (*session)->finalize();
        return (*session)->exit_code();
    } catch (...) {
        return 1;
    }
}

} // namespace music
