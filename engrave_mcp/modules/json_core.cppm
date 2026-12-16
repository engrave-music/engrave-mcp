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

// The text cap leaves room for the typed payload within the wire budget.
[[nodiscard]] inline loia::Expected<Json, loia::String> make_tool_result(Json payload, bool publication = false) {
    if (test_hooks_enabled() && publication && loia::env::has("ENGRAVE_MCP_TEST_THROW_WRAPPER")) {
        return loia::err(loia::String("Injected failure inside completed export wrapper"));
    }
    constexpr usize text_limit = 256u * 1024u;
    loia::Optional<loia::String> text;
    bool supplied = false;
    if (Json *summary = payload.find("summary")) {
        auto *s = summary->try_string();
        if (!s) return loia::err(loia::String("tool summary must be a string"));
        supplied = !s->empty();
        if (supplied && s->size() <= text_limit) text = loia::move(*s);
        json_erase(payload, "summary");
    }
    if (!supplied) text = music::dump_json_bounded(payload, text_limit);
    if (!text) {
        text = "Result exceeds the text budget. Read structuredContent or request a smaller range.";
        if (const loia::JsonRef e = payload["error"]) {
            const auto code = e["code"].try_str();
            const auto message = e["message"].try_str();
            if (!code || !message) return loia::err(loia::String("tool error requires string code and message"));
            if (code->size() <= text_limit - 2 && message->size() <= text_limit - 2 - code->size()) {
                text = loia::format("{}: {}", *code, *message);
            }
        } else {
            for (const auto &[key, field] : payload.members()) {
                if (field.is_array()) {
                    if (key.size() + 32 > text_limit - text->size()) break;
                    loia::format_to(*text, " {}={} items.", key.view(), field.size());
                }
            }
            static constexpr loia::StrView summary_keys[] = {"next_cursor", "next_measure", "document", "revision", "source_revision"};
            for (const loia::StrView key : summary_keys) {
                if (key.size() + 2 > text_limit - text->size()) break;
                if (const Json *val = payload.find(key)) {
                    if (auto encoded = music::dump_json_bounded(*val, text_limit - text->size() - key.size() - 2)) {
                        loia::format_to(*text, " {}={}", key, *encoded);
                    }
                }
            }
        }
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
