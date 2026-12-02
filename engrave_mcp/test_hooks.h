#pragma once

#include <loia/atomic.h>
#include <loia/env.h>
#include <loia/io.h>
#include <loia/optional.h>
#include <loia/str_view.h>
#include <loia/string.h>

namespace music {

inline loia::Atomic<bool> g_test_hooks_enabled{false};

inline bool test_hooks_enabled() noexcept { return g_test_hooks_enabled.load(loia::MemoryOrder::Relaxed); }

inline void enable_test_hooks() noexcept { g_test_hooks_enabled.store(true, loia::MemoryOrder::Relaxed); }

// One stderr line that integration tests wait for; silent unless test hooks are enabled.
inline void test_marker(loia::StrView marker) noexcept {
    if (!test_hooks_enabled()) return;
    try {
        loia::eprintln("{}", marker);
    } catch (...) {}
}

// A test-only environment override; production ignores the variable.
inline loia::Optional<loia::String> test_env(loia::StrView name) { return test_hooks_enabled() ? loia::env::get(name) : loia::nullopt; }

inline bool has_test_env(loia::StrView name) noexcept { return test_hooks_enabled() && loia::env::has(name); }

} // namespace music
