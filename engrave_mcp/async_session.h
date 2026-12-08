#pragma once

#include <engrave/engine.h>
#include <loia/arc.h>
#include <loia/optional.h>
#include <loia/string.h>

#include "event_loop.h"
#include "json.h"
#include "mcp_transport.h"
#include "publication_gate.h"

namespace music {

// Invoke on the session thread. A separate owning OS thread contains the engine.
struct AsyncSession {
    explicit AsyncSession(engrave::EngineOptions options);
    ~AsyncSession();
    AsyncSession(const AsyncSession &) = delete;
    AsyncSession &operator=(const AsyncSession &) = delete;

    void call(EventLoop &loop, loia::String name, Json arguments, loia::Optional<loia::Arc<RequestExecution>> execution,
              loia::Optional<loia::Arc<CancelSignal>> cancel, ToolCallCallback callback);
    void shutdown() noexcept;

private:
    struct Impl;
    loia::Arc<Impl> impl_;
};

} // namespace music
