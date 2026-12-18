#include <loia/macros/test.h>

import engrave;
import engrave_mcp.json;
import engrave_mcp.registry;
import engrave_mcp.test_json;
import engrave_mcp.types;
import loia.containers.hash;
import loia.core;
import loia.json;
import loia.reflect;
import loia.sys;
import loia.test;
import loia.text;

namespace {
using namespace music::api;

Json unwrap_tool_result(Json payload) {
    auto res = music::make_tool_result(loia::move(payload));
    if (!res) {
        CHECK(false, "{}", res.error().c_str());
        loia::panic(res.error());
    }
    return loia::move(*res);
}

TEST("Registry/SyntheticPublicationBoundary") {
    // Synthetic artifact lists cross the real 16 MiB budget without
    // rendering thousands of pages or relying on host path-length limits.
    constexpr loia::usize limit = 16u * 1024u * 1024u;
    Json payload = music::json_obj(
        {{"ok", true}, {"source_revision", "1"}, {"artifacts", music::make_array()}, {"export_warnings", music::make_array()}});
    const loia::String path = "/" + loia::String::repeated('"', 3000) + "/page.svg";
    const Json artifact = music::json_obj({{"mime", "image/svg+xml"}, {"path", path}, {"size", "1"}});
    const loia::String id = loia::String::repeated('x', transport_request_limit - 256);
    const music::PublicationFrame frame{music::dump_json(Json(id)).size(), true};
    auto report = [&](int count) {
        music::JsonArray artifacts;
        artifacts.reserve(static_cast<loia::usize>(count));
        for (int page = 0; page < count; ++page) artifacts.push_back(artifact);
        music::json_set(payload, "artifacts", Json(loia::move(artifacts)));
        return music::export_report_bounds(payload, frame).wire_limit();
    };
    int low = 0, high = 4096;
    REQUIRE(report(high) > limit, "synthetic list did not cross limit");
    while (high - low > 1) {
        const int middle = (low + high) / 2;
        if (report(middle) <= limit) {
            low = middle;
        } else {
            high = middle;
        }
    }
    const auto over = report(high), under = report(low);
    CHECK(under <= limit);
    CHECK(over > limit);
    Json legacy_response = music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", unwrap_tool_result(payload)}});
    CHECK(music::dump_json(legacy_response).size() + 1 <= limit);
    Json modern_response = legacy_response;
    music::add_modern_result_fields(music::json_at(modern_response, "result"));
    CHECK(music::dump_json(modern_response).size() + 1 <= limit);

    Json paths = music::make_array();
    for (const auto &entry : payload["artifacts"].elements()) music::json_push(paths, music::json_at(entry, "path"));
    Json fallback_result = unwrap_tool_result(music::json_obj({{"ok", false},
                                                               {"error", music::json_obj({{"code", "EngineFailure"},
                                                                                          {"message", "Completed export wrapper failed"},
                                                                                          {"published_artifacts", loia::move(paths)}})}}));
    music::add_modern_result_fields(fallback_result);
    Json fallback_response = music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(fallback_result)}});
    CHECK(music::dump_json(fallback_response).size() + 1 <= limit);

    const Json small = music::json_obj(
        {{"ok", true}, {"source_revision", "1"}, {"artifacts", music::json_array({artifact})}, {"export_warnings", music::make_array()}});
    Json small_result = unwrap_tool_result(small);
    music::add_modern_result_fields(small_result);
    Json small_response = music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(small_result)}});
    CHECK(music::dump_json(small_response).size() + 1 <= music::export_report_bounds(small, frame).wire_limit());
}

TEST("Registry/PublicationFallbackFitsOneArtifactAndItsActualRpcId") {
    const Json path("/page-\n\"\\\x01.svg");
    const Json success =
        music::json_obj({{"ok", true},
                         {"source_revision", "1"},
                         {"artifacts", music::json_array(music::json_obj({{"path", path}, {"mime", "image/svg+xml"}, {"size", 1}}))},
                         {"export_warnings", music::make_array()}});
    const Json failure = music::json_obj({{"ok", false},
                                          {"error", music::json_obj({{"code", "UnsupportedFormat"},
                                                                     {"message", loia::String::repeated('\1', diagnostic_max_bytes)},
                                                                     {"published_artifacts", music::json_array(path)}})}});
    const Json ids[] = {17, "request\n\"\\"};
    for (const auto &id : ids) {
        constexpr bool protocols[] = {false, true};
        for (bool modern : protocols) {
            const auto bounds = music::export_report_bounds(success, {music::dump_json(id).size(), modern});
            const auto wire_size = [&](const Json &payload) {
                auto result = unwrap_tool_result(payload);
                if (modern) music::add_modern_result_fields(result);
                return music::dump_json(music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(result)}})).size() + 1;
            };
            CHECK(wire_size(success) <= bounds.success_wire);
            CHECK(bounds.failure_text == music::dump_json(failure).size());
            CHECK(wire_size(failure) <= bounds.failure_wire);
            CHECK(bounds.success_wire + bounds.failure_wire + bounds.failure_text < 384u * 1024u);
            auto success_res = unwrap_tool_result(success);
            CHECK(music::json_sv(success_res["content"][0]["text"]).starts_with("ok "));
            CHECK(!music::json_sv(success_res["content"][0]["text"]).starts_with("{"));
            auto failure_res = unwrap_tool_result(failure);
            CHECK(music::json_sv(failure_res["content"][0]["text"]).starts_with("UnsupportedFormat: "));
            CHECK(!music::json_sv(failure_res["content"][0]["text"]).starts_with("{"));
        }
    }
}

