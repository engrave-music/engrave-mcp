#pragma once

#include <ankerl/unordered_dense.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/traits.h>

namespace music {

template <class Key>
using Hash = ankerl::unordered_dense::hash<Key>;

// Transparent hash and equality for loia::String / loia::StrView / non-null C-string keys.
struct TransparentStringHash {
    using is_transparent = void;
    using is_avalanching = void;

    [[nodiscard]] loia::usize operator()(loia::StrView sv) const noexcept {
        return ankerl::unordered_dense::detail::hash_bytes(sv.size() ? sv.data() : "", sv.size());
    }
};

struct TransparentStringEqual {
    using is_transparent = void;

    [[nodiscard]] constexpr bool operator()(loia::StrView a, loia::StrView b) const noexcept { return a == b; }
};

template <class Key>
struct KeyEqual {
    [[nodiscard]] constexpr bool operator()(const Key &a, const Key &b) const noexcept(noexcept(a == b)) { return a == b; }
};

template <class Key>
inline constexpr bool is_string_key_v = loia::SameAs<Key, loia::String> || loia::SameAs<Key, loia::StrView>;

template <class Key>
using DefaultHash = loia::conditional_t<is_string_key_v<Key>, TransparentStringHash, Hash<Key>>;

template <class Key>
using DefaultKeyEqual = loia::conditional_t<is_string_key_v<Key>, TransparentStringEqual, KeyEqual<Key>>;

template <class Key, class Value, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using HashMap = ankerl::unordered_dense::map<Key, Value, Hash, KeyEqual>;

template <class Key, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using HashSet = ankerl::unordered_dense::set<Key, Hash, KeyEqual>;

template <class Key, class Value, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using SegmentedHashMap = ankerl::unordered_dense::segmented_map<Key, Value, Hash, KeyEqual>;

template <class Key, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using SegmentedHashSet = ankerl::unordered_dense::segmented_set<Key, Hash, KeyEqual>;

} // namespace music
