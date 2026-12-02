#include "registry.h"

#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

#include <engrave/fn.h>
#include <gtest/gtest.h>
#include <loia/array.h>
#include <loia/box.h>
#include <loia/fmt.h>
#include <loia/json_reflect.h>
#include <loia/optional.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/traits.h>
#include <loia/utility.h>

#include "arguments.h"
#include "containers.h"
#include "schema_defs.h"
#include "tool_result.h"
#include "types.h"
#include "unique_fn.h"

namespace {
using namespace music::api;

template <loia::usize I>
Json mock_handler(void *, const Json &) {
    return I;
}

template <loia::usize... I>
constexpr HandlerTable handlers(loia::IndexSeq<I...>) {
    return {&mock_handler<I>...};
}

TEST(Registry, SyntheticPublicationBoundary) {
    // Synthetic artifact lists cross the real 16 MiB budget without
    // rendering thousands of pages or relying on host path-length limits.
    constexpr loia::usize limit = 16u * 1024u * 1024u;
    Json payload = music::json_obj(
        {{"ok", true}, {"source_revision", "1"}, {"artifacts", music::make_array()}, {"export_warnings", music::make_array()}});
    const loia::String path = "/" + loia::String::repeated('"', 3000) + "/page.svg";
    const Json artifact = music::json_obj({{"mime", "image/svg+xml"}, {"path", path}, {"size", "1"}});
    auto report = [&](int count) {
        music::JsonArray artifacts;
        artifacts.reserve(static_cast<loia::usize>(count));
        for (int page = 0; page < count; ++page) artifacts.push_back(artifact);
        music::json_set(payload, "artifacts", Json(loia::move(artifacts)));
        return music::export_report_bound(payload);
    };
    int low = 0, high = 4096;
    ASSERT_GT(report(high), limit) << "synthetic list did not cross limit";
    while (high - low > 1) {
        const int middle = (low + high) / 2;
        if (report(middle) <= limit) {
            low = middle;
        } else {
            high = middle;
        }
    }
    const auto over = report(high), under = report(low);
    EXPECT_LE(under, limit);
    EXPECT_GT(over, limit);
    const loia::String id = loia::String::repeated('x', transport_request_limit - 256);
    Json legacy_response = music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", music::make_tool_result(payload)}});
    EXPECT_LE(music::dump_json(legacy_response).size() + 1, limit);
    Json modern_response = legacy_response;
    music::add_modern_result_fields(music::json_at(modern_response, "result"));
    EXPECT_LE(music::dump_json(modern_response).size() + 1, limit);

    Json paths = music::make_array();
    for (const auto &entry : payload["artifacts"].elements()) music::json_push(paths, music::json_at(entry, "path"));
    Json fallback_result =
        music::make_tool_result(music::json_obj({{"ok", false},
                                                 {"error", music::json_obj({{"code", "EngineFailure"},
                                                                            {"message", "Completed export wrapper failed"},
                                                                            {"published_artifacts", loia::move(paths)}})}}));
    music::add_modern_result_fields(fallback_result);
    Json fallback_response = music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(fallback_result)}});
    EXPECT_LE(music::dump_json(fallback_response).size() + 1, limit);

    const Json small = music::json_obj(
        {{"ok", true}, {"source_revision", "1"}, {"artifacts", music::json_array({artifact})}, {"export_warnings", music::make_array()}});
    Json small_result = music::make_tool_result(small);
    music::add_modern_result_fields(small_result);
    Json small_response = music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(small_result)}});
    EXPECT_LE(music::dump_json(small_response).size() + 1, music::export_report_bound(small));
}

TEST(Registry, MusicSummaryAndTypedEvents) {
    Json bar = music::json_obj({{"measure", 1}, {"duration", "3/4"}});
    const Json payload =
        music::json_obj({{"ok", true}, {"revision", "2"}, {"summary", "Bar 1  s1v1 Eb4:3/4"}, {"measures", music::json_array({bar})}});
    auto result = music::make_tool_result(payload);
    EXPECT_EQ(music::json_sv(result["content"][0]["text"]), "Bar 1  s1v1 Eb4:3/4");
    EXPECT_EQ(music::json_as<Json>(result["structuredContent"]["measures"][0]), bar);
    EXPECT_FALSE(result["structuredContent"].contains("summary"));
    const Json large = music::json_obj({{"ok", true}, {"types", music::json_array(loia::String::repeated('x', 300u * 1024u))}});
    const auto large_structured = music::make_tool_result(large);
    EXPECT_LT(music::json_sv(large_structured["content"][0]["text"]).size(), 1024u);
    EXPECT_EQ(music::json_at(large_structured, "structuredContent"), large);
}

TEST(Registry, DslSchemaDescribesItsEntryGrammar) {
    const auto tools = declared_tools();
    for (const auto &tool : tools.elements()) {
        if (music::json_at(tool, "name") != "score_write_phrase") continue;
        EXPECT_TRUE(music::json_as<bool>(music::json_at(music::json_at(tool, "annotations"), "destructiveHint")));
        const auto &lane =
            music::json_at(music::json_at(music::json_at(music::json_at(tool, "inputSchema"), "properties"), "lanes"), "items");
        EXPECT_EQ(music::json_at(lane, "required"), music::json_array({"measure", "content"}));
        EXPECT_FALSE(music::json_at(lane, "properties").contains("events"));
        const auto &content = music::json_at(music::json_at(lane, "properties"), "content");
        EXPECT_EQ(music::json_at(content, "maxLength"), 65536);
        const auto description = music::json_sv(music::json_at(content, "description"));
        for (auto token : {"Eb4", "F#5", "C###4", "d36", "[C4~ E4]", ":h..", ":3/8", "3:2(A4:e G4:e F4:e)", "|", "acciac(D5)", "appog(E5)",
                           "grace4(F5)", "grace16(G5)", "grace32(A5)", "after8(D5)", "after16(E5)", "after32(F5)"}) {
            EXPECT_TRUE(description.contains(token)) << token;
        }
        return;
    }
    ADD_FAILURE() << "DSL phrase tool missing";
}

