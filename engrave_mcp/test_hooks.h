#pragma once

#include <cstdio>
#include <cstdlib>

#include <loia/atomic.h>
#include <loia/str_view.h>

namespace music {

inline loia::Atomic<bool> g_test_hooks_enabled{false};

inline bool test_hooks_enabled() noexcept { return g_test_hooks_enabled.load(loia::MemoryOrder::Relaxed); }

inline void enable_test_hooks() noexcept { g_test_hooks_enabled.store(true, loia::MemoryOrder::Relaxed); }

// One stderr line that integration tests wait for; silent unless test hooks are enabled.
inline void test_marker(loia::StrView marker) noexcept {
    if (!test_hooks_enabled()) return;
    std::fprintf(stderr, "%.*s\n", static_cast<int>(marker.size()), marker.data());
    std::fflush(stderr);
}

// A test-only environment override; production ignores the variable.
inline const char *test_env(const char *name) noexcept { return test_hooks_enabled() ? std::getenv(name) : nullptr; }

} // namespace music
