# Code Style Guide

This is a concise code style guide shared by `engrave-mcp` and `vendor/engrave`. Contributors and agents should follow these guidelines across the entire codebase unless there is a compelling reason to deviate.

If not specified here, follow the style of clean `@loia`/data-oriented code nearby (not inherited MuseScore patterns). Build, formatting, linting, and test commands live in [build.md](build.md) and [validation.md](validation.md), not in this guide.

## Naming

Enforced by [.clang-tidy](../../.clang-tidy) (root `.clang-tidy` also enforces `modernize-use-nullptr` and `readability-braces-around-statements` with `ShortStatementLines: 1`):

- Types (`struct`, `enum`, `union`): `CamelCase`.
- Functions, methods, parameters, variables, and struct fields: `lower_case` (no `m_` prefix; avoid trailing `_` on public/plain data fields, while trailing `_` is permitted for private implementation fields per `.clang-tidy`).
- Enum constants: `UPPER_CASE`.
- Short uppercase template parameters or domain acronyms (`T`, `ID`) are fine.

## Basic Types

Prefer concise fixed-width and pointer-sized aliases from `<loia/types.h>` (pulled into `namespace music` via `using namespace loia::types;` in `"types.h"`):

```cpp
using namespace loia::types; // i8..i64, u8..u64, isize, usize, iptr, uptr, f32, f64
```

Use `engrave-music/loia` (`@loia`, `<loia/...>`) across headers and implementations to avoid pulling heavy `libc++` headers (`<cstdint>`, `<cstdio>`, `<array>`, `<string_view>`, `<utility>`, `<type_traits>`, `<concepts>`, `<functional>`, `<algorithm>`, `<span>`, `<optional>`, `<expected>`, `<variant>`, `<tuple>`, `<vector>`, `<deque>`, `<string>`, `<memory>`, `<atomic>`, `<random>`, `<limits>`, `<charconv>`, `<format>`, `<system_error>`, `<thread>`, `<mutex>`, `<condition_variable>`, `<chrono>`):

- Views & sum types: `npos`-free `loia::StrView` (search methods return `loia::Optional<usize>`, plus `contains`/`starts_with`/`ends_with`), `loia::Span`, `loia::Array`, `loia::Optional` (including reference specialization `loia::Optional<T &>` and niche-optimized `loia::Optional<loia::Box<T>>` / `loia::Optional<loia::FnRef<Sig>>`; `Optional<bool>` requires `.has_value()` rather than boolean conversion), `loia::Expected` (including `loia::Expected<T &, E>`; non-void `Expected` is not default-constructible, and `Expected<bool, E>` requires `.is_ok()`/`.is_err()`), `loia::Variant`, `loia::Tuple`, non-null `loia::FnRef`, `loia::Pair`, `loia::Defer`.
- Owned containers & pointers: `loia::Vec<T>` (1.5× growth, `realloc`/`memmove` fast paths via `loia::TriviallyRelocatable<T>`, `Vec::filled(count, val)` for fill construction), `loia::SmallVec<T, N>` (non-self-referential inline storage, `SmallVec::filled(count, val)`), `loia::Ring<T>` (circular deque), `npos`-free `loia::String` (24-byte non-self-referential SSO; `String::repeated(ch, count)` / `append_repeated` / `assign_repeated`), non-null deep-`const` `loia::Box<T>` (use 8-byte niche `loia::Optional<loia::Box<T>>` for nullable ownership, and `loia::move(box).into_raw()` to detach raw pointers), and `loia::Arc<T>`/`loia::Weak<T>`, all backed by the centralized link-time allocator seam (`<loia/alloc.h>`).
- Formatting, numeric conversion & concurrency: `loia::format` / `loia::format_to` / `loia::StrBuf` (`consteval` format-spec-vs-type checked `<loia/fmt.h>`), `loia::from_chars` / `loia::from_chars_prefix` / `loia::to_chars` / `loia::append_chars` (`<loia/charconv.h>`), `loia::Atomic<T>`, data-owning `loia::Mutex<T>` (and lock-only `loia::Mutex<void>`) with `loia::MutexGuard<T>`, predicate-required `loia::CondVar`, `loia::OnceFlag`/`loia::call_once`, auto-joining `loia::Thread` (with built-in `loia::StopSource`/`loia::StopToken` and explicit `loia::Thread::spawn_detached`), and `loia::Duration`/`loia::TimePoint`/`loia::SteadyClock` alongside wall-clock `loia::SystemTime`/`loia::SystemClock`.
- OS, filesystem, path, env & I/O: `<loia/path.h>`, `<loia/fs.h>`, `<loia/env.h>`, `<loia/io.h>`, and `<loia/io_error.h>` (`loia::IoError`, `loia::IoErrorCode`, `loia::IoResult`) — UTF-8 everywhere, with Win32 UTF-16 `loia::fs::WideString` helpers isolated inside `<loia/fs.h>` without `<string>`. Prefer `loia::env::get`/`has`/`exe_path` over `std::getenv` and `loia::print`/`println`/`eprint`/`eprintln`/`loia::io::write_stdout`/`write_stderr` over `<cstdio>`.
- **UTF-8 everywhere**: Use UTF-8 `loia::String`, `loia::StrView`, and `muse::text_ops` across host and engine internals (legacy `muse::String`, `ByteArray`, `AsciiStringView`, `StringList`, `muse::Char`, `UtfCodec`, and `textscan.h` are retired); never add `std::string` or `std::u16string` usage. External UTF-16 belongs strictly at Win32 OS boundaries (already isolated in `<loia/fs.h>`) and XML/legacy-importer ingress decoding.
- Public `<engrave/...>` headers use `@loia` (`loia::String`, `loia::StrView`, `loia::Vec`, `loia::Span`, `loia::u8`, `loia::Optional`, `loia::Expected`, `loia::Variant`, `loia::Tuple`, `loia::Box`, `<engrave/fn.h>`, `<engrave/fs.h>`) with no JSON, third-party container, or engine-internal leaks.