TEST(Registry, InvalidUtf8Replacement) {
    const loia::String invalid = loia::String("bad") + "\xFF" + "\xFE" + "tail";
    const loia::String replaced = music::replace_invalid_utf8(invalid);
    EXPECT_EQ(replaced, loia::String("bad") + "\xEF\xBF\xBD\xEF\xBF\xBD" + "tail");
    EXPECT_EQ(music::replace_invalid_utf8("x\xE2\x82"), "x\xEF\xBF\xBD");
    EXPECT_EQ(music::replace_invalid_utf8("caf\xC3\xA9"), "caf\xC3\xA9");
    EXPECT_FALSE(music::valid_utf8(invalid));
    EXPECT_TRUE(music::valid_utf8(replaced));

    const music::Json payload = music::json_obj({{"ok", true}, {"text", invalid}});
    const auto text = music::dump_json(payload);
    EXPECT_TRUE(music::valid_utf8(text));
    const auto parsed = music::parse_json(text);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(music::json_string(music::json_at(*parsed, "text")), replaced);
    const auto wrapped = music::dump_json(music::make_tool_result(payload));
    EXPECT_TRUE(music::valid_utf8(wrapped));

    const loia::String bad_key = loia::String("k") + "\x80" + "y";
    const loia::String fixed_key = music::replace_invalid_utf8(bad_key);
    EXPECT_EQ(fixed_key, loia::String("k") + "\xEF\xBF\xBD" + "y");
    const loia::String truncated_val = "x\xE2\x82";
    const loia::String fixed_val = music::replace_invalid_utf8(truncated_val);
    const loia::String inner_bad = loia::String("inner_") + "\xF0\x90\x80";
    const loia::String inner_fixed = loia::String("inner_") + "\xEF\xBF\xBD";

    const music::Json nested_invalid =
        music::json_obj({{bad_key, invalid},
                         {"nested_array", music::json_array({
                                              "caf\xC3\xA9",
                                              truncated_val,
                                              music::json_obj({{inner_bad, music::json_array({invalid, 42, true, nullptr})}}),
                                          })},
                         {"valid_subtree", music::json_obj({{"clef", "G"}, {"glyph", "\xF0\x9F\x8E\xBC"}})}});
    const music::Json expected_repaired =
        music::json_obj({{fixed_key, replaced},
                         {"nested_array", music::json_array({
                                              "caf\xC3\xA9",
                                              fixed_val,
                                              music::json_obj({{inner_fixed, music::json_array({replaced, 42, true, nullptr})}}),
                                          })},
                         {"valid_subtree", music::json_obj({{"clef", "G"}, {"glyph", "\xF0\x9F\x8E\xBC"}})}});
    for (int indent : {-1, 2}) {
        const auto repaired_dump = music::dump_json(nested_invalid, indent);
        EXPECT_TRUE(music::valid_utf8(repaired_dump));
        EXPECT_EQ(repaired_dump, music::dump_json(expected_repaired, indent));
        const auto reparsed = music::parse_json(repaired_dump);
        ASSERT_TRUE(reparsed.has_value());
        EXPECT_EQ(*reparsed, expected_repaired);
    }

    const music::Json valid_tree =
        music::json_obj({{"title", "caf\xC3\xA9 \xF0\x9F\x8E\xBC"},
                         {"items", music::json_array({1, false, nullptr, music::json_obj({{"key_\xC3\xBC", "val"}})})}});
    for (int indent : {-1, 0, 2}) {
        const auto dumped = music::dump_json(valid_tree, indent);
        EXPECT_TRUE(music::valid_utf8(dumped));
        const auto reparsed = music::parse_json(dumped);
        ASSERT_TRUE(reparsed.has_value());
        EXPECT_EQ(*reparsed, valid_tree);
    }
}

TEST(Registry, Handlers) {
    EXPECT_NO_THROW(validate_registry());
    auto bound = handlers(loia::MakeIndexSeq<static_cast<loia::usize>(HandlerId::COUNT)>{});
    EXPECT_NO_THROW(validate_handlers(bound));
    for (loia::usize i = 0; i < bound.size(); ++i) {
        auto missing = bound;
        missing[i] = nullptr;
        EXPECT_THROW(validate_handlers(missing), std::logic_error);
    }
    auto shared = bound;
    shared[1] = shared[0];
    EXPECT_NO_THROW(validate_handlers(shared)); // Different IDs may use the same callable.
    ASSERT_NE(find_tool("score_export"), nullptr);
    EXPECT_EQ(find_tool("runtime_job"), nullptr);
    EXPECT_EQ(find_tool("unknown"), nullptr);
    for (const auto &spec : registry()) {
        EXPECT_EQ(find_tool(spec.name), &spec);
    }
}

int add_two(int x) noexcept { return x + 2; }

