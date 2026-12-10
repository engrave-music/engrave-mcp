#pragma once

#include <loia/json_reflect.h>

#include "api_json_internal.h"

namespace music::api::detail {

// Decodes through the type's reflection or JsonCodec; failures name `path` and the offending field.
template <class T>
Result<T> decode_as(loia::JsonRef j, loia::StrView path = {}) {
    auto parsed = loia::from_json_dom<T>(j);
    if (!parsed) return loia::Unexpected(decode_error(parsed.error(), path));
    return loia::move(*parsed);
}

inline Result<engrave::ElementId> eid(loia::JsonRef j, loia::StrView path = {}) { return decode_as<engrave::ElementId>(j, path); }

inline Result<engrave::Fraction> fraction(loia::JsonRef j, loia::StrView path = {}) { return decode_as<engrave::Fraction>(j, path); }

} // namespace music::api::detail
