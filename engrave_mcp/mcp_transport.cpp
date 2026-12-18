module;

#include <stdlib.h>

#ifndef _WIN32
#include <errno.h>
#include <signal.h>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

#ifdef EOF
#undef EOF
#endif

module engrave_mcp.host;

import engrave_mcp.json;
import engrave_mcp.registry;
import engrave_mcp.types;
import engrave_mcp.win32;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.mem;
import loia.sys;
import loia.text;

namespace music {

namespace {

#ifdef _WIN32
using namespace win32;
#endif

// Signals can arrive on any thread, including before transport startup. Keep
// the handler independent of session lifetime and never lock or allocate in it.
int interrupt_requested = 0;
static_assert(__atomic_always_lock_free(sizeof(interrupt_requested), nullptr));

void request_interrupt(int) noexcept { __atomic_store_n(&interrupt_requested, 1, __ATOMIC_RELAXED); }

#if defined(_WIN32)
BOOL __stdcall console_interrupt(DWORD event) noexcept {
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT && event != CTRL_CLOSE_EVENT) return FALSE;
    request_interrupt(0);
    // Returning from a close handler terminates the process. Let main unwind
    // the engine and its caches first, within the OS console-close timeout.
    if (event == CTRL_CLOSE_EVENT) WaitForSingleObject(GetCurrentProcess(), 5000);
    return TRUE;
}
#endif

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

enum struct ServerState { UNINITIALIZED, INITIALIZED_PENDING, READY };

enum struct WireStatus { OK, TOO_LARGE, BUDGET_FULL, FAILED };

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
    return "engrave-mcp (9 tools):\n"
           "- Lifecycle: score_create (parts, key, meter, tempo, measures, pickup) or score_open -> keep document + revision -> "
           "score_close.\n"
           "- Indexing: physical measure/staff/voice/part/note/page are 1-based; printed bar is 0 (pickup) or 1..N; ops[i] and "
           "{from_op,item} are 0-based. Offsets are exact whole-note fractions from bar start (\"0\", \"1/4\", \"3/8\").\n"
           "- Read: score_read supports music (default; pitch_mode concert/written/both; resume via bar=next_bar or measure=next_measure), "
           "outline, elements, properties, audio_mix, styles. score_layout: pages, boxes (1/1200 in), lint (layout:false = source-only), "
           "drift.\n"
           "- Edit: score_edit runs atomic batches (expected_revision guards writes; score_checkpoint snapshots). Use write_phrase (| "
           "spans bars; replace_tuplets:true overwrites tuplets), add_lyrics, add_mark (at=point, start+end=span; scope:\"staff\" for "
           "piano; upserts unless stack:true). Keys: fifths or \"Eb\"/\"F#m\"; colors: \"#RRGGBB\". Selectors: {measure|bar, offset?, "
           "staff?, voice?, note?|pitch?, type?, index?}.\n"
           "- Export & runtime: score_export writes format+path or outputs[] (audio mix via set_mix; MIDI export is mix-independent; "
           ".png/.svg take dir or 1-page file). runtime: overview, instruments, templates, types, type, styles, ops, configure.";
}

void add_cache_fields(Json &result) {
    auto *obj = result.try_object();
    if (!obj) return;
    obj->set("ttlMs", 3600000);
    obj->set("cacheScope", "public");
}

struct ReaderEvent {
    enum struct Kind { LINE, OVERSIZE, ERROR, EOF };

    Kind kind = Kind::LINE;
    loia::String data;
    loia::Optional<u64> deferred_request_id;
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
    usize output_reservation = 0;
    EventLoop::TimerId watchdog{};
    loia::String watchdog_barrier_path;
    bool watchdog_barrier_done = false;
    bool watchdog_logged_wait = false;
};

using CallStatePtr = loia::Arc<CallState>;

struct OutputMessage {
    loia::String wire;
};

