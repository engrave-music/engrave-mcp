// SPDX-License-Identifier: GPL-3.0-only
#include "json.h"

namespace music { inline namespace host_json {

base::Optional<Json> parse_json(base::StrView text) {
    auto parsed = base::parse_json(text, {}, /*sorted_objects=*/true);
    if (!parsed) return base::nullopt;
    return base::Optional<Json>(base::move(*parsed));
}

std::string dump_json(const Json &value, int indent) {
    const base::String text = base::dump_json(value, {.indent = indent, .repair_invalid_utf8 = true, .sort_keys = true});
    return std::string(text.data(), text.size());
}

}} // namespace music::host_json
