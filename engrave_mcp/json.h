// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <base/json.h>
#include <base/optional.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/traits.h>
#include <base/utility.h>

namespace music {
// Inline sub-namespace isolates host JSON helpers from engine-internal
// music::engine_json helpers at the ABI/ODR level (both alias base::Json).
inline namespace host_json {

using Json = base::Json;
using JsonRef = base::JsonRef;
using JsonArray = base::JsonArray;
using JsonObject = base::JsonObject;

[[nodiscard]] inline std::string_view to_std_sv(base::StrView s) noexcept { return std::string_view(s.data(), s.size()); }

[[nodiscard]] inline std::string to_std_string(base::StrView s) { return std::string(s.data(), s.size()); }

[[nodiscard]] inline Json make_array() noexcept { return Json::array(); }

[[nodiscard]] inline Json make_object() noexcept { return Json::sorted_object(); }

[[nodiscard]] inline Json json_obj(std::initializer_list<std::pair<base::StrView, Json>> entries) {
    base::JsonObject map = base::JsonObject::sorted();
    if (entries.size() == 0) return Json(base::move(map));
    map.reserve(entries.size());
    for (const auto &[key, value] : entries) map.push_back(base::String(key), value);
    map.sort_keys();
    return Json(base::move(map));
}

template <class... V>
[[nodiscard]] inline Json json_array(V &&...values) {
    base::JsonArray elements;
    if constexpr (sizeof...(V) > 0) {
        elements.reserve(sizeof...(V));
        (elements.emplace_back(Json(base::forward<V>(values))), ...);
    }
    return Json(base::move(elements));
}

[[nodiscard]] inline Json json_array(std::initializer_list<Json> values) {
    base::JsonArray elements;
    if (values.size() > 0) {
        elements.reserve(values.size());
        for (const auto &value : values) elements.push_back(value);
    }
    return Json(base::move(elements));
}

template <class V>
inline void json_push(Json &array, V &&value) {
    auto *elements = array.try_array();
    if (!elements) throw std::runtime_error("json_push: expected array");
    elements->emplace_back(Json(base::forward<V>(value)));
}

template <class V>
inline void json_set(Json &object, base::StrView key, V &&value) {
    auto *map = object.try_object();
    if (!map) throw std::runtime_error("json_set: expected object");
    map->set(key, Json(base::forward<V>(value)));
}

inline void json_erase(Json &object, base::StrView key) {
    if (auto *map = object.try_object()) map->erase(key);
}

[[nodiscard]] inline Json &json_at(Json &object, base::StrView key) {
    if (Json *found = object.find(key)) return *found;
    throw std::out_of_range("json_at: key not found");
}

[[nodiscard]] inline const Json &json_at(const Json &object, base::StrView key) {
    if (const Json *found = object.find(key)) return *found;
    throw std::out_of_range("json_at: key not found");
}

[[nodiscard]] inline const Json &json_at(base::JsonRef object, base::StrView key) {
    if (const Json *found = object.find(key)) return *found;
    throw std::out_of_range("json_at: key not found");
}

[[nodiscard]] inline base::StrView json_sv(base::JsonRef value) {
    if (const auto s = value.try_str()) return *s;
    throw std::runtime_error("json_sv: expected string");
}

[[nodiscard]] inline base::StrView json_sv(const Json &value) { return json_sv(base::JsonRef(value)); }

[[nodiscard]] inline base::String json_string(base::JsonRef value) {
    if (const auto *s = value.try_string()) return *s;
    throw std::runtime_error("json_string: expected string");
}

[[nodiscard]] inline base::String json_string(const Json &value) { return json_string(base::JsonRef(value)); }

[[nodiscard]] inline bool json_is_int(base::JsonRef value) noexcept { return value.is_int() || value.is_uint(); }

[[nodiscard]] inline bool json_is_int(const Json &value) noexcept { return value.is_int() || value.is_uint(); }

template <class T>
[[nodiscard]] inline T json_as(base::JsonRef value) {
    if constexpr (base::SameAs<T, Json>) {
        if (!value) throw std::runtime_error("json_as: missing value");
        return *value.ptr();
    } else if constexpr (base::SameAs<T, bool>) {
        if (const auto v = value.try_bool(); v.has_value()) return *v;
        throw std::runtime_error("json_as: expected bool");
    } else if constexpr (base::SameAs<T, base::String>) {
        if (const auto *s = value.try_string()) return *s;
        throw std::runtime_error("json_as: expected string");
    } else if constexpr (base::SameAs<T, base::StrView>) {
        if (const auto s = value.try_str()) return *s;
        throw std::runtime_error("json_as: expected string");
    } else if constexpr (base::SameAs<T, std::string>) {
        if (const auto s = value.try_str()) return to_std_string(*s);
        throw std::runtime_error("json_as: expected string");
    } else if constexpr (base::SameAs<T, std::string_view>) {
        if (const auto s = value.try_str()) return to_std_sv(*s);
        throw std::runtime_error("json_as: expected string");
    } else if constexpr (base::FloatingPoint<T>) {
        if (const auto v = value.try_f64()) return static_cast<T>(*v);
        throw std::runtime_error("json_as: expected number");
    } else if constexpr (base::Integral<T>) {
        if (const auto v = value.try_int<T>()) return *v;
        throw std::runtime_error("json_as: expected integer");
    } else {
        static_assert(sizeof(T) == 0, "unsupported json_as target type");
    }
}

template <class T>
[[nodiscard]] inline T json_as(const Json &value) {
    return json_as<T>(base::JsonRef(value));
}

// A missing key returns the fallback; wrong-typed present values throw.
template <class T>
[[nodiscard]] inline T json_value(const Json &object, base::StrView key, T fallback) {
    const Json *found = object.find(key);
    if (!found) return fallback;
    if constexpr (base::SameAs<T, Json>) {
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
[[nodiscard]] inline bool valid_utf8(base::StrView text) noexcept { return base::is_valid_utf8(text); }

[[nodiscard]] inline base::String replace_invalid_utf8(base::StrView text) { return base::repair_utf8(text); }

// Non-throwing parse: the transport classifies errors from the result.
[[nodiscard]] base::Optional<Json> parse_json(base::StrView text);

// Serialize with wire UTF-8 repair and sorted object keys; indent < 0 is compact.
[[nodiscard]] std::string dump_json(const Json &value, int indent = -1);

} // namespace host_json
} // namespace music