TEST(Vocabulary, FnRefAndUniqueFn) {
    static_assert(sizeof(music::FnRef<int(int)>) == 2 * sizeof(void *));
    static_assert(sizeof(loia::Optional<music::FnRef<int(int)>>) == 2 * sizeof(void *));
    static_assert(loia::is_trivially_copyable_v<music::FnRef<int(int)>>);
    static_assert(loia::is_trivially_copyable_v<loia::Optional<music::FnRef<int(int)>>>);
    static_assert(!loia::is_default_constructible_v<music::FnRef<int(int)>>);
    static_assert(!loia::is_constructible_v<music::FnRef<int(int)>, loia::nullptr_t>);
    static_assert(!loia::is_assignable_v<music::FnRef<int(int)> &, decltype(&add_two)>);
    static_assert(!loia::is_constructible_v<music::FnRef<const int &(int)>, decltype(&add_two)>);
    static_assert(loia::is_constructible_v<music::FnRef<int(int)>, music::FnRef<int(int) const noexcept>>);
    static_assert(!loia::is_constructible_v<music::FnRef<int(int) const>, music::FnRef<int(int)>>);
    static_assert(!loia::is_constructible_v<music::UniqueFn<int(int)>, music::FnRef<int(int)>>);
    static_assert(!loia::is_constructible_v<music::UniqueFn<int(int) const>, music::FnRef<int(int)>>);
    static_assert(!loia::is_assignable_v<music::UniqueFn<int(int)> &, music::FnRef<int(int)>>);

    loia::Optional<music::FnRef<int(int)>> empty_ref;
    EXPECT_FALSE(empty_ref.has_value());

    music::FnRef<int(int) const noexcept> strict_ref(add_two);
    music::FnRef<int(int)> widened_ref(strict_ref);
    EXPECT_EQ(widened_ref(5), 7);
    loia::Optional<music::FnRef<int(int)>> opt_ref = strict_ref;
    ASSERT_TRUE(opt_ref.has_value());
    EXPECT_EQ((*opt_ref)(5), 7);
    opt_ref = loia::nullopt;
    EXPECT_FALSE(opt_ref.has_value());

    int (*null_fn)(int) = nullptr;
    music::UniqueFn<int(int)> owned_from_null_ptr = null_fn;
    EXPECT_FALSE(owned_from_null_ptr);
    music::UniqueFn<int(int)> owned_from_empty_unique = music::UniqueFn<int(int) const>{};
    EXPECT_FALSE(owned_from_empty_unique);

    struct NonMovableArg {
        int value;

        explicit NonMovableArg(int initial) noexcept : value(initial) {}

        NonMovableArg(const NonMovableArg &) = delete;
        NonMovableArg(NonMovableArg &&) = delete;
    };

    const music::UniqueFn<int(NonMovableArg) const noexcept> read_arg = [](NonMovableArg &&arg) noexcept { return arg.value; };
    EXPECT_EQ(read_arg(NonMovableArg{29}), 29);

    music::UniqueFn<int(int)> owned = [bias = loia::make_box<int>(10)](int x) mutable {
        *bias += x;
        return *bias;
    };
    ASSERT_TRUE(static_cast<bool>(owned));
    music::FnRef<int(int)> view_owned(owned);
    EXPECT_EQ(view_owned(3), 13);
    EXPECT_EQ(owned(4), 17);
    owned = nullptr;
    EXPECT_FALSE(static_cast<bool>(owned));

    // Reassignment, conversion adapter (void discard / implicit conversion), member pointer, and std::ref unwrapping.
    owned = [](int x) { return x * 3; };
    ASSERT_TRUE(static_cast<bool>(owned));
    EXPECT_EQ(owned(4), 12);

    int adapted_sum = 0;
    music::UniqueFn<void(short)> adapted = [&](int x) {
        adapted_sum += x;
        return adapted_sum;
    };
    adapted(static_cast<short>(6));
    EXPECT_EQ(adapted_sum, 6);

    struct MemberBox {
        int value = 0;

        int doubled() const { return value * 2; }

        int bump(int delta) {
            value += delta;
            return value;
        }
    };

    int MemberBox::*null_mp = nullptr;
    music::UniqueFn<int(const MemberBox &) const> empty_mp = null_mp;
    EXPECT_FALSE(static_cast<bool>(empty_mp));
    music::UniqueFn<int(const MemberBox &) const> live_mp = &MemberBox::value;
    ASSERT_TRUE(static_cast<bool>(live_mp));
    EXPECT_EQ(live_mp(MemberBox{42}), 42);

    int (MemberBox::*null_mfp)() const = nullptr;
    music::UniqueFn<int(const MemberBox &) const> empty_mfp = null_mfp;
    EXPECT_FALSE(static_cast<bool>(empty_mfp));
    music::UniqueFn<int(const MemberBox &) const> const_mfp = &MemberBox::doubled;
    EXPECT_EQ(const_mfp(MemberBox{21}), 42);
    music::UniqueFn<int(MemberBox &, int)> mut_mfp = &MemberBox::bump;
    MemberBox mutable_box{10};
    EXPECT_EQ(mut_mfp(mutable_box, 5), 15);
    EXPECT_EQ(mutable_box.value, 15);

    // Non-empty wrapper conversion and const/noexcept qualification dispatch and rejection.
    music::UniqueFn<int(int) const> strict_unique = [](int x) { return x * 5; };
    music::UniqueFn<int(int)> widened_unique = loia::move(strict_unique);
    EXPECT_FALSE(static_cast<bool>(strict_unique));
    ASSERT_TRUE(static_cast<bool>(widened_unique));
    EXPECT_EQ(widened_unique(4), 20);

    struct ConstOverload {
        int operator()() { return 1; }

        int operator()() const { return 2; }
    };

    music::UniqueFn<int()> call_non_const = ConstOverload{};
    const music::UniqueFn<int() const> call_const = ConstOverload{};
    EXPECT_EQ(call_non_const(), 1);
    EXPECT_EQ(call_const(), 2);

    auto mutable_only = [n = 0]() mutable { return ++n; };
    auto throwing_fn = []() { return 1; };
    static_assert(!loia::is_constructible_v<music::UniqueFn<int() const>, decltype(mutable_only)>);
    static_assert(!loia::is_constructible_v<music::UniqueFn<int() noexcept>, decltype(throwing_fn)>);

    int acc = 5;
    auto bump = [&acc](int delta) {
        acc += delta;
        return acc;
    };
    music::FnRef<int(int)> unwrapped = std::ref(bump);
    EXPECT_EQ(unwrapped(4), 9);
    EXPECT_EQ(acc, 9);

    static_assert(sizeof(engrave::FnRef<bool()>) == 2 * sizeof(void *));
    static_assert(sizeof(loia::Optional<engrave::FnRef<bool()>>) == 2 * sizeof(void *));
    static_assert(loia::is_trivially_copyable_v<engrave::FnRef<bool()>>);
    static_assert(!loia::is_default_constructible_v<engrave::FnRef<bool()>>);
    static_assert(!loia::is_assignable_v<engrave::FnRef<bool()> &, decltype(bump)>);
    engrave::FnRef<int(int)> public_ref(bump);
    EXPECT_EQ(public_ref(2), 11);

    int ref_count = 0;
    auto counter = [&ref_count]() { return ++ref_count; };
    engrave::FnRef<int()> unwrapped_public = std::ref(counter);
    EXPECT_EQ(unwrapped_public(), 1);
    EXPECT_EQ(unwrapped_public(), 2);
    engrave::FnRef<int() const> unwrapped_const = std::cref(counter);
    EXPECT_EQ(unwrapped_const(), 3);
    EXPECT_EQ(ref_count, 3);

    struct MemberProbe {
        int value = 0;

        int bump(int x) const { return value + x; }
    };

    static_assert(!loia::is_constructible_v<music::FnRef<int(const MemberProbe &, int)>, decltype(&MemberProbe::bump)>);
    static_assert(!loia::is_constructible_v<engrave::FnRef<int(const MemberProbe &)>, decltype(&MemberProbe::value)>);
    static_assert(loia::is_constructible_v<music::FnRef<int(const MemberProbe &, int)>, music::NontypeT<&MemberProbe::bump>>);

    const music::Json empty_json = "";
    const char *null_cstr = nullptr;
    EXPECT_FALSE(empty_json == null_cstr);
    EXPECT_FALSE(null_cstr == empty_json);
    EXPECT_TRUE(empty_json != null_cstr);
    EXPECT_TRUE(null_cstr != empty_json);
}