### `loia` Contracts

Code in `engrave_mcp/` and `vendor/engrave` using `@loia` types, containers, or algorithms must follow `loia`'s compile-time value and callable contracts (see `docs/contracts.md` in `engrave-music/loia`):

- **Nothrow destructors & moves**: Stored types must have `noexcept` destructors and `noexcept` move operations (`NothrowMoveOrImmovable` / `NothrowRelocatable`). When declaring a copy constructor or copy assignment operator, explicitly `= default` (or mark `noexcept`) the move constructor and move assignment so implicit moves are not suppressed.
- **Nothrow comparisons, comparators, hashers, and equality**: All `==`/`<` operators on elements or keys, custom `Compare`/`Hash`/`KeyEqual` functors (including transparent overloads), function-pointer comparators (`bool (*)(K, K) noexcept`), and comparator/equality lambdas passed to `loia::sort`, `loia::stable_sort`, `loia::lower_bound`, `loia::upper_bound`, `loia::equal`, `loia::unique`, `BTree*`, `Flat*`, or `Hash*` must be `noexcept`:

```cpp
loia::sort(items.begin(), items.end(), [](const Item &a, const Item &b) noexcept {
    return a.id < b.id;
});
```

Unary predicates (`find_if`, `erase_if`, `retain`, etc.), visitors, monadic callbacks, constructors, and copies may still throw. Where a comparison itself must throw (e.g., cooperative write-budget polling), use an explicit loop or local helper instead of `loia::equal`/`loia::sort`.

- **Recursive types**: Spell `noexcept` explicitly on defaulted comparison operators (`bool operator==(const Node &) const noexcept = default;`) so `= default` does not probe incomplete self-referential constraints.
- **Explicit-category `operator<=>`**: `loia` types provide `==`, `!=`, `<`, `<=`, `>`, `>=` and intentionally omit `operator<=>` / `<compare>`. Never write `auto operator<=>(...) = default;` on structs holding `loia::` members; specify the ordering category and `noexcept` explicitly:

```cpp
friend bool operator==(const Key &, const Key &) noexcept = default;
friend std::strong_ordering operator<=>(const Key &, const Key &) noexcept = default;
```

