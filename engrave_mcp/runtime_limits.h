#pragma once

#include <base/time.h>

#include "types.h"

namespace music::api {

// Shared by the live transport, export and runtime_info contract.
inline constexpr usize transport_request_limit = 4 * 1024 * 1024;

struct ExportLimits {
    u64 output_bytes = 1024ull * 1024 * 1024;
    base::Duration deadline = base::Duration::ms(120000);
};

} // namespace music::api