TEST(Vocabulary, UniqueFnStorage) {
    using AddressFn = music::UniqueFn<loia::uptr() const noexcept>;
    static_assert(sizeof(AddressFn) == 4 * sizeof(void *));
    static_assert(alignof(AddressFn) == alignof(void *));
    static_assert(loia::is_nothrow_move_constructible_v<AddressFn>);
    static_assert(loia::is_nothrow_move_assignable_v<AddressFn>);

    AddressFn small = [value = 17]() noexcept { return reinterpret_cast<loia::uptr>(&value); };
    const auto small_address = small();
    AddressFn moved_small = loia::move(small);
    EXPECT_FALSE(small);
    EXPECT_NE(moved_small(), small_address);

    music::UniqueFn<int()> move_only = [value = loia::make_box<int>(19)] { return *value; };
    auto moved_only = loia::move(move_only);
    EXPECT_FALSE(move_only);
    auto &same = moved_only;
    moved_only = loia::move(same);
    ASSERT_TRUE(moved_only);
    EXPECT_EQ(moved_only(), 19);

    struct Lifetime {
        int &destructions;

        ~Lifetime() { ++destructions; }
    };

    struct LargeTarget {
        loia::Array<int, 32> values;
        loia::Box<Lifetime> lifetime;

        int operator()(loia::uptr &address) const {
            address = reinterpret_cast<loia::uptr>(this);
            return values.front();
        }
    };

    static_assert(sizeof(LargeTarget) > 3 * sizeof(void *));

    int destructions = 0;
    {
        music::UniqueFn<int(loia::uptr &) const> large = LargeTarget{{23}, loia::make_box<Lifetime>(destructions)};
        loia::uptr address = 0;
        EXPECT_EQ(large(address), 23);
        auto moved_large = loia::move(large);
        EXPECT_FALSE(large);
        loia::uptr moved_address = 0;
        EXPECT_EQ(moved_large(moved_address), 23);
        EXPECT_EQ(moved_address, address);
        EXPECT_EQ(destructions, 0);
    }
    EXPECT_EQ(destructions, 1);

    // Over-aligned target with sizeof <= SBO size still falls back to aligned global heap allocation.
    struct alignas(16) SmallAlignedTarget {
        loia::u64 a = 1;
        loia::u64 b = 2;

        loia::uptr operator()() const noexcept { return reinterpret_cast<loia::uptr>(this); }
    };

    static_assert(sizeof(SmallAlignedTarget) <= 3 * sizeof(void *));
    AddressFn small_aligned = SmallAlignedTarget{};
    const auto small_aligned_addr = small_aligned();
    EXPECT_EQ(small_aligned_addr % 16, 0u);
    AddressFn moved_small_aligned = loia::move(small_aligned);
    EXPECT_FALSE(small_aligned);
    EXPECT_EQ(moved_small_aligned(), small_aligned_addr);

    struct alignas(64) AlignedTarget {
        loia::uptr operator()() const noexcept { return reinterpret_cast<loia::uptr>(this); }
    };

    AddressFn aligned = AlignedTarget{};
    const auto aligned_address = aligned();
    EXPECT_EQ(aligned_address % 64, 0u);
    AddressFn moved_aligned = loia::move(aligned);
    EXPECT_FALSE(aligned);
    EXPECT_EQ(moved_aligned(), aligned_address);

    // Heap allocation uses ::new / ::delete and ignores class-specific operator new overrides.
    struct NullClassNewTarget {
        loia::Array<int, 16> pad{};

        static void *operator new(loia::usize) noexcept { return nullptr; }

        static void operator delete(void *) noexcept {}

        int operator()() const { return 73; }
    };

    struct DeletedClassNewTarget {
        loia::Array<int, 16> pad{};

        static void *operator new(loia::usize) = delete;
        static void operator delete(void *) = delete;

        int operator()() const { return 79; }
    };

    music::UniqueFn<int()> from_null_new = NullClassNewTarget{};
    ASSERT_TRUE(static_cast<bool>(from_null_new));
    EXPECT_EQ(from_null_new(), 73);
    music::UniqueFn<int()> from_deleted_new = DeletedClassNewTarget{};
    ASSERT_TRUE(static_cast<bool>(from_deleted_new));
    EXPECT_EQ(from_deleted_new(), 79);
}

