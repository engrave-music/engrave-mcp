// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>

#include <base/optional.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/traits.h>
#include <base/utility.h>
#include <glaze/json/generic.hpp>

#include "containers.h"

namespace music {

// Indirected string-keyed B-tree map usable with incomplete value types
// (recursive glz::generic_json). Empty objects hold nullptr with zero heap
// allocation and keep sizeof == sizeof(void*). Unlike std::map, insertions and
// erasures invalidate references and iterators into the same object.
template <class Value>
struct SortedJsonMap {
    using map_type = BTreeMap<std::string, Value, TransparentStringLess>;
    using key_type = std::string;
    using mapped_type = Value;
    using value_type = std::pair<const std::string, Value>;
    using key_compare = TransparentStringLess;
    using size_type = base::usize;
    using difference_type = base::isize;

    SortedJsonMap() noexcept = default;

    SortedJsonMap(const SortedJsonMap &other) : map_(other.map_ && !other.map_->empty() ? new map_type(*other.map_) : nullptr) {}

    SortedJsonMap(SortedJsonMap &&other) noexcept : map_(base::exchange(other.map_, nullptr)) {}

    SortedJsonMap &operator=(const SortedJsonMap &other) {
        if (this == &other) return *this;
        // Allocate the copy before destroying old storage: other may live inside *map_.
        map_type *copy = other.map_ && !other.map_->empty() ? new map_type(*other.map_) : nullptr;
        delete base::exchange(map_, copy);
        return *this;
    }

    SortedJsonMap &operator=(SortedJsonMap &&other) noexcept {
        if (this != &other) {
            // Detach incoming storage before deleting old storage: other may live inside *map_.
            map_type *incoming = base::exchange(other.map_, nullptr);
            delete base::exchange(map_, incoming);
        }
        return *this;
    }

    ~SortedJsonMap() noexcept { delete map_; }

    [[nodiscard]] bool empty() const noexcept { return !map_ || map_->empty(); }

    [[nodiscard]] size_type size() const noexcept { return map_ ? map_->size() : 0; }

    void clear() noexcept {
        if (map_) map_->clear();
    }

    void swap(SortedJsonMap &other) noexcept { base::swap(map_, other.map_); }

    friend void swap(SortedJsonMap &lhs, SortedJsonMap &rhs) noexcept { lhs.swap(rhs); }

    auto begin() noexcept { return map_ ? map_->begin() : typename map_type::iterator{}; }

    auto end() noexcept { return map_ ? map_->end() : typename map_type::iterator{}; }

    auto begin() const noexcept { return map_ ? map_->cbegin() : typename map_type::const_iterator{}; }

    auto end() const noexcept { return map_ ? map_->cend() : typename map_type::const_iterator{}; }

    auto cbegin() const noexcept { return begin(); }

    auto cend() const noexcept { return end(); }

    auto find(base::StrView key) { return map_ ? map_->find(key) : typename map_type::iterator{}; }

    auto find(base::StrView key) const { return map_ ? map_->find(key) : typename map_type::const_iterator{}; }

    [[nodiscard]] bool contains(base::StrView key) const { return map_ && map_->find(key) != map_->end(); }

    [[nodiscard]] size_type count(base::StrView key) const { return contains(key) ? 1 : 0; }

    Value &at(base::StrView key) {
        if (map_) {
            if (auto it = map_->find(key); it != map_->end()) return it->second;
        }
        throw std::out_of_range("SortedJsonMap::at: key not found");
    }

    const Value &at(base::StrView key) const {
        if (map_) {
            if (auto it = map_->find(key); it != map_->end()) return it->second;
        }
        throw std::out_of_range("SortedJsonMap::at: key not found");
    }

    template <class K>
        requires base::ConvertibleTo<const K &, base::StrView>
    Value &operator[](K &&key) {
        auto &m = ensure();
        if constexpr (base::SameAs<K, std::string>) {
            return m[base::move(key)];
        } else {
            const base::StrView sv(key);
            if (auto it = m.find(sv); it != m.end()) return it->second;
            return m.emplace(std::string(sv.data(), sv.size()), Value{}).first->second;
        }
    }

    template <class... Args>
    auto insert(Args &&...args) {
        return ensure().insert(base::forward<Args>(args)...);
    }

    template <class... Args>
    auto emplace(Args &&...args) {
        return ensure().emplace(base::forward<Args>(args)...);
    }

    template <class K, class... Args>
    auto try_emplace(K &&key, Args &&...args) {
        return ensure().try_emplace(base::forward<K>(key), base::forward<Args>(args)...);
    }

    size_type erase(base::StrView key) {
        if (!map_) return 0;
        auto it = map_->find(key);
        if (it == map_->end()) return 0;
        map_->erase(it);
        return 1;
    }

    template <class It>
        requires(!base::ConvertibleTo<const It &, base::StrView>)
    auto erase(It pos) {
        return map_->erase(pos);
    }