TEST("Registry/EditArgumentsBorrowMovedOperationStorage") {
    Json ops = music::json_array(music::json_obj({{"op", "set_pitch"}, {"pitch", 64}}));
    const auto *storage = ops.elements().data();
    const Json args = music::json_obj({{"document", "doc"}, {"ops", loia::move(ops)}});
    CHECK(args["ops"].elements().data() == storage);
    const auto decoded = loia::from_json_dom<detail::args_wire::ScoreEditArgs>(args);
    REQUIRE(decoded);
    CHECK(decoded->ops.elements.data() == storage);
}

TEST("Registry/MusicSummaryAndTypedEvents") {
    Json bar = music::json_obj({{"measure", 1}, {"duration", "3/4"}});
    const Json payload =
        music::json_obj({{"ok", true}, {"revision", "2"}, {"summary", "Bar 1  s1v1 Eb4:3/4"}, {"measures", music::json_array({bar})}});
    auto result = unwrap_tool_result(payload);
    CHECK(music::json_sv(result["content"][0]["text"]) == "Bar 1  s1v1 Eb4:3/4");
    CHECK(music::json_as<Json>(result["structuredContent"]["measures"][0]) == bar);
    CHECK(!result["structuredContent"].contains("summary"));
    const Json large = music::json_obj({{"ok", true}, {"types", music::json_array(loia::String::repeated('x', 300u * 1024u))}});
    const auto large_structured = unwrap_tool_result(large);
    CHECK(music::json_sv(large_structured["content"][0]["text"]).size() < 1024u);
    CHECK(music::json_at(large_structured, "structuredContent") == large);
}

TEST("Registry/DslSchemaDescribesItsEntryGrammar") {
    const auto tools = declared_tools();
    for (const auto &tool : tools.elements()) {
        if (music::json_at(tool, "name") != "score_edit") continue;
        CHECK(music::json_as<bool>(music::json_at(music::json_at(tool, "annotations"), "destructiveHint")));
        const auto &ops = music::json_at(music::json_at(music::json_at(tool, "inputSchema"), "properties"), "ops");
        const auto &branches = music::json_at(music::json_at(ops, "items"), "anyOf");
        for (const auto &branch : branches.elements()) {
            const auto &props = music::json_at(branch, "properties");
            if (music::json_at(music::json_at(props, "op"), "const") != "write_phrase") continue;
            CHECK(music::json_at(branch, "required") == music::json_array({"op", "lanes"}));
            const auto &lane = music::json_at(music::json_at(props, "lanes"), "items");
            CHECK(music::json_at(lane, "required") == music::json_array({"content"}));
            CHECK(music::json_at(lane, "properties").contains("measure"));
            CHECK(music::json_at(lane, "properties").contains("bar"));
            const auto &content = music::json_at(music::json_at(lane, "properties"), "content");
            CHECK(!content.contains("maxLength"));
            const auto description = music::json_sv(music::json_at(content, "description"));
            static constexpr const char *tokens[] = {"Eb4",
                                                     "F#5",
                                                     "[C4 E4 G4]",
                                                     "d36=kick",
                                                     "d38=snare",
                                                     "~C4",
                                                     "C4~",
                                                     "@1/4",
                                                     ":h..",
                                                     ":3/8",
                                                     "3:2(A4:e G4:e F4:e)",
                                                     "|",
                                                     "acciac/appog/grace4/16/32",
                                                     "after8/16/32",
                                                     "(ghost)",
                                                     "(dead)"};
            for (const auto *token : tokens) {
                CHECK(description.contains(token), "{}", token);
            }
            CHECK(description.ends_with(phrase_grace_defaults), "{}", description);
            return;
        }
    }
    CHECK(false, "write_phrase op missing");
}

