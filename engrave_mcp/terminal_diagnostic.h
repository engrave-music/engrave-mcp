#pragma once

#include <loia/str_view.h>

namespace music {

// One synchronous nonblocking attempt, no threads or retained messages.
// Pipes that cannot be made nonblocking are deliberately skipped.
bool terminal_diagnostic(loia::StrView message) noexcept;

} // namespace music
