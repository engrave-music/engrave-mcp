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
struct JsonSizeBudget {
    usize left;
    usize extra_escapes = 0; // Extra backslashes when the encoded JSON is quoted as text.

    bool consume(usize bytes) {
        if (bytes > left) return false;
        left -= bytes;
        return true;
    }
};

bool measure_string(loia::StrView s, JsonSizeBudget &budget) {
    // Escaping and replacing an invalid UTF-8 subpart can only increase its byte length.
    if (!budget.consume(2) || s.size() > budget.left) return false;
    budget.extra_escapes += 2; // The string delimiters.
    for (usize i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c >= 0x80) {
            const auto decoded = loia::utf8::decode_next(s, i);
            if (!budget.consume(decoded.valid ? decoded.len : 3)) return false;
            i += decoded.len;
        } else {
            ++i;
            usize bytes = 1;
            if (c == '"' || c == '\\' || c == '\b' || c == '\f' || c == '\n' || c == '\r' || c == '\t') {
                bytes = 2;
            } else if (c < 0x20) {
                bytes = 6;
            }
            if (bytes > 1) budget.extra_escapes += (c == '"' || c == '\\') ? 2 : 1;
            if (!budget.consume(bytes)) return false;
        }
    }
    return true;
}

bool measure_json(const Json &value, JsonSizeBudget &budget) {
    if (const auto *s = value.try_string()) return measure_string(*s, budget);
    if (value.is_array() || value.is_object()) {
        // Delimiters and commas, even for empty containers.
        if (!budget.consume(2) || (value.size() && !budget.consume(value.size() - 1))) return false;
        if (value.is_object()) {
            for (const auto &[key, field] : value.members()) {
                if (!measure_string(key, budget) || !budget.consume(1) || !measure_json(field, budget)) return false;
            }
        } else {
            for (const auto &item : value.elements()) {
                if (!measure_json(item, budget)) return false;
            }
        }
        return true;
    }
    if (value.is_null()) return budget.consume(4);
    if (value.is_bool()) return budget.consume(value.bool_or() ? 4 : 5);
    if (value.is_int()) {
        const i64 v = *value.try_int<i64>();
        usize digits = v < 0 ? 1 : 0;
        u64 mag = v < 0 ? (u64{0} - static_cast<u64>(v)) : static_cast<u64>(v);
        do {
            ++digits;
            mag /= 10;
        } while (mag != 0);
        return budget.consume(digits);
    }
    if (value.is_uint()) {
        usize digits = 0;
        u64 mag = *value.try_int<u64>();
        do {
            ++digits;
            mag /= 10;
        } while (mag != 0);
        return budget.consume(digits);
    }
    // Delegate floating-point formatting (including non-finite doubles) to the wire writer.
    return budget.consume(music::dump_json(value).size());
}
} // namespace

loia::Optional<loia::String> dump_json_bounded(const Json &value, usize limit) {
    JsonSizeBudget budget{limit};
    if (!measure_json(value, budget)) return loia::nullopt;
    return music::dump_json(value);
}

}} // namespace music::host_json

namespace music {
namespace {
// JSON already encoded by the wire writer contains no raw control characters.
// Only quotes and backslashes grow when it is embedded in content[0].text.
constexpr usize embedded_size(loia::StrView json) {
    usize size = json.size();
    for (char c : json) {
        if (c == '"' || c == '\\') ++size;
    }
    return size;
}
} // namespace

PublicationReportBounds export_report_bounds(const Json &success, PublicationFrame frame) {
    constexpr usize limit = api::transport_response_limit;
    JsonSizeBudget payload{limit};
    if (!measure_json(success, payload)) return {.success_wire = api::transport_response_limit + 1};

    // Empty text, id and structuredContent slots. The final LF is on the wire.
    constexpr loia::StrView envelope =
        R"({"id":,"jsonrpc":"2.0","result":{"content":[{"text":"","type":"text"}],"isError":true,"structuredContent":}})";
    constexpr loia::StrView modern_fields =
        R"("_meta":{"io.modelcontextprotocol/serverInfo":{"name":"engrave-mcp","version":""}},"resultType":"complete",)";
    const usize framing = envelope.size() + 1 + frame.id_bytes + (frame.modern ? modern_fields.size() + host_version.size() : 0);

    // Budget the full payload as text even when the wrapper uses a short summary.
    PublicationReportBounds bounds{.success_wire = framing + 1 /* isError:false */ + 2 * (limit - payload.left) + payload.extra_escapes};
    constexpr loia::StrView failure = R"({"error":{"code":"","message":"","published_artifacts":[]},"ok":false})";
    constexpr usize code_size = [] {
        usize longest = 0;
        for (const auto &[name, code] : loia::JsonEnum<api::HostErrorCode>::table) {
            if (name.size() > longest) longest = name.size();
        }
        return longest;
    }();
    // A control byte such as NUL takes six bytes as \u0000 and seven when the
    // backslash is escaped again. This also covers UTF-8 repair (three bytes).
    bounds.failure_text = failure.size() + code_size + 6 * api::diagnostic_max_bytes;
    usize embedded = embedded_size(failure) + code_size + 7 * api::diagnostic_max_bytes;
    const auto artifacts = success["artifacts"].elements();
    if (!artifacts.empty()) {
        bounds.failure_text += artifacts.size() - 1;
        embedded += artifacts.size() - 1;
        for (const auto &artifact : artifacts) {
            JsonSizeBudget path{limit};
            if (!measure_string(artifact["path"].str_or(), path)) return {.failure_wire = limit + 1};
            bounds.failure_text += limit - path.left;
            embedded += limit - path.left + path.extra_escapes;
        }
    }
    bounds.failure_wire = framing + bounds.failure_text + embedded;
    return bounds;
}

} // namespace music
