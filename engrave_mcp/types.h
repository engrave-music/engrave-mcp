#pragma once

#include <loia/fn.h>
#include <loia/types.h>

namespace music {

using namespace loia::types;

using loia::FnRef;
using loia::nontype;
using loia::NontypeT;

// loia has no numeric_limits; wire ordinals are bounded by the engine's i32 indices.
inline constexpr i32 max_i32 = 0x7fffffff;

} // namespace music