    friend bool operator==(const SortedJsonMap &lhs, const SortedJsonMap &rhs) {
        if (lhs.size() != rhs.size()) return false;
        if (lhs.empty()) return true;
        return *lhs.map_ == *rhs.map_;
    }

private:
    map_type &ensure() {
        if (!map_) map_ = new map_type();
        return *map_;
    }

    map_type *map_ = nullptr;
};

using Json = glz::generic_json<glz::num_mode::u64, SortedJsonMap>;
static_assert(sizeof(SortedJsonMap<int>) == sizeof(void *));
static_assert(sizeof(Json) <= sizeof(glz::generic_u64));
#if defined(_LIBCPP_VERSION)
static_assert(sizeof(Json) == 32);
#endif

[[nodiscard]] inline std::string_view to_std_sv(base::StrView s) noexcept { return std::string_view(s.data(), s.size()); }

[[nodiscard]] inline std::string to_std_string(base::StrView s) { return std::string(s.data(), s.size()); }

[[nodiscard]] inline base::StrView json_sv(const Json &value) {
    const auto &s = value.get<std::string>();
    return base::StrView(s.data(), s.size());
}

[[nodiscard]] inline base::String json_string(const Json &value) {
    const auto &s = value.get<std::string>();
    return base::String(s.data(), s.size());
}

template <class V>
decltype(auto) to_json_arg(V &&value) {
    using Decayed = base::remove_cvref_t<V>;
    if constexpr (base::SameAs<Decayed, base::String> || base::SameAs<Decayed, base::StrView>) {
        return to_std_sv(value);
    } else {
        return base::forward<V>(value);
    }
}

template <class J = Json>
J make_array() {
    return J(typename J::array_t{});
}

template <class J = Json>
J make_object() {
    return J(typename J::object_t{});
}

template <class J = Json, class... V>
J json_array(V &&...values) {
    J array = make_array<J>();
    (array.get_array().emplace_back(J(to_json_arg(base::forward<V>(values)))), ...);
    return array;
}

template <class J = Json>
J json_array(std::initializer_list<J> values) {
    J array = make_array<J>();
    for (const auto &value : values) array.get_array().push_back(value);
    return array;
}

template <class J, class V>
void json_push(J &array, V &&value) {
    array.get_array().emplace_back(to_json_arg(base::forward<V>(value)));
}

template <class J>
void json_erase(J &object, base::StrView key) {
    if (!object.is_object()) return;
    object.get_object().erase(key);
}

// A missing key returns the fallback; integers convert through u64/i64/double.
template <class T, class J>
T json_value(const J &object, base::StrView key, T fallback) {
    if (!object.is_object()) return fallback;
    const auto &values = object.get_object();
    const auto found = values.find(key);
    if (found == values.end()) return fallback;
    const auto &value = found->second;
    if constexpr (base::SameAs<T, J>) {
        return value;
    } else if constexpr (base::SameAs<T, bool>) {
        return value.template get<bool>();
    } else if constexpr (base::SameAs<T, base::String>) {
        const auto &s = value.template get<std::string>();
        return base::String(s.data(), s.size());
    } else if constexpr (base::SameAs<T, base::StrView>) {
        const auto &s = value.template get<std::string>();
        return base::StrView(s.data(), s.size());
    } else if constexpr (base::Integral<T> || base::FloatingPoint<T>) {
        return value.template as<T>();
    } else {
        return value.template get<T>();
    }
}

// Object merge in source order: existing keys keep their position, new keys
// are appended.
template <class J>
void json_merge(J &target, const J &source) {
    for (const auto &[key, value] : source.get_object()) target[key] = value;
}

template <class J>
bool json_equal(const J &left, const J &right) {
    if (left.is_number() && right.is_number()) {
        if (left.template holds<std::uint64_t>() && right.template holds<std::uint64_t>()) {
            return left.template get<std::uint64_t>() == right.template get<std::uint64_t>();
        }
        if (left.template holds<std::int64_t>() && right.template holds<std::int64_t>()) {
            return left.template get<std::int64_t>() == right.template get<std::int64_t>();
        }
        if (left.template holds<double>() || right.template holds<double>()) return left.as_number() == right.as_number();
        const auto unsigned_value =
            left.template holds<std::uint64_t>() ? left.template get<std::uint64_t>() : right.template get<std::uint64_t>();
        const auto signed_value =
            left.template holds<std::int64_t>() ? left.template get<std::int64_t>() : right.template get<std::int64_t>();
        return signed_value >= 0 && unsigned_value == static_cast<std::uint64_t>(signed_value);
    }
    if (left.template holds<std::string>() && right.template holds<std::string>()) {
        return left.template get<std::string>() == right.template get<std::string>();
    }
    if (left.template holds<bool>() && right.template holds<bool>()) return left.template get<bool>() == right.template get<bool>();
    if (left.template holds<std::nullptr_t>() && right.template holds<std::nullptr_t>()) return true;
    if (left.is_array() && right.is_array()) {
        const auto &a = left.get_array();
        const auto &b = right.get_array();
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (!json_equal(a[i], b[i])) return false;
        }
        return true;
    }
    if (left.is_object() && right.is_object()) {
        const auto &a = left.get_object();
        const auto &b = right.get_object();
        if (a.size() != b.size()) return false;
        for (const auto &[key, value] : a) {
            const auto found = b.find(key);
            if (found == b.end() || !json_equal(value, found->second)) return false;
        }
        return true;
    }
    return false;
}

} // namespace music