TEST(Vocabulary, UniqueFnFailedReplacement) {
    struct ThrowingTarget {
        bool reject_copy = false;

        ThrowingTarget() = default;

        ThrowingTarget(const ThrowingTarget &other) : reject_copy(other.reject_copy) {
            if (reject_copy) {
                throw std::runtime_error("copy failed");
            }
        }

        ThrowingTarget(ThrowingTarget &&) { throw std::runtime_error("move failed"); }

        int operator()() const noexcept { return 31; }
    };

    using Fn = music::UniqueFn<int() noexcept>;
    static_assert(loia::is_nothrow_move_constructible_v<Fn>);
    static_assert(loia::is_nothrow_move_assignable_v<Fn>);

    ThrowingTarget source;
    Fn original = source;
    Fn moved = loia::move(original);
    EXPECT_FALSE(original);
    original = loia::move(moved);
    EXPECT_FALSE(moved);
    ASSERT_TRUE(original);
    EXPECT_EQ(original(), 31);

    source.reject_copy = true;
    EXPECT_THROW(original = source, std::runtime_error);
    ASSERT_TRUE(original);
    EXPECT_EQ(original(), 31);
}

TEST(Vocabulary, UniqueFnReentrantReplacement) {
    using Fn = music::UniqueFn<int()>;

    struct OnDestroy {
        Fn *owner;
        int *destructions;
        void (*callback)(Fn &);

        OnDestroy(Fn &fn, int &count, void (*action)(Fn &)) : owner(&fn), destructions(&count), callback(action) {}

        OnDestroy(OnDestroy &&other) noexcept
            : owner(loia::exchange(other.owner, nullptr)), destructions(loia::exchange(other.destructions, nullptr)),
              callback(other.callback) {}

        ~OnDestroy() {
            if (destructions) {
                ++(*destructions);
            }
            if (owner) {
                callback(*owner);
            }
        }

        int operator()() const { return 11; }
    };

    int reset_destructions = 0;
    Fn fn;
    fn = OnDestroy(fn, reset_destructions, [](Fn &owner) {
        EXPECT_FALSE(owner);
        owner.reset();
        owner = [] { return 37; };
    });
    fn.reset();
    EXPECT_EQ(reset_destructions, 1);
    ASSERT_TRUE(fn);
    EXPECT_EQ(fn(), 37);

    // Move-assignment publishes incoming rhs before running the old target's destructor once.
    int assign_destructions = 0;
    fn = OnDestroy(fn, assign_destructions, [](Fn &owner) {
        ASSERT_TRUE(owner);
        EXPECT_EQ(owner(), 41);
        owner = [] { return 43; };
    });
    Fn incoming = [] { return 41; };
    fn = loia::move(incoming);
    EXPECT_FALSE(incoming);
    EXPECT_EQ(assign_destructions, 1);
    ASSERT_TRUE(fn);
    EXPECT_EQ(fn(), 43);

    // A non-trivially-destructible target with defaulted move ctor must neither double-destroy nor corrupt storage on move-assign.
    struct ReentrantDefaultedMove {
        loia::Optional<loia::Box<int>> live;
        Fn *owner;
        int *destructions;

        ReentrantDefaultedMove(loia::Box<int> v, Fn *o, int *d) noexcept : live(loia::move(v)), owner(o), destructions(d) {}

        ReentrantDefaultedMove(ReentrantDefaultedMove &&) noexcept = default;

        ~ReentrantDefaultedMove() {
            if (live) {
                if (destructions) {
                    ++(*destructions);
                }
                if (owner) {
                    EXPECT_TRUE(*owner);
                    EXPECT_EQ((*owner)(), 61);
                    *owner = [p = loia::make_box<int>(67)] { return *p; };
                }
            }
        }

        int operator()() const { return **live; }
    };

    int defaulted_destructions = 0;
    fn = ReentrantDefaultedMove(loia::make_box<int>(59), &fn, &defaulted_destructions);
    Fn rhs = [] { return 61; };
    fn = loia::move(rhs);
    EXPECT_FALSE(rhs);
    EXPECT_EQ(defaulted_destructions, 1);
    ASSERT_TRUE(fn);
    EXPECT_EQ(fn(), 67);

    // Scope-exit ~UniqueFnBase drains heap targets installed re-entrantly during destruction.
    int scope_inner_destructions = 0;
    int scope_outer_destructions = 0;
    {
        Fn scoped;

        struct ScopeInstall {
            Fn *owner;
            int *outer_count;
            int *inner_count;

            ScopeInstall(Fn *o, int *outer, int *inner) noexcept : owner(o), outer_count(outer), inner_count(inner) {}

            ScopeInstall(ScopeInstall &&other) noexcept
                : owner(loia::exchange(other.owner, nullptr)), outer_count(loia::exchange(other.outer_count, nullptr)),
                  inner_count(other.inner_count) {}

            ~ScopeInstall() {
                if (outer_count) {
                    ++(*outer_count);
                }
                if (owner) {
                    int *count = inner_count;
                    *owner = [guard = loia::make_defer([count] { ++(*count); })] { return guard.active() ? 1 : 0; };
                }
            }

            int operator()() const { return 0; }
        };

        scoped = ScopeInstall(&scoped, &scope_outer_destructions, &scope_inner_destructions);
    }
    EXPECT_EQ(scope_outer_destructions, 1);
    EXPECT_EQ(scope_inner_destructions, 1);

    fn = [&fn] {
        fn.reset();
        return 47;
    };
    EXPECT_EQ(fn(), 47);
    EXPECT_FALSE(fn);

    fn = [&fn] {
        fn = [] { return 53; };
        return 51;
    };
    EXPECT_EQ(fn(), 51);
    ASSERT_TRUE(fn);
    EXPECT_EQ(fn(), 53);
}

