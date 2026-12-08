#include <loia/algo.h>
#include <loia/atomic.h>
#include <loia/expected.h>
#include <loia/limits.h>
#include <loia/thread.h>
#include <loia/time.h>
#include <loia/utility.h>
#include <loia/variant.h>

#include "engine_eh_bridge.h"
#include "op_defs.h"
#include "tests/host_api_test_support.h"

using namespace host_api_test;
using music::api::HostApi;
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

TEST_F(HostApiTest, RuntimeOperationExamplesDecodeAndAddAnArticulation) {
    auto &api = session();
    const auto unknown = api.runtime_info(json_obj({{"scope", "type"}, {"type", "AbsentType"}}));
    ASSERT_EQ(unknown.size(), 2u) << music::dump_json(unknown);
    EXPECT_EQ(json_at(unknown, "ok"), false);
    EXPECT_EQ(json_at(json_at(unknown, "error"), "code"), "NotFound");

    const auto doc = json_at(ok(api, "score_create", music::make_object()), "document");
    music::api::ValueCatalogue catalogue;
    catalogue.properties.insert_or_assign(loia::String("visible"), engrave::ValueKind::BOOL);
    catalogue.properties.insert_or_assign(loia::String("symbol"), engrave::ValueKind::ENUM);
    catalogue.styles.insert_or_assign(loia::String("pageWidth"), engrave::ValueKind::REAL);
    const auto ops_resp = ok(api, "runtime_info", json_obj({{"scope", "ops"}}));
    const auto ops = ops_resp["ops"].elements();
    // Each engrave::Op alternative appears once, and its published example decodes back to that alternative.
    for (const auto name : music::api::operation_names) {
        const auto same_op = [&](const Json &entry) { return json_at(entry, "op") == name; };
        EXPECT_EQ(loia::count_if(ops.begin(), ops.end(), same_op), 1u) << name;
        const auto entry = loia::find_if(ops.begin(), ops.end(), same_op);
        ASSERT_NE(entry, ops.end()) << name;
        const auto decoded = decode_ops(music::json_array({json_at(*entry, "example")}), catalogue);
        ASSERT_TRUE(decoded) << name << ": " << decoded.error().message;
        EXPECT_EQ(music::api::operation_names[decoded->ops[0].index()], name);
    }
    const auto selected = json_at(ok(api, "runtime_info", json_obj({{"scope", "ops"}, {"op", "add"}})), "ops");
    ASSERT_EQ(selected.size(), 1u);
    const auto example = json_at(selected[0], "example");
    ASSERT_EQ(json_at(example, "anchor"), json_obj({{"measure", 1}}));
    const auto entered =
        ok(api, "score_edit",
           json_obj({{"document", doc},
                     {"detail", true},
                     {"ops", music::json_array({json_obj({{"op", "enter_notes"},
                                                          {"at", json_obj({{"measure", 1}})},
                                                          {"duration", "1/4"},
                                                          {"pitches", music::json_array({json_obj({{"pitch", 60}})})}})})}}));
    const auto added = ok(api, "score_edit", json_obj({{"document", doc}, {"ops", music::json_array({example})}}));
    EXPECT_EQ(json_at(added, "applied"), 1);
    const auto marks =
        ok(api, "score_query",
           json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Articulation"})}})}}));
    ASSERT_EQ(json_at(marks, "elements").size(), 1u);
    EXPECT_EQ(json_at(marks["elements"][0], "parent"), json_as<Json>(entered["ops"][0]["created"][0]));
}

TEST_F(HostApiTest, InstrumentFilterAndDrumMetadata) {
    auto &api = session();
    const auto lookup = [&](loia::StrView query) {
        const auto result = api.runtime_info(json_obj({{"scope", "instruments"}, {"query", query}}));
        EXPECT_EQ(json_at(result, "ok"), true) << music::dump_json(result);
        return music::json_value<Json>(result, "instruments", music::make_array());
    };
    const auto bass_drums = lookup("bAsS-dRuM");
    EXPECT_EQ(bass_drums, lookup("bass-drum"));
    EXPECT_LT(bass_drums.size(), lookup("").size());
    EXPECT_TRUE(lookup("no-such-instrument").empty());
    const auto instruments = bass_drums.elements();
    const auto bass = loia::find_if(instruments.begin(), instruments.end(), [](const Json &i) { return json_at(i, "id") == "bass-drum"; });
    ASSERT_NE(bass, instruments.end());
    EXPECT_EQ(json_at(*bass, "uses_drumset"), true);
    EXPECT_EQ(json_at(*bass, "transpose"), json_obj({{"diatonic", 0}, {"chromatic", 0}}));
    const auto drums = json_at(*bass, "drums");
    ASSERT_EQ(drums.size(), 1u);
    EXPECT_EQ(drums.elements()[0], json_obj({{"key", 36}, {"name", "Concert Bass Drum"}, {"line", 0}, {"voice", 1}}));
    error(api, "runtime_info", json_obj({{"query", "bass-drum"}}), "InvalidArgument");
    error(api, "runtime_info", json_obj({{"scope", "templates"}, {"query", "bass-drum"}}), "InvalidArgument");
}

TEST(HostApi, ToolContractRuntimeAndMetadata) {
    ASSERT_EQ(g_args.size(), 4u) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    const auto paths = contract_paths();
    engrave::EngineOptions options;
    options.resources = paths.assets;
    music::api::ExportLimits configured;
    configured.output_bytes = 234567;
    configured.deadline = loia::Duration::ms(3456);
    auto made = HostApi::create(options, configured);
    ASSERT_TRUE(made) << made.error().message;
    auto &host = **made;

    auto info = ok(host, "runtime_info", json_obj({{"scope", "templates"}}));
    ASSERT_TRUE(json_at(info, "tool_revision") == "3" && !json_at(info, "templates").empty()) << "runtime catalogue is empty";
    const auto &limits = json_at(info, "limits");
    ASSERT_TRUE(json_at(limits, "output_bytes") == 234567 && json_at(limits, "deadline_ms") == 3456 &&
                json_at(limits, "transport_request_bytes") == 4194304)
        << "runtime limits differ from configuration";
    for (const auto *field : {"title", "subtitle", "composer", "lyricist"}) {
        for (const char *text : {"bad\xef\xbf\xbe", "bad\xef\xbf\xbf", "bad\x01"}) {
            Json invalid_create = json_obj({{"template_id", "Treble_Clef"}, {field, text}});
            error(host, "score_create", invalid_create, "InvalidArgument");
        }
    }
    auto created = ok(host, "score_create", json_obj({{"template_id", "Treble_Clef"}, {"title", "Store test"}}));
    auto doc = json_at(created, "document");
    ASSERT_TRUE(json_at(created, "revision") == "1") << "new revision differs from 1";
    auto outline = ok(host, "score_outline", json_obj({{"document", doc}, {"expected_revision", "1"}}));
    ASSERT_TRUE(json_at(json_at(outline, "outline"), "title") == "Store test") << "template metadata missing";
    auto measure = music::json_string(json_at(json_at(json_at(outline, "outline"), "measures")[0], "id"));
    const Json phrase_lane = json_obj({{"measure", 1}, {"content", "Eb4"}});
    loia::Atomic<bool> cancelled{true};
    auto interrupted = host.write_phrase(json_obj({{"document", doc}, {"lanes", music::json_array({phrase_lane})}}), &cancelled);
    EXPECT_EQ(json_at(json_at(interrupted, "error"), "code"), "Cancelled");
    auto after_cancel = host.read_music(json_obj({{"document", doc}, {"count", 1}, {"expected_revision", "1"}}));
    EXPECT_TRUE(json_as<bool>(json_at(after_cancel, "ok")));
    EXPECT_TRUE(json_as<bool>(json_at(json_at(json_at(json_at(after_cancel, "measures")[0], "voices")[0], "events")[0], "rest")));
    auto foreign = error(host, "score_outline", json_obj({{"document", "doc-foreign-1"}}), "NotFound");
    ASSERT_TRUE(json_at(json_at(foreign, "error"), "document") == "doc-foreign-1") << "foreign document omitted";
    auto conflict = error(host, "score_outline", json_obj({{"document", doc}, {"expected_revision", "2"}}), "RevisionConflict");
    ASSERT_TRUE(json_at(json_at(conflict, "error"), "current_revision") == "1") << "read conflict omitted current revision";
    error(host, "score_query", json_obj({{"document", doc}, {"mode", "elements"}, {"expected_revision", "18446744073709551616"}}),
          "InvalidArgument");
    error(host, "score_query", json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"unknown", 1}})}}),
          "InvalidArgument");
    auto no_op = ok(host, "score_edit", json_obj({{"document", doc}, {"expected_revision", "1"}, {"ops", music::make_array()}}));
    ASSERT_TRUE(json_at(no_op, "revision") == "1") << "empty batch changed the revision";
    error(host, "score_edit", json_obj({{"document", doc}, {"expected_revision", "0"}, {"ops", music::make_array()}}), "RevisionConflict");

    auto elements = ok(host, "score_query", json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"limit", 1}})}}));
    ASSERT_TRUE(!json_at(elements, "elements").empty()) << "element query is empty";
    ASSERT_TRUE(json_as<loia::usize>(json_at(elements, "total")) > 1 && json_at(elements, "next_cursor") == 1)
        << "query did not expose its next page";
    auto next_page =
        ok(host, "score_query",
           json_obj(
               {{"document", doc}, {"mode", "elements"}, {"expected_revision", "1"}, {"query", json_obj({{"limit", 1}, {"cursor", 1}})}}));
    ASSERT_TRUE(json_at(next_page, "elements").size() == 1 &&
                json_at(json_at(next_page, "elements")[0], "id") != json_at(json_at(elements, "elements")[0], "id"))
        << "pagination did not advance";
    ok(host, "score_query", json_obj({{"document", doc}, {"mode", "properties"}, {"target", idref(measure)}}));
    ok(host, "score_query", json_obj({{"document", doc}, {"mode", "audio_tracks"}}));
    ok(host, "runtime_info", json_obj({{"scope", "types"}}));
    ok(host, "runtime_info", json_obj({{"scope", "type"}, {"type", "Note"}}));
    ok(host, "runtime_info", json_obj({{"scope", "styles"}}));
    error(host, "runtime_info", json_obj({{"scope", "type"}, {"type", "NoSuchType"}}), "NotFound");
    bool visited = false;
    auto visit = host.with_document(music::json_sv(doc), 1, [&](engrave::Document &d) -> music::api::Result<void> {
        visited = d.revision() == 1;
        return {};
    });
    ASSERT_TRUE(visit && visited) << "with_document did not visit owner document";
    auto guarded = host.with_document(music::json_sv(doc), 1, [&](engrave::Document &) -> music::api::Result<void> {
        error(host, "score_close", json_obj({{"document", doc}}), "InvalidArgument");
        return {};
    });
    ASSERT_TRUE(bool(guarded)) << "with_document did not guard its document's lifetime";
    ASSERT_TRUE(!host.with_document(music::json_sv(doc), 2, [](engrave::Document &) -> music::api::Result<void> { return {}; }))
        << "with_document ignored revision";
    Json wrong_thread;
    loia::Thread other([&] { wrong_thread = host.outline(json_obj({{"document", doc}})); });
    other.join();
    ASSERT_TRUE(json_at(json_at(wrong_thread, "error"), "code") == "EngineFailure") << "wrong-thread call reached the engine";
}

