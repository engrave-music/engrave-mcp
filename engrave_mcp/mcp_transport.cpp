#include "mcp_transport.h"

#include <cerrno>
#include <cstdlib>

#include <engrave/fs.h>
#include <loia/algo.h>
#include <loia/arc.h>
#include <loia/ascii.h>
#include <loia/atomic.h>
#include <loia/charconv.h>
#include <loia/env.h>
#include <loia/expected.h>
#include <loia/fmt.h>
#include <loia/io.h>
#include <loia/json.h>
#include <loia/optional.h>
#include <loia/ring.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/sync.h>
#include <loia/thread.h>
#include <loia/time.h>
#include <loia/unique_fn.h>
#include <loia/utility.h>
#include <loia/vec.h>

#if defined(_WIN32)
#include <windows.h>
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
loia::Duration test_hook_ms(loia::StrView name, i64 minimum, loia::Duration fallback) {
    if (!test_hooks_enabled()) return fallback;
    const auto text = loia::env::get(name);
    if (!text) return fallback;
    const auto ms = loia::from_chars<i64>(*text);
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

struct PreparedPublicationReport {
    loia::String success_wire;
    loia::String id_json;
    loia::String wire_buffer;
    loia::String text_buffer;
    bool wrapper_fault = false;
    bool prepared = false;
};

struct BoundedJsonBuf {
    loia::String &buf;
    usize cap = 0;

    explicit BoundedJsonBuf(loia::String &target) noexcept : buf(target), cap(target.capacity()) { buf.clear(); }

    [[nodiscard]] bool append_raw(loia::StrView s) noexcept {
        if (s.size() > cap - buf.size()) return false;
        buf.append(s);
        return true;
    }

    [[nodiscard]] bool append_char(char c) noexcept {
        if (buf.size() >= cap) return false;
        buf.push_back(c);
        return true;
    }

    [[nodiscard]] bool append_json_string(loia::StrView s) noexcept {
        return append_char('"') && append_json_escaped(s) && append_char('"');
    }

    [[nodiscard]] bool append_json_escaped(loia::StrView s) noexcept {
        static constexpr char hex[] = "0123456789abcdef";
        static constexpr loia::StrView replacement("\xEF\xBF\xBD", 3);
        const auto *bytes = reinterpret_cast<const u8 *>(s.data());
        const usize n = s.size();
        usize i = 0;
        while (i < n) {
            const u8 c = bytes[i];
            if (c < 0x80u) {
                ++i;
                switch (c) {
                    case '"':
                        if (!append_raw("\\\"")) return false;
                        break;
                    case '\\':
                        if (!append_raw("\\\\")) return false;
                        break;
                    case '\b':
                        if (!append_raw("\\b")) return false;
                        break;
                    case '\f':
                        if (!append_raw("\\f")) return false;
                        break;
                    case '\n':
                        if (!append_raw("\\n")) return false;
                        break;
                    case '\r':
                        if (!append_raw("\\r")) return false;
                        break;
                    case '\t':
                        if (!append_raw("\\t")) return false;
                        break;
                    default:
                        if (c < 0x20u) {
                            const char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
                            if (!append_raw(loia::StrView(esc, 6))) return false;
                        } else {
                            if (!append_char(static_cast<char>(c))) return false;
                        }
                        break;
                }
                continue;
            }
            usize len = 0;
            if (c >= 0xC2u && c <= 0xDFu) {
                if (i + 1 < n && (bytes[i + 1] & 0xC0u) == 0x80u) len = 2;
            } else if (c == 0xE0u) {
                if (i + 2 < n && bytes[i + 1] >= 0xA0u && bytes[i + 1] <= 0xBFu && (bytes[i + 2] & 0xC0u) == 0x80u) len = 3;
            } else if ((c >= 0xE1u && c <= 0xECu) || (c >= 0xEEu && c <= 0xEFu)) {
                if (i + 2 < n && (bytes[i + 1] & 0xC0u) == 0x80u && (bytes[i + 2] & 0xC0u) == 0x80u) len = 3;
            } else if (c == 0xEDu) {
                if (i + 2 < n && bytes[i + 1] >= 0x80u && bytes[i + 1] <= 0x9Fu && (bytes[i + 2] & 0xC0u) == 0x80u) len = 3;
            } else if (c == 0xF0u) {
                if (i + 3 < n && bytes[i + 1] >= 0x90u && bytes[i + 1] <= 0xBFu && (bytes[i + 2] & 0xC0u) == 0x80u &&
                    (bytes[i + 3] & 0xC0u) == 0x80u) {
                    len = 4;
                }
            } else if (c >= 0xF1u && c <= 0xF3u) {
                if (i + 3 < n && (bytes[i + 1] & 0xC0u) == 0x80u && (bytes[i + 2] & 0xC0u) == 0x80u && (bytes[i + 3] & 0xC0u) == 0x80u) {
                    len = 4;
                }
            } else if (c == 0xF4u) {
                if (i + 3 < n && bytes[i + 1] >= 0x80u && bytes[i + 1] <= 0x8Fu && (bytes[i + 2] & 0xC0u) == 0x80u &&
                    (bytes[i + 3] & 0xC0u) == 0x80u) {
                    len = 4;
                }
            }
            if (len > 0) {
                if (!append_raw(loia::StrView(s.data() + i, len))) return false;
                i += len;
            } else {
                if (!append_raw(replacement)) return false;
                ++i;
            }
        }
        return true;
    }
};

struct CallState {
    CallState(loia::Arc<CancelSignal> cancel_sig, loia::Arc<RequestExecution> exec) noexcept
        : cancel(loia::move(cancel_sig)), execution(loia::move(exec)) {}

    Json id;
    loia::Arc<CancelSignal> cancel;
    bool modern = false;
    bool cancel_requested = false;
    bool response_started = false;
    bool live_export = false;
    loia::Arc<RequestExecution> execution;
    bool tool_finished = false;
    bool outcome_done = false;
    bool watchdog_reply_pending = false;
    EventLoop::TimerId watchdog{};
    loia::String watchdog_barrier_path;
    bool watchdog_barrier_done = false;
    bool watchdog_logged_wait = false;
};

using CallStatePtr = loia::Arc<CallState>;

struct OutputMessage {
    loia::String wire;
};

struct PendingWire {
    Json value;
    UniqueFn<void(WireStatus)> on_done;
};

using OutputWaiter = loia::UniqueFn<void() && noexcept, 32>;

struct ArmedWaiter {
    OutputWaiter waiter;
    bool invoked = false;

    static ArmedWaiter arm(OutputWaiter w) noexcept {
        ArmedWaiter armed;
        armed.waiter = loia::move(w);
        return armed;
    }

    ArmedWaiter() noexcept = default;

    ArmedWaiter(ArmedWaiter &&other) noexcept : waiter(loia::move(other.waiter)), invoked(loia::exchange(other.invoked, true)) {}

    ArmedWaiter &operator=(ArmedWaiter &&) = delete;

    ~ArmedWaiter() {
        if (!invoked && waiter) loia::move(waiter)();
    }

    void operator()() noexcept {
        invoked = true;
        if (waiter) loia::move(waiter)();
    }
};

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
    Session(loia::Weak<Session> self, EventLoop &loop, UniqueFn<Json()> list_tools, UniqueFn<bool(loia::StrView)> tool_exists,
            AsyncToolCall call_tool, UniqueFn<void() noexcept> shutdown) noexcept
        : self_(loia::move(self)), loop_(loop), list_tools_(loia::move(list_tools)), tool_exists_(loia::move(tool_exists)),
          call_tool_(loia::move(call_tool)), shutdown_(loia::move(shutdown)), work_(loop.make_work_guard()) {}

    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    ~Session() {
        stop_threads();
#if !defined(_WIN32)
        if (reader_wake_[0] >= 0) ::close(reader_wake_[0]);
        if (reader_wake_[1] >= 0) ::close(reader_wake_[1]);
#endif
    }

    [[nodiscard]] loia::Expected<void, loia::String> init() {
        if (!inflight_.try_reserve(max_inflight_calls)) {
            return loia::err(loia::String("out of memory reserving inflight call table"));
        }
        if (!loop_.try_reserve_timers(max_inflight_calls * 2)) {
            return loia::err(loia::String("out of memory reserving timer heap"));
        }
#if !defined(_WIN32)
        if (::pipe2(reader_wake_, O_CLOEXEC | O_NONBLOCK) != 0) {
            return loia::err(loia::io_error_from_os(errno, "stdin wake pipe failed").message);
        }
#endif
        return {};
    }

    loia::Arc<Session> arc_from_this() const noexcept { return self_.upgrade().value(); }

    [[nodiscard]] bool start_threads() noexcept {
        auto self = arc_from_this();
        auto writer = loia::Thread::try_spawn([self] { self->writer_main(); });
        if (!writer) return false;
        writer_thread_ = loia::move(*writer);
        auto reader = loia::Thread::try_spawn([self](loia::StopToken stop) { self->reader_main(stop); });
        if (!reader) return false;
        reader_thread_ = loia::move(*reader);
        return true;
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
        release_work_guard();
    }

    int exit_code() const noexcept { return failed_.load(loia::MemoryOrder::Relaxed) ? 1 : 0; }

    // Called on the session thread when transport initialization or startup fails.
    void fatal_from_owner(const char *reason) noexcept {
        fatal_shutdown(reason != nullptr ? loia::StrView(reason) : loia::StrView("event loop handler failure"));
    }

private:
#if defined(_WIN32)
    static HANDLE thread_handle(const loia::Thread &thread) noexcept {
        return reinterpret_cast<HANDLE>(static_cast<loia::uptr>(thread.native_handle()));
    }
#endif

    void reader_main(loia::StopToken stop) noexcept { reader_loop(stop); }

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
                const void *newline = loia::mem_chr(data + pos, '\n', size - pos);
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

            const void *newline = loia::mem_chr(data + pos, '\n', size - pos);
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
        HANDLE handle = ::GetStdHandle(STD_INPUT_HANDLE);
        if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
            error = "invalid stdin handle";
            return read_failed;
        }
        if (stop.stop_requested() || stop_reader_.load(loia::MemoryOrder::SeqCst)) {
            return read_stopped;
        }
        DWORD count = 0;
        if (::ReadFile(handle, buffer, static_cast<DWORD>(capacity), &count, nullptr)) {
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
                error = loia::io_error_from_os(errno, "stdin poll failed").message;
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
                error = loia::io_error_from_os(errno, "stdin read failed").message;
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

            if (!state->queue.try_push_back(loia::move(event))) {
                stop_reader_.store(true, loia::MemoryOrder::Release);
                queue_cv_.notify_all();
                post_reader_failure("stdin reader queue failure");
                return false;
            }
            state->queued_bytes += line_bytes;
            if (!state->drain_scheduled) {
                state->drain_scheduled = true;
                schedule = true;
            }
        }

        if (schedule) {
            auto self = arc_from_this();
            auto drain = [self]() { self->drain_step(); };
            static_assert(sizeof(drain) <= EventLoop::Task::k_inline_bytes, "reader drain wakeup must fit inline in EventLoop::Task SBO");
            if (!loop_.try_post(loia::move(drain))) {
                {
                    auto state = queue_state_.lock();
                    state->drain_scheduled = false;
                }
                stop_reader_.store(true, loia::MemoryOrder::Release);
                queue_cv_.notify_all();
                post_reader_failure("stdin reader queue post failed");
                return false;
            }
        }
        return true;
    }

    void post_reader_failure(const char *reason) noexcept {
        auto self = arc_from_this();
        const char *msg = reason != nullptr ? reason : "stdin reader failure";
        auto fail = [self, msg]() { self->fatal_shutdown(msg); };
        static_assert(sizeof(fail) <= EventLoop::Task::k_inline_bytes, "reader failure wakeup must fit inline in EventLoop::Task SBO");
        if (!loop_.try_post(loia::move(fail))) {
            post_writer_failure(msg);
        }
    }

    void writer_main() noexcept {
#if !defined(_WIN32)
        original_stdout_flags_ = ::fcntl(STDOUT_FILENO, F_GETFL, 0);
        if (original_stdout_flags_ >= 0) {
            loia::ignore = ::fcntl(STDOUT_FILENO, F_SETFL, original_stdout_flags_ | O_NONBLOCK);
        }
#endif
        writer_loop();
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
        auto cancel_active_stdout = [this]() noexcept -> bool {
            auto active = active_stdout_writer_.lock();
            if (*active != nullptr) {
                ::CancelSynchronousIo(*active);
                return true;
            }
            return false;
        };
        if (writer_thread_.joinable()) {
            // CancelSynchronousIo can race the writer or a synchronous publisher
            // entering WriteFile after observing writer_abort_ == false. Retry
            // until the writer leaves writer_loop().
            if (HANDLE thread = thread_handle(writer_thread_); thread != nullptr) {
                ::CancelSynchronousIo(thread);
                loia::ignore = cancel_active_stdout();
                while (!writer_exited_.load(loia::MemoryOrder::SeqCst) && ::WaitForSingleObject(thread, 1) == WAIT_TIMEOUT) {
                    ::CancelSynchronousIo(thread);
                    loia::ignore = cancel_active_stdout();
                }
            }
        }
        // Keep retrying cancellation independently of writer_thread_ exit so a synchronous
        // publisher on the owner or audio lane cannot remain stuck in WriteFile.
        while (cancel_active_stdout()) {
            loia::this_thread::sleep_for(loia::Duration::ms(1));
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
            if (const auto barrier = loia::env::get("ENGRAVE_MCP_TEST_WRITE_BARRIER")) {
                const loia::String arm = *barrier + ".arm";
                if (engrave::fs::exists(arm)) {
                    loia::ignore = engrave::fs::remove(arm);
                    loia::eprintln("WRITE_REGISTERED");
                    while (!engrave::fs::exists(*barrier)) loia::this_thread::sleep_for(loia::Duration::ms(1));
                }
            }
        }
        return write_all(message.data(), message.size());
    }

    // Pre-builds the expected success wire line and pre-reserves bounded error/fallback
    // buffers BEFORE any staged file is renamed to its destination. If allocation fails
    // here, no file is visible yet so the caller aborts cleanly without exit 74.
    static bool prepare_publication_report(PreparedPublicationReport &prep, const Json &id, const Json &success_payload, usize report_bound,
                                           bool modern) noexcept {
        const usize reserve_bytes = loia::min(report_bound, max_response_bytes);
        if (!prep.wire_buffer.try_reserve(reserve_bytes) || !prep.text_buffer.try_reserve(reserve_bytes)) {
            return false;
        }
        prep.id_json = music::dump_json(id);
        prep.wrapper_fault = test_hooks_enabled() && loia::env::has("ENGRAVE_MCP_TEST_THROW_WRAPPER");
        prep.success_wire.clear();
        if (auto built = make_tool_result(success_payload, true)) {
            Json result = loia::move(*built);
            if (modern) add_modern_result_fields(result);
            auto wire = music::dump_json(json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(result)}}));
            wire.push_back('\n');
            if (wire.size() > max_response_bytes) return false;
            prep.success_wire = loia::move(wire);
        } else {
            prep.wrapper_fault = true;
        }
        prep.prepared = true;
        return true;
    }

    // Called synchronously on the owner or audio lane while a PublicationScope
    // holds active_publications. Performs zero heap allocations: emits either the
    // pre-built success wire line or serializes into the pre-reserved bounded buffer.
    // On terminal failure, fences closing and returns the reason so the caller can
    // release its publication token and task count before calling post_writer_failure.
    const char *publish_report(PreparedPublicationReport &prep, const PublishedReport &report, bool modern) noexcept {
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
        if (!prep.prepared || report.kind == PublishedReport::Kind::UNAVAILABLE) {
            return fence_failure("published report unavailable");
        }
        loia::StrView wire;
        if (report.kind == PublishedReport::Kind::SUCCESS && !prep.wrapper_fault && !prep.success_wire.empty()) {
            wire = prep.success_wire;
        } else {
            const bool fallback = prep.wrapper_fault || report.kind == PublishedReport::Kind::SUCCESS;
            const loia::StrView code = fallback ? json_enum_name(api::HostErrorCode::ENGINE_FAILURE) : report.error_code;
            const loia::StrView message = fallback ? loia::StrView("Completed export wrapper failed") : report.error_message;

            BoundedJsonBuf structured(prep.text_buffer);
            bool ok = structured.append_raw(R"({"error":{"code":)") && structured.append_json_string(code) &&
                      structured.append_raw(R"(,"message":)") && structured.append_json_string(message);
            if (ok && !report.published_artifacts.empty()) {
                ok = structured.append_raw(R"(,"published_artifacts":[)");
                for (usize i = 0; ok && i < report.published_artifacts.size(); ++i) {
                    if (i > 0) ok = structured.append_char(',');
                    if (ok) ok = structured.append_json_string(report.published_artifacts[i]);
                }
                if (ok) ok = structured.append_char(']');
            }
            if (ok) ok = structured.append_raw(R"(},"ok":false})");
            if (!ok) return fence_failure("cannot construct published report");

            BoundedJsonBuf out(prep.wire_buffer);
            ok = out.append_raw(R"({"id":)") && out.append_raw(prep.id_json) && out.append_raw(R"(,"jsonrpc":"2.0","result":{)");
            if (ok && modern) {
                ok = out.append_raw(R"("_meta":{"io.modelcontextprotocol/serverInfo":{"name":"engrave-mcp","version":)") &&
                     out.append_json_string(host_version) && out.append_raw(R"(}},)");
            }
            if (ok) ok = out.append_raw(R"("content":[{"text":)");
            if (ok) {
                if (prep.text_buffer.size() <= (256u * 1024u)) {
                    ok = out.append_json_string(prep.text_buffer);
                } else {
                    ok = out.append_char('"') && out.append_json_escaped(code) && out.append_raw(": ") &&
                         out.append_json_escaped(message) && out.append_char('"');
                }
            }
            if (ok) ok = out.append_raw(R"(,"type":"text"}],"isError":true,)");
            if (ok && modern) ok = out.append_raw(R"("resultType":"complete",)");
            if (ok) {
                ok = out.append_raw(R"("structuredContent":)") && out.append_raw(prep.text_buffer) && out.append_raw("}}\n");
            }
            if (!ok || prep.wire_buffer.size() > max_response_bytes) {
                return fence_failure("cannot construct published report");
            }
            wire = prep.wire_buffer;
        }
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
    }

    bool write_all(const char *data, usize size) noexcept {
        usize offset = 0;
#if defined(_WIN32)
        HANDLE handle = ::GetStdHandle(STD_OUTPUT_HANDLE);
        if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
            return false;
        }

        struct ActiveWinWriterGuard {
            loia::Mutex<HANDLE> &slot;
            HANDLE dup = nullptr;

            bool enter(const loia::Atomic<bool> &abort_flag) noexcept {
                if (abort_flag.load(loia::MemoryOrder::SeqCst)) return false;
                if (!::DuplicateHandle(::GetCurrentProcess(), ::GetCurrentThread(), ::GetCurrentProcess(), &dup, 0, FALSE,
                                       DUPLICATE_SAME_ACCESS)) {
                    dup = nullptr;
                    return false;
                }
                auto active = slot.lock();
                if (abort_flag.load(loia::MemoryOrder::SeqCst)) {
                    return false;
                }
                *active = dup;
                return true;
            }

            ~ActiveWinWriterGuard() noexcept {
                if (dup != nullptr) {
                    {
                        auto active = slot.lock();
                        if (*active == dup) *active = nullptr;
                    }
                    ::CloseHandle(dup);
                }
            }
        } win_writer{active_stdout_writer_};

        if (!win_writer.enter(writer_abort_)) {
            return false;
        }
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

    void release_work_guard() noexcept {
        auto guard = work_.lock();
        guard->reset();
    }

    void schedule_output_progress() noexcept {
        if (output_progress_pending_.exchange(true, loia::MemoryOrder::AcqRel)) {
            return;
        }
        auto self = arc_from_this();
        auto notify = [self]() {
            self->output_progress_pending_.store(false, loia::MemoryOrder::Release);
            self->resume_output_waiters();
            self->maybe_finish_graceful();
        };
        static_assert(sizeof(notify) <= EventLoop::Task::k_inline_bytes, "output progress wakeup must fit inline in EventLoop::Task SBO");
        if (!loop_.try_post(loia::move(notify))) {
            output_progress_pending_.store(false, loia::MemoryOrder::Release);
            post_writer_failure("cannot schedule output progress");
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
            if (const auto barrier = loia::env::get("ENGRAVE_MCP_TEST_CLOSING_BARRIER")) {
                loia::eprintln("CLOSING_REGISTERED");
                while (!engrave::fs::exists(*barrier)) {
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
        {
            // Format on the stack so OOM never traps before std::_Exit(74).
            char buf[1024];
            usize pos = 0;
            auto append = [&](loia::StrView s) noexcept {
                const usize room = sizeof(buf) - pos;
                const usize n = s.size() < room ? s.size() : room;
                if (n > 0) {
                    loia::mem_copy(buf + pos, s.data(), n);
                    pos += n;
                }
            };
            append("mcp transport terminal: ");
            append(reason != nullptr ? loia::StrView(reason) : loia::StrView("unknown"));
            append("; exit 74 after publication cleanup; cleanup failures=");
            char num_buf[32];
            const auto failures = publication_gate.cleanup_failures.load(loia::MemoryOrder::Acquire);
            if (const auto res = loia::to_chars(loia::Span<char>(num_buf, sizeof(num_buf)), failures)) {
                append(*res);
            }
            append(cleaned ? "; owners cleaned; directories may remain\n" : "; cleanup timed out; staging may remain\n");
            loia::ignore = terminal_diagnostic(loia::StrView(buf, pos));
        }
        std::_Exit(74);
    }

    void post_writer_exited() noexcept {
        auto self = arc_from_this();
        auto finish = [self]() {
            self->resume_output_waiters();
            // No response producer can legitimately still be waiting:
            // graceful stop is only requested with no in-flight calls,
            // and fatal stop aborts all waiters. The guard is released
            // only here, after the writer thread can no longer post.
            self->release_work_guard();
        };
        static_assert(sizeof(finish) <= EventLoop::Task::k_inline_bytes, "writer exit wakeup must fit inline in EventLoop::Task SBO");
        if (!loop_.try_post(loia::move(finish))) {
            // Queue growth failed while the writer is exiting; release the work guard
            // directly as the writer's final action so loop.run() cannot hang permanently.
            release_work_guard();
        }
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
        {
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
            if (!out->messages.try_push_back({loia::move(message)})) {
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
        }
        out_cv_.notify_one();
        return true;
    }

    void resume_output_waiters() noexcept {
        const bool is_fatal = fatal_.load(loia::MemoryOrder::Acquire);
        while (!output_waiters_.empty()) {
            OutputWaiter waiter = loia::move(output_waiters_.front());
            output_waiters_.pop_front();
            if (is_fatal) {
                if (waiter) loia::move(waiter)();
                continue;
            }
            ArmedWaiter armed = ArmedWaiter::arm(loia::move(waiter));
            static_assert(sizeof(armed) <= EventLoop::Task::k_inline_bytes, "ArmedWaiter must fit inline in EventLoop::Task SBO");
            if (!loop_.try_post(loia::move(armed))) {
                // ArmedWaiter's destructor invokes the parked waiter inline when try_post fails.
            }
        }
    }

    void send_wire(Json value, UniqueFn<void(WireStatus)> on_done) noexcept {
        if (fatal_.load(loia::MemoryOrder::Acquire)) {
            if (on_done) on_done(WireStatus::FAILED);
            return;
        }

        if (!try_reserve_output(max_response_bytes)) {
            if (output_closed()) {
                if (on_done) on_done(WireStatus::FAILED);
                return;
            }
            auto self = arc_from_this();
            auto pending = loia::try_make_arc<PendingWire>();
            if (!pending) {
                fatal_shutdown("cannot queue MCP response waiter");
                if (on_done) on_done(WireStatus::FAILED);
                return;
            }
            auto pending_arc = loia::move(*pending);
            pending_arc->value = loia::move(value);
            pending_arc->on_done = loia::move(on_done);
            if (!output_waiters_.try_push_back(OutputWaiter([self, pending_arc]() mutable noexcept {
                    self->send_wire(loia::move(pending_arc->value), loia::move(pending_arc->on_done));
                }))) {
                fatal_shutdown("cannot queue MCP response waiter");
                if (pending_arc->on_done) pending_arc->on_done(WireStatus::FAILED);
            }
            return;
        }

        loia::String wire = music::dump_json(value);
        wire.push_back('\n');

        if (wire.size() > max_response_bytes) {
            release_output_reservation(max_response_bytes);
            if (on_done) on_done(WireStatus::TOO_LARGE);
            return;
        }

        if (!commit_output(max_response_bytes, wire)) {
            fatal_shutdown("cannot queue MCP response");
            if (on_done) on_done(WireStatus::FAILED);
            return;
        }
        if (on_done) on_done(WireStatus::OK);
    }

    void send_result_status(const Json &id, Json result, bool modern, UniqueFn<void(WireStatus)> on_done) noexcept {
        if (modern) add_modern_result_fields(result);
        loia::JsonObject response = loia::JsonObject::sorted();
        response.set("jsonrpc", "2.0");
        response.set("id", id);
        response.set("result", loia::move(result));
        send_wire(Json(loia::move(response)), loia::move(on_done));
    }

    void send_error(const Json &id, int code, loia::StrView message, Json data, UniqueFn<void(bool)> on_done) noexcept {
        loia::JsonObject err_obj = loia::JsonObject::sorted();
        err_obj.set("code", code);
        err_obj.set("message", message);
        if (!data.is_null()) err_obj.set("data", loia::move(data));

        loia::JsonObject error = loia::JsonObject::sorted();
        error.set("jsonrpc", "2.0");
        error.set("id", is_valid_id(id) ? id : Json(nullptr));
        error.set("error", Json(loia::move(err_obj)));
        auto self = arc_from_this();
        send_wire(Json(loia::move(error)), [self, on_done = loia::move(on_done)](WireStatus status) mutable {
            if (status == WireStatus::TOO_LARGE) {
                self->fatal_shutdown("MCP error response exceeded the 16 MiB limit");
            }
            if (on_done) on_done(status == WireStatus::OK);
        });
    }

    void send_error(const Json &id, int code, loia::StrView message, UniqueFn<void(bool)> on_done) noexcept {
        send_error(id, code, message, nullptr, loia::move(on_done));
    }

    // Generic protocol results: if the response is over budget, replace it
    // with a bounded protocol resource error rather than silently dropping it.
    void send_result(const Json &id, Json result, UniqueFn<void(bool)> on_done) noexcept {
        auto self = arc_from_this();
        send_result_status(id, loia::move(result), false, [self, id, on_done = loia::move(on_done)](WireStatus status) mutable {
            if (status == WireStatus::OK) {
                if (on_done) on_done(true);
                return;
            }
            if (status == WireStatus::TOO_LARGE && !self->fatal_.load(loia::MemoryOrder::Acquire)) {
                self->send_error(id, -32603, "Internal error: response exceeds the 16 MiB transport limit", loia::move(on_done));
                return;
            }
            if (on_done) on_done(false);
        });
    }

    void on_drain_event_done(bool should_continue) noexcept {
        if (in_drain_call_) {
            drain_completed_sync_ = true;
            drain_continue_ = should_continue;
            return;
        }
        if (!should_continue) {
            {
                auto state = queue_state_.lock();
                state->drain_scheduled = false;
            }
            maybe_finish_graceful();
            return;
        }
        auto self = arc_from_this();
        if (!loop_.try_post([self]() { self->drain_step(); })) {
            {
                auto state = queue_state_.lock();
                state->drain_scheduled = false;
            }
            fatal_shutdown("cannot resume MCP input dispatcher");
            maybe_finish_graceful();
        }
    }

    void drain_step() noexcept {
        if (fatal_.load(loia::MemoryOrder::Acquire)) {
            {
                auto state = queue_state_.lock();
                state->drain_scheduled = false;
            }
            maybe_finish_graceful();
            return;
        }
        usize processed = 0;
        auto self = arc_from_this();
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

            in_drain_call_ = true;
            drain_completed_sync_ = false;
            drain_continue_ = false;
            process_event(event, [self](bool cont) { self->on_drain_event_done(cont); });
            in_drain_call_ = false;

            if (!drain_completed_sync_) {
                // Suspended on output backpressure; drain_scheduled stays true until resumed.
                return;
            }
            if (!drain_continue_) {
                {
                    auto state = queue_state_.lock();
                    state->drain_scheduled = false;
                }
                break;
            }

            if (++processed >= drain_batch) {
                // Yield so queued owner completions and timers run even
                // while input is continuously available.
                if (!loop_.try_post([self]() { self->drain_step(); })) {
                    {
                        auto state = queue_state_.lock();
                        state->drain_scheduled = false;
                    }
                    fatal_shutdown("MCP input dispatch failed");
                    maybe_finish_graceful();
                }
                return;
            }
        }

        maybe_finish_graceful();
    }

    void process_event(ReaderEvent &event, UniqueFn<void(bool)> on_done) {
        switch (event.kind) {
            case ReaderEvent::Kind::LINE: handle_line(event.data, loia::move(on_done)); return;

            case ReaderEvent::Kind::OVERSIZE:
                send_error(nullptr, -32700, "Parse error: line exceeds 4 MiB limit", loia::move(on_done));
                return;

            case ReaderEvent::Kind::ERROR:
                loia::eprintln("stdin read error: {}", event.data);
                fatal_shutdown(loia::String("stdin read error: ") + event.data);
                on_done(false);
                return;

            case ReaderEvent::Kind::EOF:
                eof_ = true;
                // This cancels queued engine work, but running committed
                // operations still complete and their responses are drained.
                shutdown_once();
                on_done(false);
                return;
        }
        on_done(false);
    }

    void handle_line(loia::StrView line, UniqueFn<void(bool)> on_done) {
        bool only_ws = true;
        for (char ch : line) {
            if (!loia::is_ascii_space(ch)) {
                only_ws = false;
                break;
            }
        }
        if (only_ws) {
            on_done(true);
            return;
        }
        process_line(line, loia::move(on_done));
    }

    void process_line(loia::StrView line, UniqueFn<void(bool)> on_done) {
        auto parsed = loia::parse_json(line, {.max_depth = 64, .sort_keys = true});
        if (!parsed) {
            if (parsed.error().code == loia::JsonErrorCode::DepthExceeded) {
                send_error(nullptr, -32600, "Invalid Request: JSON nesting exceeds 64 levels", loia::move(on_done));
                return;
            }
            send_error(nullptr, -32700, "Parse error", loia::move(on_done));
            return;
        }
        Json req = loia::move(*parsed);

        if (req.is_array()) {
            send_error(nullptr, -32600, "Batch requests are not supported", loia::move(on_done));
            return;
        }
        if (!req.is_object()) {
            send_error(nullptr, -32600, "Invalid Request", loia::move(on_done));
            return;
        }

        const loia::JsonRef id_ref = req["id"];
        auto fallback_id = [&]() -> Json { return is_valid_id(id_ref) ? *id_ref.ptr() : Json(nullptr); };

        if (const auto version = req["jsonrpc"].try_str(); !version || *version != "2.0") {
            send_error(fallback_id(), -32600, "Invalid Request: invalid or missing jsonrpc version", loia::move(on_done));
            return;
        }

        const auto method_sv = req["method"].try_str();
        if (!method_sv) {
            send_error(fallback_id(), -32600, "Invalid Request: method must be a string", loia::move(on_done));
            return;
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
            on_done(true);
            return;
        }

        if (!is_valid_id(id_ref)) {
            send_error(nullptr, -32600, "Invalid Request: id must be a string or integer", loia::move(on_done));
            return;
        }
        const Json &id = *id_ref.ptr();

        for (const auto &call : inflight_) {
            if (call->id == id) {
                // The original request still owns this id. Returning the
                // duplicate with a null id avoids two responses that
                // claim the same request id.
                send_error(nullptr, -32600, "Invalid Request: request id is already in flight", loia::move(on_done));
                return;
            }
        }

        Json params = make_object();
        if (const loia::JsonRef req_params = req["params"]) {
            if (!req_params.is_object()) {
                send_error(id, -32602, "Invalid params: must be an object", loia::move(on_done));
                return;
            }
            params = *req_params.ptr();
        }

        const loia::JsonRef meta = params["_meta"];
        if (meta && !meta.is_object()) {
            send_error(id, -32602, "Invalid params: _meta must be an object", loia::move(on_done));
            return;
        }
        const bool modern = method == "server/discover" || (method != "initialize" && meta && has_modern_meta_key(meta));
        if (modern) {
            if (!meta) {
                send_error(id, -32602, "Invalid params: _meta object required", loia::move(on_done));
                return;
            }
            const auto requested = meta[protocol_version_key].try_str();
            if (!requested) {
                send_error(id, -32602, "Invalid params: _meta protocol version string required", loia::move(on_done));
                return;
            }
            if (*requested != modern_version) {
                Json data = json_obj({{"supported", supported_versions()}, {"requested", *requested}});
                send_error(id, -32022, "Unsupported protocol version", loia::move(data), loia::move(on_done));
                return;
            }
            if (!meta[client_capabilities_key].is_object()) {
                send_error(id, -32602, "Invalid params: _meta client capabilities object required", loia::move(on_done));
                return;
            }
            if (const loia::JsonRef client_info = meta[client_info_key]; client_info && !valid_client_info(client_info)) {
                send_error(id, -32602, "Invalid params: _meta client info requires name and version strings", loia::move(on_done));
                return;
            }
            if (const loia::JsonRef log_level = meta[log_level_key]; log_level && !valid_log_level(log_level)) {
                send_error(id, -32602, "Invalid params: _meta logLevel must be a valid logging level", loia::move(on_done));
                return;
            }
        }

        if (method == "server/discover") {
            const auto instructions = server_instructions();
            Json result = json_obj({{"supportedVersions", supported_versions()},
                                    {"capabilities", json_obj({{"tools", make_object()}})},
                                    {"instructions", instructions}});
            add_modern_result_fields(result);
            add_cache_fields(result);
            send_result(id, loia::move(result), loia::move(on_done));
            return;
        }

        if (method == "initialize") {
            if (state_ != ServerState::UNINITIALIZED) {
                send_error(id, -32600, "Server already initialized", loia::move(on_done));
                return;
            }
            const auto proto_ver = params["protocolVersion"].try_str();
            if (!proto_ver) {
                send_error(id, -32602, "Invalid params: protocolVersion string required", loia::move(on_done));
                return;
            }
            if (!params["capabilities"].is_object()) {
                send_error(id, -32602, "Invalid params: capabilities object required", loia::move(on_done));
                return;
            }
            const loia::JsonRef client_info = params["clientInfo"];
            if (!client_info.is_object()) {
                send_error(id, -32602, "Invalid params: clientInfo object required", loia::move(on_done));
                return;
            }
            if (!valid_client_info(client_info)) {
                send_error(id, -32602, "Invalid params: clientInfo name and version strings required", loia::move(on_done));
                return;
            }

            loia::StrView version = *proto_ver;
            if (version != oldest_legacy_version) version = latest_legacy_version;
            const auto instructions = server_instructions();
            Json result = json_obj({{"protocolVersion", version},
                                    {"capabilities", json_obj({{"tools", make_object()}})},
                                    {"serverInfo", server_info()},
                                    {"instructions", instructions}});
            auto self = arc_from_this();
            send_result(id, loia::move(result), [self, on_done = loia::move(on_done)](bool ok) mutable {
                if (ok) self->state_ = ServerState::INITIALIZED_PENDING;
                if (on_done) on_done(ok);
            });
            return;
        }

        if (method == "ping") {
            Json result = make_object();
            if (modern) add_modern_result_fields(result);
            send_result(id, loia::move(result), loia::move(on_done));
            return;
        }

        if (method == "tools/list") {
            if (!modern && state_ != ServerState::READY) {
                send_error(id, -32600, "Tools available only after initialized notification", loia::move(on_done));
                return;
            }

            Json tools_raw = list_tools_();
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
            send_result(id, loia::move(result), loia::move(on_done));
            return;
        }

        if (method == "tools/call") {
            if (!modern && state_ != ServerState::READY) {
                send_error(id, -32600, "Tools available only after initialized notification", loia::move(on_done));
                return;
            }
            const auto tool_name_sv = params["name"].try_str();
            if (!tool_name_sv) {
                send_error(id, -32602, "Invalid params: tool name required and must be a string", loia::move(on_done));
                return;
            }

            loia::String tool_name(*tool_name_sv);
            Json arguments = make_object();
            if (const loia::JsonRef args_ref = params["arguments"]) {
                if (!args_ref.is_object()) {
                    send_error(id, -32602, "Invalid params: arguments must be an object", loia::move(on_done));
                    return;
                }
                arguments = *args_ref.ptr();
            }

            if (inflight_.size() >= max_inflight_calls) {
                send_error(id, -32000, "Server overload: 64 outstanding tool calls already in flight", loia::move(on_done));
                return;
            }

            if (!tool_exists_(tool_name)) {
                send_error(id, -32602, loia::String("Unknown tool: ") + tool_name, loia::move(on_done));
                return;
            }

            start_tool_call(id, loia::move(tool_name), loia::move(arguments), modern, loia::move(on_done));
            return;
        }

        send_error(id, -32601, loia::String("Method not found: ") + method, loia::move(on_done));
    }

    void schedule_watchdog_fallback(CallStatePtr target, loia::Duration delay) noexcept {
        auto self = arc_from_this();
        auto tick = [self, target]() mutable {
            if (publication_gate.closing.load(loia::MemoryOrder::Acquire) ||
                target->execution->state.load(loia::MemoryOrder::Acquire) != ExecutionState::WATCHDOG_TERMINATING) {
                return;
            }
            if (!target->watchdog_barrier_done && !target->watchdog_barrier_path.empty() &&
                !engrave::fs::exists(target->watchdog_barrier_path)) {
                self->schedule_watchdog_fallback(loia::move(target), loia::Duration::ms(1));
                return;
            }
            target->watchdog_barrier_done = true;
            {
                auto gate = publication_gate.state.lock();
                if (!publication_gate.closing.load(loia::MemoryOrder::Acquire) && gate->active_publications == 0 &&
                    gate->active_stdout_writes == 0) {
                    if (target->execution->state.load(loia::MemoryOrder::Acquire) == ExecutionState::WATCHDOG_TERMINATING) {
                        std::_Exit(70);
                    }
                    return;
                }
            }
            if (!target->watchdog_logged_wait && test_hooks_enabled()) {
                target->watchdog_logged_wait = true;
                loia::eprintln("WATCHDOG_LOCK_WAITING");
            }
            self->schedule_watchdog_fallback(loia::move(target), loia::Duration::ms(1));
        };
        static_assert(sizeof(tick) <= EventLoop::Task::k_inline_bytes,
                      "watchdog fallback timer closure must fit inline in EventLoop::Task SBO");
        if (!loop_.try_schedule_after(delay, loia::move(tick))) {
            if (!publication_gate.closing.load(loia::MemoryOrder::Acquire) &&
                target->execution->state.load(loia::MemoryOrder::Acquire) == ExecutionState::WATCHDOG_TERMINATING) {
                auto gate = publication_gate.state.lock();
                if (gate->active_publications == 0 && gate->active_stdout_writes == 0) {
                    std::_Exit(70);
                }
            }
            fatal_shutdown("cannot schedule cancel watchdog fallback");
        }
    }

    void handle_cancelled(const Json &req) noexcept {
        const loia::JsonRef request_id_ref = req["params"]["requestId"];
        if (!is_valid_id(request_id_ref)) {
            return;
        }

        // Terminal cancellation is cooperative: it only takes effect
        // before the tool callback yields its result. Once on_tool_outcome
        // runs it clears the cancel slot, so a late notifications/cancelled
        // can neither discard the payload nor replace it with an error.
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
            call->cancel->emit();
            if (first && call->live_export && !call->tool_finished &&
                call->execution->state.load(loia::MemoryOrder::Acquire) == ExecutionState::EXECUTING) {
                const auto watchdog_timeout = test_hook_ms("ENGRAVE_MCP_TEST_WATCHDOG_MS", 1, loia::Duration::s(5));
                auto self = arc_from_this();
                auto fire_watchdog = [self, target = call]() {
                    if (target->tool_finished || target->response_started ||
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
                        loia::eprintln("WATCHDOG_CLAIMED");
                    }
                    target->response_started = true;
                    // Decoupled exit waits for all committed reports. The
                    // identity check still prevents an old exit killing new work.
                    const auto barrier = test_hooks_enabled() ? loia::env::get("ENGRAVE_MCP_TEST_WATCHDOG_BARRIER") : loia::nullopt;
                    const loia::String barrier_path = barrier ? *barrier : loia::String{};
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
                                loia::eprintln("WATCHDOG_LOCK_WAITING");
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
                        const bool no_barrier = barrier_path.empty();
                        target->watchdog_barrier_path = barrier_path;
                        target->watchdog_barrier_done = no_barrier;
                        target->watchdog_logged_wait = false;
                        self->schedule_watchdog_fallback(target, no_barrier ? settle : loia::Duration::ms(1));
                    }
                    if (!target->modern) {
                        target->watchdog_reply_pending = true;
                        self->send_error(target->id, -32603,
                                         "Live export cancellation watchdog expired after 5 seconds; session "
                                         "terminates if export remains blocked",
                                         [self, target](bool) {
                                             target->watchdog_reply_pending = false;
                                             self->finish_call_slot(target);
                                         });
                    }
                };
                static_assert(sizeof(fire_watchdog) <= EventLoop::Task::k_inline_bytes,
                              "watchdog timer closure must fit inline in EventLoop::Task SBO");
                call->watchdog = loop_.try_schedule_after(watchdog_timeout, loia::move(fire_watchdog));
                if (!call->watchdog) {
                    fatal_shutdown("cannot handle request cancellation");
                    return;
                }
            }
            if (test_hooks_enabled()) {
                loia::eprintln("CANCEL_HANDLED");
            }
        }
    }

    void start_tool_call(const Json &id, loia::String name, Json arguments, bool modern, UniqueFn<void(bool)> on_done) {
        loia::Optional<CallStatePtr> call_slot;
        bool allocation_failed = false;
        auto cancel_sig = loia::try_make_arc<CancelSignal>();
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
                call->execution->abort_transport = [self = arc_from_this()](const char *reason) { self->post_writer_failure(reason); };
                if (call->live_export) {
                    auto prep = loia::try_make_arc<PreparedPublicationReport>();
                    if (!prep) {
                        allocation_failed = true;
                    } else {
                        auto prep_arc = loia::move(*prep);
                        call->execution->prepare_report = [prep_arc, id, modern](const Json &success_payload,
                                                                                 usize report_bound) noexcept -> bool {
                            return prepare_publication_report(*prep_arc, id, success_payload, report_bound, modern);
                        };
                        call->execution->report = [self = arc_from_this(), prep_arc,
                                                   modern](const PublishedReport &report) noexcept -> const char * {
                            return self->publish_report(*prep_arc, report, modern);
                        };
                    }
                }
                if (!allocation_failed && !inflight_.try_push_back(call)) {
                    allocation_failed = true;
                }
            }
        }
        if (allocation_failed) {
            send_error(id, -32603, "Internal error: unable to start tool call", loia::move(on_done));
            return;
        }

        auto call = *call_slot;
        auto self = arc_from_this();
        call_tool_(loop_, loia::move(name), loia::move(arguments), call->execution, call->cancel,
                   [self, call](ToolCallOutcome outcome) { self->on_tool_outcome(call, loia::move(outcome)); });
        on_done(true);
    }

    void on_tool_outcome(CallStatePtr call, ToolCallOutcome outcome) noexcept {
        if (call->tool_finished) return;
        call->tool_finished = true;
        if (call->watchdog) {
            loop_.cancel_timer(call->watchdog);
            call->watchdog = {};
        }
        call->cancel->clear();

        if (outcome.kind == ToolCallOutcome::Kind::ABORTED) {
            if (call->cancel_requested) {
                call->response_started = true;
                call->outcome_done = true;
                finish_call_slot(call);
                return;
            }
            deliver_tool_error(call, api::HostErrorCode::CANCELLED, "Session is shutting down");
            return;
        }

        if (outcome.kind == ToolCallOutcome::Kind::ERROR) {
            deliver_generic_error(call, loia::move(outcome.error_message));
            return;
        }

        if (fatal_.load(loia::MemoryOrder::Acquire) || call->execution->was_reported()) {
            call->response_started = true;
            call->outcome_done = true;
            finish_call_slot(call);
            return;
        }
        if (!outcome.value["ok"].is_bool()) {
            deliver_tool_error(call, api::HostErrorCode::ENGINE_FAILURE, "Tool result must be an envelope with a boolean ok field");
            return;
        }

        auto result = make_tool_result(loia::move(outcome.value));
        if (!result) {
            deliver_generic_error(call, loia::move(result.error()));
            return;
        }
        deliver_tool_result(call, loia::move(*result));
    }

    Json make_tool_error_result(api::HostErrorCode code, loia::StrView message) const {
        loia::String bounded_message(message);
        bounded_message.resize(utf8_prefix(bounded_message, api::diagnostic_max_bytes));
        auto result_res = make_tool_result(
            json_obj({{"ok", false}, {"error", json_obj({{"code", json_enum_name(code)}, {"message", bounded_message}})}}));
        if (!result_res) loia::panic(result_res.error());
        auto result = loia::move(*result_res);
        if (auto *content = result.find("content")) {
            if (auto *arr = content->try_array(); arr && !arr->empty()) {
                json_set((*arr)[0], "text", bounded_message);
            }
        }
        return result;
    }

    void deliver_tool_result(CallStatePtr call, Json result) noexcept {
        if (call->response_started || call->execution->was_reported() || (call->modern && call->cancel_requested) ||
            fatal_.load(loia::MemoryOrder::Acquire)) {
            call->response_started = true;
            call->outcome_done = true;
            finish_call_slot(call);
            return;
        }
        call->response_started = true;

        auto self = arc_from_this();
        send_result_status(call->id, loia::move(result), call->modern, [self, call](WireStatus status) {
            if (status == WireStatus::TOO_LARGE && !self->fatal_.load(loia::MemoryOrder::Acquire)) {
                Json fallback = self->make_tool_error_result(
                    api::HostErrorCode::RESOURCE_LIMIT,
                    "Tool response exceeds the 16 MiB transport limit; the requested operation may already have completed.");
                self->send_result_status(call->id, loia::move(fallback), call->modern, [self, call](WireStatus fallback_status) {
                    if (fallback_status == WireStatus::TOO_LARGE) {
                        self->fatal_shutdown("tool resource-limit response exceeded 16 MiB");
                    }
                    call->outcome_done = true;
                    self->finish_call_slot(call);
                });
                return;
            }
            call->outcome_done = true;
            self->finish_call_slot(call);
        });
    }

    void deliver_tool_error(const CallStatePtr &call, api::HostErrorCode code, loia::String message) noexcept {
        if (call->response_started || call->execution->was_reported() || (call->modern && call->cancel_requested) ||
            fatal_.load(loia::MemoryOrder::Acquire)) {
            call->response_started = true;
            call->outcome_done = true;
            finish_call_slot(call);
            return;
        }
        call->response_started = true;

        Json result = make_tool_error_result(code, message);
        auto self = arc_from_this();
        send_result_status(call->id, loia::move(result), call->modern, [self, call](WireStatus status) {
            if (status == WireStatus::TOO_LARGE && !self->fatal_.load(loia::MemoryOrder::Acquire)) {
                Json fallback =
                    self->make_tool_error_result(api::HostErrorCode::RESOURCE_LIMIT, "Tool error exceeds the 16 MiB transport limit.");
                self->send_result_status(call->id, loia::move(fallback), call->modern, [self, call](WireStatus fallback_status) {
                    if (fallback_status == WireStatus::TOO_LARGE) {
                        self->fatal_shutdown("tool error response exceeded 16 MiB");
                    }
                    call->outcome_done = true;
                    self->finish_call_slot(call);
                });
                return;
            }
            call->outcome_done = true;
            self->finish_call_slot(call);
        });
    }

    void deliver_generic_error(const CallStatePtr &call, loia::String message) noexcept {
        if (call->response_started || call->execution->was_reported() || (call->modern && call->cancel_requested) ||
            fatal_.load(loia::MemoryOrder::Acquire)) {
            call->response_started = true;
            call->outcome_done = true;
            finish_call_slot(call);
            return;
        }
        call->response_started = true;

        if (message.empty()) {
            message = "Unknown application error";
        }
        Json result = make_tool_error_result(api::HostErrorCode::ENGINE_FAILURE, message);
        auto self = arc_from_this();
        send_result_status(call->id, loia::move(result), call->modern, [self, call](WireStatus status) {
            if (status == WireStatus::TOO_LARGE) {
                self->fatal_shutdown("generic tool error response exceeded 16 MiB");
            }
            call->outcome_done = true;
            self->finish_call_slot(call);
        });
    }

    void finish_call_slot(const CallStatePtr &call) noexcept {
        if (!call->outcome_done || call->watchdog_reply_pending) {
            return;
        }
        erase_inflight(call);
        maybe_finish_graceful();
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
            shutdown_();
        }
    }

    void fatal_shutdown(loia::StrView reason) noexcept {
        if (fatal_.exchange(true, loia::MemoryOrder::AcqRel)) {
            return;
        }
        failed_.store(true, loia::MemoryOrder::Relaxed);
        if (!reason.empty()) {
            // Format on the stack so OOM callers never trap before diagnostic and teardown run.
            constexpr loia::StrView prefix = "mcp transport failure: ";
            char buf[1024];
            const usize prefix_len = prefix.size();
            const usize max_reason = sizeof(buf) - prefix_len - 1;
            const usize reason_len = reason.size() < max_reason ? reason.size() : max_reason;
            loia::mem_copy(buf, prefix.data(), prefix_len);
            loia::mem_copy(buf + prefix_len, reason.data(), reason_len);
            buf[prefix_len + reason_len] = '\n';
            loia::ignore = terminal_diagnostic(loia::StrView(buf, prefix_len + reason_len + 1));
        }

        // Cancel queued engine work and stop both input and output. Crucially
        // do NOT abort the EventLoop: completion callbacks from the separate
        // Engine-owner thread may still post here, and their own WorkGuards
        // keep the loop alive until they unwind; work_ is released after the
        // writer thread exits.
        shutdown_once();
        request_reader_stop();
        request_writer_abort();
        resume_output_waiters();
    }

    loia::Weak<Session> self_;
    EventLoop &loop_;
    UniqueFn<Json()> list_tools_;
    UniqueFn<bool(loia::StrView)> tool_exists_;
    AsyncToolCall call_tool_;
    UniqueFn<void() noexcept> shutdown_;
    loia::Mutex<EventLoop::WorkGuard> work_;

    ServerState state_ = ServerState::UNINITIALIZED;
    loia::Vec<CallStatePtr> inflight_;

    // Session-thread-only state for synchronous vs backpressured drain_step().
    bool in_drain_call_ = false;
    bool drain_completed_sync_ = false;
    bool drain_continue_ = false;

    // Reader admission queue. Only the reader thread waits on queue_cv_; the
    // session thread merely locks briefly to pop or enqueue.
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
#if defined(_WIN32)
    loia::Mutex<HANDLE> active_stdout_writer_{nullptr};
#else
    int reader_wake_[2] = {-1, -1};
    int original_stdout_flags_ = -1;
#endif
};

} // namespace

int serve_stdio_async(UniqueFn<Json()> list_tools, UniqueFn<bool(loia::StrView)> tool_exists, AsyncToolCall call_tool,
                      UniqueFn<void() noexcept> shutdown) {
#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN);
#endif

    EventLoop loop;
    auto session_opt = loia::try_make_arc_cyclic<Session>([&](loia::Weak<Session> self) noexcept {
        return Session(loia::move(self), loop, loia::move(list_tools), loia::move(tool_exists), loia::move(call_tool),
                       loia::move(shutdown));
    });
    if (!session_opt) return 1;
    auto &session = *session_opt;
    if (auto ok = session->init(); !ok) {
        session->fatal_from_owner(ok.error().c_str());
        session->stop_threads();
        session->finalize();
        return 1;
    }
    if (!session->start_threads()) {
        session->fatal_from_owner("cannot start MCP transport threads");
        // Join any thread that did start and release the work guard
        // before the EventLoop goes out of scope.
        session->stop_threads();
        session->finalize();
        return 1;
    }

    loop.run();

    session->stop_threads();
    session->finalize();
    return session->exit_code();
}

} // namespace music
