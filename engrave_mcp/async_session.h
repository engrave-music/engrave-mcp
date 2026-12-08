#pragma once

#include <engrave/engine.h>
#include <loia/arc.h>
#include <loia/expected.h>
#include <loia/optional.h>
#include <loia/string.h>

#include "event_loop.h"
#include "json.h"
#include "mcp_transport.h"
#include "publication_gate.h"

namespace music {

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

} // namespace music
