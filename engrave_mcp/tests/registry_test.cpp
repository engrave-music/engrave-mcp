#include "registry.h"

#include <gtest/gtest.h>
#include <loia/fmt.h>
#include <loia/io.h>
#include <loia/json_reflect.h>
#include <loia/optional.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/utility.h>
#include <loia/variant.h>

#include "arguments.h"
#include "containers.h"
#include "schema_defs.h"
#include "tests/test_json.h"
#include "tool_result.h"
#include "types.h"

namespace {
using namespace music::api;

Json unwrap_tool_result(Json payload) {
    auto res = music::make_tool_result(loia::move(payload));
    if (!res) {
        ADD_FAILURE() << res.error().c_str();
        loia::panic(res.error());
    }
    return loia::move(*res);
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
    Json legacy_response = music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", unwrap_tool_result(payload)}});
    EXPECT_LE(music::dump_json(legacy_response).size() + 1, limit);
    Json modern_response = legacy_response;
    music::add_modern_result_fields(music::json_at(modern_response, "result"));
    EXPECT_LE(music::dump_json(modern_response).size() + 1, limit);

    Json paths = music::make_array();
    for (const auto &entry : payload["artifacts"].elements()) music::json_push(paths, music::json_at(entry, "path"));
    Json fallback_result = unwrap_tool_result(music::json_obj({{"ok", false},
                                                               {"error", music::json_obj({{"code", "EngineFailure"},
                                                                                          {"message", "Completed export wrapper failed"},
                                                                                          {"published_artifacts", loia::move(paths)}})}}));
    music::add_modern_result_fields(fallback_result);
    Json fallback_response = music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(fallback_result)}});
    EXPECT_LE(music::dump_json(fallback_response).size() + 1, limit);

    const Json small = music::json_obj(
        {{"ok", true}, {"source_revision", "1"}, {"artifacts", music::json_array({artifact})}, {"export_warnings", music::make_array()}});
    Json small_result = unwrap_tool_result(small);
    music::add_modern_result_fields(small_result);
    Json small_response = music::json_obj({{"jsonrpc", "2.0"}, {"id", id}, {"result", loia::move(small_result)}});
    EXPECT_LE(music::dump_json(small_response).size() + 1, music::export_report_bound(small));
}