struct QueueState {
    loia::Ring<ReaderEvent> queue;
    usize queued_bytes = 0;
    usize queued_events = 0; // includes input deferred on the session thread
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
        original_stdout_flags_ = ::fcntl(STDOUT_FILENO, F_GETFL, 0);
        if (original_stdout_flags_ >= 0) {
            loia::ignore = ::fcntl(STDOUT_FILENO, F_SETFL, original_stdout_flags_ | O_NONBLOCK);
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
        check_interrupt();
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
                while (WaitForSingleObject(thread, 1) == WAIT_TIMEOUT) {
                    CancelSynchronousIo(thread);
                }
            }
#endif
            reader_thread_.join();
        }
        if (writer_thread_.joinable()) {
            writer_thread_.join();
        }
#if !defined(_WIN32)
        if (original_stdout_flags_ >= 0) {
            loia::ignore = ::fcntl(STDOUT_FILENO, F_SETFL, original_stdout_flags_);
            original_stdout_flags_ = -1;
        }
#endif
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

    // Observe the flag even when stdin, the reader admission queue or stdout
    // is blocked. Only the session thread cancels tasks and tears down I/O.
    void check_interrupt() noexcept {
        if (writer_exited_.load(loia::MemoryOrder::Acquire) || fatal_.load(loia::MemoryOrder::Acquire)) return;
        if (!__atomic_load_n(&interrupt_requested, __ATOMIC_RELAXED)) {
            interrupt_timer_ = loop_.try_schedule_after(loia::Duration::ms(50), [this] { check_interrupt(); });
            if (!interrupt_timer_) fatal_shutdown("cannot schedule shutdown check");
            return;
        }
        // Stop dispatch without setting failed_. Work guards keep draining
        // completions, including any publication already committed to disk.
        fatal_.store(true, loia::MemoryOrder::Release);
        shutdown_once();
        // A queued cancellation may synchronously remove its call.
        for (usize i = inflight_.size(); i > 0; --i) {
            auto call = inflight_[i - 1];
            if (call->watchdog) loop_.cancel_timer(call->watchdog);
            call->cancel->emit();
        }
        request_reader_stop();
        request_writer_abort();
    }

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
                CancelSynchronousIo(handle);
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
        HANDLE handle = GetStdHandle(STD_INPUT_HANDLE);
        if (handle == nullptr || handle == invalid_handle_value()) {
            error = "invalid stdin handle";
            return read_failed;
        }
        if (stop.stop_requested() || stop_reader_.load(loia::MemoryOrder::SeqCst)) {
            return read_stopped;
        }
        DWORD count = 0;
        if (ReadFile(handle, buffer, static_cast<DWORD>(capacity), &count, nullptr)) {
            return static_cast<int>(count);
        }
        const DWORD code = GetLastError();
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
                if (s.queued_events >= max_pending_lines) {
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
            ++state->queued_events;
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
        writer_loop();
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
                CancelSynchronousIo(*active);
                return true;
            }
            return false;
        };
        if (writer_thread_.joinable()) {
            // CancelSynchronousIo can race the writer or a synchronous publisher
            // entering WriteFile after observing writer_abort_ == false. Retry
            // until the writer leaves writer_loop().
            if (HANDLE thread = thread_handle(writer_thread_); thread != nullptr) {
                CancelSynchronousIo(thread);
                loia::ignore = cancel_active_stdout();
                while (!writer_exited_.load(loia::MemoryOrder::SeqCst) && WaitForSingleObject(thread, 1) == WAIT_TIMEOUT) {
                    CancelSynchronousIo(thread);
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

    bool write_report_bytes(loia::StrView message, RequestExecution *modern_export = nullptr) {
        if (test_hooks_enabled()) {
            if (const auto barrier = loia::env::get("ENGRAVE_MCP_TEST_WRITE_BARRIER")) {
                const loia::String arm = *barrier + ".arm";
                if (loia::fs::exists(arm)) {
                    loia::ignore = loia::fs::remove(arm);
                    loia::eprintln("WRITE_REGISTERED");
                    while (!loia::fs::exists(*barrier)) loia::this_thread::sleep_for(loia::Duration::ms(1));
                }
            }
        }
        return write_all(message.data(), message.size(), modern_export);
    }

    // Pre-builds the expected success wire line and pre-reserves bounded error/fallback
    // buffers BEFORE any staged file is renamed to its destination. If allocation fails
    // here, no file is visible yet so the caller aborts cleanly without exit 74.
    static bool prepare_publication_report(PreparedPublicationReport &prep, const Json &id, const Json &success_payload,
                                           PublicationReportBounds bounds, bool modern) noexcept {
        if (!prep.wire_buffer.try_reserve(bounds.failure_wire) || !prep.text_buffer.try_reserve(bounds.failure_text)) {
            return false;
        }
        prep.wrapper_fault = test_hooks_enabled() && loia::env::has("ENGRAVE_MCP_TEST_THROW_WRAPPER");
        prep.success_wire.clear();
        if (auto built = make_tool_result(success_payload, true)) {
            Json result = loia::move(*built);
            if (modern) add_modern_result_fields(result);
            auto wire = music::dump_json_bounded(json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(result)}}),
                                                 max_response_bytes - 1);
            if (!wire) return false;
            wire->push_back('\n');
            prep.success_wire = loia::move(*wire);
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
    const char *publish_report(PreparedPublicationReport &prep, const PublishedReport &report, bool modern,
                               RequestExecution &execution) noexcept {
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
                ok = out.append_char('"') && out.append_json_escaped(code) && out.append_raw(": ") && out.append_json_escaped(message) &&
                     out.append_char('"');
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
                written = write_report_bytes(wire, modern ? &execution : nullptr);
                if (!written && writer_abort_.load(loia::MemoryOrder::Acquire)) return nullptr;
                if (!written) write_scope.failed = true;
            }
        }
        if (!written) return fence_failure("stdout write failed");
        return nullptr;
    }

    bool write_all(const char *data, usize size, RequestExecution *modern_export) noexcept {
        usize offset = 0;
        // Decide under stdout_mutex immediately before the first write (and
        // again after EAGAIN). Never truncate a line or hold the response
        // lock across blocking I/O.
        const auto suppress = [&] { return offset == 0 && modern_export && modern_export->response.lock()->cancel_requested; };
#if defined(_WIN32)
        HANDLE handle = GetStdHandle(STD_OUTPUT_HANDLE);
        if (handle == nullptr || handle == invalid_handle_value()) {
            return false;
        }

        struct ActiveWinWriterGuard {
            loia::Mutex<HANDLE> &slot;
            HANDLE dup = nullptr;

            bool enter(const loia::Atomic<bool> &abort_flag) noexcept {
                if (abort_flag.load(loia::MemoryOrder::SeqCst)) return false;
                if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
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
                    CloseHandle(dup);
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
            if (suppress()) return true;
            if (!WriteFile(handle, data + offset, chunk, &written, nullptr)) {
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
            if (suppress()) return true;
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
            self->resume_input();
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
                while (!loia::fs::exists(*barrier)) {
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
        _Exit(74);
    }

    void post_writer_exited() noexcept {
        auto self = arc_from_this();
        auto finish = [self]() {
            self->loop_.cancel_timer(self->interrupt_timer_);
            self->release_work_guard();
        };
        static_assert(sizeof(finish) <= EventLoop::Task::k_inline_bytes, "writer exit wakeup must fit inline in EventLoop::Task SBO");
        if (!loop_.try_post(loia::move(finish))) {
            // Queue growth failed while the writer is exiting; release the work guard
            // directly as the writer's final action so loop.run() cannot hang permanently.
            release_work_guard();
        }
    }

    bool input_has_output_credit() noexcept {
        auto out = out_state_.lock();
        return out->message_slots < max_output_messages && output_budget_bytes - out->budget_used >= max_response_bytes;
    }

    // Only the session thread adds bytes and message slots. The writer only releases them.
    void release_call_credit(CallState &call) noexcept {
        if (!call.output_reservation) return;
        {
            auto out = out_state_.lock();
            out->budget_used -= loia::exchange(call.output_reservation, usize(0));
            --out->message_slots;
        }
        resume_input();
    }

    WireStatus send_wire(Json value, CallState *call = nullptr) noexcept {
        if (fatal_.load(loia::MemoryOrder::Acquire)) {
            return WireStatus::FAILED;
        }
        const usize reserved = call ? call->output_reservation : 0;
        usize available;
        {
            auto out = out_state_.lock();
            available = output_budget_bytes - out->budget_used + reserved;
        }
        if (available == 0) return WireStatus::BUDGET_FULL;
        const usize limit = loia::min(available, max_response_bytes);
        auto wire = music::dump_json_bounded(value, limit - 1);
        if (!wire) {
            return limit < max_response_bytes ? WireStatus::BUDGET_FULL : WireStatus::TOO_LARGE;
        }
        wire->push_back('\n');
        wire->shrink_to_fit();
        const usize bytes = wire->size();
        bool committed = false;
        {
            auto out = out_state_.lock();
            if (!out->abort && !writer_abort_.load(loia::MemoryOrder::Acquire) && out->messages.try_push_back({loia::move(*wire)})) {
                out->budget_used = out->budget_used - reserved + bytes;
                if (reserved) {
                    call->output_reservation = 0;
                } else {
                    ++out->message_slots;
                }
                committed = true;
            }
        }
        if (!committed) {
            fatal_shutdown("cannot queue MCP response");
            return WireStatus::FAILED;
        }
        out_cv_.notify_one();
        if (reserved > bytes) resume_input();
        return WireStatus::OK;
    }

    WireStatus send_result_status(const Json &id, Json result, bool modern, CallState *call = nullptr) noexcept {
        if (modern) add_modern_result_fields(result);
        loia::JsonObject response = loia::JsonObject::sorted();
        response.set("jsonrpc", "2.0");
        response.set("id", id);
        response.set("result", loia::move(result));
        return send_wire(Json(loia::move(response)), call);
    }

    void send_error(const Json &id, int code, loia::StrView message, Json data = {}, CallState *call = nullptr) noexcept {
        loia::JsonObject err_obj = loia::JsonObject::sorted();
        err_obj.set("code", code);
        err_obj.set("message", message);
        if (!data.is_null()) err_obj.set("data", loia::move(data));

        loia::JsonObject error = loia::JsonObject::sorted();
        error.set("jsonrpc", "2.0");
        error.set("id", is_valid_id(id) ? id : Json(nullptr));
        error.set("error", Json(loia::move(err_obj)));
        const auto status = send_wire(Json(loia::move(error)), call);
        if (status != WireStatus::OK) fatal_shutdown("cannot deliver MCP protocol error");
    }

    bool send_result(const Json &id, Json result) noexcept {
        auto status = send_result_status(id, loia::move(result), false);
        if (status == WireStatus::TOO_LARGE) {
            send_error(id, -32603, "Internal error: response exceeds the 16 MiB transport limit");
        }
        return status == WireStatus::OK;
    }

    void resume_input() noexcept {
        if (deferred_.empty() || !input_has_output_credit() || fatal_.load(loia::MemoryOrder::Acquire)) return;
        {
            auto state = queue_state_.lock();
            if (state->drain_scheduled) return;
            state->drain_scheduled = true;
        }
        auto self = arc_from_this();
        if (!loop_.try_post([self]() { self->drain_step(); })) fatal_shutdown("cannot resume MCP input dispatcher");
    }

    bool consume_active_cancel(ReaderEvent &event) {
        if (event.kind != ReaderEvent::Kind::LINE) return false;
        auto req = loia::parse_json(event.data, {.max_depth = 64, .sort_keys = true});
        if (!req || (*req)["jsonrpc"].str_or() != "2.0") return false;
        // A queued request reusing an active id must precede a cancellation for that id.
        auto fingerprint = [](loia::JsonRef id) -> u64 {
            if (id.is_string()) return Hash<loia::StrView>{}(id.str_or());
            return id.is_uint() ? id.u64_or() : static_cast<u64>(id.i64_or());
        };
        if (auto id = (*req)["id"]) {
            if (is_valid_id(id)) event.deferred_request_id = fingerprint(id);
            return false;
        }
        if ((*req)["method"].str_or() != "notifications/cancelled") return false;
        const auto target = (*req)["params"]["requestId"];
        if (!is_valid_id(target)) return false;
        const auto key = fingerprint(target);
        for (const auto &earlier : deferred_) {
            // A collision merely keeps the notification in FIFO order.
            if (earlier.deferred_request_id && *earlier.deferred_request_id == key) return false;
        }
        for (const auto &call : inflight_) {
            if (call->id == *target.ptr()) {
                handle_cancelled(*req);
                return true;
            }
        }
        return false; // Its tools/call may itself still be in the input FIFO.
    }

    void drain_step() noexcept {
        usize processed = 0;
        for (; processed < drain_batch; ++processed) {
            const bool ready = input_has_output_credit();
            ReaderEvent event;
            {
                auto state = queue_state_.lock();
                auto &source = ready && !deferred_.empty() ? deferred_ : state->queue;
                if (fatal_.load(loia::MemoryOrder::Acquire) || source.empty()) {
                    state->drain_scheduled = false;
                    break;
                }
                event = loia::move(source.front());
                source.pop_front();
            }
            if (!ready && !consume_active_cancel(event)) {
                if (deferred_.empty()) test_marker("INPUT_WAITING_FOR_OUTPUT");
                if (!deferred_.try_push_back(loia::move(event))) fatal_shutdown("cannot defer MCP input");
                continue;
            }
            {
                auto state = queue_state_.lock();
                --state->queued_events;
                if (event.kind == ReaderEvent::Kind::LINE) state->queued_bytes -= event.data.size();
            }
            queue_cv_.notify_all();
            if (ready) process_event(event);
        }
        if (processed == drain_batch) {
            auto self = arc_from_this();
            if (!loop_.try_post([self]() { self->drain_step(); })) fatal_shutdown("MCP input dispatch failed");
        }
        maybe_finish_graceful();
    }

    void process_event(ReaderEvent &event) {
        switch (event.kind) {
            case ReaderEvent::Kind::LINE: handle_line(event.data); return;

            case ReaderEvent::Kind::OVERSIZE: send_error(nullptr, -32700, "Parse error: line exceeds 4 MiB limit"); return;

            case ReaderEvent::Kind::ERROR:
                loia::eprintln("stdin read error: {}", event.data);
                fatal_shutdown(loia::String("stdin read error: ") + event.data);
                return;

            case ReaderEvent::Kind::EOF:
                eof_ = true;
                // This cancels queued engine work, but running committed
                // operations still complete and their responses are drained.
                shutdown_once();
                return;
        }
    }

    void handle_line(loia::StrView line) {
        bool only_ws = true;
        for (char ch : line) {
            if (!loia::is_ascii_space(ch)) {
                only_ws = false;
                break;
            }
        }
        if (only_ws) {
            return;
        }
        process_line(line);
    }

    void process_line(loia::StrView line) {
        auto parsed = loia::parse_json(line, {.max_depth = 64, .sort_keys = true});
        if (!parsed) {
            if (parsed.error().code == loia::JsonErrorCode::DepthExceeded) {
                send_error(nullptr, -32600, "Invalid Request: JSON nesting exceeds 64 levels");
                return;
            }
            send_error(nullptr, -32700, "Parse error");
            return;
        }
        Json req = loia::move(*parsed);

        if (req.is_array()) {
            send_error(nullptr, -32600, "Batch requests are not supported");
            return;
        }
        if (!req.is_object()) {
            send_error(nullptr, -32600, "Invalid Request");
            return;
        }

        const loia::JsonRef id_ref = req["id"];
        auto fallback_id = [&]() -> Json { return is_valid_id(id_ref) ? *id_ref.ptr() : Json(nullptr); };

        if (const auto version = req["jsonrpc"].try_str(); !version || *version != "2.0") {
            send_error(fallback_id(), -32600, "Invalid Request: invalid or missing jsonrpc version");
            return;
        }

        const auto method_sv = req["method"].try_str();
        if (!method_sv) {
            send_error(fallback_id(), -32600, "Invalid Request: method must be a string");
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
            return;
        }

        if (!is_valid_id(id_ref)) {
            send_error(nullptr, -32600, "Invalid Request: id must be a string or integer");
            return;
        }
        const Json &id = *id_ref.ptr();

        for (const auto &call : inflight_) {
            if (call->id == id) {
                // The original request still owns this id. Returning the
                // duplicate with a null id avoids two responses that
                // claim the same request id.
                send_error(nullptr, -32600, "Invalid Request: request id is already in flight");
                return;
            }
        }

        Json *params_object = req.find("params");
        const loia::JsonRef params(params_object);
        if (params && !params.is_object()) {
            send_error(id, -32602, "Invalid params: must be an object");
            return;
        }

        const loia::JsonRef meta = params["_meta"];
        if (meta && !meta.is_object()) {
            send_error(id, -32602, "Invalid params: _meta must be an object");
            return;
        }
        const bool modern = method == "server/discover" || (method != "initialize" && meta && has_modern_meta_key(meta));
        if (modern) {
            if (!meta) {
                send_error(id, -32602, "Invalid params: _meta object required");
                return;
            }
            const auto requested = meta[protocol_version_key].try_str();
            if (!requested) {
                send_error(id, -32602, "Invalid params: _meta protocol version string required");
                return;
            }
            if (*requested != modern_version) {
                Json data = json_obj({{"supported", supported_versions()}, {"requested", *requested}});
                send_error(id, -32022, "Unsupported protocol version", loia::move(data));
                return;
            }
            if (!meta[client_capabilities_key].is_object()) {
                send_error(id, -32602, "Invalid params: _meta client capabilities object required");
                return;
            }
            if (const loia::JsonRef client_info = meta[client_info_key]; client_info && !valid_client_info(client_info)) {
                send_error(id, -32602, "Invalid params: _meta client info requires name and version strings");
                return;
            }
            if (const loia::JsonRef log_level = meta[log_level_key]; log_level && !valid_log_level(log_level)) {
                send_error(id, -32602, "Invalid params: _meta logLevel must be a valid logging level");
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
            send_result(id, loia::move(result));
            return;
        }

        if (method == "initialize") {
            if (state_ != ServerState::UNINITIALIZED) {
                send_error(id, -32600, "Server already initialized");
                return;
            }
            const auto proto_ver = params["protocolVersion"].try_str();
            if (!proto_ver) {
                send_error(id, -32602, "Invalid params: protocolVersion string required");
                return;
            }
            if (!params["capabilities"].is_object()) {
                send_error(id, -32602, "Invalid params: capabilities object required");
                return;
            }
            const loia::JsonRef client_info = params["clientInfo"];
            if (!client_info.is_object()) {
                send_error(id, -32602, "Invalid params: clientInfo object required");
                return;
            }
            if (!valid_client_info(client_info)) {
                send_error(id, -32602, "Invalid params: clientInfo name and version strings required");
                return;
            }

            loia::StrView version = *proto_ver;
            if (version != oldest_legacy_version) version = latest_legacy_version;
            const auto instructions = server_instructions();
            Json result = json_obj({{"protocolVersion", version},
                                    {"capabilities", json_obj({{"tools", make_object()}})},
                                    {"serverInfo", server_info()},
                                    {"instructions", instructions}});
            if (send_result(id, loia::move(result))) state_ = ServerState::INITIALIZED_PENDING;
            return;
        }

        if (method == "ping") {
            Json result = make_object();
            if (modern) add_modern_result_fields(result);
            send_result(id, loia::move(result));
            return;
        }

        if (method == "tools/list") {
            if (!modern && state_ != ServerState::READY) {
                send_error(id, -32600, "Tools available only after initialized notification");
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
            send_result(id, loia::move(result));
            return;
        }

        if (method == "tools/call") {
            if (!modern && state_ != ServerState::READY) {
                send_error(id, -32600, "Tools available only after initialized notification");
                return;
            }
            const auto tool_name_sv = params["name"].try_str();
            if (!tool_name_sv) {
                send_error(id, -32602, "Invalid params: tool name required and must be a string");
                return;
            }

            Json *arguments = params_object->find("arguments");
            if (arguments && !arguments->is_object()) {
                send_error(id, -32602, "Invalid params: arguments must be an object");
                return;
            }

            if (inflight_.size() >= max_inflight_calls) {
                // MCP SEP-2575 leaves -32000..-32019 implementation-defined.
                send_error(id, -32000, "Server overload: 64 outstanding tool calls already in flight");
                return;
            }

            if (!tool_exists_(*tool_name_sv)) {
                send_error(id, -32602, loia::String("Unknown tool: ") + *tool_name_sv);
                return;
            }

            start_tool_call(id, loia::String(*tool_name_sv), arguments ? loia::move(*arguments) : make_object(), modern);
            return;
        }

        send_error(id, -32601, loia::String("Method not found: ") + method);
    }

    void schedule_watchdog_fallback(CallStatePtr target, loia::Duration delay) noexcept {
        auto self = arc_from_this();
        auto tick = [self, target]() mutable {
            if (publication_gate.closing.load(loia::MemoryOrder::Acquire) ||
                target->execution->state.load(loia::MemoryOrder::Acquire) != ExecutionState::WATCHDOG_TERMINATING) {
                return;
            }
            if (!target->watchdog_barrier_done && !target->watchdog_barrier_path.empty() &&
                !loia::fs::exists(target->watchdog_barrier_path)) {
                self->schedule_watchdog_fallback(loia::move(target), loia::Duration::ms(1));
                return;
            }
            target->watchdog_barrier_done = true;
            {
                auto gate = publication_gate.state.lock();
                if (!publication_gate.closing.load(loia::MemoryOrder::Acquire) && gate->active_publications == 0 &&
                    gate->active_stdout_writes == 0) {
                    if (target->execution->state.load(loia::MemoryOrder::Acquire) == ExecutionState::WATCHDOG_TERMINATING) {
                        _Exit(70);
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
                    _Exit(70);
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

        // Cancellation stops pre-commit work and suppresses unsent modern
        // reports. A committed publication always runs to completion.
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
                response->cancel_requested = true;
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
                            while (!loia::fs::exists(barrier_path)) {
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
                            _Exit(70);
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
                        self->send_error(target->id, -32603,
                                         "Live export cancellation watchdog expired after 5 seconds; session "
                                         "terminates if export remains blocked",
                                         nullptr, target.get());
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

    void start_tool_call(const Json &id, loia::String name, Json arguments, bool modern) {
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
                auto id_json = music::dump_json(id);
                call->output_reservation = id_json.size() + 2048;
                call->live_export = name == "score_export";
                call->execution->abort_transport = [self = arc_from_this()](const char *reason) { self->post_writer_failure(reason); };
                if (call->live_export) {
                    auto prep = loia::try_make_arc<PreparedPublicationReport>();
                    if (!prep) {
                        allocation_failed = true;
                    } else {
                        auto prep_arc = loia::move(*prep);
                        call->execution->publication_frame = {id_json.size(), modern};
                        prep_arc->id_json = loia::move(id_json);
                        call->execution->prepare_report = [prep_arc, id, modern](const Json &success_payload,
                                                                                 PublicationReportBounds bounds) noexcept -> bool {
                            return prepare_publication_report(*prep_arc, id, success_payload, bounds, modern);
                        };
                        // The callback belongs to execution and never outlives it.
                        call->execution->report = [self = arc_from_this(), prep_arc, execution = call->execution.get(),
                                                   modern](const PublishedReport &report) noexcept -> const char * {
                            return self->publish_report(*prep_arc, report, modern, *execution);
                        };
                    }
                }
                if (!allocation_failed && !inflight_.try_push_back(call)) {
                    allocation_failed = true;
                }
            }
        }
        if (allocation_failed) {
            send_error(id, -32603, "Internal error: unable to start tool call");
            return;
        }

        auto call = *call_slot;
        // Admission left room for a maximum response. Retain a slot and sufficient bytes
        // for a small terminal envelope, including this request's actual escaped RPC id.
        {
            auto out = out_state_.lock();
            out->budget_used += call->output_reservation;
            ++out->message_slots;
        }
        auto self = arc_from_this();
        call_tool_(loop_, loia::move(name), loia::move(arguments), call->execution, call->cancel,
                   [self, call](ToolCallOutcome outcome) { self->on_tool_outcome(call, loia::move(outcome)); });
    }

    void on_tool_outcome(CallStatePtr call, ToolCallOutcome outcome) noexcept {
        if (call->tool_finished) {
            test_marker("DUPLICATE_TOOL_COMPLETION");
            return;
        }
        call->tool_finished = true;
        if (call->watchdog) {
            loop_.cancel_timer(call->watchdog);
            call->watchdog = {};
        }
        call->cancel->clear();
        const bool suppressed = call->response_started || call->execution->report_handled() || fatal_.load(loia::MemoryOrder::Acquire) ||
                                (call->cancel_requested && (call->modern || outcome.kind == ToolCallOutcome::Kind::ABORTED));

        if (!suppressed) {
            call->response_started = true;
            Json result;
            bool original = false;
            if (outcome.kind == ToolCallOutcome::Kind::ABORTED) {
                result = make_tool_error_result(api::HostErrorCode::CANCELLED, "Session is shutting down");
            } else if (outcome.kind == ToolCallOutcome::Kind::ERROR) {
                if (outcome.error_message.empty()) outcome.error_message = "Unknown application error";
                result = make_tool_error_result(api::HostErrorCode::ENGINE_FAILURE, outcome.error_message);
            } else if (!outcome.value["ok"].is_bool()) {
                result =
                    make_tool_error_result(api::HostErrorCode::ENGINE_FAILURE, "Tool result must be an envelope with a boolean ok field");
            } else {
                auto wrapped = make_tool_result(loia::move(outcome.value));
                original = wrapped.has_value();
                result = wrapped ? loia::move(*wrapped) : make_tool_error_result(api::HostErrorCode::ENGINE_FAILURE, wrapped.error());
            }
            auto status = send_result_status(call->id, loia::move(result), call->modern, call.get());
            if (original && status == WireStatus::OK) outcome.discard_document = {};
            if (status == WireStatus::TOO_LARGE || status == WireStatus::BUDGET_FULL) {
                const auto message =
                    status == WireStatus::TOO_LARGE ?
                        "Tool response exceeds the 16 MiB transport limit; the requested operation may already have completed." :
                        "Tool response exceeds the available output budget; the requested operation may already have completed.";
                auto fallback = make_tool_error_result(api::HostErrorCode::RESOURCE_LIMIT, message);
                if (send_result_status(call->id, loia::move(fallback), call->modern, call.get()) != WireStatus::OK) {
                    fatal_shutdown("cannot deliver reserved resource-limit response");
                }
            }
        }
        if (outcome.discard_document) outcome.discard_document();
        release_call_credit(*call);
        erase_inflight(call);
        maybe_finish_graceful();
    }

    Json make_tool_error_result(api::HostErrorCode code, loia::StrView message) const {
        const loia::String bounded_message(message.substr(0, utf8_prefix(message, api::diagnostic_max_bytes)));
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
            if (state->drain_scheduled || state->queued_events != 0) {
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

    // Deferred ordinary requests retain their reader admission until processed in FIFO order.
    loia::Ring<ReaderEvent> deferred_;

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

    loia::Atomic<bool> fatal_{false};
    loia::Atomic<bool> failed_{false};
    bool eof_ = false;
    EventLoop::TimerId interrupt_timer_;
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

bool install_interrupt_handlers() noexcept {
#if defined(_WIN32)
    return SetConsoleCtrlHandler(console_interrupt, TRUE) != FALSE;
#else
    struct sigaction action{};
    action.sa_handler = request_interrupt;
    action.sa_flags = SA_RESTART;
    return sigemptyset(&action.sa_mask) == 0 && sigaction(SIGINT, &action, nullptr) == 0 && sigaction(SIGTERM, &action, nullptr) == 0;
#endif
}

int serve_stdio_async(UniqueFn<Json()> list_tools, UniqueFn<bool(loia::StrView)> tool_exists, AsyncToolCall call_tool,
                      UniqueFn<void() noexcept> shutdown) {
#if !defined(_WIN32)
    signal(SIGPIPE, SIG_IGN);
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