namespace glz {

inline bool operator==(const music::Json &left, const music::Json &right) { return music::json_equal(left, right); }

inline bool operator!=(const music::Json &left, const music::Json &right) { return !music::json_equal(left, right); }

inline bool operator==(const music::Json &left, base::StrView right) {
    return left.is_string() && base::StrView(left.get<std::string>()) == right;
}

inline bool operator==(base::StrView left, const music::Json &right) { return right == left; }

inline bool operator!=(const music::Json &left, base::StrView right) { return !(left == right); }

inline bool operator!=(base::StrView left, const music::Json &right) { return !(right == left); }

inline bool operator==(const music::Json &left, const std::string &right) { return left == base::StrView(right); }

inline bool operator==(const std::string &left, const music::Json &right) { return right == base::StrView(left); }

inline bool operator!=(const music::Json &left, const std::string &right) { return !(left == right); }

inline bool operator!=(const std::string &left, const music::Json &right) { return !(right == left); }

inline bool operator==(const music::Json &left, const char *right) { return right != nullptr && left == base::StrView(right); }

inline bool operator==(const char *left, const music::Json &right) { return left != nullptr && right == base::StrView(left); }

inline bool operator!=(const music::Json &left, const char *right) { return !(left == right); }

inline bool operator!=(const char *left, const music::Json &right) { return !(right == left); }

template <class S>
    requires(!base::SameAs<base::remove_cvref_t<S>, music::Json> && !base::SameAs<base::remove_cvref_t<S>, base::StrView> &&
             !base::SameAs<base::remove_cvref_t<S>, std::string> && !base::is_pointer_v<base::remove_cvref_t<S>> &&
             !base::is_array_v<base::remove_cvref_t<S>> && base::ConvertibleTo<const S &, base::StrView>)
inline bool operator==(const music::Json &left, const S &right) {
    return left == base::StrView(right);
}

template <class S>
    requires(!base::SameAs<base::remove_cvref_t<S>, music::Json> && !base::SameAs<base::remove_cvref_t<S>, base::StrView> &&
             !base::SameAs<base::remove_cvref_t<S>, std::string> && !base::is_pointer_v<base::remove_cvref_t<S>> &&
             !base::is_array_v<base::remove_cvref_t<S>> && base::ConvertibleTo<const S &, base::StrView>)
inline bool operator==(const S &left, const music::Json &right) {
    return right == base::StrView(left);
}

template <class S>
    requires(!base::SameAs<base::remove_cvref_t<S>, music::Json> && !base::SameAs<base::remove_cvref_t<S>, base::StrView> &&
             !base::SameAs<base::remove_cvref_t<S>, std::string> && !base::is_pointer_v<base::remove_cvref_t<S>> &&
             !base::is_array_v<base::remove_cvref_t<S>> && base::ConvertibleTo<const S &, base::StrView>)
inline bool operator!=(const music::Json &left, const S &right) {
    return !(left == base::StrView(right));
}

template <class S>
    requires(!base::SameAs<base::remove_cvref_t<S>, music::Json> && !base::SameAs<base::remove_cvref_t<S>, base::StrView> &&
             !base::SameAs<base::remove_cvref_t<S>, std::string> && !base::is_pointer_v<base::remove_cvref_t<S>> &&
             !base::is_array_v<base::remove_cvref_t<S>> && base::ConvertibleTo<const S &, base::StrView>)
inline bool operator!=(const S &left, const music::Json &right) {
    return !(right == base::StrView(left));
}

template <base::Integral T>
bool operator==(const music::Json &left, T right) {
    return music::json_equal(left, music::Json(right));
}

template <base::Integral T>
bool operator==(T left, const music::Json &right) {
    return music::json_equal(music::Json(left), right);
}

template <base::Integral T>
bool operator!=(const music::Json &left, T right) {
    return !(left == right);
}

template <base::Integral T>
bool operator!=(T left, const music::Json &right) {
    return !(right == left);
}

} // namespace glz

namespace music {

// Repair emits one U+FFFD per maximal invalid subsequence.
bool valid_utf8(base::StrView text) noexcept;
base::String replace_invalid_utf8(base::StrView text);

// Non-throwing parse: the transport classifies errors from the result.
template <class J = Json>
base::Optional<J> parse_json(base::StrView text);

template <>
base::Optional<Json> parse_json<Json>(base::StrView text);

// Serialize with the wire UTF-8 rules; indent < 0 is compact, otherwise that
// many spaces per level.
std::string dump_json(const Json &value, int indent = -1);

} // namespace music