TEST(Vocabulary, HashContainersTransparentStringLookup) {
    music::HashMap<std::string, int> map;
    map.emplace("alpha", 1);
    map.emplace("beta", 2);
    const std::string_view key = "beta";
    auto it = map.find(key);
    ASSERT_NE(it, map.end());
    EXPECT_EQ(it->second, 2);
    EXPECT_EQ(map.find(std::string_view("gamma")), map.end());

    music::HashMap<loia::String, int> bmap;
    bmap.emplace("alpha", 1);
    bmap.emplace("beta", 2);
    const loia::StrView bkey = "beta";
    auto bit = bmap.find(bkey);
    ASSERT_NE(bit, bmap.end());
    EXPECT_EQ(bit->second, 2);
    EXPECT_EQ(bmap.find(loia::StrView("gamma")), bmap.end());

    music::HashSet<std::string> set;
    set.insert("token-1");
    EXPECT_TRUE(set.contains(std::string_view("token-1")));
    EXPECT_FALSE(set.contains(std::string_view("token-2")));

    music::HashSet<loia::String> bset;
    bset.insert("token-1");
    EXPECT_TRUE(bset.contains(loia::StrView("token-1")));
    EXPECT_FALSE(bset.contains(loia::StrView("token-2")));

    music::SegmentedHashMap<std::string, int> smap;
    smap.emplace("one", 11);
    auto &ref = smap.at("one");
    for (int i = 0; i < 64; ++i) smap.emplace(music::to_std_string(loia::format("k{}", i)), i);
    EXPECT_EQ(&smap.find(std::string_view("one"))->second, &ref);

    music::SegmentedHashSet<std::string> sset;
    sset.insert("seg-1");
    EXPECT_TRUE(sset.contains(std::string_view("seg-1")));
    EXPECT_FALSE(sset.contains(std::string_view("seg-2")));
}

TEST(Vocabulary, SortedJsonObject) {
    music::Json empty = music::make_object();
    EXPECT_TRUE(empty.empty());
    EXPECT_EQ(empty.size(), 0u);
    EXPECT_TRUE(empty.is_sorted_object());
    const auto *empty_obj = empty.try_object();
    ASSERT_NE(empty_obj, nullptr);
    EXPECT_TRUE(empty_obj->is_sorted());
    EXPECT_EQ(empty_obj->begin(), empty_obj->end());
    EXPECT_EQ(empty_obj->find(std::string_view("missing")), empty_obj->end());
    EXPECT_EQ(music::dump_json(empty), "{}");

    music::Json obj = music::make_object();
    music::json_set(obj, "zeta", 3);
    music::json_set(obj, "alpha", 1);
    music::json_set(obj, "mu", 2);
    EXPECT_TRUE(obj.is_sorted_object());
    EXPECT_EQ(music::dump_json(obj), R"({"alpha":1,"mu":2,"zeta":3})");

    const music::Json dedup = music::json_obj({{"z", 1}, {"a", 2}, {"a", 3}});
    EXPECT_TRUE(dedup.is_sorted_object());
    EXPECT_EQ(music::dump_json(dedup), R"({"a":3,"z":1})");

    const std::string_view sv = "mu";
    EXPECT_TRUE(obj.contains(sv));
    EXPECT_EQ(music::json_value<int>(obj, sv, -1), 2);
    EXPECT_EQ(obj[sv].try_int<int>(), loia::Optional<int>(2));
    EXPECT_FALSE(obj["missing"][0]["deep"].exists());
    EXPECT_EQ(obj["missing"][0]["deep"].i64_or(99), 99);
    music::json_erase(obj, sv);
    EXPECT_FALSE(obj.contains(sv));
    EXPECT_EQ(music::dump_json(obj), R"({"alpha":1,"zeta":3})");

    music::Json copy = obj;
    music::json_set(copy, "beta", 4);
    EXPECT_EQ(music::dump_json(obj), R"({"alpha":1,"zeta":3})");
    EXPECT_EQ(music::dump_json(copy), R"({"alpha":1,"beta":4,"zeta":3})");

    const auto parsed = music::parse_json(R"({"b":2,"a":1,"nested":{"y":true,"x":null}})");
    ASSERT_TRUE(parsed.has_value());
    EXPECT_TRUE(parsed->is_sorted_object());
    EXPECT_EQ((*parsed)["nested"]["y"].try_bool(), loia::Optional<bool>(true));
    EXPECT_TRUE((*parsed)["nested"]["x"].is_null());
    EXPECT_EQ(music::dump_json(*parsed), R"({"a":1,"b":2,"nested":{"x":null,"y":true}})");

    // Nested sub-object self-assignment must survive destroying the outer map.
    music::Json moved_nested = *parsed;
    ASSERT_NE(moved_nested.find("nested"), nullptr);
    moved_nested = loia::move(*moved_nested.find("nested"));
    EXPECT_EQ(music::dump_json(moved_nested), R"({"x":null,"y":true})");

    music::Json copied_nested = *parsed;
    ASSERT_NE(copied_nested.find("nested"), nullptr);
    copied_nested = *copied_nested.find("nested");
    EXPECT_EQ(music::dump_json(copied_nested), R"({"x":null,"y":true})");

    music::Json empty_child_owner = music::json_obj({{"child", music::make_object()}, {"keep", 1}});
    ASSERT_NE(empty_child_owner.find("child"), nullptr);
    empty_child_owner = *empty_child_owner.find("child");
    EXPECT_EQ(music::dump_json(empty_child_owner), "{}");
}

