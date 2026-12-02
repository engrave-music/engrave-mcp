#pragma once

#include <loia/array.h>
#include <loia/json_reflect.h>
#include <loia/str_view.h>
#include <loia/utility.h>

#include "types.h"

namespace music::api {

// Every engrave::ErrorCode, in engine order, followed by the outcomes only the host reports.
enum struct HostErrorCode : u8 {
    INVALID_ARGUMENT,
    INVALID_INPUT,
    UNSUPPORTED_FORMAT,
    NOT_FOUND,
    STALE_HANDLE,
    RESOURCE_LIMIT,
    UNSUPPORTED,
    IO,
    REVISION_CONFLICT,
    EDIT_REJECTED,
    POISONED,
    CANCELLED,
    DEADLINE_EXCEEDED,
    ENGINE_FAILURE,
};

} // namespace music::api

namespace loia {

template <>
struct JsonEnum<music::api::HostErrorCode> {
    using C = music::api::HostErrorCode;
    static constexpr Array<Pair<StrView, C>, 14> table{{
        {"InvalidArgument", C::INVALID_ARGUMENT},
        {"InvalidInput", C::INVALID_INPUT},
        {"UnsupportedFormat", C::UNSUPPORTED_FORMAT},
        {"NotFound", C::NOT_FOUND},
        {"StaleHandle", C::STALE_HANDLE},
        {"ResourceLimit", C::RESOURCE_LIMIT},
        {"Unsupported", C::UNSUPPORTED},
        {"Io", C::IO},
        {"RevisionConflict", C::REVISION_CONFLICT},
        {"EditRejected", C::EDIT_REJECTED},
        {"Poisoned", C::POISONED},
        {"Cancelled", C::CANCELLED},
        {"DeadlineExceeded", C::DEADLINE_EXCEEDED},
        {"EngineFailure", C::ENGINE_FAILURE},
    }};
};

} // namespace loia