TEST(HostApi, ToolContractDecodeOpsAndErrors) {
    ASSERT_EQ(g_args.size(), 4u) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    const auto paths = contract_paths();
    auto made = HostApi::create({.resources = paths.assets});
    ASSERT_TRUE(made) << made.error().message;
    auto &host = **made;

    // This fixture has consecutive quarter-note segments, which are the
    // existing positions the public EnterNotes address API requires.
    auto editable = ok(host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}}));
    const auto doc = json_at(editable, "document");
    const auto measure = music::json_string(
        json_at(json_at(json_at(ok(host, "score_outline", json_obj({{"document", doc}})), "outline"), "measures")[0], "id"));

    // Independent examples cover every declared Op variant and strict decoding.
    const Json r = idref(measure), a = address(measure, "0", "1"), f = fraction("1", "4");
    const Json samples = music::json_array(
        {json_obj({{"op", "set_property"}, {"target", r}, {"property", "color"}, {"value", nullptr}}),
         json_obj({{"op", "reset_property"}, {"target", r}, {"property", "color"}}),
         json_obj({{"op", "set_style"}, {"style", "staffDistance"}, {"value", 9.0}}),
         json_obj({{"op", "enter_notes"}, {"at", a}, {"duration", f}, {"pitches", music::json_array({json_obj({{"pitch", 60}})})}}),
         json_obj({{"op", "set_pitch"}, {"note", r}, {"pitch", 62}}),
         json_obj({{"op", "set_duration"}, {"chord_rest", r}, {"duration", f}}),
         json_obj({{"op", "remove"}, {"target", r}}),
         json_obj({{"op", "insert_measures"}, {"count", 1}}),
         json_obj({{"op", "remove_measures"}, {"first", r}, {"last", r}}),
         json_obj({{"op", "set_time_sig"}, {"measure", r}, {"sig", f}}),
         json_obj({{"op", "set_key_sig"}, {"measure", r}, {"key", 1}}),
         json_obj({{"op", "insert_clef"}, {"at", a}, {"clef", "G"}}),
         json_obj({{"op", "set_layout_break"}, {"measure", r}, {"kind", "page"}, {"on", true}}),
         json_obj({{"op", "add_part"}, {"instrument_id", "keyboard.piano"}}),
         json_obj({{"op", "remove_part"}, {"part", r}}),
         json_obj({{"op", "add_staff"}, {"part", r}}),
         json_obj({{"op", "remove_staff"}, {"staff", r}}),
         json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({r})}}),
         json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", r}, {"end", r}}),
         json_obj({{"op", "add_tie"}, {"note", r}}),
         json_obj({{"op", "add_tuplet"}, {"first", r}, {"last", r}}),
         json_obj({{"op", "add_text"}, {"at", a}, {"style", "staff"}, {"text", "hello"}}),
         json_obj({{"op", "add"}, {"anchor", r}, {"type", "Dynamic"}}),
         json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "Pedal"}, {"start", r}, {"end", r}}),
         json_obj({{"op", "set_repeat_barlines"}, {"measure", r}, {"start", true}}),
         json_obj({{"op", "add_volta"}, {"first_measure", r}, {"last_measure", r}, {"endings", music::json_array({1})}}),
         json_obj({{"op", "add_grace_chord"},
                   {"principal", r},
                   {"kind", "acciac"},
                   {"duration", "1/8"},
                   {"pitches", music::json_array({json_obj({{"pitch", 62}})})}}),
         json_obj({{"op", "enter_drums"}, {"at", a}, {"duration", f}, {"keys", music::json_array({36})}})});
    music::api::ValueCatalogue catalogue;
    catalogue.properties["color"] = engrave::ValueKind::COLOR;
    catalogue.styles["staffDistance"] = engrave::ValueKind::REAL;
    const auto sample_list = samples.elements();
    ASSERT_TRUE(sample_list.size() == music::api::operation_names.size()) << "operation coverage count differs";
    for (loia::usize i = 0; i < sample_list.size(); ++i) {
        auto decoded = decode_ops(music::json_array({sample_list[i]}), catalogue);
        ASSERT_TRUE(decoded && json_at(sample_list[i], "op") == music::api::operation_names[decoded->ops[0].index()])
            << "operation failed codec coverage: " << music::dump_json(sample_list[i]);
        auto extra = sample_list[i];
        music::json_set(extra, "unknown", 1);
        ASSERT_TRUE(!decode_ops(music::json_array({extra}))) << "unknown operation key accepted";
    }
    ASSERT_TRUE(!decode_ops(music::json_array({json_obj({{"op", "remove"}, {"target", opref(0, 0)}})}))) << "forward OpRef accepted";
    auto bad_fraction = sample_list[3];
    music::json_set(bad_fraction, "duration", "9223372036854775808/4");
    ASSERT_TRUE(!decode_ops(music::json_array({bad_fraction}))) << "overflowing int64 accepted";
    auto malformed =
        error(host, "score_edit", json_obj({{"document", doc}, {"ops", music::json_array({bad_fraction})}}), "InvalidArgument");
    ASSERT_TRUE(json_at(json_at(malformed, "error"), "op_index") == 0) << "invalid operation omitted its index";
    const loia::Pair<engrave::ValueKind, Json> value_cases[] = {
        {engrave::ValueKind::BOOL, true},
        {engrave::ValueKind::INT, loia::min_value<loia::i64>()},
        {engrave::ValueKind::REAL, 1.5},
        {engrave::ValueKind::STRING, "text"},
        {engrave::ValueKind::FRACTION, "-1/4"},
        {engrave::ValueKind::POINT, json_obj({{"x", 1.5}, {"y", -2}})},
        {engrave::ValueKind::SIZE, json_obj({{"w", 4}, {"h", 5}})},
        {engrave::ValueKind::COLOR, json_obj({{"r", 1}, {"g", 2}, {"b", 3}, {"a", 4}})},
        {engrave::ValueKind::ENUM, "up"},
        {engrave::ValueKind::INT_LIST, music::json_array({-1, 0, loia::max_value<loia::i64>()})},
    };
    for (const auto &[kind, v] : value_cases) {
        auto item = sample_list[0];
        music::json_set(item, "property", "test");
        music::json_set(item, "value", v);
        catalogue.properties["test"] = kind;
        auto decoded = decode_ops(music::json_array({item}), catalogue);
        ASSERT_TRUE(decoded && music::api::encode(loia::get<engrave::SetProperty>(decoded->ops[0]).value) == v)
            << "native property codec mismatch";
    }
    auto opaque = sample_list[0];
    music::json_set(opaque, "value", json_obj({{"kind", "opaque"}, {"type", "path"}}));
    ASSERT_TRUE(!decode_ops(music::json_array({opaque}))) << "opaque edit value accepted";
    ASSERT_TRUE(music::api::decode_revision("18446744073709551615").has_value() &&
                !music::api::decode_revision("18446744073709551616").has_value() && !music::api::decode_revision("01").has_value())
        << "revision decimal bounds not enforced";
    const Json addresses =
        music::json_array({a, json_obj({{"kind", "page"}, {"index", 0}}), json_obj({{"kind", "system"}, {"page", 0}, {"index", 0}}),
                           json_obj({{"kind", "spanner_segment"}, {"spanner", idref(measure)}, {"index", 0}})});
    for (const auto &addr : addresses.elements()) {
        ASSERT_TRUE(music::api::decode_ref(addr).has_value()) << "address codec rejected a declared address";
    }
    // Exercise every variant through Document::edit, including invalid
    // combinations that the engine must reject with an operation index.
    auto all_ops_doc = json_at(ok(host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}})), "document");
    for (const auto &operation : sample_list) {
        auto out = call(host, "score_edit", json_obj({{"document", all_ops_doc}, {"ops", music::json_array({operation})}}));
        if (!json_as<bool>(json_at(out, "ok"))) {
            ASSERT_TRUE(music::json_value<int>(json_at(out, "error"), "op_index", -1) == 0 &&
                        json_at(json_at(out, "error"), "code") != "EngineFailure")
                << "operation did not reach the engine: " << music::dump_json(operation) << " => " << music::dump_json(out);
        }
    }
    ok(host, "score_close", json_obj({{"document", all_ops_doc}}));

    Json enter1 = json_obj({{"op", "enter_notes"},
                            {"at", address(measure, "0", "1")},
                            {"duration", f},
                            {"pitches", music::json_array({json_obj({{"pitch", 60}})})}});
    auto bad_text =
        error(host, "score_edit",
              json_obj({{"document", doc},
                        {"ops",
                         music::json_array({json_obj({{"op", "add_text"}, {"at", a}, {"style", "staff"}, {"text", "bad\xef\xbf\xbe"}})})}}),
              "InvalidArgument");
    ASSERT_TRUE(json_at(json_at(bad_text, "error"), "op_index") == 0) << "invalid text did not identify its operation";
    error(host, "score_edit",
          json_obj({{"document", doc},
                    {"ops",
                     music::json_array({json_obj({{"op", "set_property"}, {"target", r}, {"property", "text"}, {"value", "bad\x01"}})})}}),
          "InvalidArgument");
    Json enter2 = json_obj({{"op", "enter_notes"},
                            {"at", address(measure, "1", "4")},
                            {"duration", f},
                            {"pitches", music::json_array({json_obj({{"pitch", 60}})})}});
    auto entered =
        ok(host, "score_edit",
           json_obj({{"document", doc},
                     {"detail", true},
                     {"ops", music::json_array({enter1, enter2, json_obj({{"op", "set_pitch"}, {"note", opref(0, 1)}, {"pitch", 60}})})}}));
    auto first_chord = music::json_string(json_at(json_at(entered, "ops")[0], "created")[0]);
    auto first_note = music::json_string(json_at(json_at(entered, "ops")[0], "created")[1]);
    auto second_chord = music::json_string(json_at(json_at(entered, "ops")[1], "created")[0]);
    ok(host, "score_edit",
       json_obj(
           {{"document", doc}, {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(first_note)}, {"pitch", 60}})})}}));
    ok(host, "score_edit",
       json_obj({{"document", doc},
                 {"ops", music::json_array({json_obj(
                             {{"op", "add_spanner"}, {"type", "Slur"}, {"start", idref(first_chord)}, {"end", idref(second_chord)}})})}}));
    ok(host, "checkpoint", json_obj({{"document", doc}, {"name", "before_stale_opref"}}));
    auto stale_opref = error(host, "score_edit",
                             json_obj({{"document", doc},
                                       {"atomic", false},
                                       {"ops", music::json_array({json_obj({{"op", "add_tie"}, {"note", idref(first_note)}}),
                                                                  json_obj({{"op", "remove"}, {"target", opref(0, 0)}}),
                                                                  json_obj({{"op", "remove"}, {"target", opref(0, 0)}})})}}),
                             "StaleHandle");
    ASSERT_TRUE(json_at(json_at(stale_opref, "error"), "op_index") == 2 && json_at(json_at(stale_opref, "error"), "applied") == 2 &&
                !json_at(stale_opref, "error").contains("poisoned") && json_at(stale_opref, "error").contains("revision") &&
                json_at(json_at(stale_opref, "error"), "created").empty() && json_at(json_at(stale_opref, "error"), "removed").empty() &&
                json_at(json_at(stale_opref, "error"), "replaced").empty())
        << "stale OpRef did not identify the operation, applied count, and prefix diff";
    ok(host, "restore_checkpoint", json_obj({{"document", doc}, {"name", "before_stale_opref"}}));
    ok(host, "drop_checkpoint", json_obj({{"document", doc}, {"name", "before_stale_opref"}}));
    auto ephemeral_tie = ok(host, "score_edit",
                            json_obj({{"document", doc},
                                      {"detail", true},
                                      {"ops", music::json_array({json_obj({{"op", "add_tie"}, {"note", idref(first_note)}}),
                                                                 json_obj({{"op", "remove"}, {"target", opref(0, 0)}})})}}));
    ASSERT_TRUE(json_at(json_at(ephemeral_tie, "ops")[0], "created").size() == 1 &&
                json_at(json_at(ephemeral_tie, "ops")[0], "created")[0].is_null() && json_at(ephemeral_tie, "created").empty() &&
                json_at(ephemeral_tie, "removed").empty())
        << "in-batch removal did not yield a null created slot";
    auto tie = ok(host, "score_edit",
                  json_obj({{"document", doc},
                            {"detail", true},
                            {"ops", music::json_array({json_obj({{"op", "add_tie"}, {"note", idref(first_note)}})})}}));
    ASSERT_TRUE(json_at(json_at(tie, "ops")[0], "created").size() == 1 && json_at(json_at(tie, "ops")[0], "created")[0].is_string())
        << "tie did not return a persisted created ID";
    const auto tie_id = music::json_string(json_at(json_at(tie, "ops")[0], "created")[0]);
    auto queried_ties =
        ok(host, "score_query",
           json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Tie"})}})}}));
    bool found_tie = false;
    for (const auto &element : queried_ties["elements"].elements()) {
        if (json_at(element, "id") == tie_id) {
            found_tie = true;
            break;
        }
    }
    ASSERT_TRUE(found_tie) << "queried ties did not include created tie ID";
    const auto pitch_rejection =
        error(host, "score_edit",
              json_obj({{"document", doc},
                        {"atomic", false},
                        {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(first_note)}, {"pitch", 62}, {"tpc", 16}}),
                                                   json_obj({{"op", "add_tie"}, {"note", idref(first_note)}})})}}),
              "EditRejected");
    const auto &pitch_error = json_at(pitch_rejection, "error");
    EXPECT_EQ(json_at(pitch_error, "applied"), 1);
    EXPECT_EQ(json_at(pitch_error, "op_index"), 1);
    const auto &pitch_diagnostics = json_at(pitch_error, "diagnostics");
    ASSERT_EQ(pitch_diagnostics.size(), 1u);
    EXPECT_EQ(json_at(pitch_diagnostics[0], "severity"), "warning");
    const auto warning = music::json_sv(json_at(pitch_diagnostics[0], "message"));
    EXPECT_TRUE(warning.contains(tie_id) && warning.contains("different pitches")) << warning;
    ok(host, "score_edit",
       json_obj({{"document", doc},
                 {"ops", music::json_array({json_obj({{"op", "add_text"}, {"at", a}, {"style", "staff"}, {"text", "hello"}})})}}));
    ok(host, "score_edit",
       json_obj(
           {{"document", doc}, {"ops", music::json_array({json_obj({{"op", "set_style"}, {"style", "staffDistance"}, {"value", 9.0}})})}}));
    ok(host, "score_edit",
       json_obj({{"document", doc}, {"ops", music::json_array({json_obj({{"op", "insert_measures"}, {"count", 1}})})}}));
    ok(host, "score_edit",
       json_obj({{"document", doc}, {"ops", music::json_array({json_obj({{"op", "add_part"}, {"instrument_id", "piano"}})})}}));
}

