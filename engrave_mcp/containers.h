#pragma once

#include <string>

#include <ankerl/unordered_dense.h>
#include <base/str_view.h>
#include <base/traits.h>
#include <gtl/btree.hpp>

namespace music {

template <class Key>
using Hash = ankerl::unordered_dense::hash<Key>;

// Transparent hash, equality, and ordering for std::string / std::string_view / base::StrView / non-null C-strings.
struct TransparentStringHash {
    using is_transparent = void;
    using is_avalanching = void;

    [[nodiscard]] base::usize operator()(base::StrView sv) const noexcept {
        return ankerl::unordered_dense::detail::hash_bytes(sv.data(), sv.size());
    }
};

struct TransparentStringEqual {
    using is_transparent = void;

    [[nodiscard]] constexpr bool operator()(base::StrView a, base::StrView b) const noexcept { return a == b; }
};

struct TransparentStringLess {
    using is_transparent = void;

    [[nodiscard]] constexpr bool operator()(base::StrView a, base::StrView b) const noexcept { return a < b; }
};

template <class Key>
struct KeyEqual {
    [[nodiscard]] constexpr bool operator()(const Key &a, const Key &b) const noexcept(noexcept(a == b)) { return a == b; }
};

template <class Key>
using DefaultHash = base::conditional_t<base::SameAs<Key, std::string>, TransparentStringHash, Hash<Key>>;

template <class Key>
using DefaultKeyEqual = base::conditional_t<base::SameAs<Key, std::string>, TransparentStringEqual, KeyEqual<Key>>;

template <class Key, class Value, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using HashMap = ankerl::unordered_dense::map<Key, Value, Hash, KeyEqual>;

template <class Key, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using HashSet = ankerl::unordered_dense::set<Key, Hash, KeyEqual>;

template <class Key, class Value, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using SegmentedHashMap = ankerl::unordered_dense::segmented_map<Key, Value, Hash, KeyEqual>;

template <class Key, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using SegmentedHashSet = ankerl::unordered_dense::segmented_set<Key, Hash, KeyEqual>;

template <class Key, class Value, class Compare = gtl::Less<Key>>
using BTreeMap = gtl::btree_map<Key, Value, Compare>;

template <class Key, class Compare = gtl::Less<Key>>
using BTreeSet = gtl::btree_set<Key, Compare>;

} // namespace music