- **Composite associative keys**: Prefer `loia::Pair<A, B>` (or a struct with `noexcept` comparisons) over `std::pair<A, B>` as keys in `BTree*`/`Flat*`/`Hash*` containers.

## Structs and Data Layout

Always use `struct`, do not use `class` for custom types. This avoids `public:` boilerplate in struct definitions and inheritance lists.

- **Separate data from behavior**: Keep data as plain `struct` definitions with free functions or focused systems rather than monolithic stateful OOP hierarchies.
- **Owned value semantics**: Value types own their data. Do not add copy-on-write wrappers, reference-counted buffers, or `std::shared_ptr` ownership graphs where single ownership (`loia::Box<T>`) or flat storage works. Avoid copies on hot paths by passing views (`loia::StrView`, `loia::Span`) or references.
- **Data-oriented layout, relocatability, and typed pools**: Prefer homogeneous contiguous typed pools (`loia::Vec<T>`, `loia::SmallVec<T, N>`, or `muse::SlabPool` when pointer stability is required) referenced by compact integer indices, spans, or tagged handles — over both pointer-chasing node graphs and heterogeneous polymorphic arrays (`loia::Vec<loia::Variant<...>>` or `loia::Vec<loia::Box<loia::Dyn<...>>>`). Plain Rule-of-Zero aggregates automatically propagate `loia::TriviallyRelocatable<T>` from their fields; custom non-self-referential owning types can opt in safely via `using trivially_relocatable_self = MyType;` or specializing `loia::IsTriviallyRelocatable<MyType>`.

## Polymorphism and Callables

Never introduce `virtual` functions, abstract base classes, or vtable hierarchies. Pick the mechanism that matches how the code varies and keep compile-time coupling bounded:

- **Typed pools + handles (default for domain entities)**: When the type set is small and known and objects live in collections, store each concrete type in its own pool and reference heterogeneous sequences via compact handles rather than storing type-erased objects.
- **Behavioral polymorphism via `<loia/dyn.h>`**: Use macro-free fat-pointer traits (`loia::DynRef<[const] Trait>`, `loia::Box<loia::Dyn<Trait>>`, and their 16-byte niche `loia::Optional<...>` specializations) only for open behavioral seams where the trait contract is stable and adding new implementations should keep consumers decoupled (such as `AudioEncoder` codecs). Do not store owning `loia::Box<loia::Dyn<...>>` objects in heterogeneous data arrays, and isolate `<loia/dyn.h>` to seam headers rather than pulling it into ubiquitous core headers.
- **Closed sum types via `loia::Variant`**: Use `loia::Variant` only for genuine sum-type payloads where the set of alternatives is small and closed and callers mainly add new operations (such as wire DTOs, command/AST nodes, or small cold metadata unions). Avoid `loia::Vec<loia::Variant<...>>` for hot-path or large domain stores, and avoid pulling wide variants into widely included headers because every consumer inherits all alternative definitions.
- **Single-signature callables**:
  - **Non-storing inline callbacks**: When a callback does not cross a compilation boundary and is not stored, prefer a template parameter (`template <class Fn>`).
  - **Non-owning synchronous callbacks**: Use non-null `music::FnRef<Sig>` (`"types.h"` in the host) or `loia::FnRef<Sig>` (`<loia/fn.h>` in the engine) for required callbacks, and 16-byte niche-optimized `loia::Optional<FnRef<Sig>>` for optional callbacks — trivially copyable views with zero heap allocation.
  - **Owning stored callbacks**: Use `loia::UniqueFn<Sig, InlineBytes>` (`<loia/unique_fn.h>`, supporting `R(Args...) [const | &&] [noexcept]` with configurable inline SBO, e.g. `loia::UniqueFn<void() && noexcept, 32>` for move-once waiters; also aliased as `music::UniqueFn<Sig>` in `"unique_fn.h"` in the host, and used directly as `loia::UniqueFn` in the engine) instead of `std::function`. Public `<engrave/...>` headers rely only on `@loia` (including `<engrave/fn.h>` and `<engrave/fs.h>`, which re-exports `<loia/fs.h>`, `<loia/path.h>`, and `<loia/io_error.h>` with Windows UTF-16 `WideString` helpers under `#if defined(_WIN32)`) — never `std::function`, `<filesystem>`, `<system_error>`, JSON, or third-party container headers.

