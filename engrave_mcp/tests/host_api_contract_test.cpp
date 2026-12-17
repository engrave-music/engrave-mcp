#include <loia/macros/test.h>

import engrave;
import engrave_mcp.host;
import engrave_mcp.host_api_test_support;
import engrave_mcp.json;
import engrave_mcp.registry;
import engrave_mcp.test_json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.sys;
import loia.test;
import loia.text;

using namespace host_api_test;
using music::api::HostApi;
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

TEST("HostApiTest/RuntimeOperationExamplesDecodeAndAddAnArticulation") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto unknown = api.runtime(json_obj({{"scope", "type"}, {"type", "AbsentType"}}));
    REQUIRE(unknown.size() == 2u, "{}", music::dump_json(unknown));
    CHECK(json_at(unknown, "ok") == false);
    CHECK(json_at(json_at(unknown, "error"), "code") == "NotFound");

    const auto doc = json_at(ok(api, "score_create", music::make_object()), "document");
    music::api::ValueCatalogue catalogue;
    catalogue.properties.insert_or_assign(loia::String("visible"), engrave::ValueKind::BOOL);
    catalogue.properties.insert_or_assign(loia::String("text"), engrave::ValueKind::STRING);
    catalogue.styles.insert_or_assign(loia::String("pageWidth"), engrave::ValueKind::REAL);
    // Default runtime(scope: "ops") returns a compact index (< 6 KB) without full schemas or examples.
    const auto ops_resp = ok(api, "runtime", json_obj({{"scope", "ops"}}));
    CHECK(ops_resp.size() == 3u, "{}", music::dump_json(ops_resp));
    CHECK(json_at(ops_resp, "scope") == "ops");
    CHECK(!ops_resp.contains("capabilities"));
    CHECK(!ops_resp.contains("assets"));
    CHECK(!ops_resp.contains("limits"));
    CHECK(!ops_resp.contains("documents"));
    CHECK(music::dump_json(ops_resp).size() < 6144u, "compact ops index size={}", music::dump_json(ops_resp).size());
    const auto compact_ops = ops_resp["ops"].elements();
    CHECK(compact_ops.size() == music::api::edit_op_specs.size());
    for (const auto &spec : music::api::edit_op_specs) {
        const auto same_op = [&](const Json &entry) { return json_at(entry, "op") == spec.name; };
        const auto entry = loia::find_if(compact_ops.begin(), compact_ops.end(), same_op);
        REQUIRE(entry != compact_ops.end(), "{}", spec.name);
        CHECK(entry->contains("fields"), "{}", spec.name);
        CHECK(entry->contains("required"), "{}", spec.name);
        CHECK(!entry->contains("schema"), "{}", spec.name);
        CHECK(!entry->contains("example"), "{}", spec.name);
    }

    // include_schemas: true returns full schemas and examples for every published operation.
    const auto full_ops_resp = ok(api, "runtime", json_obj({{"scope", "ops"}, {"include_schemas", true}}));
    const auto ops = full_ops_resp["ops"].elements();
    // Each published operation appears once under its tool, and its example decodes back to that operation.
    loia::usize published = 0;
    for (const auto &spec : music::api::edit_op_specs) {
        ++published;
        const auto same_op = [&](const Json &entry) { return json_at(entry, "op") == spec.name; };
        CHECK(loia::count_if(ops.begin(), ops.end(), same_op) == 1u, "{}", spec.name);
        const auto entry = loia::find_if(ops.begin(), ops.end(), same_op);
        REQUIRE(entry != ops.end(), "{}", spec.name);
        CHECK(json_at(*entry, "tool") == "score_edit");
        CHECK(json_at(json_at(json_at(*entry, "schema"), "properties"), "op") == json_obj({{"const", spec.name}}));
        const auto decoded = decode_ops(music::json_array({json_at(*entry, "example")}), catalogue);
        REQUIRE(decoded, "{}: {}", spec.name, decoded.error().message);
        CHECK(music::api::op_name(decoded->ops[0]) == spec.name);
    }
    CHECK(ops.size() == published);
    // add_mark publishes a compact 1-branch schema plus a structured mark_kinds catalogue (< 5 KB total).
    const auto mark_resp = ok(api, "runtime", json_obj({{"scope", "ops"}, {"op", "add_mark"}}));
    CHECK(music::dump_json(mark_resp).size() < 5120u, "add_mark catalogue size={}", music::dump_json(mark_resp).size());
    const auto mark = json_at(mark_resp, "ops");
    REQUIRE(mark.size() == 1u);
    const auto &mark_schema = json_at(mark[0], "schema");
    CHECK(!mark_schema.contains("anyOf"));
    CHECK(json_at(mark_schema, "$defs").contains("anchor"));
    const auto &mark_kinds = json_at(mark[0], "mark_kinds");
    CHECK(mark_kinds.size() == 17u, "{}", music::dump_json(mark_kinds));
    CHECK(!mark_kinds.contains("lyric"));
    CHECK(!mark_kinds.contains("line"));
    CHECK(json_at(json_at(mark_kinds, "barline"), "anchor") == "point");
    CHECK(json_at(json_at(mark_kinds, "slur"), "anchor") == "span");
    CHECK(json_at(json_at(mark_kinds, "tremolo"), "anchor") == "point|span");
    CHECK(json_at(json_at(mark_kinds, "dynamic"), "scope") == true);

    static constexpr const char *barlines[] = {"end", "double_heavy", "reverse_end"};
    for (const auto *token : barlines) {
        const auto list = json_at(json_at(json_at(mark_kinds, "barline"), "fields"), "subtype").elements();
        CHECK(loia::find(list.begin(), list.end(), Json(loia::StrView(token))) != list.end(), "{}", token);
    }
    // dynamic omits the internal "other-dynamics" sentinel and exposes custom_text.
    {
        const auto &dyn_fields = json_at(json_at(mark_kinds, "dynamic"), "fields");
        const auto dyn_values = json_at(dyn_fields, "value").elements();
        CHECK(loia::find(dyn_values.begin(), dyn_values.end(), Json("other-dynamics")) == dyn_values.end());
        CHECK(json_at(dyn_fields, "custom_text") == "str");
    }
    // clef publishes the compact common clef list.
    {
        const auto clefs = json_at(json_at(json_at(mark_kinds, "clef"), "fields"), "clef").elements();
        for (const auto *c : loia::Array{"treble", "bass", "alto", "tenor", "G", "F", "C3", "C4", "PERC", "TAB"}) {
            CHECK(loia::find(clefs.begin(), clefs.end(), Json(loia::StrView(c))) != clefs.end(), "{}", c);
        }
    }
    CHECK(json_at(json_at(json_at(mark_kinds, "tremolo"), "fields"), "subtype").size() == 13u);
    {
        const auto artics = json_at(json_at(json_at(mark_kinds, "articulation"), "fields"), "symbol").elements();
        CHECK(loia::find(artics.begin(), artics.end(), Json("staccato")) != artics.end());
        CHECK(loia::find(artics.begin(), artics.end(), Json("<smufl>")) != artics.end());
    }
    const auto add_lyrics_schema =
        json_at(json_at(ok(api, "runtime", json_obj({{"scope", "ops"}, {"op", "add_lyrics"}})), "ops")[0], "schema");
    CHECK(json_at(json_at(json_at(add_lyrics_schema, "properties"), "verse"), "maximum") == 64);
    // set_pitch and set_tempo refer to the shared ref/selector shape, which their $defs carry.
    const auto set_pitch = json_at(json_at(ok(api, "runtime", json_obj({{"scope", "ops"}, {"op", "set_pitch"}})), "ops")[0], "schema");
    CHECK(json_at(json_at(set_pitch, "properties"), "note") == json_obj({{"$ref", "#/$defs/ref"}}));
    CHECK(json_at(set_pitch, "$defs").contains("selector"));
    const auto set_tempo = json_at(json_at(ok(api, "runtime", json_obj({{"scope", "ops"}, {"op", "set_tempo"}})), "ops")[0], "schema");
    CHECK(json_at(json_at(set_tempo, "properties"), "at") == json_obj({{"$ref", "#/$defs/ref"}}));
    CHECK(json_at(set_tempo, "properties").contains("stack"));
    const auto selected = json_at(ok(api, "runtime", json_obj({{"scope", "ops"}, {"op", "add"}})), "ops");
    REQUIRE(selected.size() == 1u);
    CHECK(json_at(selected[0], "tool") == "score_edit");
    const auto example = json_at(selected[0], "example");
    REQUIRE(json_at(example, "anchor") == json_obj({{"measure", 1}}));
    ok(api, "score_edit",
       json_obj(
           {{"document", doc},
            {"include_ids", true},
            {"ops", music::json_array({json_obj(
                        {{"op", "write_phrase"}, {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4:1/4"}})})}})})}}));
    const auto added = ok(api, "score_edit", json_obj({{"document", doc}, {"ops", music::json_array({example})}}));
    CHECK(json_at(added, "applied") == 1);
    CHECK(json_at(added, "created_count") == 1);
    CHECK(!added.contains("created"));
    const auto marks =
        ok(api, "score_read",
           json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"StaffText"})}})}}));
    REQUIRE(json_at(marks, "elements").size() == 1u);
    CHECK(json_at(marks["elements"][0], "measure_number") == 1);
}