TEST(Registry, MusicSummaryAndTypedEvents) {
    Json bar = music::json_obj({{"measure", 1}, {"duration", "3/4"}});
    const Json payload =
        music::json_obj({{"ok", true}, {"revision", "2"}, {"summary", "Bar 1  s1v1 Eb4:3/4"}, {"measures", music::json_array({bar})}});
    auto result = unwrap_tool_result(payload);
    EXPECT_EQ(music::json_sv(result["content"][0]["text"]), "Bar 1  s1v1 Eb4:3/4");
    EXPECT_EQ(music::json_as<Json>(result["structuredContent"]["measures"][0]), bar);
    EXPECT_FALSE(result["structuredContent"].contains("summary"));
    const Json large = music::json_obj({{"ok", true}, {"types", music::json_array(loia::String::repeated('x', 300u * 1024u))}});
    const auto large_structured = unwrap_tool_result(large);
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
    const auto wrapped = music::dump_json(unwrap_tool_result(payload));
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

TEST(Registry, ToolLookup) {
    EXPECT_TRUE(validate_registry());
    const auto *exporter = find_tool("score_export");
    ASSERT_NE(exporter, nullptr);
    EXPECT_EQ(exporter->handler, HandlerId::EXPORT);
    const auto *phrase = find_tool("score_write_phrase");
    ASSERT_NE(phrase, nullptr);
    EXPECT_EQ(phrase->handler, HandlerId::WRITE_PHRASE);
    EXPECT_EQ(find_tool("runtime_job"), nullptr);
    EXPECT_EQ(find_tool("unknown"), nullptr);
}

TEST(Containers, TransparentStringLookup) {
    music::HashMap<loia::String, int> map;
    map.emplace("", 11);
    map.emplace("beta", 2);
    const auto beta = map.find(loia::StrView("beta"));
    ASSERT_NE(beta, map.end());
    EXPECT_EQ(beta->second, 2);
    EXPECT_EQ(map.find(loia::StrView("gamma")), map.end());
    // A default StrView has a null data pointer; it must hash and compare like the empty key.
    const loia::StrView null_empty{};
    ASSERT_EQ(null_empty.data(), nullptr);
    const auto empty = map.find(null_empty);
    ASSERT_NE(empty, map.end());
    EXPECT_EQ(empty->second, 11);

    music::HashSet<loia::String> set;
    set.insert("token-1");
    EXPECT_TRUE(set.contains(loia::StrView("token-1")));
    EXPECT_FALSE(set.contains(loia::StrView("token-2")));

    // Segmented storage keeps element addresses stable while it grows.
    music::SegmentedHashMap<loia::String, int> segmented;
    segmented.emplace("one", 11);
    const auto *one = &segmented.find(loia::StrView("one"))->second;
    for (int i = 0; i < 64; ++i) segmented.emplace(loia::format("k{}", i), i);
    EXPECT_EQ(&segmented.find(loia::StrView("one"))->second, one);
}

TEST(Codecs, CanonicalNumbersAndFractions) {
    using music::api::detail::canonical_decimal;
    using music::api::detail::format_fraction;
    using music::api::detail::parse_fraction;
    EXPECT_EQ(canonical_decimal<loia::u64>("18446744073709551615"), loia::Optional<loia::u64>(18446744073709551615ull));
    EXPECT_FALSE(canonical_decimal<loia::u64>("18446744073709551616").has_value());
    for (const loia::StrView text : {"01", "+1", "-0", "", "1x"}) {
        EXPECT_FALSE(canonical_decimal<loia::i64>(text).has_value()) << text.data();
    }
    EXPECT_EQ(canonical_decimal<loia::i64>("-12"), loia::Optional<loia::i64>(-12));

    const auto three_eighths = parse_fraction("3/8");
    ASSERT_TRUE(three_eighths.has_value());
    EXPECT_EQ(three_eighths->num, 3);
    EXPECT_EQ(three_eighths->den, 8);
    const auto negative = parse_fraction("-1/4");
    ASSERT_TRUE(negative.has_value());
    EXPECT_EQ(negative->num, -1);
    const auto zero = parse_fraction("0");
    ASSERT_TRUE(zero.has_value());
    EXPECT_EQ(zero->num, 0);
    EXPECT_EQ(zero->den, 1);
    for (const loia::StrView text : {"1/0", "1/-2", "01/4", "1/2/3", "3", "/4", "1/"}) {
        EXPECT_FALSE(parse_fraction(text).has_value()) << text.data();
    }

    EXPECT_EQ(format_fraction({6, 8}), "3/4");
    EXPECT_EQ(format_fraction({6, 8}, false), "6/8");
    EXPECT_EQ(format_fraction({0, 5}), "0");
    EXPECT_EQ(format_fraction({-2, 4}), "-1/2");
}

TEST(Codecs, EnumTablesNameAndFindTokens) {
    using music::api::HostErrorCode;
    using music::api::detail::args_wire::QueryMode;
    EXPECT_EQ(music::json_enum_name(HostErrorCode::IO), "Io");
    EXPECT_EQ(music::json_enum_name(HostErrorCode::DEADLINE_EXCEEDED), "DeadlineExceeded");
    EXPECT_EQ(music::json_enum_find<HostErrorCode>("EngineFailure"), loia::Optional<HostErrorCode>(HostErrorCode::ENGINE_FAILURE));
    EXPECT_FALSE(music::json_enum_find<HostErrorCode>("engine_failure").has_value());
    EXPECT_EQ(music::json_enum_find<QueryMode>("page_count"), loia::Optional<QueryMode>(QueryMode::PAGE_COUNT));
    EXPECT_EQ(music::enum_choices<QueryMode>(),
              music::json_obj({{"type", "string"}, {"enum", music::json_array({"elements", "properties", "page_count", "audio_tracks"})}}));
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
    EXPECT_EQ(loia::get<loia::String>(opts_ok->tracks.value()[0].soundfont.value()), "piano.sf3");
    ASSERT_TRUE(opts_ok->tracks.value()[1].soundfont.has_value());
    EXPECT_EQ(loia::get<music::i32>(opts_ok->tracks.value()[1].soundfont.value()), 0);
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
    EXPECT_FALSE(music::json_push(not_array, 1));
    music::Json not_object = music::make_array();
    EXPECT_FALSE(music::json_set(not_object, "k", 1));
}

} // namespace

int main(int argc, char **argv) {
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
