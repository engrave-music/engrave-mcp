// SPDX-License-Identifier: GPL-3.0-only
export module engrave_mcp.json:core;

import engrave_mcp.types;
import loia.core;
import loia.json;
import loia.json_meta;
import loia.sys;
import loia.text;

export namespace music {
// Inline sub-namespace isolates host JSON helpers from engine-internal
// music::engine_json helpers at the ABI/ODR level (both alias loia::Json).
inline namespace host_json {

using Json = loia::Json;
using JsonRef = loia::JsonRef;
using JsonArray = loia::JsonArray;
using JsonObject = loia::JsonObject;

[[nodiscard]] inline Json make_array() noexcept { return Json::array(); }

[[nodiscard]] inline Json make_object() noexcept { return Json::sorted_object(); }

using JsonField = loia::Pair<loia::StrView, Json>;

[[nodiscard]] inline Json json_obj(loia::Span<const JsonField> entries = {}) {
    loia::JsonObject map = loia::JsonObject::sorted();
    if (entries.empty()) return Json(loia::move(map));
    map.reserve(entries.size());
    for (const auto &[key, value] : entries) map.push_back(loia::String(key), value);
    map.sort_keys();
    return Json(loia::move(map));
}

template <loia::usize N>
[[nodiscard]] inline Json json_obj(const JsonField (&entries)[N]) {
    return json_obj(loia::Span<const JsonField>(entries, N));
}

template <loia::usize N>
[[nodiscard]] inline Json json_obj(JsonField (&&entries)[N]) {
    loia::JsonObject map = loia::JsonObject::sorted();
    map.reserve(N);
    for (auto &[key, value] : entries) map.push_back(loia::String(key), loia::move(value));
    map.sort_keys();
    return Json(loia::move(map));
}

template <class... V>
[[nodiscard]] inline Json json_array(V &&...values) {
    loia::JsonArray elements;
    if constexpr (sizeof...(V) > 0) {
        elements.reserve(sizeof...(V));
        (elements.emplace_back(Json(loia::forward<V>(values))), ...);
    }
    return Json(loia::move(elements));
}

[[nodiscard]] inline Json json_array(loia::Span<const Json> values) {
    loia::JsonArray elements;
    if (!values.empty()) {
        elements.reserve(values.size());
        for (const auto &value : values) elements.push_back(value);
    }
    return Json(loia::move(elements));
}

template <loia::usize N>
[[nodiscard]] inline Json json_array(const Json (&values)[N]) {
    return json_array(loia::Span<const Json>(values, N));
}

template <class V>
inline bool json_push(Json &array, V &&value) {
    auto *elements = array.try_array();
    if (!elements) return false;
    elements->emplace_back(Json(loia::forward<V>(value)));
    return true;
}

template <class V>
inline bool json_set(Json &object, loia::StrView key, V &&value) {
    auto *map = object.try_object();
    if (!map) return false;
    map->set(key, Json(loia::forward<V>(value)));
    return true;
}

inline void json_erase(Json &object, loia::StrView key) {
    if (auto *map = object.try_object()) map->erase(key);
}

[[nodiscard]] inline bool json_is_int(loia::JsonRef value) noexcept { return value.is_int() || value.is_uint(); }

inline void json_merge(Json &target, const Json &source) {
    auto *dst = target.try_object();
    const auto *src = source.try_object();
    if (!dst || !src || dst == src) return;
    dst->reserve(dst->size() + src->size());
    for (const auto &[key, value] : *src) dst->set(key.view(), value);
}

inline void json_merge(Json &target, Json &&source) {
    auto *dst = target.try_object();
    auto *src = source.try_object();
    if (!dst || !src || dst == src) return;
    dst->reserve(dst->size() + src->size());
    for (auto &[key, value] : *src) dst->set(key.view(), loia::move(value));
}

// Repair emits one U+FFFD per maximal invalid subsequence.
[[nodiscard]] inline bool valid_utf8(loia::StrView text) noexcept { return loia::is_valid_utf8(text); }

[[nodiscard]] inline loia::String replace_invalid_utf8(loia::StrView text) { return loia::repair_utf8(text); }

// Returns nullopt on invalid JSON; the transport classifies errors from the result.
[[nodiscard]] loia::Optional<Json> parse_json(loia::StrView text);

// Serialize with wire UTF-8 repair and sorted object keys; indent < 0 is compact.
[[nodiscard]] loia::String dump_json(const Json &value, int indent = -1);

[[nodiscard]] loia::Optional<loia::String> dump_json_bounded(const Json &value, usize limit);

} // namespace host_json

// Wire tokens come from loia::JsonEnum<E>::table, the same table the reflected codecs use.
template <class E>
[[nodiscard]] constexpr loia::StrView json_enum_name(E value) noexcept {
    for (const auto &[name, entry] : loia::JsonEnum<E>::table) {
        if (entry == value) return name;
    }
    return {};
}

template <class E>
[[nodiscard]] constexpr loia::Optional<E> json_enum_find(loia::StrView token) noexcept {
    for (const auto &[name, entry] : loia::JsonEnum<E>::table) {
        if (name == token) return entry;
    }
    return loia::nullopt;
}

// A string schema listing the tokens in table order.
template <class E>
[[nodiscard]] Json enum_choices() {
    loia::JsonArray names;
    names.reserve(loia::JsonEnum<E>::table.size());
    for (const auto &[name, entry] : loia::JsonEnum<E>::table) names.emplace_back(name);
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "string");
    out.set("enum", Json(loia::move(names)));
    return Json(loia::move(out));
}

