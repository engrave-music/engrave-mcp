// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <loia/json.h>
#include <loia/optional.h>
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

[[nodiscard]] inline std::string_view to_std_sv(loia::StrView s) noexcept { return std::string_view(s.data(), s.size()); }

[[nodiscard]] inline std::string to_std_string(loia::StrView s) { return std::string(s.data(), s.size()); }

[[nodiscard]] inline Json make_array() noexcept { return Json::array(); }

[[nodiscard]] inline Json make_object() noexcept { return Json::sorted_object(); }

[[nodiscard]] inline Json json_obj(std::initializer_list<std::pair<loia::StrView, Json>> entries) {
    loia::JsonObject map = loia::JsonObject::sorted();
    if (entries.size() == 0) return Json(loia::move(map));
    map.reserve(entries.size());
    for (const auto &[key, value] : entries) map.push_back(loia::String(key), value);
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

[[nodiscard]] inline Json json_array(std::initializer_list<Json> values) {
    loia::JsonArray elements;
    if (values.size() > 0) {
        elements.reserve(values.size());
        for (const auto &value : values) elements.push_back(value);
    }
    return Json(loia::move(elements));
}

template <class V>
inline void json_push(Json &array, V &&value) {
    auto *elements = array.try_array();
    if (!elements) throw std::runtime_error("json_push: expected array");
    elements->emplace_back(Json(loia::forward<V>(value)));
}

template <class V>
inline void json_set(Json &object, loia::StrView key, V &&value) {
    auto *map = object.try_object();
    if (!map) throw std::runtime_error("json_set: expected object");
    map->set(key, Json(loia::forward<V>(value)));
}

inline void json_erase(Json &object, loia::StrView key) {
    if (auto *map = object.try_object()) map->erase(key);
}

[[nodiscard]] inline Json &json_at(Json &object, loia::StrView key) {
    if (Json *found = object.find(key)) return *found;
    throw std::out_of_range("json_at: key not found");
}

[[nodiscard]] inline const Json &json_at(const Json &object, loia::StrView key) {
    if (const Json *found = object.find(key)) return *found;
    throw std::out_of_range("json_at: key not found");
}

[[nodiscard]] inline const Json &json_at(loia::JsonRef object, loia::StrView key) {
    if (const Json *found = object.find(key)) return *found;
    throw std::out_of_range("json_at: key not found");
}

[[nodiscard]] inline loia::StrView json_sv(loia::JsonRef value) {
    if (const auto s = value.try_str()) return *s;
    throw std::runtime_error("json_sv: expected string");
}

[[nodiscard]] inline loia::StrView json_sv(const Json &value) { return json_sv(loia::JsonRef(value)); }

[[nodiscard]] inline loia::String json_string(loia::JsonRef value) {
    if (const auto *s = value.try_string()) return *s;
    throw std::runtime_error("json_string: expected string");
}

[[nodiscard]] inline loia::String json_string(const Json &value) { return json_string(loia::JsonRef(value)); }

[[nodiscard]] inline bool json_is_int(loia::JsonRef value) noexcept { return value.is_int() || value.is_uint(); }

[[nodiscard]] inline bool json_is_int(const Json &value) noexcept { return value.is_int() || value.is_uint(); }

template <class T>
[[nodiscard]] inline T json_as(loia::JsonRef value) {
    if constexpr (loia::SameAs<T, Json>) {
        if (!value) throw std::runtime_error("json_as: missing value");
        return *value.ptr();
    } else if constexpr (loia::SameAs<T, bool>) {
        if (const auto v = value.try_bool(); v.has_value()) return *v;
        throw std::runtime_error("json_as: expected bool");
    } else if constexpr (loia::SameAs<T, loia::String>) {
        if (const auto *s = value.try_string()) return *s;
        throw std::runtime_error("json_as: expected string");
    } else if constexpr (loia::SameAs<T, loia::StrView>) {
        if (const auto s = value.try_str()) return *s;
        throw std::runtime_error("json_as: expected string");
    } else if constexpr (loia::SameAs<T, std::string>) {
        if (const auto s = value.try_str()) return to_std_string(*s);
        throw std::runtime_error("json_as: expected string");
    } else if constexpr (loia::SameAs<T, std::string_view>) {
        if (const auto s = value.try_str()) return to_std_sv(*s);
        throw std::runtime_error("json_as: expected string");
    } else if constexpr (loia::FloatingPoint<T>) {
        if (const auto v = value.try_f64()) return static_cast<T>(*v);
        throw std::runtime_error("json_as: expected number");
    } else if constexpr (loia::Integral<T>) {
        if (const auto v = value.try_int<T>()) return *v;
        throw std::runtime_error("json_as: expected integer");
    } else {
        static_assert(sizeof(T) == 0, "unsupported json_as target type");
    }
}

template <class T>
[[nodiscard]] inline T json_as(const Json &value) {
    return json_as<T>(loia::JsonRef(value));
}

// A missing key returns the fallback; wrong-typed present values throw.
template <class T>
[[nodiscard]] inline T json_value(const Json &object, loia::StrView key, T fallback) {
    const Json *found = object.find(key);
    if (!found) return fallback;
    if constexpr (loia::SameAs<T, Json>) {
        return *found;
    } else {
        return json_as<T>(*found);
    }
}

inline void json_merge(Json &target, const Json &source) {
    auto *dst = target.try_object();
    const auto *src = source.try_object();
    if (!dst || !src) return;
    for (const auto &[key, value] : *src) dst->set(key.view(), value);
}

// Repair emits one U+FFFD per maximal invalid subsequence.
[[nodiscard]] inline bool valid_utf8(loia::StrView text) noexcept { return loia::is_valid_utf8(text); }

[[nodiscard]] inline loia::String replace_invalid_utf8(loia::StrView text) { return loia::repair_utf8(text); }

// Non-throwing parse: the transport classifies errors from the result.
[[nodiscard]] loia::Optional<Json> parse_json(loia::StrView text);

// Serialize with wire UTF-8 repair and sorted object keys; indent < 0 is compact.
[[nodiscard]] std::string dump_json(const Json &value, int indent = -1);

} // namespace host_json
} // namespace music
