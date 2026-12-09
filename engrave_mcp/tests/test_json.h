// SPDX-License-Identifier: GPL-3.0-only
// Test-only checked JSON accessors (fail via loia::test + loia::panic instead of exceptions).
#pragma once

#include <loia/io.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/test.h>
#include <loia/traits.h>

#include "json.h"

namespace music { inline namespace host_json {

[[noreturn]] inline void test_fatal(loia::StrView msg) noexcept {
    CHECK(false, "{}", msg);
    loia::panic(msg);
}

[[nodiscard]] inline Json &json_at(Json &object, loia::StrView key) {
    if (Json *found = object.find(key)) return *found;
    test_fatal("json_at: key not found");
}

[[nodiscard]] inline const Json &json_at(const Json &object, loia::StrView key) {
    if (const Json *found = object.find(key)) return *found;
    test_fatal("json_at: key not found");
}

[[nodiscard]] inline const Json &json_at(loia::JsonRef object, loia::StrView key) {
    if (const Json *found = object.find(key)) return *found;
    test_fatal("json_at: key not found");
}

[[nodiscard]] inline loia::StrView json_sv(loia::JsonRef value) {
    if (const auto s = value.try_str()) return *s;
    test_fatal("json_sv: expected string");
}

[[nodiscard]] inline loia::StrView json_sv(const Json &value) { return json_sv(loia::JsonRef(value)); }

[[nodiscard]] inline loia::String json_string(loia::JsonRef value) {
    if (const auto *s = value.try_string()) return *s;
    test_fatal("json_string: expected string");
}

[[nodiscard]] inline loia::String json_string(const Json &value) { return json_string(loia::JsonRef(value)); }

template <class T>
[[nodiscard]] inline T json_as(loia::JsonRef value) {
    if constexpr (loia::SameAs<T, Json>) {
        if (!value) test_fatal("json_as: missing value");
        return *value.ptr();
    } else if constexpr (loia::SameAs<T, bool>) {
        if (const auto v = value.try_bool(); v.has_value()) return *v;
        test_fatal("json_as: expected bool");
    } else if constexpr (loia::SameAs<T, loia::String>) {
        if (const auto *s = value.try_string()) return *s;
        test_fatal("json_as: expected string");
    } else if constexpr (loia::SameAs<T, loia::StrView>) {
        if (const auto s = value.try_str()) return *s;
        test_fatal("json_as: expected string");
    } else if constexpr (loia::FloatingPoint<T>) {
        if (const auto v = value.try_f64()) return static_cast<T>(*v);
        test_fatal("json_as: expected number");
    } else if constexpr (loia::Integral<T>) {
        if (const auto v = value.try_int<T>()) return *v;
        test_fatal("json_as: expected integer");
    } else {
        static_assert(sizeof(T) == 0, "unsupported json_as target type");
    }
}

template <class T>
[[nodiscard]] inline T json_as(const Json &value) {
    return json_as<T>(loia::JsonRef(value));
}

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

}} // namespace music::host_json
