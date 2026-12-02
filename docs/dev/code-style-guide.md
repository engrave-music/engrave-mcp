# Code Style Guide

This is a concise code style guide shared by `engrave-mcp` and new/refactored code in `vendor/engrave`. Contributors and agents should follow these guidelines unless there is a compelling reason to deviate.

If not specified here, follow the style of modern refactored code nearby. Build, formatting, linting, and test commands live in [build.md](build.md) and [validation.md](validation.md), not in this guide.

## Naming

Enforced by [.clang-tidy](../../.clang-tidy) (root `.clang-tidy` also enforces `modernize-use-nullptr` and `readability-braces-around-statements` with `ShortStatementLines: 1`):

- Types (`struct`, `enum`, `union`): `CamelCase`.
- Functions, methods, parameters, variables, and struct fields: `lower_case` (no `m_` prefix; avoid trailing `_` on public/plain data fields, while trailing `_` is permitted for private implementation fields per `.clang-tidy`).
- Enum constants: `UPPER_CASE`.
- Short uppercase template parameters or domain acronyms (`T`, `ID`) are fine.

## Basic Types

Prefer concise fixed-width and pointer-sized aliases from `<base/types.h>` (pulled into `namespace music` via `using namespace base::types;` in `"types.h"`):

```cpp
using namespace base::types; // i8..i64, u8..u64, isize, usize, iptr, uptr, f32, f64
```

Use `engrave-music/base` (`@base`, `<base/...>`) across headers and implementations to avoid pulling heavy `libc++` headers (`<cstdint>`, `<array>`, `<string_view>`, `<utility>`, `<type_traits>`, `<concepts>`, `<functional>`, `<algorithm>`, `<span>`, `<optional>`, `<expected>`, `<vector>`, `<string>`, `<memory>`, `<charconv>`, `<format>`, `<thread>`, `<mutex>`, `<condition_variable>`, `<chrono>`):

- Views & sum types: `npos`-free `base::StrView` (search methods return `base::Optional<usize>`, plus `contains`/`starts_with`/`ends_with`), `base::Span`, `base::Array`, `base::Optional` (including reference specialization `base::Optional<T &>` and niche-optimized `base::Optional<base::Box<T>>` / `base::Optional<base::FnRef<Sig>>`; `Optional<bool>` requires `.has_value()` rather than boolean conversion), `base::Expected` (including `base::Expected<T &, E>`; non-void `Expected` is not default-constructible, and `Expected<bool, E>` requires `.is_ok()`/`.is_err()`), non-null `base::FnRef`, `base::Pair`, `base::Defer`.
- Owned containers & pointers: `base::Vec<T>` (1.5× growth, `realloc`/`memmove` fast paths via `base::TriviallyRelocatable<T>`, `Vec::filled(count, val)` for fill construction), `base::SmallVec<T, N>` (non-self-referential inline storage, `SmallVec::filled(count, val)`), `npos`-free `base::String` (24-byte non-self-referential SSO; `String::repeated(ch, count)` / `append_repeated` / `assign_repeated`), and non-null deep-`const` `base::Box<T>` (use 8-byte niche `base::Optional<base::Box<T>>` for nullable ownership, and `base::move(box).into_raw()` to detach raw pointers), all backed by the centralized link-time allocator seam (`<base/alloc.h>`).
- Formatting, numeric conversion & concurrency: `base::format` / `base::format_to` / `base::StrBuf` (`consteval` format-spec-vs-type checked `<base/fmt.h>`), `base::from_chars` / `base::from_chars_prefix` / `base::to_chars` / `base::append_chars` (`<base/charconv.h>`), data-owning `base::Mutex<T>` (and lock-only `base::Mutex<void>`) with `base::MutexGuard<T>`, predicate-required `base::CondVar`, `base::OnceFlag`/`base::call_once`, auto-joining `base::Thread` (with built-in `base::StopSource`/`base::StopToken` and explicit `base::Thread::spawn_detached`), and `base::Duration`/`base::TimePoint`/`base::SteadyClock` alongside wall-clock `base::SystemTime`/`base::SystemClock`.
- Public `<engrave/...>` headers use `@base` (`base::String`, `base::StrView`, `base::Vec`, `base::Span`, `base::u8`, `base::Optional`, `base::Expected`, `base::Box`, `<engrave/fn.h>`, `<engrave/fs.h>`) with no JSON, third-party container, or engine-internal leaks.

## Structs and Data Layout

Always use `struct`, do not use `class` for custom types. This avoids `public:` boilerplate in struct definitions and inheritance lists.

