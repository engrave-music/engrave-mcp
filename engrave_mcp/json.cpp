// SPDX-License-Identifier: GPL-3.0-only
#include "json.h"

namespace music { inline namespace host_json {

loia::Optional<Json> parse_json(loia::StrView text) {
    auto parsed = loia::parse_json(text, {.sort_keys = true});
    if (!parsed) return loia::nullopt;
    return loia::Optional<Json>(loia::move(*parsed));
}

std::string dump_json(const Json &value, int indent) {
    const loia::String text = loia::dump_json(value, {.indent = indent, .repair_invalid_utf8 = true, .sort_keys = true});
    return std::string(text.data(), text.size());
}

}} // namespace music::host_json
