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

namespace {
// Measure before invoking the canonical writer. Key order does not affect length,
// so even an oversized unsorted object needs no scratch array or encoded string.
bool consume(usize &left, usize bytes) {
    if (bytes > left) return false;
    left -= bytes;
    return true;
}

bool measure_string(loia::StrView s, usize &left) {
    // Escaping and replacing an invalid UTF-8 subpart can only increase its byte length.
    if (!consume(left, 2) || s.size() > left) return false;
    for (usize i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c >= 0x80) {
            const auto decoded = loia::utf8::decode_next(s, i);
            if (!consume(left, decoded.valid ? decoded.len : 3)) return false;
            i += decoded.len;
        } else {
            ++i;
            usize bytes = 1;
            if (c == '"' || c == '\\' || c == '\b' || c == '\f' || c == '\n' || c == '\r' || c == '\t') {
                bytes = 2;
            } else if (c < 0x20) {
                bytes = 6;
            }
            if (!consume(left, bytes)) return false;
        }
    }
    return true;
}

bool measure_json(const Json &value, usize &left) {
    if (const auto *s = value.try_string()) return measure_string(*s, left);
    if (value.is_array() || value.is_object()) {
        // Delimiters and commas, even for empty containers.
        if (!consume(left, 2) || (value.size() && !consume(left, value.size() - 1))) return false;
        if (value.is_object()) {
            for (const auto &[key, field] : value.members()) {
                if (!measure_string(key, left) || !consume(left, 1) || !measure_json(field, left)) return false;
            }
        } else {
            for (const auto &item : value.elements()) {
                if (!measure_json(item, left)) return false;
            }
        }
        return true;
    }
    if (value.is_null()) return consume(left, 4);
    if (value.is_bool()) return consume(left, value.bool_or() ? 4 : 5);
    // Delegate numeric formatting (including non-finite doubles) to the wire writer.
    return consume(left, music::dump_json(value).size());
}
} // namespace

loia::Optional<loia::String> dump_json_bounded(const Json &value, usize limit) {
    if (!measure_json(value, limit)) return loia::nullopt;
    return music::dump_json(value);
}

}} // namespace music::host_json