- **Separate data from behavior**: Keep data as plain `struct` definitions with free functions or focused systems rather than monolithic stateful OOP hierarchies.
- **Owned value semantics**: Value types own their data. Do not add copy-on-write wrappers, reference-counted buffers, or `std::shared_ptr` ownership graphs where single ownership (`base::Box<T>`) or flat storage works. Avoid copies on hot paths by passing views (`base::StrView`, `base::Span`) or references.
- **Data-oriented layout, relocatability, and typed pools**: Prefer homogeneous contiguous typed pools (`base::Vec<T>`, `base::SmallVec<T, N>`, or `muse::SlabPool` when pointer stability is required) referenced by compact integer indices, spans, or tagged handles — over both pointer-chasing node graphs and heterogeneous polymorphic arrays (`std::vector<std::variant<...>>` or `std::vector<dyn::Box<...>>`). Plain Rule-of-Zero aggregates automatically propagate `base::TriviallyRelocatable<T>` from their fields; custom non-self-referential owning types can opt in safely via `using trivially_relocatable_self = MyType;` or specializing `base::IsTriviallyRelocatable<MyType>`.

## Polymorphism and Callables

Never introduce `virtual` functions, abstract base classes, or vtable hierarchies. Pick the mechanism that matches how the code varies and keep compile-time coupling bounded:

- **Typed pools + handles (default for domain entities)**: When the type set is small and known and objects live in collections, store each concrete type in its own pool and reference heterogeneous sequences via compact handles rather than storing type-erased objects.
- **Behavioral polymorphism via `dyn`**: Use `dyn::Box<Trait>` or `dyn::SmallBox<Trait, N>` from `<dyn/dyn.h>` only for open behavioral seams where the trait contract is stable and adding new implementations should keep consumers decoupled (such as `AudioEncoder` codecs or a move-once waiter like `OutputWaiter`). Do not store owning `dyn::Box` objects in heterogeneous data arrays, and isolate `<dyn/dyn.h>` to seam headers rather than pulling it into ubiquitous core headers.
- **Closed sum types via `std::variant`**: Use `std::variant` only for genuine sum-type payloads where the set of alternatives is small and closed and callers mainly add new operations (such as wire DTOs, command/AST nodes, or small cold metadata unions). Avoid `std::vector<std::variant<...>>` for hot-path or large domain stores, and avoid pulling wide variants into widely included headers because every consumer inherits all alternative definitions.
- **Single-signature callables**:
  - **Non-storing inline callbacks**: When a callback does not cross a compilation boundary and is not stored, prefer a template parameter (`template <class Fn>`).
  - **Non-owning synchronous callbacks**: Use non-null `music::FnRef<Sig>` (`"types.h"` in the host) or `muse::FnRef<Sig>` (`"global/fn.h"` in the engine) for required callbacks, and 16-byte niche-optimized `base::Optional<FnRef<Sig>>` for optional callbacks — trivially copyable views with zero heap allocation and no `<dyn/dyn.h>` include.
  - **Owning stored callbacks**: Use `base::UniqueFn<Sig>` (`<base/unique_fn.h>`, also aliased as `music::UniqueFn<Sig>` in `"unique_fn.h"` and `muse::UniqueFn<Sig>` in `"global/unique_fn.h"`) instead of `std::function` — self-contained with 32-byte SBO and no `<dyn/dyn.h>` include. Public `<engrave/...>` headers rely only on `@base` (including `<engrave/fn.h>`), `<engrave/fs.h>` (with Windows UTF-16 helpers isolated in `<engrave/fs_win32.h>`), and minimal standard vocabulary (`std::variant`, `std::tuple`, `std::error_code`) — never `std::function`, `<filesystem>`, JSON, or third-party container headers.

## Containers and JSON

- **No node-based associative containers**: Do not use `std::map`, `std::unordered_map`, `std::set`, `std::unordered_set`, `std::multimap`, or `std::multiset`. Use the thin internal vocabulary headers instead of including third-party container headers directly:
  - `music::HashMap`, `music::HashSet`, `music::SegmentedHashMap`, `music::SegmentedHashSet`, and `music::Hash` (`"containers.h"` in the host) and `muse::HashMap`, `muse::HashSet`, `muse::SegmentedHashMap`, `muse::SegmentedHashSet`, and `muse::Hash` (`"global/hashmap.h"` in the engine, backed by `ankerl::unordered_dense`) for lookup-only data (`base::String` and `std::string` keys support transparent `base::StrView` lookup; use `Segmented*` when references or pointers must survive insertion).
  - `muse::BTreeMap`, `muse::BTreeSet`, `muse::BTreeMultiMap`, `muse::BTreeMultiSet` (`"global/btree.h"` in `vendor/engrave`, backed by `gtl::btree_*`) for large or dynamically mutated ordered containers (`BTreeMap` provides aliasing-safe `insert_or_assign`).
  - `muse::FlatMap` (`"global/flatmap.h"`, backed uniformly by `base::Vec`) and `muse::FlatSet` (`"global/flatset.h"`, backed by `amc::FlatSet`) for small or monotonically built ordered data in `vendor/engrave`.
  - `muse::SlabPool` (`"global/slab_pool.h"` in `vendor/engrave`, backed by `base::Vec<base::Box<Chunk>>`) for pointer-stable homogeneous typed pools indexed by compact `uint32_t` slots with re-entrant `detach`/`finish_destroy` teardown and ASan slot poisoning.