TEST("HostApiTest/InstrumentFilterAndDrumMetadata") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto lookup = [&](loia::StrView query, loia::Optional<bool> include_drums = loia::nullopt) {
        Json req = json_obj({{"scope", "instruments"}, {"query", query}});
        if (include_drums.has_value()) music::json_set(req, "include_drums", *include_drums);
        const auto result = api.runtime(req);
        CHECK(json_at(result, "ok") == true, "{}", music::dump_json(result));
        CHECK(result.size() == 3u, "{}", music::dump_json(result));
        CHECK(json_at(result, "scope") == "instruments");
        return music::json_value<Json>(result, "instruments", music::make_array());
    };
    const auto bass_drums = lookup("bAsS-dRuM");
    CHECK(bass_drums == lookup("bass-drum"));
    CHECK(bass_drums.size() < lookup("").size());
    CHECK(lookup("no-such-instrument").empty());
    // Exact match sorts first; multi-match results omit drums unless include_drums is true.
    const auto instruments = bass_drums.elements();
    REQUIRE(!instruments.empty());
    CHECK(json_at(instruments[0], "id") == "bass-drum");
    CHECK(json_at(instruments[0], "uses_drumset") == true);
    CHECK(json_at(instruments[0], "transpose") == json_obj({{"diatonic", 0}, {"chromatic", 0}}));
    if (instruments.size() > 1u) {
        CHECK(!instruments[0].contains("drums"));
    }
    const auto with_drums = lookup("bass-drum", true);
    const auto drums_elems = with_drums.elements();
    const auto bass = loia::find_if(drums_elems.begin(), drums_elems.end(), [](const Json &i) { return json_at(i, "id") == "bass-drum"; });
    REQUIRE(bass != drums_elems.end());
    const auto drums = json_at(*bass, "drums");
    REQUIRE(drums.size() == 1u);
    CHECK(drums.elements()[0] == json_obj({{"key", 36}, {"name", "Concert Bass Drum"}, {"line", 0}, {"voice", 1}}));

    // A query with exactly 1 match automatically includes drums even without include_drums: true.
    const auto single_drum = lookup("drum-kit-5");
    if (single_drum.size() == 1u) {
        CHECK(single_drum[0].contains("drums"));
    }
    error(api, "runtime", json_obj({{"query", "bass-drum"}}), "InvalidArgument");
    error(api, "runtime", json_obj({{"scope", "type"}, {"type", "Note"}, {"query", "note"}}), "InvalidArgument");
    error(api, "runtime", json_obj({{"scope", "types"}, {"include_drums", true}}), "InvalidArgument");
}

