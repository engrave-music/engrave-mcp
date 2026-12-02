#pragma once

#include <asio/awaitable.hpp>
#include <engrave/engine.h>
#include <loia/arc.h>
#include <loia/optional.h>
#include <loia/string.h>

#include "json.h"
#include "publication_gate.h"

namespace music {

// Invoke on the session I/O thread. A separate owning OS thread contains the engine.
struct AsyncSession {
    explicit AsyncSession(engrave::EngineOptions options);
    ~AsyncSession();
    AsyncSession(const AsyncSession &) = delete;
    AsyncSession &operator=(const AsyncSession &) = delete;
    asio::awaitable<Json> call(loia::String name, Json arguments, loia::Optional<loia::Arc<RequestExecution>> execution = {});
    void shutdown() noexcept;

private:
    struct Impl;
    loia::Arc<Impl> impl_;
};

} // namespace music
