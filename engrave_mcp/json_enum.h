#pragma once

#include <loia/json_reflect.h>
#include <loia/optional.h>
#include <loia/str_view.h>
#include <loia/utility.h>

#include "json.h"

namespace music {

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

} // namespace music
