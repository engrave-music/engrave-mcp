#pragma once

#include <loia/hash.h>
#include <loia/hash_map.h>

namespace music {

template <class Key>
using Hash = loia::Hash<Key>;

using TransparentStringHash = loia::TransparentStrHash;
using TransparentStringEqual = loia::TransparentStrEqual;

template <class Key>
using DefaultHash = loia::DefaultHash<Key>;

template <class Key>
using DefaultKeyEqual = loia::DefaultEqual<Key>;

template <class Key, class Value, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using HashMap = loia::HashMap<Key, Value, Hash, KeyEqual>;

template <class Key, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using HashSet = loia::HashSet<Key, Hash, KeyEqual>;

template <class Key, class Value, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using SegmentedHashMap = loia::SegmentedHashMap<Key, Value, Hash, KeyEqual>;

template <class Key, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using SegmentedHashSet = loia::SegmentedHashSet<Key, Hash, KeyEqual>;

} // namespace music