TEST(Vocabulary, LoiaStringHashAndNullEmptyStrView) {
    const loia::StrView null_empty{};
    ASSERT_EQ(null_empty.data(), nullptr);
    ASSERT_EQ(null_empty.size(), 0u);

    const loia::StrView lit_empty{""};
    const loia::String owned_empty;
    const loia::StrView key_sv{"tempo"};
    const loia::String key_owned{"tempo"};

    music::TransparentStringHash transparent_hash;
    ankerl::unordered_dense::hash<loia::StrView> sv_hash;
    ankerl::unordered_dense::hash<loia::String> str_hash;

    EXPECT_EQ(transparent_hash(null_empty), transparent_hash(lit_empty));
    EXPECT_EQ(transparent_hash(null_empty), transparent_hash(owned_empty));
    EXPECT_EQ(sv_hash(null_empty), sv_hash(lit_empty));
    EXPECT_EQ(sv_hash(null_empty), str_hash(owned_empty));
    EXPECT_EQ(sv_hash(key_sv), str_hash(key_owned));

    ankerl::unordered_dense::map<loia::String, int> dense_owned;
    dense_owned.emplace(owned_empty, 7);
    dense_owned.emplace(key_owned, 120);
    EXPECT_EQ(dense_owned.at(owned_empty), 7);
    EXPECT_EQ(dense_owned.at(key_owned), 120);

    ankerl::unordered_dense::map<loia::StrView, int> dense_view;
    dense_view.emplace(lit_empty, 9);
    dense_view.emplace(key_sv, 140);
    EXPECT_EQ(dense_view.at(null_empty), 9);
    EXPECT_EQ(dense_view.at(key_sv), 140);

    music::HashMap<loia::String, int> transparent_map;
    transparent_map.emplace(owned_empty, 11);
    transparent_map.emplace(key_owned, 88);
    const auto it_empty = transparent_map.find(null_empty);
    ASSERT_NE(it_empty, transparent_map.end());
    EXPECT_EQ(it_empty->second, 11);
    const auto it_key = transparent_map.find(key_sv);
    ASSERT_NE(it_key, transparent_map.end());
    EXPECT_EQ(it_key->second, 88);
}

TEST(Vocabulary, HostWireStructsAndEnumCodec) {
    using namespace music::api::detail;
    using namespace music::api::detail::args_wire;

    // ScoreOpenArgs: single-sourced strict_ids default, enum decode, cross-field validation.
    const auto open_ok = loia::from_json_dom<ScoreOpenArgs>(
        music::json_obj({{"path", "scores/nocturne.mnx"}, {"format", "mnx"}, {"filename_hint", "nocturne.mnx"}}));
    ASSERT_TRUE(open_ok) << open_ok.error().detail.c_str();
    ASSERT_TRUE(open_ok->path.has_value());
    EXPECT_EQ(open_ok->path.value(), "scores/nocturne.mnx");
    EXPECT_FALSE(open_ok->data.has_value());
    ASSERT_TRUE(open_ok->format.has_value());
    EXPECT_EQ(open_ok->format.value(), engrave::Format::MNX);
    EXPECT_FALSE(open_ok->strict_ids);

    const auto open_null_path = loia::from_json_dom<ScoreOpenArgs>(music::json_obj({{"path", nullptr}}));
    ASSERT_FALSE(open_null_path);
    EXPECT_EQ(open_null_path.error().code, loia::JsonErrorCode::ExpectedString);
    EXPECT_EQ(decode_error(open_null_path.error()).message, "path: wrong type; expected a string");

    const auto open_both = loia::from_json_dom<ScoreOpenArgs>(music::json_obj({{"path", "a.mscz"}, {"data", "AAAA"}}));
    ASSERT_FALSE(open_both);
    EXPECT_EQ(open_both.error().code, loia::JsonErrorCode::ConstraintViolated);
    EXPECT_EQ(decode_error(open_both.error()).message, "path: ambiguous source; expected exactly one of path or data");

    const auto open_bad_fmt = loia::from_json_dom<ScoreOpenArgs>(music::json_obj({{"path", "a.mscz"}, {"format", "aac"}}));
    ASSERT_FALSE(open_bad_fmt);
    EXPECT_EQ(open_bad_fmt.error().code, loia::JsonErrorCode::ConstraintViolated);
    EXPECT_EQ(decode_error(open_bad_fmt.error()).message, "format: invalid choice; expected a listed token");

    // RuntimeInfoArgs: single-sourced scope default + selector invariants.
    const auto info_default = loia::from_json_dom<RuntimeInfoArgs>(music::make_object());
    ASSERT_TRUE(info_default) << info_default.error().detail.c_str();
    EXPECT_EQ(info_default->scope, RuntimeScope::OVERVIEW);
    EXPECT_FALSE(info_default->query.has_value());

    const auto info_null_scope = loia::from_json_dom<RuntimeInfoArgs>(music::json_obj({{"scope", nullptr}}));
    ASSERT_FALSE(info_null_scope);
    EXPECT_EQ(info_null_scope.error().code, loia::JsonErrorCode::ExpectedString);
    EXPECT_EQ(decode_error(info_null_scope.error()).message, "scope: wrong type; expected a string");

    const auto info_bad_selector = loia::from_json_dom<RuntimeInfoArgs>(music::json_obj({{"scope", "templates"}, {"query", "piano"}}));
    ASSERT_FALSE(info_bad_selector);
    EXPECT_EQ(decode_error(info_bad_selector.error()).message, "query: invalid selector; expected scope instruments");

    // ExportOptionsWire + AudioTrackWire: variant SoundFontSelector, bit_depth check, range checks.
    const auto opts_ok = loia::from_json_dom<ExportOptionsWire>(
        music::json_obj({{"bit_depth", 24},
                         {"master_volume_db", -3.5},
                         {"tracks", music::json_array({music::json_obj({{"track", 0}, {"soundfont", "piano.sf3"}, {"mute", true}}),
                                                       music::json_obj({{"track", 1}, {"soundfont", 0}}),
                                                       music::json_obj({{"track", 2}, {"soundfont", nullptr}})})}}));
    ASSERT_TRUE(opts_ok) << opts_ok.error().detail.c_str();
    ASSERT_TRUE(opts_ok->bit_depth.has_value());
    EXPECT_EQ(opts_ok->bit_depth.value(), 24);
    ASSERT_TRUE(opts_ok->tracks.has_value());
    ASSERT_EQ(opts_ok->tracks.value().size(), 3u);
    ASSERT_TRUE(opts_ok->tracks.value()[0].soundfont.has_value());
    EXPECT_EQ(std::get<loia::String>(opts_ok->tracks.value()[0].soundfont.value()), "piano.sf3");
    ASSERT_TRUE(opts_ok->tracks.value()[1].soundfont.has_value());
    EXPECT_EQ(std::get<music::i32>(opts_ok->tracks.value()[1].soundfont.value()), 0);
    EXPECT_TRUE(opts_ok->tracks.value()[2].soundfont.is_null());

    const auto opts_bad_depth = loia::from_json_dom<ExportOptionsWire>(music::json_obj({{"bit_depth", 12}}));
    ASSERT_FALSE(opts_bad_depth);
    EXPECT_EQ(decode_error(opts_bad_depth.error(), "options").message, "options.bit_depth: invalid bit depth; expected 0, 16, 24 or 32");

    const auto opts_null_depth = loia::from_json_dom<ExportOptionsWire>(music::json_obj({{"bit_depth", nullptr}}));
    ASSERT_FALSE(opts_null_depth);
    EXPECT_EQ(opts_null_depth.error().code, loia::JsonErrorCode::ExpectedInt);
    EXPECT_EQ(decode_error(opts_null_depth.error(), "options").message, "options.bit_depth: wrong type; expected an integer");

    const auto opts_null_mute = loia::from_json_dom<ExportOptionsWire>(
        music::json_obj({{"tracks", music::json_array({music::json_obj({{"track", 0}, {"mute", nullptr}})})}}));
    ASSERT_FALSE(opts_null_mute);
    EXPECT_EQ(opts_null_mute.error().code, loia::JsonErrorCode::ExpectedBool);
    EXPECT_EQ(decode_error(opts_null_mute.error(), "options").message, "options.tracks[0].mute: wrong type; expected true or false");

    // ExportFormatWire: text and DOM enum decode match wire error wording required by audio facade tests.
    const auto fmt_text = loia::from_json<ExportFormatWire>(R"("opus")");
    ASSERT_TRUE(fmt_text) << fmt_text.error().detail.c_str();
    EXPECT_EQ(*fmt_text, ExportFormatWire::OPUS);
    const auto fmt_bad = loia::from_json_dom<ExportFormatWire>(music::Json("aac"));
    ASSERT_FALSE(fmt_bad);
    EXPECT_EQ(decode_error(fmt_bad.error(), "format").message, "format: invalid choice; expected a listed token");

    // Consolidated engrave:: reflection metadata produces sorted-key JSON.
    const engrave::PositionElement pos{7, 1.5, 2.5, 3.0, 4.0, 0};
    EXPECT_EQ(loia::to_json(pos), R"({"id":7,"page":0,"sx":3,"sy":4,"x":1.5,"y":2.5})");
    const engrave::ExportWarning warning(loia::String("W1"), loia::String("dropped"),
                                         engrave::ExportWarningObject{loia::String("part"), loia::String("A_A")});
    EXPECT_EQ(music::dump_json(loia::to_json_dom(warning)), R"({"code":"W1","message":"dropped","object":{"id":"A_A","kind":"part"}})");
}