## Containers and JSON

- **No node-based associative containers**: Do not use `std::map`, `std::unordered_map`, `std::set`, `std::unordered_set`, `std::multimap`, or `std::multiset`. Use `@loia` containers directly (or the thin host aliases in `"containers.h"`, and internal `muse/framework/global/` headers only where noted):
  - `music::HashMap`, `music::HashSet`, `music::SegmentedHashMap`, `music::SegmentedHashSet`, and `music::Hash` (`"containers.h"` in the host) and `loia::HashMap`, `loia::HashSet`, `loia::SegmentedHashMap`, `loia::SegmentedHashSet`, and `loia::Hash` (`<loia/hash_map.h>`, `<loia/hash.h>` in the engine) for lookup-only data (`loia::String` keys support transparent `loia::StrView` lookup; engine maps also support `std::string` keys; use `Segmented*` when references or pointers must survive insertion).
  - `loia::BTreeMap`, `loia::BTreeSet`, `loia::BTreeMultiMap`, `loia::BTreeMultiSet` (`<loia/btree.h>`) for large or dynamically mutated ordered containers (`BTreeMap` provides aliasing-safe `insert_or_assign` and transparent lookup).
  - `muse::FlatMap` (`"global/flatmap.h"` in `vendor/engrave`, backed uniformly by `loia::Vec`) and `loia::FlatSet` (`<loia/flat_set.h>`) for small or monotonically built ordered data.
  - `muse::SlabPool` (`"global/slab_pool.h"` in `vendor/engrave`, backed by `loia::Vec<loia::Box<Chunk>>`) for pointer-stable homogeneous typed pools indexed by compact `uint32_t` slots with re-entrant `detach`/`finish_destroy` teardown and ASan slot poisoning.
- **JSON via `<loia/json.h>` and `<loia/json_reflect.h>`**: Prefer reflected structs (`loia::from_json` / `loia::to_json`, `JsonMeta`, `JsonEnum`, `JsonCodec`) for typed wire and schema models (such as MNX and MCP tool payloads) — using `JsonNullPolicy::Reject` (or per-field `json_reject_null`) with plain `loia::Optional<T>` when omitted keys are optional but JSON `null` is rejected, reserving `loia::JsonNullable<T>` for tri-state or explicitly nullable fields inside a `JsonNullPolicy::Reject` struct (such as `AudioTrackWire::soundfont`). Use total `loia::JsonRef` (`try_*`, `try_int<T>`, `*_or`, `elements()`, `members()`) for dynamic or lenient DOM access, and streaming `loia::JsonReader` / `loia::JsonWriter` (including zero-copy `JsonReader::{read_string_view, next_object_key_view, next_object_key_view_with_offset}` to avoid string copies on unescaped tokens) for selective partial reads or budget-checked streaming output. Public `<engrave/...>` headers must not expose any JSON or reflection header.
- **No Boost**: Do not introduce Boost dependencies.

## Headers

Use `#pragma once` (never `#ifndef` include guards). Group includes in the following order, separated by blank lines (matching [.clang-format](../../.clang-format)):

```cpp
// 1. Interface header of the current .cpp file
#include "host_api.h"

// 2. Standard library headers
#include <cassert>

// 3. Third-party headers (including <engrave/...> in host code)
#include <engrave/engrave.h>
#include <engrave/fs.h>
#include <loia/algo.h>
#include <loia/dyn.h>
#include <loia/rng.h>
#include <loia/str_view.h>
#include <loia/variant.h>
#include <loia/vec.h>

// 4. Project headers
#include "containers.h"
#include "schema_defs.h"
```

Host code in `engrave_mcp/` must include only public engine headers under `<engrave/...>`, never internal engine headers.

## Unused Values, Assertions, and Error Handling