TEST("HostApiTest/RuntimeCatalogueQueriesMatchNamesAndKeepFullEntries") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto check = [&](loia::StrView scope, loia::StrView field, loia::StrView name, loia::StrView query) {
        const auto lookup = [&](loia::StrView q) {
            const auto res = ok(api, "runtime", json_obj({{"scope", scope}, {"query", q}}));
            CHECK(res.size() == 3u, "{}", music::dump_json(res));
            CHECK(json_at(res, "scope") == scope);
            return json_at(res, scope);
        };
        const auto all_res = ok(api, "runtime", json_obj({{"scope", scope}}));
        CHECK(all_res.size() == 3u, "{}", music::dump_json(all_res));
        const auto all = json_at(all_res, scope);
        CHECK(lookup("") == all);
        CHECK(lookup("no-such-catalogue-entry").empty());
        const auto filtered = lookup(query);
        REQUIRE((!filtered.empty() && filtered.size() < all.size()), "{}", scope);
        const auto rows = all.elements();
        const auto expected = loia::find_if(rows.begin(), rows.end(), [&](const Json &row) { return json_at(row, field) == name; });
        REQUIRE(expected != rows.end(), "{}", name);
        const auto hits = filtered.elements();
        CHECK(loia::find(hits.begin(), hits.end(), *expected) != hits.end(), "{}", name);
    };
    check("styles", "name", "staffDistance", "AfFdIsT");
    check("types", "type", "Chord", "HoRd");
    check("templates", "id", "Treble_Clef", "ReBlE");
    check("ops", "op", "set_property", "T_PrOp");
    check("ops", "op", "write_phrase", "LaNeS");
    check("ops", "op", "lock_systems", "ACCEPT_conflicts");
    check("ops", "op", "set_mix", "mix defaults");
    const auto excluded = ok(api, "runtime", json_obj({{"scope", "ops"}, {"op", "add"}, {"query", "remove"}}));
    CHECK(json_at(excluded, "ops").empty());
    const auto unknown_op = error(api, "runtime", json_obj({{"scope", "ops"}, {"op", "set_temp"}, {"query", "add"}}), "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(unknown_op, "error"), "message")).contains("set_tempo"));

    // Type alias normalization and fuzzy suggestions on runtime(scope: "type").
    const auto alias_type = ok(api, "runtime", json_obj({{"scope", "type"}, {"type", "TempoText"}}));
    CHECK(alias_type.size() == 3u);
    CHECK(json_at(json_at(alias_type, "type"), "type") == "Tempo");
    const auto hairpin_alias = ok(api, "runtime", json_obj({{"scope", "type"}, {"type", "Hairpin"}}));
    CHECK(json_at(json_at(hairpin_alias, "type"), "type") == "HairPin");
    const auto fuzzy_type = error(api, "runtime", json_obj({{"scope", "type"}, {"type", "Notee"}}), "NotFound");
    CHECK(music::json_sv(json_at(json_at(fuzzy_type, "error"), "message")).contains("Note"));
}

TEST("HostApi/ToolContractRuntimeAndMetadata") {
    REQUIRE(g_args.size() == 4u, "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT");
    const auto paths = contract_paths();
    engrave::EngineOptions options;
    options.resources = paths.assets;
    music::api::ExportLimits configured;
    configured.output_bytes = 234567;
    configured.deadline = loia::Duration::ms(3456);
    auto made = HostApi::create(options, configured);
    REQUIRE(made, "{}", made.error().message);
    auto &host = **made;

    auto info = ok(host, "runtime", json_obj({{"scope", "overview"}}));
    REQUIRE(json_at(info, "tool_revision") == "5", "tool_revision mismatch");
    const auto &limits = json_at(info, "limits");
    REQUIRE((json_at(limits, "output_bytes") == 234567 && json_at(limits, "deadline_ms") == 3456 &&
             json_at(limits, "transport_request_bytes") == 4194304),
            "runtime limits differ from configuration");
    auto templates_resp = ok(host, "runtime", json_obj({{"scope", "templates"}}));
    REQUIRE(!json_at(templates_resp, "templates").empty(), "runtime catalogue is empty");
    CHECK(templates_resp.size() == 3u);
    CHECK(!templates_resp.contains("limits"));
    CHECK(!templates_resp.contains("capabilities"));

    static constexpr const char *fields[] = {"title", "subtitle", "composer", "lyricist"};
    static constexpr const char *bad_texts[] = {"bad\xef\xbf\xbe", "bad\xef\xbf\xbf", "bad\x01"};
    for (const auto *field : fields) {
        for (const char *text : bad_texts) {
            Json invalid_create = json_obj({{"template_id", "Treble_Clef"}, {field, text}});
            error(host, "score_create", invalid_create, "InvalidArgument");
        }
    }
    auto created = ok(host, "score_create", json_obj({{"template_id", "Treble_Clef"}, {"title", "Store test"}}));
    auto doc = json_at(created, "document");
    REQUIRE((json_at(created, "revision") == "1"), "new revision differs from 1");
    // Default outline omits per-measure IDs and exposes printed_measure & pickup.
    CHECK(!json_at(created, "outline")["measures"][0].contains("id"));
    CHECK(json_at(json_at(created, "outline")["measures"][0], "printed_measure") == 1);
    CHECK(json_at(json_at(created, "outline")["measures"][0], "pickup") == false);

    auto outline_default = ok(host, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));
    CHECK(json_at(outline_default, "checkpoints") == music::make_array());
    CHECK(json_at(created["outline"], "pages") == json_at(outline_default["outline"], "pages"));
    CHECK(!json_at(outline_default, "outline")["measures"][0].contains("id"));
    REQUIRE((json_at(json_at(outline_default, "outline"), "title") == "Store test"), "template metadata missing");

    auto outline = ok(host, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"include_ids", true}}));
    auto measure = music::json_string(json_at(json_at(json_at(outline, "outline"), "measures")[0], "id"));

    auto overview = ok(host, "runtime", json_obj({{"scope", "overview"}}));
    REQUIRE(json_at(overview, "documents").size() == 1u);
    CHECK(json_at(overview, "documents").elements()[0] ==
          json_obj({{"document", doc}, {"title", "Store test"}, {"revision", "1"}, {"checkpoints", music::make_array()}}));
    CHECK(json_at(ok(host, "runtime", music::make_object()), "documents") == json_at(overview, "documents"));

    const Json phrase = json_obj({{"op", "write_phrase"}, {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "Eb4"}})})}});
    loia::Atomic<bool> cancelled{true};
    auto interrupted = host.edit(json_obj({{"document", doc}, {"ops", music::json_array({phrase})}}), &cancelled);
    CHECK(json_at(json_at(interrupted, "error"), "code") == "Cancelled");
    auto after_cancel = host.read(json_obj({{"document", doc}, {"count", 1}, {"format", "events"}}));
    CHECK(json_as<bool>(json_at(after_cancel, "ok")));
    CHECK(json_as<bool>(json_at(json_at(json_at(json_at(after_cancel, "measures")[0], "voices")[0], "events")[0], "rest")));
    auto foreign = error(host, "score_read", json_obj({{"document", "doc-foreign-1"}, {"mode", "outline"}}), "NotFound");
    REQUIRE((json_at(json_at(foreign, "error"), "document") == "doc-foreign-1"), "foreign document omitted");
    // Read-only tools (score_read, score_layout) reject expected_revision.
    error(host, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"expected_revision", "1"}}), "InvalidArgument");
    error(host, "score_layout", json_obj({{"document", doc}, {"mode", "pages"}, {"expected_revision", "1"}}), "InvalidArgument");
    error(host, "score_edit", json_obj({{"document", doc}, {"expected_revision", "18446744073709551616"}, {"ops", music::make_array()}}),
          "InvalidArgument");
    error(host, "score_read", json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"unknown", 1}})}}),
          "InvalidArgument");
    auto no_op = ok(host, "score_edit", json_obj({{"document", doc}, {"expected_revision", "1"}, {"ops", music::make_array()}}));
    REQUIRE((json_at(no_op, "revision") == "1"), "empty batch changed the revision");
    auto conflict = error(host, "score_edit", json_obj({{"document", doc}, {"expected_revision", "0"}, {"ops", music::make_array()}}),
                          "RevisionConflict");
    REQUIRE((json_at(json_at(conflict, "error"), "current_revision") == "1"), "edit conflict omitted current revision");

    auto elements = ok(host, "score_read", json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"limit", 1}})}}));
    REQUIRE(!json_at(elements, "elements").empty(), "element query is empty");
    REQUIRE((json_as<loia::usize>(json_at(elements, "total")) > 1 && json_at(elements, "next_cursor") == 1),
            "query did not expose its next page");
    auto next_page =
        ok(host, "score_read", json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"limit", 1}, {"cursor", 1}})}}));
    REQUIRE((json_at(next_page, "elements").size() == 1 &&
             json_at(json_at(next_page, "elements")[0], "id") != json_at(json_at(elements, "elements")[0], "id")),
            "pagination did not advance");
    ok(host, "score_read", json_obj({{"document", doc}, {"mode", "properties"}, {"target", idref(measure)}}));
    ok(host, "score_read", json_obj({{"document", doc}, {"mode", "audio_mix"}}));
    ok(host, "score_read", json_obj({{"document", doc}, {"mode", "styles"}}));
    ok(host, "runtime", json_obj({{"scope", "types"}}));
    ok(host, "runtime", json_obj({{"scope", "type"}, {"type", "Note"}}));
    ok(host, "runtime", json_obj({{"scope", "styles"}}));
    error(host, "runtime", json_obj({{"scope", "type"}, {"type", "NoSuchType"}}), "NotFound");
    bool visited = false;
    auto visit = host.with_document(music::json_sv(doc), 1, [&](engrave::Document &d) -> music::api::Result<void> {
        visited = d.revision() == 1;
        return {};
    });
    REQUIRE((visit && visited), "with_document did not visit owner document");
    auto guarded = host.with_document(music::json_sv(doc), 1, [&](engrave::Document &) -> music::api::Result<void> {
        error(host, "score_close", json_obj({{"document", doc}}), "InvalidArgument");
        return {};
    });
    REQUIRE(bool(guarded), "with_document did not guard its document's lifetime");
    REQUIRE(!host.with_document(music::json_sv(doc), 2, [](engrave::Document &) -> music::api::Result<void> { return {}; }),
            "with_document ignored revision");
    Json wrong_thread;
    loia::Thread other([&] { wrong_thread = host.read(json_obj({{"document", doc}, {"mode", "outline"}})); });
    other.join();
    REQUIRE((json_at(json_at(wrong_thread, "error"), "code") == "EngineFailure"), "wrong-thread call reached the engine");
}