TEST("Registry/InvalidUtf8Replacement") {
    const loia::String invalid = loia::String("bad") + "\xFF" + "\xFE" + "tail";
    const loia::String replaced = music::replace_invalid_utf8(invalid);
    CHECK(replaced == loia::String("bad") + "\xEF\xBF\xBD\xEF\xBF\xBD" + "tail");
    CHECK(music::replace_invalid_utf8("x\xE2\x82") == "x\xEF\xBF\xBD");
    CHECK(music::replace_invalid_utf8("caf\xC3\xA9") == "caf\xC3\xA9");
    CHECK(!music::valid_utf8(invalid));
    CHECK(music::valid_utf8(replaced));

    const music::Json payload = music::json_obj({{"ok", true}, {"text", invalid}});
    const auto text = music::dump_json(payload);
    CHECK(music::valid_utf8(text));
    const auto parsed = music::parse_json(text);
    REQUIRE(parsed.has_value());
    CHECK(music::json_string(music::json_at(*parsed, "text")) == replaced);
    const auto wrapped = music::dump_json(unwrap_tool_result(payload));
    CHECK(music::valid_utf8(wrapped));

    const loia::String bad_key = loia::String("k") + "\x80" + "y";
    const loia::String fixed_key = music::replace_invalid_utf8(bad_key);
    CHECK(fixed_key == loia::String("k") + "\xEF\xBF\xBD" + "y");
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
    const auto full = music::dump_json(nested_invalid);
    REQUIRE(music::dump_json_bounded(nested_invalid, full.size()).value() == full);
    CHECK(!music::dump_json_bounded(nested_invalid, full.size() - 1));
    const auto escaped = music::json_array(loia::String::repeated('\0', 4 * 1024 * 1024));
    CHECK(!music::dump_json_bounded(escaped, transport_response_limit));
    const music::Json expected_repaired =
        music::json_obj({{fixed_key, replaced},
                         {"nested_array", music::json_array({
                                              "caf\xC3\xA9",
                                              fixed_val,
                                              music::json_obj({{inner_fixed, music::json_array({replaced, 42, true, nullptr})}}),
                                          })},
                         {"valid_subtree", music::json_obj({{"clef", "G"}, {"glyph", "\xF0\x9F\x8E\xBC"}})}});
    static constexpr int repair_indents[] = {-1, 2};
    for (int indent : repair_indents) {
        const auto repaired_dump = music::dump_json(nested_invalid, indent);
        CHECK(music::valid_utf8(repaired_dump));
        CHECK(repaired_dump == music::dump_json(expected_repaired, indent));
        const auto reparsed = music::parse_json(repaired_dump);
        REQUIRE(reparsed.has_value());
        CHECK(*reparsed == expected_repaired);
    }

    const music::Json valid_tree =
        music::json_obj({{"title", "caf\xC3\xA9 \xF0\x9F\x8E\xBC"},
                         {"items", music::json_array({1, false, nullptr, music::json_obj({{"key_\xC3\xBC", "val"}})})}});
    static constexpr int valid_indents[] = {-1, 0, 2};
    for (int indent : valid_indents) {
        const auto dumped = music::dump_json(valid_tree, indent);
        CHECK(music::valid_utf8(dumped));
        const auto reparsed = music::parse_json(dumped);
        REQUIRE(reparsed.has_value());
        CHECK(*reparsed == valid_tree);
    }
}

TEST("Json/MoveMergeTransfersSubtreesAndBoundedIntSizing") {
    music::Json target = music::json_obj({{"ok", true}, {"shared", "old"}});
    music::Json source = music::json_obj({
        {"shared", "new"},
        {"items", music::json_array(1, 2, 3, 4)},
        {"nested", music::json_obj({{"a", 10}, {"b", 20}})},
        {"long_text", loia::String::repeated('x', 128)},
    });
    const auto *items_ptr = music::json_at(source, "items").try_array()->data();
    const auto *nested_ptr = music::json_at(source, "nested").try_object()->data();
    const auto *text_ptr = music::json_at(source, "long_text").try_string()->data();

    music::json_merge(target, loia::move(source));

    CHECK(music::json_at(target, "ok") == true);
    CHECK(music::json_at(target, "shared") == "new");
    REQUIRE(music::json_at(target, "items").try_array() != nullptr);
    REQUIRE(music::json_at(target, "nested").try_object() != nullptr);
    REQUIRE(music::json_at(target, "long_text").try_string() != nullptr);
    CHECK(music::json_at(target, "items").try_array()->data() == items_ptr);
    CHECK(music::json_at(target, "nested").try_object()->data() == nested_ptr);
    CHECK(music::json_at(target, "long_text").try_string()->data() == text_ptr);

    // Const lvalue merge deep-copies and preserves source.
    const music::Json extra = music::json_obj({{"copied", music::json_array(7, 8)}});
    music::json_merge(target, extra);
    CHECK(music::json_at(target, "copied") == music::json_at(extra, "copied"));
    CHECK(music::json_at(target, "copied").try_array()->data() != music::json_at(extra, "copied").try_array()->data());

    // Self-merge and non-object inputs are safe no-ops.
    const music::Json before_self = target;
    music::json_merge(target, target);
    music::json_merge(target, music::json_array(1, 2));
    CHECK(target == before_self);

    // Bounded integer measurement matches wire size exactly at signed/unsigned extremes.
    const music::Json ints = music::json_obj({
        {"min_i64", static_cast<music::i64>(-9223372036854775807LL - 1LL)},
        {"neg_one", static_cast<music::i64>(-1)},
        {"zero", static_cast<music::i64>(0)},
        {"max_i64", static_cast<music::i64>(9223372036854775807LL)},
        {"max_u64", static_cast<music::u64>(18446744073709551615ULL)},
    });
    const auto wire = music::dump_json(ints);
    REQUIRE(music::dump_json_bounded(ints, wire.size()).value() == wire);
    CHECK(!music::dump_json_bounded(ints, wire.size() - 1));
}