- **JSON via `<base/json.h>` and `<base/json_reflect.h>`**: Prefer reflected structs (`base::from_json` / `base::to_json`, `JsonMeta`, `JsonEnum`, `JsonCodec`) for typed wire and schema models (such as MNX and MCP tool payloads) — using `JsonNullPolicy::Reject` (or per-field `json_reject_null`) with plain `base::Optional<T>` when omitted keys are optional but JSON `null` is rejected, reserving `base::JsonNullable<T>` for tri-state or explicitly nullable fields inside a `JsonNullPolicy::Reject` struct (such as `AudioTrackWire::soundfont`). Use total `base::JsonRef` (`try_*`, `try_int<T>`, `*_or`, `elements()`, `members()`) for dynamic or lenient DOM access, and streaming `base::JsonReader` / `base::JsonWriter` (including zero-copy `JsonReader::{read_string_view, next_object_key_view, next_object_key_view_with_offset}` to avoid string copies on unescaped tokens) for selective partial reads or budget-checked streaming output. Public `<engrave/...>` headers must not expose any JSON or reflection header.
- **No Boost**: Do not introduce Boost dependencies.

## Headers

Use `#pragma once` (never `#ifndef` include guards). Group includes in the following order, separated by blank lines (matching [.clang-format](../../.clang-format)):

```cpp
// 1. Interface header of the current .cpp file
#include "host_api.h"

// 2. Standard library headers
#include <algorithm>
#include <random>
#include <string_view>
#include <vector>

// 3. Third-party headers (including <engrave/...> in host code)
#include <engrave/engrave.h>
#include <engrave/fs.h>
#include <dyn/dyn.h>

// 4. Project headers
#include "containers.h"
#include "schema_defs.h"
```

Host code in `engrave_mcp/` must include only public engine headers under `<engrave/...>`, never internal engine headers.

## Unused Values, Assertions, and Error Handling

- **Unused values**: Mark intentionally unused parameters/variables with `[[maybe_unused]]`. Discard `[[nodiscard]]` return values explicitly with `base::ignore = expr;` (or `std::ignore = expr;` when `<tuple>` is already included), never `(void)` casts.
- **Assertions and panic**: Use `<cassert>` `assert(...)` for internal preconditions checked in debug builds, `std::unreachable()` for impossible branches, and small local `check(condition, message)` / `panic(message)` helpers for invariants that must stay checked in release builds.
- **Error handling**: Distinguish the 3 kinds of failures by asking who can act on the failure:
  - **Expected failures** (invalid arguments, malformed score/JSON input, unknown IDs, resource limits): the immediate caller acts on it — return `base::Expected` (`Result<T>`), never throw.
  - **Rare failures** (unexpected OS/protocol failures or internal store limits whose only sensible handler is a distant recovery boundary): throw a runtime exception.
  - **Fatal failures** (broken transport stdout, watchdog expiry, owner-thread or global-invariant corruption): no caller can recover — terminate or panic.

## Redundancy and Comments

- **No redundant or dead paths**: Every branch must be reachable. When replacing an old path, migrate all callers and delete the old path in the same change.
- **Comments**: Default to self-explanatory names and zero tautological comments. Add a comment only to explain a non-obvious _why_, an un-enforced invariant, or an external platform/library quirk. Do not add section-banner comments or comments that narrate git history.

## Python Test Boundaries

- Shared test helpers live only in the `engrave_mcp_testing` package (`engrave_testing` in the engine fork); executable scripts under `tests/integration/` never import other `test_*` scripts.

## Concurrency in Tests

Tests for concurrent code must be deterministic and coordinate via observable state transitions (events, barriers, condition variables, atomics, futures), never `sleep` or wall-clock timing assumptions.

## Commit Messages

Format commit headlines as `<type>(<scope>): <subject>` (omitting type or scope when not applicable), with an optional bulleted body separated by a blank line:

```text
feat(export): add svg vector rendering support

- Adds svg export option to score_export handler using Cairo SVG surface.
- Verifies output against configured export byte quotas before staging.
- Enforces atomic file rename and durable publication at destination.
```

## Upstream Engine Code (`vendor/engrave`)

Legacy MuseScore code under `vendor/engrave/src/` and `vendor/engrave/muse/` still contains inherited classes and virtual hierarchies until refactored, not because it is off-limits. Structural, ownership, and data-oriented cleanup of legacy engine subsystems is encouraged as long as observable behavior is preserved and verified against the engine gate (`tests/engine_gate.py`) and playback identity harness (`test_playback_dod.py`); newly written or refactored engine code follows [vendor/engrave/docs/code-style-guide.md](../../vendor/engrave/docs/code-style-guide.md).
