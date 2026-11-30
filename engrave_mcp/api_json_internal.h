#pragma once

#include <base/optional.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/utility.h>

#include "api_json.h"
#include "types.h"

namespace music::api::detail {

inline HostError invalid_error(base::String message) { return HostError{"InvalidArgument", base::move(message)}; }

// Engine indices are 0-based with -1 for "none"; the wire is 1-based with null for "none". Widened so INT32_MAX + 1 cannot overflow.
inline Json one_based(i64 index) { return index >= 0 ? Json(index + 1) : Json(nullptr); }

Result<void> validate_tool(base::StrView name, const Json &value);
Result<void> validate_op(const Json &value, usize index);

// Text persisted to MSCX/MusicXML must satisfy XML 1.0 character rules.
Result<void> validate_xml_text(base::StrView value);

Result<i64> signed_decimal(base::StrView value);
Result<engrave::ElementId> eid(const Json &value);
Result<engrave::Fraction> fraction(const Json &value);
Result<engrave::Address> address(const Json &value);
// A compact {measure, staff?, voice?, offset?} object; the engine resolves it when its operation runs.
bool is_relative_position(const Json &value);
Result<engrave::RelativePosition> relative_position(const Json &value);
Result<engrave::EditAddress> edit_address(const Json &value);
Result<engrave::Ref> ref(const Json &value, bool allow_op, usize before);
Result<engrave::ScoreSel> score(const Json &value);
base::StrView grace_kind_name(engrave::GraceKind kind);
base::Optional<engrave::GraceKind> grace_kind(base::StrView name);
Result<engrave::Value> value(const Json &j, engrave::ValueKind kind, base::StrView path);
Result<base::String> path(const Json &value);
base::String path_text(base::StrView value);

} // namespace music::api::detail