TEST(HostApi, ToolContractScoreEditAndCheckpoints) {
    ASSERT_EQ(g_args.size(), 4u) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    const auto paths = contract_paths();
    auto made = HostApi::create({.resources = paths.assets});
    ASSERT_TRUE(made) << made.error().message;
    auto &host = **made;

    const Json phrase_lane = json_obj({{"measure", 1}, {"content", "Eb4"}});
    auto linked = ok(host, "score_open", json_obj({{"path", path_text(paths.linked_input)}}));
    const auto linked_doc = json_at(linked, "document");
    const auto excerpt = json_at(json_at(json_at(linked, "outline"), "excerpts")[0], "id");
    const auto part_window =
        host.read_music(json_obj({{"document", linked_doc}, {"excerpt", excerpt}, {"count", 1}, {"include_ids", true}}));
    ASSERT_TRUE(json_as<bool>(json_at(part_window, "ok"))) << music::dump_json(part_window);
    EXPECT_EQ(json_at(part_window, "score"), "excerpt");
    EXPECT_EQ(json_at(part_window, "excerpt"), excerpt);
    EXPECT_TRUE(music::json_sv(json_at(part_window, "summary")).starts_with("Excerpt " + music::json_string(excerpt) + "\n"));
    Json part_query =
        json_obj({{"document", linked_doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Note"})}})}});
    music::json_set(json_at(part_query, "query"), "excerpt", excerpt);
    const auto nested = ok(host, "score_query", part_query);
    ASSERT_FALSE(json_at(nested, "elements").empty());
    EXPECT_EQ(json_at(json_at(json_at(nested, "elements")[0], "score"), "excerpt"), excerpt);
    music::json_set(part_query, "excerpt", excerpt);
    EXPECT_EQ(ok(host, "score_query", part_query), nested);
    music::json_set(part_query, "query", json_obj({{"types", music::json_array({"Note"})}}));
    EXPECT_EQ(ok(host, "score_query", part_query), nested);
    const auto bar_id = json_at(json_at(json_at(linked, "outline"), "measures")[0], "id");
    music::json_set(json_at(part_query, "query"), "excerpt", bar_id);
    error(host, "score_query", part_query, "InvalidArgument");
    const auto invalid_read = host.read_music(json_obj({{"document", linked_doc}, {"excerpt", bar_id}}));
    const auto invalid_write =
        host.write_phrase(json_obj({{"document", linked_doc}, {"excerpt", bar_id}, {"lanes", music::json_array({phrase_lane})}}));
    EXPECT_EQ(json_at(json_at(invalid_read, "error"), "document"), linked_doc);
    EXPECT_EQ(json_at(json_at(invalid_write, "error"), "document"), linked_doc);
    auto notes =
        ok(host, "score_query",
           json_obj({{"document", linked_doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Note"})}})}}));
    Json target;
    for (const auto &note : notes["elements"].elements()) {
        if (json_at(note, "links").size() > 1) {
            target = note;
            break;
        }
    }
    ASSERT_TRUE(target.is_object()) << "fixture has no linked note";
    const auto note = music::json_string(json_at(target, "id")), copy = music::json_string(json_at(target, "links")[1]);
    auto initial_note_props = ok(
        host, "score_query",
        json_obj(
            {{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"color", "pitch"})}}));
    const Json initial_color = json_at(json_at(initial_note_props, "properties")[0], "value");
    const Json initial_pitch = json_at(json_at(initial_note_props, "properties")[1], "value");
    ASSERT_TRUE(initial_pitch != Json(74)) << "fixture note already at test pitch";

    ok(host, "checkpoint", json_obj({{"document", linked_doc}, {"name", "initial"}}));
    Json color = json_obj({{"r", 12}, {"g", 34}, {"b", 56}, {"a", 255}});
    ok(host, "score_edit",
       json_obj({{"document", linked_doc},
                 {"ops", music::json_array(
                             {json_obj({{"op", "set_property"}, {"target", idref(note)}, {"property", "color"}, {"value", color}})})}}));
    ok(host, "score_edit",
       json_obj({{"document", linked_doc},
                 {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(note)}, {"pitch", 74}})})}}));
    auto linked_prop =
        ok(host, "score_query",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(copy)}, {"props", music::json_array({"pitch"})}}));
    ASSERT_TRUE(json_at(json_at(linked_prop, "properties")[0], "value") == Json(74)) << "linked pitch did not propagate";

    auto restored = ok(host, "restore_checkpoint", json_obj({{"document", linked_doc}, {"name", "initial"}}));
    ASSERT_TRUE(json_at(restored, "revision") != json_at(linked_prop, "revision")) << "restore_checkpoint did not advance revision";
    auto after_restore = ok(
        host, "score_query",
        json_obj(
            {{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"color", "pitch"})}}));
    ASSERT_TRUE(json_at(json_at(after_restore, "properties")[0], "value") == initial_color &&
                json_at(json_at(after_restore, "properties")[1], "value") == initial_pitch)
        << "restore_checkpoint did not revert note edits";
    auto copy_after_restore =
        ok(host, "score_query",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(copy)}, {"props", music::json_array({"pitch"})}}));
    ASSERT_TRUE(json_at(json_at(copy_after_restore, "properties")[0], "value") == initial_pitch)
        << "restore_checkpoint did not revert linked copy pitch";

    auto export_mscx = [&](const Json &token) {
        loia::Vec<loia::u8> out;
        auto res = host.with_document(music::json_sv(token), {}, [&](engrave::Document &d) -> music::api::Result<void> {
            auto bridged = music::api::engine_eh::export_score(d, {.format = engrave::Format::MSCX});
            if (!bridged) return loia::Unexpected(loia::move(bridged.error()));
            if (!*bridged) return loia::Unexpected(music::api::api_error(bridged->error()));
            out = loia::move(**bridged);
            return {};
        });
        if (!res) ADD_FAILURE() << res.error().message;
        return out;
    };
    const auto mscx_before = export_mscx(linked_doc);

    // Preflight failures change nothing and leave the document unpoisoned.
    Json blue = json_obj({{"r", 0}, {"g", 0}, {"b", 255}, {"a", 255}});
    const auto before_preflight_rev = json_at(after_restore, "revision");
    auto preflight_fail = error(
        host, "score_edit",
        json_obj(
            {{"document", linked_doc},
             {"ops", music::json_array({json_obj({{"op", "set_property"}, {"target", idref(note)}, {"property", "color"}, {"value", blue}}),
                                        json_obj({{"op", "set_property"},
                                                  {"target", idref(music::json_sv(json_at(target, "measure")))},
                                                  {"property", "pitch"},
                                                  {"value", 72}})})}}),
        "InvalidArgument");
    ASSERT_TRUE(json_at(json_at(preflight_fail, "error"), "op_index") == 1 && !json_at(preflight_fail, "error").contains("poisoned") &&
                json_at(json_at(preflight_fail, "error"), "applied") == 0)
        << "preflight failure reported wrong state";
    auto after_preflight =
        ok(host, "score_query",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"color"})}}));
    ASSERT_TRUE(json_at(after_preflight, "revision") == before_preflight_rev &&
                json_at(json_at(after_preflight, "properties")[0], "value") == initial_color)
        << "preflight failure altered document";

    // Mid-batch rejection keeps prefix ops applied without poisoning the document.
    auto mid_fail = error(
        host, "score_edit",
        json_obj(
            {{"document", linked_doc},
             {"atomic", false},
             {"ops", music::json_array(
                         {json_obj({{"op", "set_property"}, {"target", idref(note)}, {"property", "color"}, {"value", blue}}),
                          json_obj({{"op", "set_pitch"}, {"note", idref(music::json_sv(json_at(target, "measure")))}, {"pitch", 72}})})}}),
        "InvalidArgument");
    ASSERT_TRUE(json_at(json_at(mid_fail, "error"), "op_index") == 1 && json_at(json_at(mid_fail, "error"), "applied") == 1 &&
                !json_at(mid_fail, "error").contains("poisoned") && json_at(json_at(mid_fail, "error"), "created").empty() &&
                json_at(json_at(mid_fail, "error"), "removed").empty() && json_at(json_at(mid_fail, "error"), "replaced").empty())
        << "mid-batch failure did not report op_index, applied count, and unpoisoned prefix diff";
    auto after_mid =
        ok(host, "score_query",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"color"})}}));
    ASSERT_TRUE(json_at(after_mid, "revision") != before_preflight_rev &&
                json_at(json_at(mid_fail, "error"), "revision") == json_at(after_mid, "revision") &&
                json_at(json_at(after_mid, "properties")[0], "value") == blue)
        << "mid-batch failure did not retain completed prefix op";
    ASSERT_TRUE(export_mscx(linked_doc) != mscx_before) << "mid-batch edit did not change native export";
    ok(host, "score_edit",
       json_obj({{"document", linked_doc},
                 {"expected_revision", json_at(json_at(mid_fail, "error"), "revision")},
                 {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(note)}, {"pitch", 75}})})}}));
    auto after_followup =
        ok(host, "score_query",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"pitch"})}}));
    ASSERT_TRUE(json_at(json_at(after_followup, "properties")[0], "value") == Json(75))
        << "follow-up edit after mid-batch rejection failed";

    ok(host, "restore_checkpoint", json_obj({{"document", linked_doc}, {"name", "initial"}}));
    ASSERT_TRUE(export_mscx(linked_doc) == mscx_before) << "restore_checkpoint did not restore original native export bytes";

    // Execution-time rejection after an op creates IDs exposes those IDs on the error for follow-up edits.
    const auto prefix_doc =
        json_at(ok(host, "score_create", json_obj({{"template_id", "Treble_Clef"}, {"title", "Prefix test"}})), "document");
    const auto prefix_m0 = music::json_string(
        json_at(json_at(json_at(ok(host, "score_outline", json_obj({{"document", prefix_doc}})), "outline"), "measures")[0], "id"));
    auto prefix_rests =
        ok(host, "score_query",
           json_obj({{"document", prefix_doc},
                     {"mode", "elements"},
                     {"query", json_obj({{"types", music::json_array({"Rest"})}, {"first_measure", 1}, {"measure_count", 1}})}}));
    ASSERT_TRUE(json_at(prefix_rests, "elements").size() == 1) << "expected one initial rest in template measure";
    const auto prefix_rest = music::json_string(json_at(json_at(prefix_rests, "elements")[0], "id"));
    auto prefix_fail = error(host, "score_edit",
                             json_obj({{"document", prefix_doc},
                                       {"expected_revision", "1"},
                                       {"atomic", false},
                                       {"ops", music::json_array({json_obj({{"op", "enter_notes"},
                                                                            {"at", address(prefix_m0, "0", "1")},
                                                                            {"duration", fraction("1", "4")},
                                                                            {"pitches", music::json_array({json_obj({{"pitch", 60}})})}}),
                                                                  json_obj({{"op", "remove"}, {"target", idref(prefix_rest)}})})}}),
                             "StaleHandle");
    const auto &prefix_err = json_at(prefix_fail, "error");
    ASSERT_TRUE(json_at(prefix_err, "op_index") == 1 && json_at(prefix_err, "applied") == 1 && !prefix_err.contains("poisoned") &&
                json_at(prefix_err, "revision") == "2" && json_at(prefix_err, "created").size() == 4 &&
                json_at(prefix_err, "removed").empty() && json_at(prefix_err, "replaced") == music::json_array(prefix_rest))
        << "prefix rejection returned unexpected error metadata";
    auto prefix_notes =
        ok(host, "score_query",
           json_obj({{"document", prefix_doc},
                     {"mode", "elements"},
                     {"query", json_obj({{"types", music::json_array({"Note"})}, {"props", music::json_array({"pitch"})}})}}));
    ASSERT_TRUE(json_at(prefix_notes, "elements").size() == 1) << "expected one created note in score";
    const auto created_note = music::json_string(json_at(json_at(prefix_notes, "elements")[0], "id"));
    const auto created_ids = prefix_err["created"].elements();
    ASSERT_TRUE(json_at(json_at(json_at(prefix_notes, "elements")[0], "props")[0], "value") == Json(60) &&
                loia::find(created_ids.begin(), created_ids.end(), idref(created_note)) != created_ids.end())
        << "created note ID or pitch missing from score after prefix rejection";
    ok(host, "score_edit",
       json_obj({{"document", prefix_doc},
                 {"expected_revision", json_at(prefix_err, "revision")},
                 {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(created_note)}, {"pitch", 67}})})}}));
    auto pitched_notes =
        ok(host, "score_query",
           json_obj({{"document", prefix_doc},
                     {"mode", "elements"},
                     {"query", json_obj({{"types", music::json_array({"Note"})}, {"props", music::json_array({"pitch"})}})}}));
    ASSERT_TRUE(json_at(pitched_notes, "elements").size() == 1 &&
                json_at(json_at(json_at(pitched_notes, "elements")[0], "props")[0], "value") == Json(67))
        << "follow-up edit using prefix-created note ID did not update score";
    ok(host, "score_close", json_obj({{"document", prefix_doc}}));
    auto recovered_props = ok(
        host, "score_query",
        json_obj(
            {{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"color", "pitch"})}}));
    ASSERT_TRUE(json_at(json_at(recovered_props, "properties")[0], "value") == initial_color &&
                json_at(json_at(recovered_props, "properties")[1], "value") == initial_pitch)
        << "restore_checkpoint did not clear mid-batch edit";
    ok(host, "score_edit",
       json_obj({{"document", linked_doc},
                 {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(note)}, {"pitch", 76}})})}}));

    error(host, "restore_checkpoint", json_obj({{"document", linked_doc}, {"name", "missing"}}), "NotFound");
    error(host, "drop_checkpoint", json_obj({{"document", linked_doc}, {"name", "missing"}}), "NotFound");
    ok(host, "drop_checkpoint", json_obj({{"document", linked_doc}, {"name", "initial"}}));
    error(host, "restore_checkpoint", json_obj({{"document", linked_doc}, {"name", "initial"}}), "NotFound");
    ok(host, "score_close", json_obj({{"document", linked_doc}}));
}