inline Json server_info() { return json_obj({{"name", "engrave-mcp"}, {"version", host_version}}); }

inline void add_modern_result_fields(Json &result) {
    auto *obj = result.try_object();
    if (!obj) return;
    obj->set("resultType", "complete");
    Json *meta = obj->find_value("_meta");
    if (!meta || !meta->is_object()) meta = &obj->set("_meta", Json::sorted_object());
    meta->try_object()->set("io.modelcontextprotocol/serverInfo", server_info());
}

// Build a compact 1-line human-readable summary so content[0].text does not duplicate structuredContent JSON.
[[nodiscard]] inline loia::Expected<loia::String, loia::String> summarize_tool_payload(const Json &payload, usize text_limit) {
    const auto ok = payload["ok"].try_bool();
    if (ok.has_value() && !*ok) {
        if (const loia::JsonRef e = payload["error"]; e.is_object()) {
            const auto code = e["code"].try_str();
            const auto message = e["message"].try_str();
            if (!code || !message) return loia::err(loia::String("tool error requires string code and message"));
            loia::String out = loia::format("{}: {}", *code, *message);
            if (const auto op_idx = e["op_index"].try_int<u64>()) {
                loia::format_to(out, " (op {})", *op_idx);
            }
            if (const loia::JsonRef pub = e["published_artifacts"]; pub.is_array() && !pub.empty()) {
                loia::format_to(out, " [published: {}]", pub.size());
            }
            if (out.size() > text_limit) out.resize(utf8_prefix(out.view(), text_limit));
            return out;
        }
        return loia::String("error");
    }
    loia::String out("ok");
    auto append_part = [&](loia::StrView part) {
        if (out.size() + 1 + part.size() <= text_limit) {
            out.push_back(' ');
            out.append(part);
        }
    };
    static constexpr loia::StrView scalar_keys[] = {"mode",         "scope",         "document",      "revision",       "source_revision",
                                                    "applied",      "created_count", "removed_count", "replaced_count", "page_count",
                                                    "system_count", "total",         "truncated",     "next_bar",       "next_measure",
                                                    "next_cursor",  "busy",          "slept_ms"};
    for (const loia::StrView key : scalar_keys) {
        if (const Json *val = payload.find(key); val && !val->is_null()) {
            if (const auto s = val->try_str()) {
                append_part(loia::format("{}={}", key, *s));
            } else if (const auto b = val->try_bool(); b.has_value()) {
                append_part(loia::format("{}={}", key, *b ? "true" : "false"));
            } else if (const auto u = val->try_int<u64>()) {
                append_part(loia::format("{}={}", key, *u));
            } else if (const auto i = val->try_int<i64>()) {
                append_part(loia::format("{}={}", key, *i));
            }
        }
    }
    if (const Json *outline = payload.find("outline"); outline && outline->is_object()) {
        if (const auto bars = (*outline)["measure_count"].try_int<i64>()) {
            append_part(loia::format("bars={}", *bars));
        }
        if (const loia::JsonRef parts = (*outline)["parts"]; parts.is_array()) {
            append_part(loia::format("parts={}", parts.size()));
        }
    }
    for (const auto &[key, field] : payload.members()) {
        if (!field.is_array()) continue;
        if (field.empty() && (key.view() == "diagnostics" || key.view() == "export_warnings")) continue;
        append_part(loia::format("{}={}", key.view(), field.size()));
    }
    return out;
}

// The text cap leaves room for the typed payload within the wire budget.
[[nodiscard]] inline loia::Expected<Json, loia::String> make_tool_result(Json payload, bool publication = false) {
    if (test_hooks_enabled() && publication && loia::env::has("ENGRAVE_MCP_TEST_THROW_WRAPPER")) {
        return loia::err(loia::String("Injected failure inside completed export wrapper"));
    }
    constexpr usize text_limit = 256u * 1024u;
    loia::Optional<loia::String> text;
    if (Json *summary = payload.find("summary")) {
        auto *s = summary->try_string();
        if (!s) return loia::err(loia::String("tool summary must be a string"));
        if (!s->empty() && s->size() <= text_limit) text = loia::move(*s);
        json_erase(payload, "summary");
    }
    if (!text) {
        auto built = summarize_tool_payload(payload, text_limit);
        if (!built) return loia::err(loia::move(built.error()));
        text = loia::move(*built);
    }
    loia::JsonObject content_item = loia::JsonObject::sorted();
    content_item.set("type", "text");
    content_item.set("text", loia::move(*text));

    const auto ok = payload["ok"].try_bool();
    loia::JsonObject result = loia::JsonObject::sorted();
    result.set("content", json_array(Json(loia::move(content_item))));
    result.set("isError", ok.has_value() && !*ok);
    result.set("structuredContent", loia::move(payload));
    return Json(loia::move(result));
}

struct PublicationFrame {
    usize id_bytes = 4; // Encoded null for callers without an RPC request.
    bool modern = false;
};

struct PublicationReportBounds {
    usize success_wire = 0;
    usize failure_wire = 0;
    usize failure_text = 0;

    [[nodiscard]] usize wire_limit() const { return success_wire > failure_wire ? success_wire : failure_wire; }
};

[[nodiscard]] PublicationReportBounds export_report_bounds(const Json &success, PublicationFrame frame);

namespace api {
using Json = music::Json;
} // namespace api

} // namespace music
