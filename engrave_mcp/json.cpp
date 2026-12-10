// SPDX-License-Identifier: GPL-3.0-only
module engrave_mcp.json;

import loia.core;
import loia.json;
import loia.text;

namespace music { inline namespace host_json {

loia::Optional<Json> parse_json(loia::StrView text) {
    auto parsed = loia::parse_json(text, {.sort_keys = true});
    if (!parsed) return loia::nullopt;
    return loia::Optional<Json>(loia::move(*parsed));
}

loia::String dump_json(const Json &value, int indent) {
    return loia::dump_json(value, {.indent = indent, .repair_invalid_utf8 = true, .sort_keys = true});
}

}} // namespace music::host_json