TEST("Registry/ToolLookup") {
    CHECK(validate_registry());
    CHECK(registry().size() == 9u);
    const auto tools = declared_tools();
    CHECK(tools.size() == 9u);
    static constexpr loia::Pair<const char *, HandlerId> expected_tools[] = {
        {"score_open", HandlerId::OPEN},     {"score_create", HandlerId::CREATE}, {"score_read", HandlerId::READ},
        {"score_layout", HandlerId::LAYOUT}, {"score_edit", HandlerId::EDIT},     {"score_checkpoint", HandlerId::CHECKPOINT},
        {"score_export", HandlerId::EXPORT}, {"score_close", HandlerId::CLOSE},   {"runtime", HandlerId::RUNTIME},
    };
    for (const auto &[name, handler] : expected_tools) {
        const auto *spec = find_tool(name);
        REQUIRE(spec != nullptr, "{}", name);
        CHECK(spec->handler == handler, "{}", name);
    }
    static constexpr const char *retired_tools[] = {"score_outline",     "score_query",        "score_read_music",   "runtime_info",
                                                    "runtime_configure", "checkpoint",         "restore_checkpoint", "drop_checkpoint",
                                                    "score_tweak_dom",   "score_write_phrase", "runtime_job",        "unknown"};
    for (const auto *retired : retired_tools) {
        CHECK(find_tool(retired) == nullptr, "{}", retired);
    }

    // v5 surface: read-only tools omit expected_revision; score_edit retires add_grace/add_tie/add_tuplet and uses 1 add_mark branch.
    bool checked_edit = false;
    bool checked_read = false;
    bool checked_layout = false;
    for (const auto &tool : tools.elements()) {
        const auto name = music::json_sv(music::json_at(tool, "name"));
        const auto &schema = music::json_at(tool, "inputSchema");
        if (name == "score_read") {
            checked_read = true;
            CHECK(!music::json_at(schema, "properties").contains("expected_revision"));
            continue;
        }
        if (name == "score_layout") {
            checked_layout = true;
            CHECK(!music::json_at(schema, "properties").contains("expected_revision"));
            continue;
        }
        if (name != "score_edit") continue;
        checked_edit = true;
        const auto &defs = music::json_at(schema, "$defs");
        CHECK(!defs.contains("pitches"));
        CHECK(music::json_at(music::json_at(music::json_at(music::json_at(defs, "set"), "properties"), "color"), "type") == "string");
        const auto &branches = music::json_at(music::json_at(music::json_at(schema, "properties"), "ops"), "items")["anyOf"];
        loia::usize add_mark_branches = 0;
        bool saw_set_tempo_stack = false;
        for (const auto &branch : branches.elements()) {
            const auto &props = music::json_at(branch, "properties");
            const auto op = music::json_sv(music::json_at(music::json_at(props, "op"), "const"));
            CHECK(op != "enter_notes");
            CHECK(op != "enter_drums");
            CHECK(op != "add_spanner_to_bar_end");
            CHECK(op != "add_grace");
            CHECK(op != "add_tie");
            CHECK(op != "add_tuplet");
            if (op == "set_tempo") {
                saw_set_tempo_stack = props.contains("stack");
            }
            if (op == "add_mark") {
                ++add_mark_branches;
                for (const auto &t : music::json_at(music::json_at(props, "type"), "enum").elements()) {
                    CHECK(t != Json("lyric"));
                }
                CHECK(props.contains("at"));
                CHECK(props.contains("start"));
                CHECK(props.contains("end"));
                CHECK(props.contains("stack"));
            }
        }
        CHECK(add_mark_branches == 1u);
        CHECK(saw_set_tempo_stack);
    }
    CHECK(checked_read);
    CHECK(checked_layout);
    CHECK(checked_edit);
}

TEST("Containers/TransparentStringLookup") {
    music::HashMap<loia::String, int> map;
    map.emplace("", 11);
    map.emplace("beta", 2);
    const auto beta = map.find(loia::StrView("beta"));
    REQUIRE(beta != map.end());
    CHECK(beta->second == 2);
    CHECK(map.find(loia::StrView("gamma")) == map.end());
    // A default StrView has a null data pointer; it must hash and compare like the empty key.
    const loia::StrView null_empty{};
    REQUIRE(null_empty.data() == nullptr);
    const auto empty = map.find(null_empty);
    REQUIRE(empty != map.end());
    CHECK(empty->second == 11);

    music::HashSet<loia::String> set;
    set.insert("token-1");
    CHECK(set.contains(loia::StrView("token-1")));
    CHECK(!set.contains(loia::StrView("token-2")));

    // Segmented storage keeps element addresses stable while it grows.
    music::SegmentedHashMap<loia::String, int> segmented;
    segmented.emplace("one", 11);
    const auto *one = &segmented.find(loia::StrView("one"))->second;
    for (int i = 0; i < 64; ++i) segmented.emplace(loia::format("k{}", i), i);
    CHECK(&segmented.find(loia::StrView("one"))->second == one);
}

TEST("Codecs/CanonicalNumbersAndFractions") {
    using music::api::detail::canonical_decimal;
    using music::api::detail::format_fraction;
    using music::api::detail::parse_fraction;
    CHECK(canonical_decimal<loia::u64>("18446744073709551615") == loia::Optional<loia::u64>(18446744073709551615ull));
    CHECK(!(canonical_decimal<loia::u64>("18446744073709551616").has_value()));
    static constexpr loia::StrView bad_decimals[] = {"01", "+1", "-0", "", "1x"};
    for (const loia::StrView text : bad_decimals) {
        CHECK(!(canonical_decimal<loia::i64>(text).has_value()), "{}", text.data());
    }
    CHECK(canonical_decimal<loia::i64>("-12") == loia::Optional<loia::i64>(-12));

    const auto three_eighths = parse_fraction("3/8");
    REQUIRE(three_eighths.has_value());
    CHECK(three_eighths->num == 3);
    CHECK(three_eighths->den == 8);
    const auto negative = parse_fraction("-1/4");
    REQUIRE(negative.has_value());
    CHECK(negative->num == -1);
    const auto zero = parse_fraction("0");
    REQUIRE(zero.has_value());
    CHECK(zero->num == 0);
    CHECK(zero->den == 1);
    static constexpr loia::StrView bad_fractions[] = {"1/0", "1/-2", "01/4", "1/2/3", "3", "/4", "1/"};
    for (const loia::StrView text : bad_fractions) {
        CHECK(!parse_fraction(text).has_value(), "{}", text.data());
    }

    CHECK(format_fraction({6, 8}) == "3/4");
    CHECK(format_fraction({6, 8}, false) == "6/8");
    CHECK(format_fraction({0, 5}) == "0");
    CHECK(format_fraction({-2, 4}) == "-1/2");
}

