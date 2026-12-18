export module engrave_mcp.host:server;

import :api;
import engrave;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.core;
import loia.mem;
import loia.text;

export namespace music {

struct ToolCallOutcome {
    enum struct Kind { VALUE, ABORTED, ERROR };

    Kind kind = Kind::VALUE;
    Json value;
    loia::String error_message;
    // Session-thread cleanup for a newly opened document until the writer accepts its token.
    UniqueFn<void()> discard_document{};

    static inline ToolCallOutcome ok(Json v) noexcept { return {Kind::VALUE, loia::move(v), {}}; }

    static inline ToolCallOutcome aborted() noexcept { return {Kind::ABORTED, {}, {}}; }

    static inline ToolCallOutcome error(loia::String msg) noexcept { return {Kind::ERROR, {}, loia::move(msg)}; }
};

using ToolCallCallback = UniqueFn<void(ToolCallOutcome)>;
using AsyncToolCall =
    UniqueFn<void(EventLoop &, loia::String, Json, loia::Arc<RequestExecution>, loia::Arc<CancelSignal>, ToolCallCallback)>;

// Asynchronous MCP stdio server. The local EventLoop is run on the caller's
// SESSION thread; list_tools, tool_exists, call_tool and shutdown are invoked
// there, so a separate Engine owner thread may post completions back to this
// loop. tool_exists answers a tools/call name check without materialising
// the full tool schema tree.
//
// A reader loia::Thread, stopped through its stop token, reads stdin and admits
// complete lines into a bounded queue, applying backpressure when the queue or
// output budget is exhausted. A writer loia::Thread sends ordinary replies using OS-native
// writes (partial writes/EINTR aware) and a bounded byte+message queue, so an
// unread or blocked stdout never blocks the session thread, timers, or job
// cancellation. Published export reports write synchronously on the engine
// owner under the same publication mutex as the ordinary writer.
//
// call_tool is invoked on the session thread and delivers its result back to
// the session EventLoop via its callback. shutdown is invoked exactly once on
// the session thread on EOF or a fatal transport error; it is expected to cancel
// queued engine work. Running operations that already committed are allowed to
// complete and report their result. The server keeps draining the EventLoop
// until all engine completion handlers have returned.
int serve_stdio_async(UniqueFn<Json()> list_tools, UniqueFn<bool(loia::StrView)> tool_exists, AsyncToolCall call_tool,
                      UniqueFn<void() noexcept> shutdown);

// Invoke on the session thread. A separate owning OS thread contains the engine.
struct AsyncSession {
    [[nodiscard]] static loia::Expected<AsyncSession, loia::String> create(engrave::EngineOptions options);
    AsyncSession(AsyncSession &&) noexcept;
    AsyncSession &operator=(AsyncSession &&) noexcept;
    ~AsyncSession();
    AsyncSession(const AsyncSession &) = delete;
    AsyncSession &operator=(const AsyncSession &) = delete;

    void call(EventLoop &loop, loia::String name, Json arguments, loia::Optional<loia::Arc<RequestExecution>> execution,
              loia::Optional<loia::Arc<CancelSignal>> cancel, ToolCallCallback callback);
    void shutdown() noexcept;

private:
    struct Impl;
    explicit AsyncSession(loia::Arc<Impl> impl) noexcept;

    loia::Optional<loia::Arc<Impl>> impl_;
};

// Install process-lifetime handlers before the engine creates threads or temporary files.
bool install_interrupt_handlers() noexcept;
int run_server(int argc, char **argv);

} // namespace music
