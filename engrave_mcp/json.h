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

[[nodiscard]] inline std::string_view to_std_sv(base::StrView s) noexcept { return std::string_view(s.data(), s.size()); }

[[nodiscard]] inline std::string to_std_string(base::StrView s) { return std::string(s.data(), s.size()); }

template <class J = Json>
[[nodiscard]] inline J make_array() noexcept {
    return J::array();
}

template <class J = Json>
[[nodiscard]] inline J make_object() noexcept {
    return J::sorted_object();
}

[[nodiscard]] inline Json json_obj(std::initializer_list<std::pair<base::StrView, Json>> entries) {
    Json object = Json::sorted_object();
    if (entries.size() == 0) return object;
    auto &map = object.as_object();
    map.reserve(entries.size());
    for (const auto &[key, value] : entries) map.push_back(base::String(key), value);
    map.sort_keys();
    return object;
}

template <class J = Json, class... V>
[[nodiscard]] inline J json_array(V &&...values) {
    J array = make_array<J>();
    if constexpr (sizeof...(V) > 0) {
        auto &elements = array.as_array();
        elements.reserve(sizeof...(V));
        (elements.emplace_back(J(base::forward<V>(values))), ...);
    }
    return array;
}

template <class J = Json>
[[nodiscard]] inline J json_array(std::initializer_list<J> values) {
    J array = make_array<J>();
    if (values.size() > 0) {
        auto &elements = array.as_array();
        elements.reserve(values.size());
        for (const auto &value : values) elements.push_back(value);
    }
    return array;
}

template <class J, class V>
inline void json_push(J &array, V &&value) {
    array.push_back(J(base::forward<V>(value)));
}

template <class J>
inline void json_erase(J &object, base::StrView key) {
    if (object.is_object() && !object.empty()) object.as_object().erase(key);
}

[[nodiscard]] inline Json &json_at(Json &object, base::StrView key) {
    if (Json *found = object.find(key)) return *found;
    throw std::out_of_range("json_at: key not found");
}

[[nodiscard]] inline const Json &json_at(const Json &object, base::StrView key) {
    if (const Json *found = object.find(key)) return *found;
    throw std::out_of_range("json_at: key not found");
}

[[nodiscard]] inline base::StrView json_sv(const Json &value) {
    if (!value.is_string()) throw std::runtime_error("json_sv: expected string");
    return value.as_str();
}

[[nodiscard]] inline base::String json_string(const Json &value) {
    if (!value.is_string()) throw std::runtime_error("json_string: expected string");
    return value.as_string();
}

[[nodiscard]] inline bool json_is_int(const Json &value) noexcept { return value.is_int() || value.is_uint(); }

template <class T>
[[nodiscard]] inline T json_as(const Json &value) {
    if constexpr (base::SameAs<T, Json>) {
        return value;
    } else if constexpr (base::SameAs<T, bool>) {
        if (!value.is_bool()) throw std::runtime_error("json_as: expected bool");
        return value.as_bool();
    } else if constexpr (base::SameAs<T, base::String>) {
        if (!value.is_string()) throw std::runtime_error("json_as: expected string");
        return value.as_string();
    } else if constexpr (base::SameAs<T, base::StrView>) {
        if (!value.is_string()) throw std::runtime_error("json_as: expected string");
        return value.as_str();
    } else if constexpr (base::SameAs<T, std::string>) {
        if (!value.is_string()) throw std::runtime_error("json_as: expected string");
        return to_std_string(value.as_str());
    } else if constexpr (base::SameAs<T, std::string_view>) {
        if (!value.is_string()) throw std::runtime_error("json_as: expected string");
        return to_std_sv(value.as_str());
    } else if constexpr (base::FloatingPoint<T>) {
        if (!value.is_number()) throw std::runtime_error("json_as: expected number");
        return static_cast<T>(value.as_f64());
    } else if constexpr (base::Integral<T>) {
        if (value.is_int()) return static_cast<T>(value.as_i64());
        if (value.is_uint()) return static_cast<T>(value.as_u64());
        if (value.is_double()) return static_cast<T>(value.as_f64());
        throw std::runtime_error("json_as: expected number");
    } else {
        static_assert(sizeof(T) == 0, "unsupported json_as target type");
    }
}

// A missing key returns the fallback; wrong-typed present values throw.
template <class T, class J = Json>
[[nodiscard]] inline T json_value(const J &object, base::StrView key, T fallback) {
    const J *found = object.find(key);
    if (!found) return fallback;
    if constexpr (base::SameAs<T, J>) {
        return *found;
    } else {
        return json_as<T>(*found);
    }
}

template <class J>
inline void json_merge(J &target, const J &source) {
    if (!target.is_object() || !source.is_object()) return;
    for (const auto &[key, value] : source.as_object()) target[key.view()] = value;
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