TEST("Codecs/EnumTablesNameAndFindTokens") {
    using music::api::HostErrorCode;
    using music::api::detail::args_wire::CheckpointAction;
    using music::api::detail::args_wire::LayoutMode;
    using music::api::detail::args_wire::ReadMode;
    using music::api::detail::args_wire::RuntimeScope;
    CHECK(music::json_enum_name(HostErrorCode::IO) == "Io");
    CHECK(music::json_enum_name(HostErrorCode::DEADLINE_EXCEEDED) == "DeadlineExceeded");
    CHECK(music::json_enum_find<HostErrorCode>("EngineFailure") == loia::Optional<HostErrorCode>(HostErrorCode::ENGINE_FAILURE));
    CHECK(!(music::json_enum_find<HostErrorCode>("engine_failure").has_value()));
    CHECK(!music::json_enum_find<ReadMode>("page_count"));
    CHECK(!music::json_enum_find<ReadMode>("describe"));
    CHECK(!music::json_enum_find<ReadMode>("lint"));
    CHECK(music::enum_choices<ReadMode>() ==
          music::json_obj(
              {{"type", "string"}, {"enum", music::json_array({"music", "outline", "elements", "properties", "audio_mix", "styles"})}}));
    CHECK(music::enum_choices<LayoutMode>() ==
          music::json_obj({{"type", "string"}, {"enum", music::json_array({"pages", "boxes", "lint", "drift"})}}));
    CHECK(music::enum_choices<RuntimeScope>() ==
          music::json_obj(
              {{"type", "string"},
               {"enum", music::json_array({"overview", "templates", "instruments", "types", "type", "styles", "ops", "configure"})}}));
    CHECK(music::json_enum_name(engrave::LintRule::LYRIC_CROWDING) == "lyric_crowding");
    CHECK(music::json_enum_name(engrave::LintRule::LYRIC_ON_TIED_NOTE) == "lyric_on_tied_note");
    CHECK(music::json_enum_name(engrave::LintRule::LYRIC_HYPHEN_BARLINE_COLLISION) == "lyric_hyphen_barline_collision");
    CHECK(music::json_enum_name(engrave::LintRule::TUPLET_ARTICULATION_COLLISION) == "tuplet_articulation_collision");
    CHECK(music::json_enum_name(engrave::LintRule::INTER_SYSTEM_PROXIMITY) == "inter_system_proximity");
    CHECK(music::enum_choices<CheckpointAction>() ==
          music::json_obj({{"type", "string"}, {"enum", music::json_array({"save", "restore", "drop", "list"})}}));
}