TEST("HostApi/ToolContractDecodeOpsAndErrors") {
    REQUIRE(g_args.size() == 4u, "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT");
    const auto paths = contract_paths();
    auto made = HostApi::create({.resources = paths.assets});
    REQUIRE(made, "{}", made.error().message);
    auto &host = **made;

    // This fixture has consecutive quarter-note segments, which are the
    // existing positions the public EnterNotes address API requires.
    auto editable = ok(host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}}));
    const auto opened_outline =
        ok(host, "score_read", json_obj({{"document", json_at(editable, "document")}, {"mode", "outline"}, {"include_ids", true}}));
    CHECK(json_at(editable["outline"], "pages") == json_at(opened_outline["outline"], "pages"));
    const auto doc = json_at(editable, "document");
    const auto measure = music::json_string(json_at(json_at(json_at(opened_outline, "outline"), "measures")[0], "id"));

    // Independent examples cover every published operation and strict decoding.
    const Json r = idref(measure), a = pos(1), f = fraction("1", "4");
    const Json edit_samples = music::json_array(
        {json_obj({{"op", "write_phrase"}, {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4"}})})}}),
         json_obj({{"op", "set_pitch"}, {"note", r}, {"pitch", 62}}),
         json_obj({{"op", "set_duration"}, {"chord_rest", r}, {"duration", f}}),
         json_obj({{"op", "remove"}, {"target", r}}),
         json_obj({{"op", "insert_measures"}, {"count", 1}}),
         json_obj({{"op", "remove_measures"}, {"first", r}, {"last", r}}),
         json_obj({{"op", "set_pickup"}, {"duration", f}}),
         json_obj({{"op", "set_meter"}, {"measure", r}, {"sig", f}}),
         json_obj({{"op", "set_key"}, {"measure", r}, {"key", 1}}),
         json_obj({{"op", "set_tempo"}, {"at", a}, {"beat_unit", "1/4"}, {"bpm", 120.0}}),
         json_obj({{"op", "set_repeat_barlines"}, {"measure", r}, {"start", true}}),
         json_obj({{"op", "add_volta"}, {"first_measure", r}, {"last_measure", r}, {"endings", music::json_array({1})}}),
         json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"value", "mf"}, {"at", r}}),
         json_obj({{"op", "add_lyrics"}, {"at", a}, {"text", "la"}}),
         json_obj({{"op", "set_score_info"}, {"title", "Example"}}),
         json_obj({{"op", "set_break"}, {"measure", r}, {"kind", "page"}, {"on", true}}),
         json_obj({{"op", "lock_systems"}, {"mode", "explicit"}, {"groups", music::json_array({json_obj({{"first", 1}, {"last", 1}})})}}),
         json_obj({{"op", "add_part"}, {"instrument_id", "keyboard.piano"}}),
         json_obj({{"op", "remove_part"}, {"part", r}}),
         json_obj({{"op", "add_staff"}, {"part", r}}),
         json_obj({{"op", "remove_staff"}, {"staff", r}}),
         json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({r})}}),
         json_obj({{"op", "set_mix"}, {"tracks", music::json_array({json_obj({{"part", 1}, {"volume_db", -3.0}})})}})});
    const Json dom_samples = music::json_array({
        json_obj({{"op", "set_property"}, {"target", r}, {"property", "color"}, {"value", nullptr}}),
        json_obj({{"op", "reset_property"}, {"target", r}, {"property", "color"}}),
        json_obj({{"op", "set_style"}, {"style", "staffDistance"}, {"value", 9.0}}),
        json_obj({{"op", "add"}, {"anchor", r}, {"type", "StaffText"}}),
        json_obj({{"op", "add_spanner"}, {"type", "LetRing"}, {"start", r}, {"end", r}}),
    });
    music::api::ValueCatalogue catalogue;
    catalogue.properties["color"] = engrave::ValueKind::COLOR;
    catalogue.styles["staffDistance"] = engrave::ValueKind::REAL;
    const loia::Span<const Json> sample_sets[] = {edit_samples.elements(), dom_samples.elements()};
    REQUIRE(edit_samples.size() + dom_samples.size() == music::api::edit_op_specs.size(), "operation coverage count differs");
    for (const auto samples : sample_sets) {
        for (const auto &sample : samples) {
            auto decoded = decode_ops(music::json_array({sample}), catalogue);
            REQUIRE(decoded, "{}", decoded.error().message);
            CHECK(json_at(sample, "op") == music::api::op_name(decoded->ops[0]), "{}", music::dump_json(sample));
            auto extra = sample;
            music::json_set(extra, "unknown", 1);
            CHECK(!decode_ops(music::json_array({extra}), catalogue), "unknown key accepted: {}", music::dump_json(sample));
        }
    }
    // Retired ops are rejected; add_spanner with integer end decodes to AddSpannerToBarEnd.
    const Json retired_ops[] = {
        json_obj({{"op", "enter_notes"}, {"at", a}, {"duration", f}, {"pitches", music::json_array({json_obj({{"pitch", 60}})})}}),
        json_obj({{"op", "enter_drums"}, {"at", a}, {"duration", f}, {"keys", music::json_array({36})}}),
        json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "PalmMute"}, {"start", r}, {"end", 1}}),
        json_obj({{"op", "add_grace"},
                  {"principal", r},
                  {"kind", "acciac"},
                  {"duration", "1/8"},
                  {"pitches", music::json_array({json_obj({{"pitch", 62}})})}}),
        json_obj({{"op", "add_tie"}, {"note", r}}),
        json_obj({{"op", "add_tuplet"}, {"first", r}, {"last", r}}),
    };
    for (const auto &retired : retired_ops) {
        CHECK(!decode_ops(music::json_array({retired}), catalogue), "retired op accepted: {}", music::dump_json(retired));
    }
    {
        const auto bar_end =
            decode_ops(music::json_array({json_obj({{"op", "add_spanner"}, {"type", "PalmMute"}, {"start", r}, {"end", 1}})}), catalogue);
        REQUIRE(bar_end, "{}", bar_end.error().message);
        CHECK(loia::holds_alternative<engrave::AddSpannerToBarEnd>(bar_end->ops[0]));
    }
    const auto sample_list = edit_samples.elements();
    const auto dom_list = dom_samples.elements();
    REQUIRE(!decode_ops(music::json_array({json_obj({{"op", "remove"}, {"target", opref(0, 0)}})})), "forward OpRef accepted");
    auto bad_fraction = sample_list[2]; // set_duration has a duration field
    music::json_set(bad_fraction, "duration", "9223372036854775808/4");
    REQUIRE(!decode_ops(music::json_array({bad_fraction})), "overflowing int64 accepted");
    auto malformed =
        error(host, "score_edit", json_obj({{"document", doc}, {"ops", music::json_array({bad_fraction})}}), "InvalidArgument");
    REQUIRE((json_at(json_at(malformed, "error"), "op_index") == 0), "invalid operation omitted its index");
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
        auto item = dom_list[0];
        music::json_set(item, "property", "test");
        music::json_set(item, "value", v);
        catalogue.properties["test"] = kind;
        auto decoded = decode_ops(music::json_array({item}), catalogue);
        REQUIRE((decoded && music::api::encode(loia::get<engrave::SetProperty>(decoded->ops[0]).value) == v),
                "native property codec mismatch");
    }
    auto opaque = dom_list[0];
    music::json_set(opaque, "value", json_obj({{"kind", "opaque"}, {"type", "path"}}));
    REQUIRE(!decode_ops(music::json_array({opaque}), {}), "opaque edit value accepted");
    REQUIRE((music::api::decode_revision("18446744073709551615").has_value() &&
             !music::api::decode_revision("18446744073709551616").has_value() && !music::api::decode_revision("01").has_value()),
            "revision decimal bounds not enforced");
    const Json addresses = music::json_array({address(measure, "0", "1"), json_obj({{"kind", "page"}, {"index", 1}}),
                                              json_obj({{"kind", "system"}, {"page", 1}, {"index", 1}}),
                                              json_obj({{"kind", "spanner_segment"}, {"spanner", idref(measure)}, {"index", 1}}),
                                              json_obj({{"owner", idref(measure)}, {"role", "measure_number"}})});
    for (const auto &addr : addresses.elements()) {
        REQUIRE(music::api::decode_ref(addr).has_value(), "address codec rejected a declared address");
    }
    REQUIRE(!music::api::decode_ref(json_obj({{"kind", "page"}, {"index", 0}})), "page addresses count from 1");
    // Exercise every variant through Document::edit, including invalid
    // combinations that the engine must reject with an operation index.
    auto all_ops_doc = json_at(ok(host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}})), "document");
    for (const auto samples : sample_sets) {
        for (const auto &operation : samples) {
            auto out = call(host, "score_edit", json_obj({{"document", all_ops_doc}, {"ops", music::json_array({operation})}}));
            if (!json_as<bool>(json_at(out, "ok"))) {
                REQUIRE((music::json_value<int>(json_at(out, "error"), "op_index", -1) == 0 &&
                         json_at(json_at(out, "error"), "code") != "EngineFailure"),
                        "operation did not reach the engine: {} => {}", music::dump_json(operation), music::dump_json(out));
            }
        }
    }
    ok(host, "score_close", json_obj({{"document", all_ops_doc}}));

    Json enter1 = enter_at(pos(1), 60);
    auto bad_text = error(
        host, "score_edit",
        json_obj({{"document", doc},
                  {"ops", music::json_array({json_obj({{"op", "add_mark"}, {"type", "text"}, {"at", a}, {"text", "bad\xef\xbf\xbe"}})})}}),
        "InvalidArgument");
    REQUIRE((json_at(json_at(bad_text, "error"), "op_index") == 0), "invalid text did not identify its operation");
    error(host, "score_edit",
          json_obj({{"document", doc},
                    {"ops",
                     music::json_array({json_obj({{"op", "set_property"}, {"target", r}, {"property", "text"}, {"value", "bad\x01"}})})}}),
          "InvalidArgument");
    Json enter2 = enter_at(pos(1, "1/4"), 60);
    auto entered =
        ok(host, "score_edit",
           json_obj({{"document", doc},
                     {"include_ids", true},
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
                             {{"op", "add_mark"}, {"type", "slur"}, {"start", idref(first_chord)}, {"end", idref(second_chord)}})})}}));
    ok(host, "score_checkpoint", json_obj({{"document", doc}, {"action", "save"}, {"name", "before_stale_opref"}}));
    auto stale_opref =
        error(host, "score_edit",
              json_obj({{"document", doc},
                        {"atomic", false},
                        {"ops", music::json_array({json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"value", "p"}, {"at", a}}),
                                                   json_obj({{"op", "remove"}, {"target", opref(0, 0)}}),
                                                   json_obj({{"op", "remove"}, {"target", opref(0, 0)}})})}}),
              "StaleHandle");
    const auto &stale_error = json_at(stale_opref, "error");
    REQUIRE((json_at(stale_error, "op_index") == 2 && json_at(stale_error, "applied") == 2 && !stale_error.contains("poisoned") &&
             stale_error.contains("revision") && json_at(stale_error, "created_count") == 0 && json_at(stale_error, "removed_count") == 0 &&
             json_at(stale_error, "replaced_count") == 0 && !stale_error.contains("created")),
            "stale OpRef did not identify the operation, applied count, and prefix diff");
    ok(host, "score_checkpoint", json_obj({{"document", doc}, {"action", "restore"}, {"name", "before_stale_opref"}}));
    ok(host, "score_checkpoint", json_obj({{"document", doc}, {"action", "drop"}, {"name", "before_stale_opref"}}));
    auto ephemeral_mark =
        ok(host, "score_edit",
           json_obj({{"document", doc},
                     {"include_ids", true},
                     {"ops", music::json_array({json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"value", "p"}, {"at", a}}),
                                                json_obj({{"op", "remove"}, {"target", opref(0, 0)}})})}}));
    REQUIRE((json_at(json_at(ephemeral_mark, "ops")[0], "created").size() == 1 &&
             json_at(json_at(ephemeral_mark, "ops")[0], "created")[0].is_null() && json_at(ephemeral_mark, "created").empty() &&
             json_at(ephemeral_mark, "removed").empty()),
            "in-batch removal did not yield a null created slot");
    // Ties are entered via write_phrase and remain queryable as Tie elements.
    ok(host, "score_edit",
       json_obj({{"document", doc},
                 {"ops", music::json_array(
                             {json_obj({{"op", "write_phrase"},
                                        {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4~:1/4 ~C4:1/4"}})})}})})}}));
    auto queried_ties =
        ok(host, "score_read",
           json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Tie"})}})}}));
    REQUIRE(!json_at(queried_ties, "elements").empty(), "queried ties did not include phrase-created tie");
    const auto tie_id = music::json_string(json_at(queried_ties["elements"][0], "id"));
    const auto pitch_rejection = error(
        host, "score_edit",
        json_obj(
            {{"document", doc},
             {"atomic", false},
             {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", json_obj({{"measure", 1}})}, {"pitch", 62}, {"tpc", 16}}),
                                        json_obj({{"op", "set_break"}, {"measure", 999}, {"kind", "line"}})})}}),
        "EditRejected");
    const auto &pitch_error = json_at(pitch_rejection, "error");
    CHECK(json_at(pitch_error, "applied") == 1);
    CHECK(json_at(pitch_error, "op_index") == 1);
    const auto &pitch_diagnostics = json_at(pitch_error, "diagnostics");
    REQUIRE(pitch_diagnostics.size() == 1u);
    CHECK(json_at(pitch_diagnostics[0], "severity") == "warning");
    const auto warning = music::json_sv(json_at(pitch_diagnostics[0], "message"));
    CHECK((warning.contains(tie_id) && warning.contains("different pitches")), "{}", warning);
    ok(host, "score_edit",
       json_obj({{"document", doc},
                 {"ops", music::json_array({json_obj({{"op", "add_mark"}, {"type", "text"}, {"at", a}, {"text", "hello"}})})}}));
    ok(host, "score_edit",
       json_obj(
           {{"document", doc}, {"ops", music::json_array({json_obj({{"op", "set_style"}, {"style", "staffDistance"}, {"value", 9.0}})})}}));
    ok(host, "score_edit",
       json_obj({{"document", doc}, {"ops", music::json_array({json_obj({{"op", "insert_measures"}, {"count", 1}})})}}));
    ok(host, "score_edit",
       json_obj({{"document", doc}, {"ops", music::json_array({json_obj({{"op", "add_part"}, {"instrument_id", "piano"}})})}}));
}

TEST("HostApi/ToolContractScoreEditAndCheckpoints") {
    REQUIRE(g_args.size() == 4u, "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT");
    const auto paths = contract_paths();
    auto made = HostApi::create({.resources = paths.assets});
    REQUIRE(made, "{}", made.error().message);
    auto &host = **made;

    const Json phrase = json_obj({{"op", "write_phrase"}, {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "Eb4"}})})}});
    auto linked = ok(host, "score_open", json_obj({{"path", path_text(paths.linked_input)}}));
    const auto linked_doc = json_at(linked, "document");
    const auto excerpt = json_at(json_at(json_at(linked, "outline"), "excerpts")[0], "id");
    const auto part_window =
        host.read(json_obj({{"document", linked_doc}, {"format", "both"}, {"excerpt", excerpt}, {"count", 1}, {"include_ids", true}}));
    REQUIRE(json_as<bool>(json_at(part_window, "ok")), "{}", music::dump_json(part_window));
    CHECK(json_at(part_window, "score") == "excerpt");
    CHECK(json_at(part_window, "excerpt") == excerpt);
    CHECK(music::json_sv(json_at(part_window, "summary")).starts_with("Excerpt " + music::json_string(excerpt) + "\n"));
    Json part_query = json_obj({{"document", linked_doc},
                                {"mode", "elements"},
                                {"excerpt", excerpt},
                                {"query", json_obj({{"types", music::json_array({"Note"})}})}});
    const auto scoped = ok(host, "score_read", part_query);
    REQUIRE(!json_at(scoped, "elements").empty());
    CHECK(json_at(json_at(json_at(scoped, "elements")[0], "score"), "excerpt") == excerpt);
    // query.excerpt is retired; excerpt is top-level only.
    Json nested_excerpt = json_obj({{"document", linked_doc},
                                    {"mode", "elements"},
                                    {"query", json_obj({{"excerpt", excerpt}, {"types", music::json_array({"Note"})}})}});
    error(host, "score_read", nested_excerpt, "InvalidArgument");
    const auto linked_outline_ids =
        ok(host, "score_read", json_obj({{"document", linked_doc}, {"mode", "outline"}, {"include_ids", true}}));
    const auto bar_id = json_at(json_at(json_at(linked_outline_ids, "outline"), "measures")[0], "id");
    music::json_set(part_query, "excerpt", bar_id);
    error(host, "score_read", part_query, "InvalidArgument");
    const auto invalid_read = host.read(json_obj({{"document", linked_doc}, {"format", "both"}, {"excerpt", bar_id}}));
    const auto invalid_write = host.edit(json_obj({{"document", linked_doc}, {"excerpt", bar_id}, {"ops", music::json_array({phrase})}}));
    CHECK(json_at(json_at(invalid_read, "error"), "document") == linked_doc);
    CHECK(json_at(json_at(invalid_write, "error"), "document") == linked_doc);
    auto notes =
        ok(host, "score_read",
           json_obj({{"document", linked_doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Note"})}})}}));
    Json target;
    for (const auto &note : notes["elements"].elements()) {
        if (json_at(note, "links").size() > 1) {
            target = note;
            break;
        }
    }
    REQUIRE(target.is_object(), "fixture has no linked note");
    const auto note = music::json_string(json_at(target, "id")), copy = music::json_string(json_at(target, "links")[1]);
    auto initial_note_props = ok(
        host, "score_read",
        json_obj(
            {{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"color", "pitch"})}}));
    const Json initial_color = json_at(json_at(initial_note_props, "properties")[0], "value");
    const Json initial_pitch = json_at(json_at(initial_note_props, "properties")[1], "value");
    REQUIRE((initial_pitch != Json(74)), "fixture note already at test pitch");

    ok(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "save"}, {"name", "initial"}}));
    const auto listed = ok(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "list"}}));
    CHECK(json_at(listed, "checkpoints") == music::json_array("initial"));
    CHECK(json_at(ok(host, "score_read", json_obj({{"document", linked_doc}, {"mode", "outline"}})), "checkpoints") ==
          music::json_array("initial"));
    error(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "list"}, {"name", "initial"}}), "InvalidArgument");
    error(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "save"}}), "InvalidArgument");
    Json color = json_obj({{"r", 12}, {"g", 34}, {"b", 56}, {"a", 255}});
    ok(host, "score_edit",
       json_obj({{"document", linked_doc},
                 {"ops", music::json_array(
                             {json_obj({{"op", "set_property"}, {"target", idref(note)}, {"property", "color"}, {"value", color}})})}}));
    ok(host, "score_edit",
       json_obj({{"document", linked_doc},
                 {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(note)}, {"pitch", 74}})})}}));
    auto linked_prop =
        ok(host, "score_read",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(copy)}, {"props", music::json_array({"pitch"})}}));
    REQUIRE((json_at(json_at(linked_prop, "properties")[0], "value") == Json(74)), "linked pitch did not propagate");

    auto restored = ok(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "restore"}, {"name", "initial"}}));
    REQUIRE((json_at(restored, "revision") != json_at(linked_prop, "revision")), "score_checkpoint restore did not advance revision");
    auto after_restore = ok(
        host, "score_read",
        json_obj(
            {{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"color", "pitch"})}}));
    REQUIRE((json_at(json_at(after_restore, "properties")[0], "value") == initial_color &&
             json_at(json_at(after_restore, "properties")[1], "value") == initial_pitch),
            "score_checkpoint restore did not revert note edits");
    auto copy_after_restore =
        ok(host, "score_read",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(copy)}, {"props", music::json_array({"pitch"})}}));
    REQUIRE((json_at(json_at(copy_after_restore, "properties")[0], "value") == initial_pitch),
            "score_checkpoint restore did not revert linked copy pitch");

    auto export_mscx = [&](const Json &token) {
        loia::Vec<loia::u8> out;
        auto res = host.with_document(music::json_sv(token), {}, [&](engrave::Document &d) -> music::api::Result<void> {
            auto exported = d.export_score({.format = engrave::Format::MSCX});
            if (!exported) return loia::Unexpected(music::api::api_error(exported.error()));
            out = loia::move(*exported);
            return {};
        });
        if (!res) CHECK(false, "{}", res.error().message);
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
    REQUIRE((json_at(json_at(preflight_fail, "error"), "op_index") == 1 && !json_at(preflight_fail, "error").contains("poisoned") &&
             json_at(json_at(preflight_fail, "error"), "applied") == 0),
            "preflight failure reported wrong state");
    auto after_preflight =
        ok(host, "score_read",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"color"})}}));
    REQUIRE((json_at(after_preflight, "revision") == before_preflight_rev &&
             json_at(json_at(after_preflight, "properties")[0], "value") == initial_color),
            "preflight failure altered document");

    // Mid-batch rejection keeps prefix ops applied without poisoning the document.
    auto mid_fail = error(
        host, "score_edit",
        json_obj(
            {{"document", linked_doc},
             {"atomic", false},
             {"ops", music::json_array(
                         {json_obj({{"op", "set_pitch"}, {"note", idref(note)}, {"pitch", 73}}),
                          json_obj({{"op", "set_pitch"}, {"note", idref(music::json_sv(json_at(target, "measure")))}, {"pitch", 72}})})}}),
        "InvalidArgument");
    const auto &mid_error = json_at(mid_fail, "error");
    REQUIRE((json_at(mid_error, "op_index") == 1 && json_at(mid_error, "applied") == 1 && !mid_error.contains("poisoned") &&
             mid_error.contains("created_count") && !mid_error.contains("created")),
            "mid-batch failure did not report op_index, applied count, and unpoisoned prefix diff");
    auto after_mid =
        ok(host, "score_read",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"pitch"})}}));
    REQUIRE((json_at(after_mid, "revision") != before_preflight_rev && json_at(mid_error, "revision") == json_at(after_mid, "revision") &&
             json_at(json_at(after_mid, "properties")[0], "value") == Json(73)),
            "mid-batch failure did not retain completed prefix op");
    REQUIRE((export_mscx(linked_doc) != mscx_before), "mid-batch edit did not change native export");
    ok(host, "score_edit",
       json_obj({{"document", linked_doc},
                 {"expected_revision", json_at(json_at(mid_fail, "error"), "revision")},
                 {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(note)}, {"pitch", 75}})})}}));
    auto after_followup =
        ok(host, "score_read",
           json_obj({{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"pitch"})}}));
    REQUIRE((json_at(json_at(after_followup, "properties")[0], "value") == Json(75)), "follow-up edit after mid-batch rejection failed");

    ok(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "restore"}, {"name", "initial"}}));
    REQUIRE((export_mscx(linked_doc) == mscx_before), "score_checkpoint restore did not restore original native export bytes");

    // Execution-time rejection after an op creates IDs exposes those IDs on the error for follow-up edits.
    const auto prefix_doc =
        json_at(ok(host, "score_create", json_obj({{"template_id", "Treble_Clef"}, {"title", "Prefix test"}})), "document");
    const auto prefix_m0 = music::json_string(
        json_at(json_at(json_at(ok(host, "score_read", json_obj({{"document", prefix_doc}, {"mode", "outline"}, {"include_ids", true}})),
                                "outline"),
                        "measures")[0],
                "id"));
    auto prefix_rests = ok(host, "score_read",
                           json_obj({{"document", prefix_doc},
                                     {"mode", "elements"},
                                     {"query", json_obj({{"types", music::json_array({"Rest"})}, {"measure", 1}, {"count", 1}})}}));
    REQUIRE((json_at(prefix_rests, "elements").size() == 1), "expected one initial rest in template measure");
    const auto prefix_rest = music::json_string(json_at(json_at(prefix_rests, "elements")[0], "id"));
    auto prefix_fail = error(
        host, "score_edit",
        json_obj({{"document", prefix_doc},
                  {"expected_revision", "1"},
                  {"include_ids", true},
                  {"atomic", false},
                  {"ops", music::json_array({json_obj({{"op", "write_phrase"},
                                                       {"lanes", music::json_array({json_obj(
                                                                     {{"measure", prefix_m0}, {"offset", "0"}, {"content", "C4:1/4"}})})}}),
                                             json_obj({{"op", "remove"}, {"target", idref(prefix_rest)}})})}}),
        "StaleHandle");
    const auto &prefix_err = json_at(prefix_fail, "error");
    REQUIRE((json_at(prefix_err, "op_index") == 1 && json_at(prefix_err, "applied") == 1 && !prefix_err.contains("poisoned") &&
             json_at(prefix_err, "revision") == "2" && json_at(prefix_err, "created").size() == 4 &&
             json_at(prefix_err, "removed").empty() && json_at(prefix_err, "replaced") == music::json_array(prefix_rest)),
            "prefix rejection returned unexpected error metadata");
    auto prefix_notes =
        ok(host, "score_read",
           json_obj({{"document", prefix_doc},
                     {"mode", "elements"},
                     {"query", json_obj({{"types", music::json_array({"Note"})}, {"props", music::json_array({"pitch"})}})}}));
    REQUIRE((json_at(prefix_notes, "elements").size() == 1), "expected one created note in score");
    const auto created_note = music::json_string(json_at(json_at(prefix_notes, "elements")[0], "id"));
    const auto created_ids = prefix_err["created"].elements();
    REQUIRE((json_at(json_at(json_at(prefix_notes, "elements")[0], "props")[0], "value") == Json(60) &&
             loia::find(created_ids.begin(), created_ids.end(), idref(created_note)) != created_ids.end()),
            "created note ID or pitch missing from score after prefix rejection");
    ok(host, "score_edit",
       json_obj({{"document", prefix_doc},
                 {"expected_revision", json_at(prefix_err, "revision")},
                 {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(created_note)}, {"pitch", 67}})})}}));
    auto pitched_notes =
        ok(host, "score_read",
           json_obj({{"document", prefix_doc},
                     {"mode", "elements"},
                     {"query", json_obj({{"types", music::json_array({"Note"})}, {"props", music::json_array({"pitch"})}})}}));
    REQUIRE((json_at(pitched_notes, "elements").size() == 1 &&
             json_at(json_at(json_at(pitched_notes, "elements")[0], "props")[0], "value") == Json(67)),
            "follow-up edit using prefix-created note ID did not update score");
    ok(host, "score_close", json_obj({{"document", prefix_doc}}));
    auto recovered_props = ok(
        host, "score_read",
        json_obj(
            {{"document", linked_doc}, {"mode", "properties"}, {"target", idref(note)}, {"props", music::json_array({"color", "pitch"})}}));
    REQUIRE((json_at(json_at(recovered_props, "properties")[0], "value") == initial_color &&
             json_at(json_at(recovered_props, "properties")[1], "value") == initial_pitch),
            "restore_checkpoint did not clear mid-batch edit");
    ok(host, "score_edit",
       json_obj({{"document", linked_doc},
                 {"ops", music::json_array({json_obj({{"op", "set_pitch"}, {"note", idref(note)}, {"pitch", 76}})})}}));

    error(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "restore"}, {"name", "missing"}}), "NotFound");
    error(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "drop"}, {"name", "missing"}}), "NotFound");
    ok(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "drop"}, {"name", "initial"}}));
    CHECK(json_at(ok(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "list"}})), "checkpoints") ==
          music::make_array());
    error(host, "score_checkpoint", json_obj({{"document", linked_doc}, {"action", "restore"}, {"name", "initial"}}), "NotFound");
    ok(host, "score_close", json_obj({{"document", linked_doc}}));
}