TEST(Vocabulary, DecodeErrorMappingAndJsonGuards) {
    using music::api::detail::decode_error;
    using music::api::detail::ExportOptionsWire;
    using music::api::detail::args_wire::ScoreCloseArgs;
    using music::api::detail::args_wire::ScoreOpenArgs;

    // Drive real header-only wire decoders so fault wording stays harmonized without pulling @engrave.
    const auto not_obj = loia::from_json_dom<ScoreCloseArgs>(music::Json(123));
    ASSERT_FALSE(not_obj);
    EXPECT_EQ(decode_error(not_obj.error()).message, "arguments: wrong type; expected an object");

    const auto missing_doc = loia::from_json_dom<ScoreCloseArgs>(music::make_object());
    ASSERT_FALSE(missing_doc);
    EXPECT_EQ(decode_error(missing_doc.error()).message, "document: missing field; expected a value");

    const auto bad_type_doc = loia::from_json_dom<ScoreCloseArgs>(music::json_obj({{"document", 42}}));
    ASSERT_FALSE(bad_type_doc);
    EXPECT_EQ(decode_error(bad_type_doc.error()).message, "document: wrong type; expected a string");

    const auto unknown_key = loia::from_json_dom<ScoreCloseArgs>(music::json_obj({{"document", "d1"}, {"extra", true}}));
    ASSERT_FALSE(unknown_key);
    EXPECT_EQ(decode_error(unknown_key.error()).message, "extra: unknown field; expected a supported parameter");

    const auto bad_bool = loia::from_json_dom<ScoreOpenArgs>(music::json_obj({{"path", "a.mscz"}, {"strict_ids", "yes"}}));
    ASSERT_FALSE(bad_bool);
    EXPECT_EQ(decode_error(bad_bool.error()).message, "strict_ids: wrong type; expected true or false");

    const auto bad_tracks = loia::from_json_dom<ExportOptionsWire>(music::json_obj({{"tracks", 7}}));
    ASSERT_FALSE(bad_tracks);
    EXPECT_EQ(decode_error(bad_tracks.error(), "options").message, "options.tracks: wrong type; expected an array");

    const auto dup_key = loia::from_json<ScoreCloseArgs>(R"({"document":"d1","document":"d2"})");
    ASSERT_FALSE(dup_key);
    EXPECT_EQ(decode_error(dup_key.error()).message, "document: duplicate field; expected unique keys");

    // Unknown field names containing NUL are truncated before emitting the wire diagnostic.
    loia::JsonObject nul_obj = loia::JsonObject::sorted();
    nul_obj.set("document", music::Json("d1"));
    nul_obj.set(loia::StrView("bad\0tail", 8), music::Json(1));
    const auto nul_unknown = loia::from_json_dom<ScoreCloseArgs>(music::Json(loia::move(nul_obj)));
    ASSERT_FALSE(nul_unknown);
    EXPECT_EQ(decode_error(nul_unknown.error()).message, "bad");

    music::Json not_array = music::make_object();
    EXPECT_THROW(music::json_push(not_array, 1), std::runtime_error);
    music::Json not_object = music::make_array();
    EXPECT_THROW(music::json_set(not_object, "k", 1), std::runtime_error);
}

} // namespace

int main(int argc, char **argv) {
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