TEST("Vocabulary/HostWireStructsAndEnumCodec") {
    using namespace music::api::detail;
    using namespace music::api::detail::args_wire;

    // ScoreOpenArgs: single-sourced strict_ids default, enum decode, cross-field validation.
    const auto open_ok = loia::from_json_dom<ScoreOpenArgs>(
        music::json_obj({{"path", "scores/nocturne.mnx"}, {"format", "mnx"}, {"filename_hint", "nocturne.mnx"}}));
    REQUIRE(open_ok, "{}", open_ok.error().detail.c_str());
    REQUIRE(open_ok->path.has_value());
    CHECK(open_ok->path.value() == "scores/nocturne.mnx");
    CHECK(!open_ok->data.has_value());
    REQUIRE(open_ok->format.has_value());
    CHECK(open_ok->format.value() == engrave::Format::MNX);
    CHECK(!open_ok->strict_ids.has_value());

    const auto open_null_path = loia::from_json_dom<ScoreOpenArgs>(music::json_obj({{"path", nullptr}}));
    REQUIRE(!open_null_path);
    CHECK(open_null_path.error().code == loia::JsonErrorCode::ConstraintViolated);

    const auto open_both = loia::from_json_dom<ScoreOpenArgs>(music::json_obj({{"path", "a.mscz"}, {"data", "AAAA"}}));
    REQUIRE(!open_both);
    CHECK(open_both.error().code == loia::JsonErrorCode::ConstraintViolated);
    CHECK(decode_error(open_both.error()).message == "path: ambiguous source; expected exactly one of path or data");

    const auto open_bad_fmt = loia::from_json_dom<ScoreOpenArgs>(music::json_obj({{"path", "a.mscz"}, {"format", "aac"}}));
    REQUIRE(!open_bad_fmt);
    CHECK(open_bad_fmt.error().code == loia::JsonErrorCode::ConstraintViolated);
    CHECK(decode_error(open_bad_fmt.error()).message == "format: invalid choice; expected a listed token");

    // RuntimeArgs: single-sourced scope default, configure auto-inference, and selector invariants.
    const auto info_default = loia::from_json_dom<RuntimeArgs>(music::make_object());
    REQUIRE(info_default, "{}", info_default.error().detail.c_str());
    CHECK(!info_default->scope);
    CHECK(!info_default->query.has_value());

    const auto info_null_scope = loia::from_json_dom<RuntimeArgs>(music::json_obj({{"scope", nullptr}}));
    REQUIRE(info_null_scope);
    CHECK(!info_null_scope->scope);

    const auto info_bad_selector = loia::from_json_dom<RuntimeArgs>(music::json_obj({{"scope", "overview"}, {"query", "piano"}}));
    REQUIRE(!info_bad_selector);
    CHECK(decode_error(info_bad_selector.error()).message ==
          "query: invalid selector; expected scope instruments, styles, types, templates or ops");

    const auto info_configure_auto = loia::from_json_dom<RuntimeArgs>(music::json_obj({{"add_font", "custom.ttf"}}));
    REQUIRE(info_configure_auto, "{}", info_configure_auto.error().detail.c_str());
    CHECK(!info_configure_auto->scope);
    REQUIRE(info_configure_auto->add_font.has_value());
    CHECK(info_configure_auto->add_font->value == "custom.ttf");

    const auto info_configure_empty = loia::from_json_dom<RuntimeArgs>(music::json_obj({{"scope", "configure"}}));
    REQUIRE(!info_configure_empty);
    CHECK(decode_error(info_configure_empty.error()).message.contains("empty configuration"));

    const auto info_drums_bad = loia::from_json_dom<RuntimeArgs>(music::json_obj({{"scope", "types"}, {"include_drums", true}}));
    REQUIRE(!info_drums_bad);
    CHECK(decode_error(info_drums_bad.error()).message == "include_drums: invalid selector; expected scope instruments");

    const auto info_schemas_ok = loia::from_json_dom<RuntimeArgs>(music::json_obj({{"scope", "ops"}, {"include_schemas", true}}));
    REQUIRE(info_schemas_ok, "{}", info_schemas_ok.error().detail.c_str());
    CHECK(info_schemas_ok->include_schemas == loia::Optional<bool>(true));
    const auto info_schemas_bad = loia::from_json_dom<RuntimeArgs>(music::json_obj({{"scope", "types"}, {"include_schemas", true}}));
    REQUIRE(!info_schemas_bad);
    CHECK(decode_error(info_schemas_bad.error()).message == "include_schemas: invalid selector; expected scope ops");
    const auto info_schemas_cfg =
        loia::from_json_dom<RuntimeArgs>(music::json_obj({{"add_font", "custom.ttf"}, {"include_schemas", true}}));
    REQUIRE(!info_schemas_cfg);
    CHECK(decode_error(info_schemas_cfg.error()).message == "arguments: invalid parameter for configure scope");

    // WireKeySig: fifths -7..7 and musical key names (major/minor, ASCII and Unicode accidentals).
    const loia::Pair<Json, music::i32> good_keys[] = {
        {Json(0), 0},
        {Json(-7), -7},
        {Json(7), 7},
        {Json("C"), 0},
        {Json("Eb"), -3},
        {Json("F#m"), 3},
        {Json("Dm"), -1},
        {Json("Bb"), -2},
        {Json("G"), 1},
        {Json("Am"), 0},
        {Json("C#"), 7},
        {Json("Cb"), -7},
        {Json("E\xe2\x99\xad"), -3},
        {Json("F\xe2\x99\xafm"), 3},
        {Json("D minor"), -1},
        {Json("Eb major"), -3},
    };
    for (const auto &[input, expected] : good_keys) {
        const auto decoded = loia::from_json_dom<WireKeySig>(input);
        REQUIRE(decoded, "{}: {}", music::dump_json(input), decoded.error().detail.c_str());
        CHECK(decoded->fifths == expected, "{}", music::dump_json(input));
    }
    const Json bad_keys[] = {Json(-8), Json(8), Json(""), Json("H"), Json("G#"), Json("Fb"), Json("Cmaj7")};
    for (const auto &bad : bad_keys) {
        CHECK(!loia::from_json_dom<WireKeySig>(bad), "{}", music::dump_json(bad));
    }

    // ExportOptionsWire: unified expand_repeats, WireBitDepth check, retired mixer fields rejected.
    const auto opts_ok = loia::from_json_dom<ExportOptionsWire>(
        music::json_obj({{"bit_depth", "24"}, {"expand_repeats", true}, {"reverb", false}, {"reverb_send", 0.25}, {"sample_rate", 48000}}));
    REQUIRE(opts_ok, "{}", opts_ok.error().detail.c_str());
    REQUIRE(opts_ok->bit_depth.has_value());
    CHECK(opts_ok->bit_depth->value == 24);
    CHECK(opts_ok->expand_repeats == loia::Optional<bool>(true));
    CHECK(opts_ok->reverb == loia::Optional<bool>(false));
    for (const auto *retired_opt : loia::Array{"tracks", "master_volume_db", "master_balance", "midi_expand_repeats", "use_repeats"}) {
        CHECK(!loia::from_json_dom<ExportOptionsWire>(music::json_obj({{retired_opt, 1}})), "{}", retired_opt);
    }

    // ScoreExportWire: single format+path vs batch outputs[], mutually exclusive.
    const auto batch_ok = loia::from_json_dom<ScoreExportWire>(music::json_obj(
        {{"document", "d1"},
         {"outputs",
          music::json_array(
              {music::json_obj({{"format", "pdf"}, {"path", "out.pdf"}}),
               music::json_obj({{"format", "midi"}, {"path", "out.mid"}, {"options", music::json_obj({{"expand_repeats", true}})}})})}}));
    REQUIRE(batch_ok, "{}", batch_ok.error().detail.c_str());
    REQUIRE(batch_ok->outputs.has_value());
    CHECK(batch_ok->outputs->size() == 2u);
    CHECK(!loia::from_json_dom<ScoreExportWire>(
        music::json_obj({{"document", "d1"},
                         {"format", "pdf"},
                         {"path", "a.pdf"},
                         {"outputs", music::json_array({music::json_obj({{"format", "midi"}, {"path", "b.mid"}})})}})));
    CHECK(!loia::from_json_dom<ScoreExportWire>(music::json_obj({{"document", "d1"}, {"outputs", music::make_array()}})));

    // WireBitDepth accepts "float32" (32) and string/integer 16, 24, 32, and rejects 0, 12, and other tokens.
    const loia::Pair<Json, music::i32> good_depths[] = {
        {Json("float32"), 32}, {Json("16"), 16}, {Json(16), 16}, {Json("24"), 24}, {Json(24), 24}, {Json("32"), 32}, {Json(32), 32},
    };
    for (const auto &[input, expected] : good_depths) {
        const auto decoded = loia::from_json_dom<ExportOptionsWire>(music::json_obj({{"bit_depth", input}}));
        REQUIRE(decoded, "{}: {}", music::dump_json(input), decoded.error().detail.c_str());
        REQUIRE(decoded->bit_depth.has_value());
        CHECK(decoded->bit_depth->value == expected, "{}", music::dump_json(input));
    }
    const Json bad_depths[] = {Json(0), Json(12), Json("0"), Json("float64"), Json(16.5)};
    for (const auto &bad : bad_depths) {
        const auto opts_bad_depth = loia::from_json_dom<ExportOptionsWire>(music::json_obj({{"bit_depth", bad}}));
        REQUIRE(!opts_bad_depth, "{}", music::dump_json(bad));
        CHECK(decode_error(opts_bad_depth.error(), "options").message ==
              "options.bit_depth: invalid bit depth; expected float32, 16, 24 or 32");
    }

    const auto opts_null_depth = loia::from_json_dom<ExportOptionsWire>(music::json_obj({{"bit_depth", nullptr}}));
    REQUIRE(opts_null_depth);
    CHECK(!opts_null_depth->bit_depth);

    // Color codec: #RRGGBB, #RRGGBBAA, {r,g,b} (default a=255), {r,g,b,a}.
    const auto hex6 = loia::from_json_dom<engrave::Color>(Json("#1234AB"));
    REQUIRE(hex6);
    CHECK((hex6->r == 0x12 && hex6->g == 0x34 && hex6->b == 0xAB && hex6->a == 0xFF));
    const auto hex8 = loia::from_json_dom<engrave::Color>(Json("#1234ab80"));
    REQUIRE(hex8);
    CHECK((hex8->r == 0x12 && hex8->g == 0x34 && hex8->b == 0xAB && hex8->a == 0x80));
    const auto rgb3 = loia::from_json_dom<engrave::Color>(music::json_obj({{"r", 10}, {"g", 20}, {"b", 30}}));
    REQUIRE(rgb3);
    CHECK((rgb3->r == 10 && rgb3->g == 20 && rgb3->b == 30 && rgb3->a == 255));
    CHECK(!loia::from_json_dom<engrave::Color>(Json("#12345")));
    CHECK(!loia::from_json_dom<engrave::Color>(Json("#GGGGGG")));

    // CheckpointArgs: save/restore/drop require name; list rejects name; expected_revision accepts string or int.
    const auto cp_save = loia::from_json_dom<CheckpointArgs>(
        music::json_obj({{"document", "d1"}, {"action", "save"}, {"name", "v1"}, {"expected_revision", "3"}}));
    REQUIRE(cp_save, "{}", cp_save.error().detail.c_str());
    CHECK(cp_save->action == CheckpointAction::SAVE);
    REQUIRE(cp_save->name.has_value());
    CHECK(*cp_save->name == "v1");
    REQUIRE(cp_save->expected_revision.has_value());
    CHECK(cp_save->expected_revision->value == 3u);

    const auto cp_list =
        loia::from_json_dom<CheckpointArgs>(music::json_obj({{"document", "d1"}, {"action", "list"}, {"expected_revision", 4}}));
    REQUIRE(cp_list, "{}", cp_list.error().detail.c_str());
    CHECK(cp_list->action == CheckpointAction::LIST);
    CHECK(!cp_list->name.has_value());
    REQUIRE(cp_list->expected_revision.has_value());
    CHECK(cp_list->expected_revision->value == 4u);

    const auto cp_list_named =
        loia::from_json_dom<CheckpointArgs>(music::json_obj({{"document", "d1"}, {"action", "list"}, {"name", "v1"}}));
    REQUIRE(!cp_list_named);
    CHECK(decode_error(cp_list_named.error()).message == "name: invalid for action; expected name only for save, restore or drop");

    for (const auto *action : loia::Array{"save", "restore", "drop"}) {
        const auto cp_unnamed = loia::from_json_dom<CheckpointArgs>(music::json_obj({{"document", "d1"}, {"action", action}}));
        REQUIRE(!cp_unnamed, "{}", action);
        CHECK(decode_error(cp_unnamed.error()).message == "name: missing field; expected a checkpoint name");
    }

    // QueryFilterWire: measure/bar and count; retired range fields are rejected.
    const auto qf_ok = loia::from_json_dom<QueryFilterWire>(music::json_obj({{"measure", 2}, {"count", 3}}));
    REQUIRE(qf_ok, "{}", qf_ok.error().detail.c_str());
    CHECK(qf_ok->measure == loia::Optional<music::i32>(2));
    CHECK(qf_ok->count == loia::Optional<music::i32>(3));
    const auto qf_bar = loia::from_json_dom<QueryFilterWire>(music::json_obj({{"bar", 0}, {"count", 1}}));
    REQUIRE(qf_bar, "{}", qf_bar.error().detail.c_str());
    CHECK(qf_bar->bar == loia::Optional<music::i32>(0));
    CHECK(!loia::from_json_dom<QueryFilterWire>(music::json_obj({{"measure", 1}, {"bar", 1}})));
    for (const auto *retired :
         loia::Array{"first_measure", "measure_count", "excerpt", "from_measure", "to_measure", "from_tick", "to_tick"}) {
        CHECK(!loia::from_json_dom<QueryFilterWire>(music::json_obj({{retired, 1}})), "{}", retired);
    }

    // ExportFormatWire: text and DOM enum decode match wire error wording required by audio facade tests.
    const auto fmt_text = loia::from_json<ExportFormatWire>(R"("opus")");
    REQUIRE(fmt_text, "{}", fmt_text.error().detail.c_str());
    CHECK(*fmt_text == ExportFormatWire::OPUS);
    const auto fmt_bad = loia::from_json_dom<ExportFormatWire>(music::Json("aac"));
    REQUIRE(!fmt_bad);
    CHECK(decode_error(fmt_bad.error(), "format").message == "format: invalid choice; expected a listed token");

    // Consolidated engrave:: reflection metadata produces sorted-key JSON.
    const engrave::PositionElement pos{7, 1.5, 2.5, 3.0, 4.0, 0};
    CHECK(loia::to_json(pos) == R"({"id":7,"page":0,"sx":3,"sy":4,"x":1.5,"y":2.5})");
    const engrave::ExportWarning warning(loia::String("W1"), loia::String("dropped"),
                                         engrave::ExportWarningObject{loia::String("part"), loia::String("A_A")});
    CHECK(music::dump_json(loia::to_json_dom(warning)) == R"({"code":"W1","message":"dropped","object":{"id":"A_A","kind":"part"}})");
}

