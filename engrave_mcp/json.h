// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <loia/json.h>
#include <loia/optional.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/traits.h>
#include <loia/utility.h>

namespace music {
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
    if (!dst || !src) return;
    for (const auto &[key, value] : *src) dst->set(key.view(), value);
}

// Repair emits one U+FFFD per maximal invalid subsequence.
[[nodiscard]] inline bool valid_utf8(loia::StrView text) noexcept { return loia::is_valid_utf8(text); }

[[nodiscard]] inline loia::String replace_invalid_utf8(loia::StrView text) { return loia::repair_utf8(text); }

// Returns nullopt on invalid JSON; the transport classifies errors from the result.
[[nodiscard]] loia::Optional<Json> parse_json(loia::StrView text);

// Serialize with wire UTF-8 repair and sorted object keys; indent < 0 is compact.
[[nodiscard]] loia::String dump_json(const Json &value, int indent = -1);

} // namespace host_json
} // namespace music