- **Unused values**: Mark intentionally unused parameters/variables with `[[maybe_unused]]`. Discard `[[nodiscard]]` return values explicitly with `loia::ignore = expr;`, never `(void)` casts.
- **Assertions and panic**: Use `<cassert>` `assert(...)` for internal preconditions checked in debug builds, `loia::unreachable()` (`<loia/utility.h>`) for impossible branches, and small local `check(condition, message)` / `panic(message)` helpers for invariants that must stay checked in release builds.
- **Error handling**: Distinguish the 3 kinds of failures by asking who can act on the failure:
  - **Expected failures** (invalid arguments, malformed score/JSON input, unknown IDs, resource limits, and OS/filesystem/publication failures on caller-supplied paths or runtime caches): the immediate caller acts on it — return `loia::Expected` (`Result<T>` / `loia::IoResult<T>`), never throw.
  - **Rare failures** (`@asio` coroutine cancellation, unmigrated deep engine internals, or store limits where no result channel exists and only a distant recovery boundary can handle the failure): throw a runtime exception.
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

## Legacy Code Modernization (`vendor/engrave` — One Engine)

`engrave/`, `src/`, and `muse/` in `vendor/engrave` are one owned codebase with zero upstream MuseScore cherry-pickability constraint. Inherited MuseScore pointer-chasing DOM classes still exist in `src/` and `muse/` only as technical debt awaiting cleanup — never treat them as an off-limits "old engine" layer to wrap around.

- Fix, replace, or delete legacy code directly in place instead of adding adapter layers in `engrave/`.
- Strip desktop/UI/interactive leftovers (`UndoStack`/`UndoCommand`, cursor/selection/palette, accessibility, messageboxes, UI-only properties, single-implementation DI interfaces, dead compat paths).
- Dissolve remaining `muse/framework/global` shims into `@loia` and keep production code on direct UTF-8 `@loia` + `muse::text_ops`. All 6 phases of the One-Engine Modernization Roadmap are complete (legacy `muse::String`, `ByteArray`, `AsciiStringView`, `StringList`, all prod `std::` containers, prod `std::unique_ptr`/`std::shared_ptr`/`std::weak_ptr`, `EngravingObject`/`EngravingItem` virtual hierarchies, 38 layout-owned artifact DOM classes, and `EditDeltaLog`/`RollbackSnapshot`/`MscMemoryArchive` are retired: `!__is_polymorphic(EngravingObject)` at 48 B, `EngravingItem` at 136 B, `Segment` at 360 B, `ItemLayoutData` <= 144 B, `SourceHandle` at 16 B, `DomId` at 8 B, static `ElementType` dispatch tables + pool-aware C++20 destroying `operator delete`, value structs on owner `LayoutData`, 48 B tagged `ShapeElement`, `PaintSortEntry` pipeline, `RetireScope`/`shape_borrowers_` deleted, 105 concrete DOM types remaining; dense score backbone complete: value `Measure::mstaves_`, dense `MeasureBaseList` + 4 B `ticks_`, dense `SegmentList` + `SegmentKey`, compact bitmask + `SmallVec` `Segment::elist_` + lazy `pre_appended_items_`; typed generational DOM pools/handles complete: all 105 concrete DOM types in `TypedDomPool<T>` via `DomPoolStore` + `LayoutDomPool`, `EIDRegister` & `LinkGroupPool` unified on 8 B `DomId`, 0 raw stored authored DOM pointers across all 105 concrete DOM classes; Phase 6E engine-level `ScoreCheckpoint` shallow pool snapshot rollback complete with COW `meta_tags_`/`automation_data_`).
- **Tiered parity**: Pure structural/container/ownership refactors must keep all golden artifacts identical (`tests/engine_gate.py` and `test_playback_dod.py`); intentional trims, simplifications, or bugfixes may update goldens when musical fidelity, audio quality, and MuseScore 4.6–5.0 interop are verified and justified. See [vendor/engrave/docs/code-style-guide.md](../../vendor/engrave/docs/code-style-guide.md) and [vendor/engrave/AGENTS.md](../../vendor/engrave/AGENTS.md).