TEST("Vocabulary/DecodeErrorMappingAndJsonGuards") {
    using music::api::detail::decode_error;
    using music::api::detail::ExportOptionsWire;
    using music::api::detail::args_wire::ScoreCloseArgs;
    using music::api::detail::args_wire::ScoreOpenArgs;

    // Drive real header-only wire decoders so fault wording stays harmonized without pulling @engrave.
    const auto not_obj = loia::from_json_dom<ScoreCloseArgs>(music::Json(123));
    REQUIRE(!not_obj);
    CHECK(decode_error(not_obj.error()).message == "arguments: wrong type; expected an object");

    const auto missing_doc = loia::from_json_dom<ScoreCloseArgs>(music::make_object());
    REQUIRE(!missing_doc);
    CHECK(decode_error(missing_doc.error()).message == "document: missing field; expected a value");

    const auto bad_type_doc = loia::from_json_dom<ScoreCloseArgs>(music::json_obj({{"document", 42}}));
    REQUIRE(!bad_type_doc);
    CHECK(decode_error(bad_type_doc.error()).message == "document: wrong type; expected a string");

    const auto unknown_key = loia::from_json_dom<ScoreCloseArgs>(music::json_obj({{"document", "d1"}, {"extra", true}}));
    REQUIRE(!unknown_key);
    CHECK(decode_error(unknown_key.error()).message == "extra: unknown field; expected a supported parameter");

    const auto bad_bool = loia::from_json_dom<ScoreOpenArgs>(music::json_obj({{"path", "a.mscz"}, {"strict_ids", "yes"}}));
    REQUIRE(!bad_bool);
    CHECK(decode_error(bad_bool.error()).message == "strict_ids: wrong type; expected true or false");

    const auto bad_tracks = loia::from_json_dom<ExportOptionsWire>(music::json_obj({{"tracks", 7}}));
    REQUIRE(!bad_tracks);
    CHECK(decode_error(bad_tracks.error(), "options").message == "options.tracks: unknown field; expected a supported parameter");

    const auto bad_staves = loia::from_json_dom<music::api::detail::QueryFilterWire>(music::json_obj({{"staves", 7}}));
    REQUIRE(!bad_staves);
    CHECK(decode_error(bad_staves.error()).message == "staves: wrong type; expected an array");

    const auto dup_key = loia::from_json<ScoreCloseArgs>(R"({"document":"d1","document":"d2"})");
    REQUIRE(!dup_key);
    CHECK(decode_error(dup_key.error()).message == "document: duplicate field; expected unique keys");

    // Unknown field names containing NUL are truncated before emitting the wire diagnostic.
    loia::JsonObject nul_obj = loia::JsonObject::sorted();
    nul_obj.set("document", music::Json("d1"));
    nul_obj.set(loia::StrView("bad\0tail", 8), music::Json(1));
    const auto nul_unknown = loia::from_json_dom<ScoreCloseArgs>(music::Json(loia::move(nul_obj)));
    REQUIRE(!nul_unknown);
    CHECK(decode_error(nul_unknown.error()).message == "bad");

    music::Json not_array = music::make_object();
    CHECK(!music::json_push(not_array, 1));
    music::Json not_object = music::make_array();
    CHECK(!music::json_set(not_object, "k", 1));
}

} // namespace
