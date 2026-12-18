#include <loia/macros/test.h>

import engrave;
import engrave_mcp.host;
import engrave_mcp.host_api_test_support;
import engrave_mcp.json;
import engrave_mcp.test_json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.test;
import loia.text;

using namespace host_api_test;
using music::api::HostApi;
using music::api::HostErrorCode;
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

namespace {

// The MIDI pitch of the single-note chord at a 1-based staff and voice and a bar offset of a read_music bar, or -1.
int chord_pitch(loia::JsonRef bar, int staff, int voice, loia::StrView offset) {
    for (const auto &v : bar["voices"].elements()) {
        if (json_at(v, "staff") != staff || json_at(v, "voice") != voice) continue;
        for (const auto &event : v["events"].elements()) {
            if (json_at(event, "offset") == offset && event.contains("notes")) {
                return json_as<int>(event["notes"][0]["midi"]);
            }
        }
    }
    return -1;
}

// The numeric pageWidth style a native MSCX export of the master or an excerpt writes, or nullopt when it omits it.
loia::Optional<double> exported_page_width(HostApi &api, const Json &doc, loia::Optional<Json> excerpt = {}) {
    loia::String xml;
    const auto exported = api.with_document(music::json_sv(doc), {}, [&](engrave::Document &d) -> music::api::Result<void> {
        engrave::ExportOptions options{.format = engrave::Format::MSCX};
        if (excerpt) {
            options.score.excerpt = engrave::element_id_from_string(music::json_sv(*excerpt));
            if (!options.score.excerpt) return loia::Unexpected(music::api::detail::invalid_error("excerpt is not an EID"));
        }
        auto exported = d.export_score(options);
        if (!exported) return loia::Unexpected(music::api::api_error(exported.error()));
        xml.assign(reinterpret_cast<const char *>(exported->data()), exported->size());
        return {};
    });
    if (!exported) {
        CHECK(false, "{}", exported.error().message);
        return loia::nullopt;
    }
    constexpr loia::StrView open = "<pageWidth>";
    const auto start = xml.find(open);
    if (!start) return loia::nullopt;
    const auto value_start = *start + open.size();
    const auto value_end = xml.find('<', value_start);
    const auto number = (value_end ? xml.view().substr(value_start, *value_end - value_start) : xml.view().substr(value_start)).trim();
    const auto parsed = loia::from_chars<loia::f64>(number);
    if (!parsed) {
        CHECK(false, "invalid <pageWidth> number: {}", number);
        return loia::nullopt;
    }
    return *parsed;
}

} // namespace

TEST("HostApiTest/OutlineAndLayoutFollowBreaksAndShowPhysicalBars") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 6);
    const auto outline = [&] {
        return json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}))["outline"], "pages");
    };
    CHECK(outline() == 1);
    const auto set_break = [](int bar, const char *kind) { return json_obj({{"op", "set_break"}, {"measure", bar}, {"kind", kind}}); };
    ok(api, "score_edit", edit_ops(doc, {set_break(1, "line"), set_break(2, "page"), set_break(3, "section"), set_break(4, "nobreak")}));
    const auto pages = outline();
    CHECK(pages == 2);
    const auto layout = ok(api, "score_layout", json_obj({{"document", doc}, {"mode", "pages"}}));
    CHECK(json_at(layout, "page_count") == pages);
    REQUIRE(layout["pages"].size() == 2u);
    int page_number = 0, system_number = 0, next = 1;
    for (const auto &page : layout["pages"].elements()) {
        CHECK(json_at(page, "page") == ++page_number);
        for (const auto &system : page["systems"].elements()) {
            CHECK(json_at(system, "system") == ++system_number);
            CHECK(json_at(system, "first_measure") == next);
            CHECK(json_at(system, "first_bar") == next);
            next += json_as<int>(system["measure_count"]);
            CHECK(json_at(system, "last_measure") == next - 1);
            CHECK(json_at(system, "last_bar") == next - 1);
        }
        if (page_number == 1) CHECK(next == 3);
    }
    CHECK(next == 7);
    CHECK(json_at(layout, "system_count") == system_number);
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 6}}));
    int i = 0;
    for (const auto *kind : loia::Array{"line", "page", "section", "nobreak"}) {
        CHECK(json_at(window["measures"][i], "layout_break") == kind);
        CHECK(json_at(window["measures"][i], "repeat_count") == 1);
        CHECK(music::json_sv(json_at(window, "summary")).contains(loia::format("break={}", kind)));
        ++i;
    }
    CHECK(!window["measures"][4].contains("layout_break"));
}

TEST("HostApiTest/TitleTextPreservesAmpersandsAndSymbols") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = json_at(ok(api, "score_create", json_obj({{"title", "Title"}})), "document");
    const auto titles =
        ok(api, "score_read",
           json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Text"})}})}}));
    REQUIRE(titles["elements"].size() == 1u);
    const auto target = json_at(titles["elements"][0], "id");
    // set_property("text", ...) expects valid XML and rejects unescaped '&'.
    error(api, "score_edit",
          edit_ops(doc, {json_obj({{"op", "set_property"}, {"target", target}, {"property", "text"}, {"value", "A & B"}})}),
          "InvalidArgument");
    for (const auto &[xml, plain] :
         loia::Array<loia::Pair<const char *, const char *>, 3>{{{"A &amp; B", "A & B"},
                                                                 {"for Piano, Guitar, Bass &amp; Drums", "for Piano, Guitar, Bass & Drums"},
                                                                 {"<sym>metNoteQuarterUp</sym> = 102", nullptr}}}) {
        ok(api, "score_edit",
           edit_ops(doc, {json_obj({{"op", "set_property"}, {"target", target}, {"property", "text"}, {"value", xml}})}));
        const auto outline = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));
        if (!plain) {
            const auto props =
                ok(api, "score_read",
                   json_obj({{"document", doc}, {"mode", "properties"}, {"target", target}, {"props", music::json_array({"text"})}}));
            CHECK(json_at(props["properties"][0], "value") == xml);
        } else {
            CHECK(json_at(outline["outline"], "title") == plain);
        }
    }
    // A text mark takes plain Unicode by default and validates XML when rich is true.
    for (const auto *plain_text : loia::Array{"A & B", "1 < 2"}) {
        ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "text"}, {"at", pos(1)}, {"text", plain_text}})}));
    }
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "text"}, {"at", pos(1)}, {"text", "<b>A &amp; B</b>"}, {"rich", true}})}));
    error(api, "score_edit",
          edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "text"}, {"at", pos(1)}, {"text", "A & B"}, {"rich", true}})}),
          "InvalidArgument");
}

TEST("HostApiTest/SetTempoSetsStructuredRateAndDisplayText") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    ok(api, "score_edit",
       edit_ops(doc,
                {json_obj(
                    {{"op", "set_tempo"}, {"at", pos(1)}, {"beat_unit", "1/4"}, {"dots", 1}, {"bpm", 96.0}, {"text", "Allegro & vivo"}})}));
    const auto outline = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));
    const auto signatures = json_at(outline["outline"], "signatures").elements();
    const auto tempo = loia::find_if(signatures.begin(), signatures.end(), [](const Json &s) { return json_at(s, "type") == "Tempo"; });
    REQUIRE(tempo != signatures.end());
    CHECK(json_at(*tempo, "text") == "Allegro & vivo");
    CHECK(json_as<double>(json_at(*tempo, "bpm")) > 143.9);
    CHECK(json_as<double>(json_at(*tempo, "bpm")) < 144.1);
    error(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_tempo"}, {"at", pos(2)}, {"dots", 3}, {"bpm", 120.0}})}),
          "InvalidArgument");
    error(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_tempo"}, {"at", pos(2)}, {"bpm", 0.0}})}), "InvalidArgument");
}

TEST("HostApiTest/HiddenTempoKeepsBatchReferencesAndPrefixCounts") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    const auto tempo = json_obj({{"op", "set_tempo"}, {"at", pos(1)}, {"bpm", 100}, {"set", json_obj({{"visible", false}})}});
    const auto mark = json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"at", pos(2)}, {"value", "mf"}});
    const auto hide = json_obj({{"op", "set_property"}, {"target", opref(1, 0)}, {"property", "visible"}, {"value", false}});
    music::api::ValueCatalogue catalogue;
    catalogue.properties["visible"] = engrave::ValueKind::BOOL;
    const auto decoded = decode_ops(music::json_array({tempo, mark, hide}), catalogue);
    REQUIRE(decoded, "{}", decoded.error().message);
    REQUIRE(decoded->ops.size() == 3u);
    const auto &props = loia::get<engrave::SetTempo>(decoded->ops[0]).props;
    REQUIRE(props.size() == 1u);
    CHECK(props[0].first == "visible");
    CHECK(!loia::get<bool>(props[0].second));
    CHECK(loia::get<engrave::OpRef>(loia::get<engrave::SetProperty>(decoded->ops[2]).target).op == 1u);

    const auto missing = json_obj({{"op", "set_break"}, {"measure", 999}, {"kind", "line"}});
    auto request = edit_ops(doc, {tempo, mark, hide, missing});
    music::json_set(request, "atomic", false);
    music::json_set(request, "include_ids", true);
    const auto rejected = json_at(error(api, "score_edit", request, "EditRejected"), "error");
    CHECK(json_at(rejected, "op_index") == 3);
    CHECK(json_at(rejected, "applied") == 3);
    REQUIRE(rejected["created"].size() == 2u);
    for (const auto &id : rejected["created"].elements()) {
        const auto properties =
            ok(api, "score_read",
               json_obj({{"document", doc}, {"mode", "properties"}, {"target", id}, {"props", music::json_array({"visible"})}}));
        CHECK(json_at(properties["properties"][0], "value") == false);
    }
}

TEST("HostApiTest/PropertyTargetsAcceptStructuralOrdinalsWithoutEids") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    const auto check = [&](Json target, const char *name, Json value) {
        ok(api, "score_edit",
           edit_ops(doc, {json_obj({{"op", "set_property"}, {"target", target}, {"property", name}, {"value", value}})}));
        const auto result =
            ok(api, "score_read",
               json_obj({{"document", doc}, {"mode", "properties"}, {"target", target}, {"props", music::json_array({name})}}));
        CHECK(json_at(result["properties"][0], "value") == value);
    };
    check(json_obj({{"measure", 2}, {"type", "Measure"}}), "stretch", 1.5);
    check(json_obj({{"staff", 1}, {"type", "Staff"}}), "small", true);
    check(json_obj({{"part", 1}}), "visible", false);
    check(json_obj({{"part", 1}, {"type", "Part"}}), "visible", true);
    check(json_obj({{"measure", 2}, {"type", "measure"}}), "stretch", 1.25);
    check(json_obj({{"staff", 1}, {"type", "sTaFf"}}), "small", false);
    check(json_obj({{"part", 1}, {"type", "PART"}}), "visible", false);
    error(api, "score_read", json_obj({{"document", doc}, {"mode", "properties"}, {"target", json_obj({{"part", 1}, {"measure", 1}})}}),
          "InvalidArgument");
}

TEST("HostApiTest/ScoreGrowthLimitsRejectBeforeMutation") {
    HostApiTest fx;
    auto &host = fx.session();
    auto parts = music::make_array();
    for (int i = 0; i < 65; ++i) music::json_push(parts, "piano");
    error(host, "score_create", json_obj({{"parts", loia::move(parts)}}), "InvalidArgument");
    const auto doc = short_score(host, 1);
    auto batch =
        edit_ops(doc, {json_obj({{"op", "insert_measures"}, {"count", 1024}}), json_obj({{"op", "insert_measures"}, {"count", 1}})});
    music::json_set(batch, "atomic", false);
    const auto rejected = error(host, "score_edit", batch, "InvalidArgument");
    CHECK(json_at(rejected["error"], "op_index") == 1);
    CHECK(json_at(rejected["error"], "applied") == 0);
    const auto read = ok(host, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));
    CHECK(read["outline"]["measures"].size() == 1u);
}

TEST("HostApiTest/ScoreEditRollsBackMidBatchByDefaultAndWhenExplicit") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto revision = json_at(created, "revision");
    const Json range = json_obj({{"document", doc}, {"format", "both"}, {"count", 1}, {"include_ids", true}});
    const auto before = api.read(range);
    REQUIRE(json_at(before, "ok") == true, "{}", music::dump_json(before));
    Json batch = json_obj(
        {{"document", doc},
         {"ops",
          music::json_array({enter_at(pos(1), 60),
                             json_obj({{"op", "set_pitch"}, {"note", json_obj({{"measure", 1}, {"offset", "1/8"}})}, {"pitch", 62}})})}});
    static constexpr bool explicit_modes[] = {false, true};
    for (bool explicit_atomic : explicit_modes) {
        if (explicit_atomic) music::json_set(batch, "atomic", true);
        const auto failed = json_at(error(api, "score_edit", batch, "EditRejected"), "error");
        CHECK(json_at(failed, "op_index") == 1);
        CHECK(json_at(failed, "applied") == 0);
        CHECK(json_at(failed, "revision") == revision);
        CHECK(api.read(range) == before);
    }
}

TEST("HostApiTest/PresetCancellationStopsSnapshotCaptureAndLeavesTheScoreEditable") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto revision = json_at(created, "revision");
    const Json range = json_obj({{"document", doc}, {"format", "both"}, {"count", 1}});
    const auto before = api.read(range);
    REQUIRE(json_at(before, "ok") == true, "{}", music::dump_json(before));

    loia::Atomic<bool> cancelled{true};
    const auto expect_cancelled = [&](const Json &out, loia::StrView message) {
        REQUIRE(json_at(out, "ok") == false, "{}", music::dump_json(out));
        const auto &e = json_at(out, "error");
        CHECK(json_at(e, "code") == "Cancelled", "{}", music::dump_json(out));
        CHECK(music::json_sv(json_at(e, "message")).contains(message), "{}", music::dump_json(out));
        CHECK(!e.contains("poisoned"), "{}", music::dump_json(out));
        CHECK(api.read(range) == before);
    };
    auto batch = edit_ops(doc, {enter_at(pos(1), 60)});
    expect_cancelled(api.edit(batch, &cancelled), "cancelled");
    music::json_set(batch, "atomic", false);
    expect_cancelled(api.edit(batch, &cancelled), "batch cancelled before edit");
    const Json phrase =
        edit_ops(doc, {json_obj({{"op", "write_phrase"}, {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "Eb4"}})})}})});
    expect_cancelled(api.edit(phrase, &cancelled), "cancelled");
    const Json save_cp = json_obj({{"document", doc}, {"action", "save"}, {"name", "draft"}});
    const Json restore_cp = json_obj({{"document", doc}, {"action", "restore"}, {"name", "draft"}});
    expect_cancelled(api.checkpoint(save_cp, &cancelled), "snapshot capture cancelled");
    error(api, "score_checkpoint", restore_cp, "NotFound");

    cancelled = false;
    music::json_set(batch, "atomic", true);
    const auto edited = api.edit(batch, &cancelled);
    REQUIRE(json_at(edited, "ok") == true, "{}", music::dump_json(edited));
    CHECK(json_at(edited, "revision") != revision);
    CHECK(!edited.contains("ops"));
    CHECK(!edited.contains("created"));
    CHECK(json_as<int>(json_at(edited, "created_count")) > 0);
    const auto checkpointed = api.checkpoint(save_cp, &cancelled);
    REQUIRE(json_at(checkpointed, "ok") == true, "{}", music::dump_json(checkpointed));
    const auto written = api.edit(phrase, &cancelled);
    REQUIRE(json_at(written, "ok") == true, "{}", music::dump_json(written));
    CHECK(chord_pitch(json_at(api.read(range), "measures")[0], 1, 1, "0") == 63);
    ok(api, "score_checkpoint", restore_cp);
    CHECK(chord_pitch(json_at(api.read(range), "measures")[0], 1, 1, "0") == 60);
}

TEST("HostApiTest/ScoreEditResolvesOneBasedPositions") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", json_obj({{"template_id", "Piano"}}));
    const auto doc = json_at(created, "document");
    const auto outlined = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"include_ids", true}}));
    const auto &bars = json_at(json_at(outlined, "outline"), "measures");
    REQUIRE(bars.size() >= 4u);
    const auto bar_two = json_at(bars[1], "id");
    const auto bar_three = json_at(bars[2], "id");
    const auto enter = json_obj(
        {{"op", "write_phrase"},
         {"lanes", music::json_array({json_obj({{"measure", 2}, {"offset", "1/4"}, {"staff", 2}, {"voice", 2}, {"content", "C4:1/4"}})})}});
    ok(api, "score_edit",
       json_obj(
           {{"document", doc},
            {"ops",
             music::json_array(
                 {enter, json_obj({{"op", "set_key"}, {"measure", 2}, {"staff", 2}, {"key", 2}}),
                  json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"start", pos(2, "1/4", 2, 2)}, {"end", 3}}),
                  json_obj({{"op", "add_volta"}, {"first_measure", 2}, {"last_measure", 3}, {"endings", music::json_array({1})}})})}}));
    const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 4}, {"include_ids", true}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    const auto bar = window["measures"][1];
    REQUIRE(json_at(bar, "id") == bar_two);
    const auto voices = bar["voices"].elements();
    const auto voice =
        loia::find_if(voices.begin(), voices.end(), [](const Json &v) { return json_at(v, "staff") == 2 && json_at(v, "voice") == 2; });
    REQUIRE(voice != voices.end());
    const auto events = (*voice)["events"].elements();
    const auto chord = loia::find_if(events.begin(), events.end(), [](const Json &event) { return event.contains("notes"); });
    REQUIRE(chord != events.end());
    CHECK(json_at(*chord, "offset") == "1/4");
    const auto changes = bar["signature_changes"].elements();
    CHECK(loia::count_if(changes.begin(), changes.end(), [](const Json &s) {
              return json_at(s, "type") == "KeySig" && json_at(s, "staff") == 2 && json_at(s, "key") == 2;
          }) == 1u);
    REQUIRE(json_at(window, "spanners").size() == 1u);
    const auto hairpin = window["spanners"][0];
    CHECK(json_at(json_at(hairpin, "start"), "measure_id") == bar_two);
    CHECK(json_at(json_at(hairpin, "end"), "measure_id") == json_at(bars[3], "id"));
    CHECK(json_at(json_at(hairpin, "end"), "offset") == "0");
    REQUIRE(json_at(window, "voltas").size() == 1u);
    const auto volta = window["voltas"][0];
    CHECK(json_at(json_at(volta, "start"), "measure_id") == bar_two);
    CHECK(json_at(json_at(volta, "end"), "measure_id") == bar_three);
    CHECK(json_at(json_at(volta, "end"), "offset") == json_at(bars[2], "duration"));

    ok(api, "score_edit",
       json_obj({{"document", doc},
                 {"ops", music::json_array({json_obj({{"op", "insert_measures"}, {"before", bar_two}, {"count", 1}}),
                                            json_obj({{"op", "set_repeat_barlines"}, {"measure", 2}, {"start", true}})})}}));
    // Bar 2 is resolved after the insertion, so it names the inserted bar rather than the old bar two.
    const auto shifted = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 4}, {"include_ids", true}}));
    REQUIRE(json_at(shifted, "ok") == true, "{}", music::dump_json(shifted));
    CHECK(json_at(json_at(shifted, "measures")[1], "repeat_start") == true);
    CHECK(json_at(json_at(shifted, "measures")[2], "id") == bar_two);
    CHECK(json_at(json_at(shifted, "measures")[2], "repeat_start") == false);
}

TEST("EditCodec/OneBasedOrdinalsDecodeToZeroBasedSelectors") {
    music::api::ValueCatalogue catalogue;
    catalogue.styles["pageWidth"] = engrave::ValueKind::REAL;
    // A failed decode yields the first Op alternative, so the caller's loia::get fails the test.
    const auto decode = [&](const Json &op) -> engrave::Op {
        auto batch = decode_ops(music::json_array({op}), catalogue);
        if (!batch) {
            CHECK(false, "{}: {}", music::dump_json(op), batch.error().message);
            return {};
        }
        CHECK(!batch->scope, "decode_batch set a batch scope");
        return loia::move(batch->ops[0]);
    };
    const auto tempo_at = [](Json at) { return json_obj({{"op", "set_tempo"}, {"at", loia::move(at)}, {"bpm", 120.0}}); };
    const auto tempo =
        loia::get<engrave::SetTempo>(decode(tempo_at(json_obj({{"measure", 3}, {"staff", 2}, {"voice", 4}, {"offset", "3/8"}}))));
    const auto &relative = loia::get<engrave::ElementAt>(tempo.at).at;
    CHECK(relative.measure.index == 2);
    CHECK(relative.staff == 1);
    CHECK(relative.voice == 3);
    CHECK(relative.offset.num == 3);
    CHECK(relative.offset.den == 8);
    const auto defaults = loia::get<engrave::ElementAt>(loia::get<engrave::SetTempo>(decode(tempo_at(json_obj({{"measure", 1}})))).at).at;
    CHECK(defaults.measure.index == 0);
    CHECK(defaults.staff == 0);
    CHECK(defaults.voice == 0);
    CHECK(defaults.offset.num == 0);

    const auto segment =
        json_obj({{"kind", "segment"}, {"measure", "A_A"}, {"staff", 2}, {"voice", 3}, {"tick", "1/2"}, {"segment_kind", "ChordRest"}});
    const auto explicit_at = loia::get<engrave::SetTempo>(decode(tempo_at(segment))).at;
    const auto &address = loia::get<engrave::SegmentAddress>(loia::get<engrave::Address>(explicit_at));
    CHECK(engrave::to_string(address.measure) == "A_A");
    CHECK(address.staff == 1);
    CHECK(address.voice == 2);
    CHECK(address.tick.num == 1);
    CHECK(address.tick.den == 2);
    CHECK(address.kind == "ChordRest");
    CHECK(loia::holds_alternative<engrave::ElementId>(loia::get<engrave::SetTempo>(decode(tempo_at("A_A"))).at));
    const auto tempo_opref = decode_ops(
        music::json_array({json_obj({{"op", "add"}, {"anchor", "A_A"}, {"type", "StaffText"}}), tempo_at(opref(0, 0))}), catalogue);
    REQUIRE(tempo_opref, "{}", tempo_opref.error().message.c_str());
    CHECK(loia::holds_alternative<engrave::OpRef>(loia::get<engrave::SetTempo>(tempo_opref->ops[1]).at));

    const auto key = loia::get<engrave::SetKeySig>(decode(json_obj({{"op", "set_key"}, {"measure", 5}, {"staff", 2}, {"key", 1}})));
    CHECK(loia::get<engrave::MeasureIndex>(key.measure).index == 4);
    CHECK(loia::get<engrave::StaffIndex>(*key.staff).index == 1);
    CHECK(loia::get<engrave::StaffIndex>(loia::get<engrave::RemoveStaff>(decode(json_obj({{"op", "remove_staff"}, {"staff", 1}}))).staff)
              .index == 0);
    const auto inserted = loia::get<engrave::InsertMeasures>(decode(json_obj({{"op", "insert_measures"}, {"before", 2}, {"count", 1}})));
    CHECK(loia::get<engrave::MeasureIndex>(*inserted.before).index == 1);
    CHECK(!(loia::get<engrave::InsertMeasures>(decode(json_obj({{"op", "insert_measures"}, {"count", 1}}))).before));
    const auto removed = loia::get<engrave::RemoveMeasures>(decode(json_obj({{"op", "remove_measures"}, {"first", 2}, {"last", "A_A"}})));
    CHECK(loia::get<engrave::MeasureIndex>(removed.first).index == 1);
    CHECK(loia::holds_alternative<engrave::ElementId>(removed.last));
    const auto volta = loia::get<engrave::AddVolta>(
        decode(json_obj({{"op", "add_volta"}, {"first_measure", 1}, {"last_measure", 2}, {"endings", music::json_array({1})}})));
    CHECK(loia::get<engrave::MeasureIndex>(volta.first_measure).index == 0);
    CHECK(loia::get<engrave::MeasureIndex>(volta.last_measure).index == 1);
    const auto meter = loia::get<engrave::SetTimeSig>(decode(json_obj({{"op", "set_meter"}, {"measure", 7}, {"sig", "3/4"}})));
    CHECK(loia::get<engrave::MeasureIndex>(meter.measure).index == 6);
    const auto line_break =
        loia::get<engrave::SetLayoutBreak>(decode(json_obj({{"op", "set_break"}, {"measure", 7}, {"kind", "line"}, {"on", true}})));
    CHECK(loia::get<engrave::MeasureIndex>(line_break.measure).index == 6);
    const auto repeat = loia::get<engrave::SetRepeatBarlines>(decode(json_obj({{"op", "set_repeat_barlines"}, {"measure", 7}})));
    CHECK(loia::get<engrave::MeasureIndex>(repeat.measure).index == 6);

    // add_spanner with an integer end decodes to AddSpannerToBarEnd; an onset/ref end decodes to AddSpanner.
    const auto bar_end = loia::get<engrave::AddSpannerToBarEnd>(
        decode(json_obj({{"op", "add_spanner"}, {"type", "PalmMute"}, {"start", pos(2, "1/4", 1, 2)}, {"end", 3}})));
    const auto &start = loia::get<engrave::ElementAt>(bar_end.start).at;
    CHECK(start.measure.index == 1);
    CHECK(start.voice == 1);
    CHECK(start.offset.den == 4);
    CHECK(loia::get<engrave::MeasureIndex>(bar_end.end.measure).index == 2);
    const auto appended =
        decode_ops(music::json_array({json_obj({{"op", "add"}, {"anchor", "A_A"}, {"type", "StaffText"}}),
                                      json_obj({{"op", "add_spanner"}, {"type", "PalmMute"}, {"start", "A_A"}, {"end", opref(0, 0)}})}),
                   catalogue);
    REQUIRE(appended, "{}", appended.error().message.c_str());
    CHECK(loia::holds_alternative<engrave::OpRef>(loia::get<engrave::AddSpanner>(appended->ops[1]).end));
    const auto spanner =
        loia::get<engrave::AddSpanner>(decode(json_obj({{"op", "add_spanner"}, {"type", "LetRing"}, {"start", pos(1)}, {"end", pos(2)}})));
    CHECK(loia::get<engrave::ElementAt>(spanner.end).at.measure.index == 1);
    const auto added =
        loia::get<engrave::Add>(decode(json_obj({{"op", "add"}, {"anchor", json_obj({{"measure", 4}})}, {"type", "StaffText"}})));
    CHECK(loia::get<engrave::ElementAt>(added.anchor).at.measure.index == 3);

    const auto inherited = loia::get<engrave::SetStyle>(decode(json_obj({{"op", "set_style"}, {"style", "pageWidth"}, {"value", 9.0}})));
    CHECK(!inherited.score);
    const auto selected =
        loia::get<engrave::SetStyle>(decode(json_obj({{"op", "set_style"}, {"excerpt", "A_B"}, {"style", "pageWidth"}, {"value", 9.0}})));
    REQUIRE((selected.score && selected.score->excerpt));
    CHECK(engrave::to_string(*selected.score->excerpt) == "A_B");

    const Json invalid_ops[] = {
        json_obj({{"op", "set_meter"}, {"measure", 0}, {"sig", "3/4"}}),
        json_obj({{"op", "remove_staff"}, {"staff", -1}}),
        json_obj({{"op", "insert_measures"}, {"before", segment}, {"count", 1}}),
        json_obj({{"op", "set_key"}, {"measure", 1}, {"staff", segment}, {"key", 0}}),
        tempo_at(json_obj({{"measure", 0}})),
        tempo_at(json_obj({{"measure", 1}, {"staff", 0}})),
        tempo_at(json_obj({{"measure", 1}, {"voice", 5}})),
        json_obj({{"op", "add"}, {"anchor", json_obj({{"measure", 0}})}, {"type", "StaffText"}}),
        json_obj({{"op", "add"}, {"anchor", 1}, {"type", "StaffText"}}),
        json_obj({{"op", "add_part"}, {"instrument_id", "violin"}, {"before", 0}}),
        json_obj({{"op", "set_pitch"}, {"note", json_obj({{"measure", 0}})}, {"pitch", 60}}),
        json_obj({{"op", "add_tie"}, {"note", 1}}),
        json_obj({{"op", "add_tuplet"}, {"first", json_obj({{"offset", "0"}})}, {"last", "A_A"}}),
        json_obj({{"op", "remove"}, {"target", json_obj({{"measure", 1}, {"staff", 0}})}}),
        json_obj({{"op", "enter_notes"}, {"at", pos(1)}, {"duration", "1/4"}, {"pitches", music::json_array({"C4"})}}),
        json_obj({{"op", "enter_drums"}, {"at", pos(1)}, {"duration", "1/4"}, {"keys", music::json_array({36})}}),
        json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "PalmMute"}, {"start", pos(1)}, {"end", 2}}),
    };
    for (const auto &invalid : invalid_ops) {
        CHECK(!decode_ops(music::json_array({invalid}), catalogue), "{}", music::dump_json(invalid));
    }
}

namespace {

// The concert spellings of the chord at a bar offset of staff 1, voice 1, joined by spaces; empty for a rest.
loia::String chord_spelling(loia::JsonRef bar, loia::StrView offset, int staff = 1) {
    loia::String out;
    for (const auto &v : bar["voices"].elements()) {
        if (json_at(v, "staff") != staff || json_at(v, "voice") != 1) continue;
        for (const auto &event : v["events"].elements()) {
            if (json_at(event, "offset") != offset || !event.contains("notes")) continue;
            for (const auto &note : event["notes"].elements()) {
                if (!out.empty()) out += " ";
                out += note.contains("concert") ? music::json_sv(json_at(note, "concert")) : loia::StrView("drum");
            }
        }
    }
    return out;
}

const Json *event_at(loia::JsonRef bar, loia::StrView offset, int staff = 1) {
    for (const auto &v : bar["voices"].elements()) {
        if (json_at(v, "staff") != staff || json_at(v, "voice") != 1) continue;
        for (const auto &event : v["events"].elements()) {
            if (json_at(event, "offset") == offset) return &event;
        }
    }
    return nullptr;
}

loia::usize count_marks(loia::JsonRef bar, loia::StrView key, loia::StrView value) {
    if (!bar.contains("markings")) return 0;
    const auto marks = bar["markings"].elements();
    return loia::count_if(marks.begin(), marks.end(),
                          [&](const Json &m) { return m.contains(key) && m[key].is_string() && music::json_sv(json_at(m, key)) == value; });
}

Json enter_spelled(const Json &at, Json pitches, const char *duration = "1/4", const char *pitch_mode = nullptr) {
    loia::String content;
    const auto items = pitches.elements();
    if (items.size() == 1u) {
        content = loia::format("{}:{}", music::json_sv(items[0]), duration);
    } else {
        content = "[";
        for (loia::usize i = 0; i < items.size(); ++i) {
            if (i) content += " ";
            content += music::json_sv(items[i]);
        }
        loia::format_to(content, "]:{}", duration);
    }
    Json lane = at;
    music::json_set(lane, "content", loia::move(content));
    if (pitch_mode) music::json_set(lane, "pitch_mode", pitch_mode);
    return json_obj({{"op", "write_phrase"}, {"lanes", music::json_array({loia::move(lane)})}});
}

Json selector(int measure, const char *offset = nullptr) {
    Json out = json_obj({{"measure", measure}});
    if (offset) music::json_set(out, "offset", offset);
    return out;
}

Json with(Json object, const char *key, Json value) {
    music::json_set(object, key, loia::move(value));
    return object;
}

// An add_mark of a kind, or of a token its vocabulary lets name the whole mark ("mf", "staccato", "crescendo"), at a
// position: "anchor" is a point mark's `at`.
Json marking(const char *type, const char *where, Json ref) {
    const loia::StrView token = type;
    Json out = json_obj({{"op", "add_mark"}, {"type", type}});
    const auto kinds = engrave::mark_vocabulary();
    if (loia::none_of(kinds.begin(), kinds.end(), [&](const auto &kind) { return kind.kind == token; })) {
        for (const auto &kind : kinds) {
            const auto field = loia::find_if(kind.fields.begin(), kind.fields.end(),
                                             [&](const auto &f) { return f.shorthand && engrave::mark_token(kind.kind, f.name, token); });
            if (field == kind.fields.end()) continue;
            music::json_set(out, "type", kind.kind);
            music::json_set(out, field->name, token);
            break;
        }
    }
    music::json_set(out, loia::StrView(where) == "anchor" ? "at" : where, loia::move(ref));
    return out;
}

} // namespace

TEST("EditCodec/CompactSelectorsPitchesAndPartsDecodeToEngineTypes") {
    music::api::ValueCatalogue catalogue;
    catalogue.properties["visible"] = engrave::ValueKind::BOOL;
    const auto decode = [&](const Json &op) -> engrave::Op {
        auto batch = decode_ops(music::json_array({op}), catalogue);
        if (!batch) {
            CHECK(false, "{}: {}", music::dump_json(op), batch.error().message);
            return {};
        }
        return loia::move(batch->ops[0]);
    };

    // Selector ordinals are 1-based, and staff, voice and offset record whether the caller gave them.
    const auto set = loia::get<engrave::SetPitch>(
        decode(json_obj({{"op", "set_pitch"},
                         {"note", json_obj({{"measure", 2}, {"offset", "1/4"}, {"staff", 2}, {"voice", 3}, {"note", 2}})},
                         {"pitch", "Eb4"},
                         {"pitch_mode", "written"}})));
    const auto &note = loia::get<engrave::ElementAt>(set.note);
    CHECK(note.at.measure.index == 1);
    CHECK(note.at.staff == 1);
    CHECK(note.at.voice == 2);
    CHECK(note.at.offset.num == 1);
    CHECK(note.at.offset.den == 4);
    CHECK(note.staff_explicit);
    CHECK(note.offset_explicit);
    CHECK(note.voice_explicit);
    REQUIRE(note.note_index.has_value());
    CHECK(*note.note_index == 1);
    CHECK(!note.pitch.has_value());
    CHECK(!note.type.has_value());
    CHECK(!note.index.has_value());
    REQUIRE(set.spelled.has_value());
    CHECK((set.spelled->step == engrave::StepName::E));
    CHECK(set.spelled->alter == -1);
    CHECK(set.spelled->octave == 4);
    CHECK(!set.tpc.has_value());
    CHECK((set.pitch_mode == engrave::PitchDomain::Written));
    const auto midi = loia::get<engrave::SetPitch>(decode(json_obj({{"op", "set_pitch"}, {"note", "A_A"}, {"pitch", 61}, {"tpc", 21}})));
    CHECK(midi.pitch == 61);
    CHECK(!midi.spelled.has_value());
    REQUIRE(midi.tpc.has_value());
    CHECK(*midi.tpc == 21);
    CHECK((midi.pitch_mode == engrave::PitchDomain::Concert));

    const auto removed = loia::get<engrave::Remove>(
        decode(json_obj({{"op", "remove"}, {"target", json_obj({{"measure", 1}, {"type", "lyric"}, {"index", 2}})}})));
    const auto &target = loia::get<engrave::ElementAt>(removed.target);
    CHECK(target.at.measure.index == 0);
    CHECK(target.at.staff == 0);
    CHECK(target.at.voice == 0);
    CHECK(target.at.offset.num == 0);
    CHECK(!target.staff_explicit);
    CHECK(!target.offset_explicit);
    CHECK(!target.voice_explicit);
    REQUIRE((target.type.has_value() && target.index.has_value()));
    CHECK(*target.type == "lyric");
    CHECK(*target.index == 1);

    const auto spelled_remove =
        loia::get<engrave::Remove>(decode(json_obj({{"op", "remove"}, {"target", json_obj({{"measure", 1}, {"pitch", "C#5"}})}})));
    const auto &spelled_target = loia::get<engrave::ElementAt>(spelled_remove.target);
    REQUIRE((spelled_target.pitch.has_value() && spelled_target.pitch->spelled.has_value()));
    CHECK((spelled_target.pitch->spelled->step == engrave::StepName::C));
    CHECK(spelled_target.pitch->spelled->alter == 1);
    CHECK(spelled_target.pitch->spelled->octave == 5);

    const auto midi_remove = loia::get<engrave::Remove>(
        decode(json_obj({{"op", "remove"}, {"target", json_obj({{"measure", 1}, {"offset", "1/4"}, {"pitch", 61}})}})));
    const auto &midi_target = loia::get<engrave::ElementAt>(midi_remove.target);
    REQUIRE(midi_target.pitch.has_value());
    CHECK(midi_target.pitch->pitch == 61);
    CHECK(!midi_target.pitch->spelled.has_value());
    CHECK(midi_target.offset_explicit);

    // Printed bar selector decodes to MeasureIndex{.index = bar, .printed = true}.
    const auto bar_remove = loia::get<engrave::Remove>(decode(json_obj({{"op", "remove"}, {"target", json_obj({{"bar", 0}})}})));
    const auto &bar_target = loia::get<engrave::ElementAt>(bar_remove.target);
    CHECK(bar_target.at.measure.index == 0);
    CHECK(bar_target.at.measure.printed);

    // Key strings and stack flags decode to engine types.
    const auto key_str = loia::get<engrave::SetKeySig>(decode(json_obj({{"op", "set_key"}, {"bar", 1}, {"key", "Eb"}})));
    CHECK(loia::get<engrave::MeasureIndex>(key_str.measure).index == 1);
    CHECK(loia::get<engrave::MeasureIndex>(key_str.measure).printed);
    CHECK(key_str.key == -3);
    const auto tempo_stack =
        loia::get<engrave::SetTempo>(decode(json_obj({{"op", "set_tempo"}, {"at", selector(1)}, {"bpm", 120.0}, {"stack", true}})));
    CHECK(tempo_stack.stack);

    CHECK(loia::holds_alternative<engrave::ElementAt>(
        loia::get<engrave::SetDuration>(decode(json_obj({{"op", "set_duration"}, {"chord_rest", selector(3)}, {"duration", "1/2"}})))
            .chord_rest));
    const auto property = loia::get<engrave::SetProperty>(decode(json_obj(
        {{"op", "set_property"}, {"target", with(selector(1), "type", "articulation")}, {"property", "visible"}, {"value", false}})));
    CHECK(*loia::get<engrave::ElementAt>(property.target).type == "articulation");
    CHECK(loia::holds_alternative<engrave::ElementAt>(
        loia::get<engrave::ResetProperty>(decode(json_obj({{"op", "reset_property"}, {"target", selector(1)}, {"property", "visible"}})))
            .target));

    // A bare number in a part field is a 1-based part.
    CHECK(
        loia::get<engrave::PartIndex>(loia::get<engrave::RemovePart>(decode(json_obj({{"op", "remove_part"}, {"part", 2}}))).part).index ==
        1);
    CHECK(loia::get<engrave::PartIndex>(loia::get<engrave::AddStaff>(decode(json_obj({{"op", "add_staff"}, {"part", 1}}))).part).index ==
          0);
    const auto inserted = loia::get<engrave::AddPart>(decode(json_obj({{"op", "add_part"}, {"instrument_id", "violin"}, {"before", 3}})));
    REQUIRE(inserted.before.has_value());
    CHECK(loia::get<engrave::PartIndex>(*inserted.before).index == 2);
    const auto excerpts =
        loia::get<engrave::GenerateExcerpts>(decode(json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({2, "A_A"})}})));
    REQUIRE(excerpts.parts.size() == 2u);
    CHECK(loia::get<engrave::PartIndex>(excerpts.parts[0]).index == 1);
    CHECK(loia::holds_alternative<engrave::ElementId>(excerpts.parts[1]));

    // Drum keys are entered via write_phrase and selected with d<key>.
    const auto drum_phrase = loia::get<engrave::WritePhrase>(decode(
        json_obj({{"op", "write_phrase"}, {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "[d36 d42 d0]:1/4"}})})}})));
    REQUIRE(drum_phrase.phrase.lanes.size() == 1u);
    for (int key : loia::Array{0, 36, 127}) {
        const auto target = with(selector(1), "pitch", loia::format("d{}", key));
        const auto remove = loia::get<engrave::Remove>(decode(json_obj({{"op", "remove"}, {"target", target}})));
        const auto &pitch = loia::get<engrave::ElementAt>(remove.target).pitch;
        REQUIRE(pitch);
        CHECK(pitch->pitch == key);
        CHECK(!pitch->spelled);
    }

    // add_lyrics handles lyrics (and add_mark type:"lyric" is retired); add_mark handles all other typed marks.
    const auto lyric_op =
        loia::get<engrave::AddLyrics>(decode(json_obj({{"op", "add_lyrics"}, {"at", selector(2, "1/2")}, {"text", "la"}, {"verse", 3}})));
    const auto &lyric_at = loia::get<engrave::ElementAt>(lyric_op.at);
    CHECK(lyric_at.at.measure.index == 1);
    CHECK(lyric_at.offset_explicit);
    CHECK(!lyric_at.staff_explicit);
    CHECK(lyric_op.verse == loia::Optional<int>(2));
    CHECK(lyric_op.text == "la");
    const auto last_verse =
        loia::get<engrave::AddLyrics>(decode(json_obj({{"op", "add_lyrics"}, {"at", selector(1)}, {"text", "la"}, {"verse", 64}})));
    CHECK(last_verse.verse == loia::Optional<int>(63));

    const auto mark_of = [&](const Json &op) { return loia::get<engrave::AddMark>(decode(op)); };
    // Only at and end take a bare bar number: an end barline and a line that reaches a bar's end.
    const auto barline = mark_of(with(marking("barline", "at", 3), "subtype", "double"));
    CHECK(loia::get<engrave::MeasureIndex>(*barline.start).index == 2);
    CHECK(barline.mark.body == (engrave::MarkBody{engrave::BarlineMark{"double"}}));
    CHECK(mark_of(with(marking("barline", "at", 3), "subtype", "final")).mark.body == (engrave::MarkBody{engrave::BarlineMark{"end"}}));
    CHECK(mark_of(with(marking("barline", "at", 3), "subtype", "double_heavy")).mark.body ==
          (engrave::MarkBody{engrave::BarlineMark{"double-heavy"}}));
    const auto hairpin = mark_of(with(with(marking("hairpin", "start", pos(1)), "end", 2), "subtype", "crescendo"));
    CHECK(loia::get<engrave::ElementAt>(*hairpin.start).staff_explicit);
    CHECK(loia::get<engrave::MeasureIndex>(*hairpin.end).index == 1);
    CHECK(hairpin.mark.body == (engrave::MarkBody{engrave::HairpinMark{"crescendo"}}));
    CHECK(hairpin.mark.scope == engrave::MarkScope::INSTRUMENT);
    CHECK(mark_of(with(with(marking("hairpin", "start", pos(1)), "end", 2), "niente", true)).mark.body ==
          (engrave::MarkBody{engrave::HairpinMark{"", true}}));
    const auto gliss =
        mark_of(with(with(marking("glissando", "start", with(selector(1), "note", 2)), "end", with(selector(1, "1/4"), "pitch", "G4")),
                     "text", "gliss."));
    CHECK(*loia::get<engrave::ElementAt>(*gliss.start).note_index == 1);
    CHECK((loia::get<engrave::ElementAt>(*gliss.end).pitch->spelled->step == engrave::StepName::G));
    CHECK(gliss.mark.body == (engrave::MarkBody{engrave::GlissandoMark{"", "gliss."}}));
    CHECK(mark_of(with(marking("clef", "at", selector(2)), "clef", "F")).mark.body == (engrave::MarkBody{engrave::ClefMark{"F"}}));
    const auto ornament = mark_of(json_obj({{"op", "add_mark"}, {"type", "ornament"}, {"at", "A_A"}, {"symbol", "trill"}}));
    CHECK(loia::holds_alternative<engrave::ElementId>(*ornament.start));
    CHECK(ornament.mark.body == (engrave::MarkBody{engrave::ArticulationMark{"trill", true}}));
    CHECK(mark_of(with(marking("articulation", "at", selector(1)), "symbol", "staccato")).mark.body ==
          (engrave::MarkBody{engrave::ArticulationMark{"staccato", false}}));
    CHECK(mark_of(with(marking("trill", "start", selector(1)), "end", 1)).mark.body == (engrave::MarkBody{engrave::TrillMark{}}));
    const auto soft = mark_of(with(with(marking("dynamic", "at", selector(1)), "value", "pp"), "scope", "voice"));
    CHECK(soft.mark.body == (engrave::MarkBody{engrave::DynamicMark{"pp"}}));
    CHECK(soft.mark.scope == engrave::MarkScope::VOICE);
    const auto custom_dyn = mark_of(with(marking("dynamic", "at", selector(1)), "custom_text", "p dolce"));
    CHECK(custom_dyn.mark.body == (engrave::MarkBody{engrave::DynamicMark{"other-dynamics", "p dolce"}}));
    CHECK(mark_of(with(with(marking("text", "at", selector(1)), "kind", "rehearsal_mark"), "text", "A")).mark.body ==
          (engrave::MarkBody{engrave::TextMark{engrave::TextMark::Kind::REHEARSAL, "A"}}));
    CHECK(mark_of(with(marking("text", "at", selector(1)), "text", "A")).mark.body ==
          (engrave::MarkBody{engrave::TextMark{engrave::TextMark::Kind::STAFF, "A"}}));
    CHECK(mark_of(with(with(marking("tremolo", "start", selector(1)), "end", selector(1, "1/4")), "subtype", "c16")).mark.body ==
          (engrave::MarkBody{engrave::TremoloMark{"c16", true}}));
    CHECK(mark_of(with(with(marking("text_line", "start", selector(1)), "end", 1), "begin_text", "rit.")).mark.body ==
          (engrave::MarkBody{engrave::TextLineMark{.begin_text = "rit."}}));

    // Each kind takes only the fields its vocabulary lists; the engine checks their tokens and anchors.
    const loia::Pair<Json, loia::StrView> refused[] = {
        {with(marking("fermata", "at", selector(1)), "ornament", false), "ops[0].ornament: fermata takes no such field"},
        {with(with(marking("hairpin", "start", selector(1)), "end", 1), "value", "crescendo"), "ops[0].value: hairpin takes no such field"},
        {with(with(marking("ottava", "start", selector(1)), "end", 1), "clef", "F"), "ops[0].clef: ottava takes no such field"},
        {with(with(marking("harmony", "at", selector(1)), "kind", "expression"), "text", "C"), "ops[0].kind: harmony takes no such field"},
        {with(with(marking("dynamic", "at", selector(1)), "end", 1), "value", "p"), "ops[0].end: dynamic takes no such field"},
        {marking("articulation", "start", selector(1)), "ops[0].start: articulation takes no such field"},
        {with(marking("slur", "start", selector(1)), "at", selector(1)), "ops[0].at: slur takes no such field"},
        {with(marking("dynamic", "at", selector(1)), "props", music::json_array()), "ops[0].props: dynamic takes no such field"},
        {with(marking("dynamic", "at", selector(1)), "scope", "system"), "ops[0].scope: invalid choice"},
        {with(with(marking("text", "at", selector(1)), "kind", "caption"), "text", "x"), "ops[0].kind: invalid choice"},
        {marking("sparkle", "at", selector(1)), "ops[0].type: unknown mark type"},
        {json_obj({{"op", "add_mark"}, {"type", "lyric"}, {"at", selector(1)}, {"text", "la"}}), "ops[0].type: use add_lyrics"},
        {json_obj({{"op", "add_mark"}, {"type", "staccato"}, {"at", selector(1)}}), "ops[0].type: unknown mark type"},
        {marking("line", "start", selector(1)), "ops[0].type: unknown mark type"},
    };
    for (const auto &[op, needle] : refused) {
        const auto failed = decode_ops(music::json_array({op}));
        REQUIRE(!failed, "{}", music::dump_json(op));
        CHECK(failed.error().message.starts_with(needle), "{} => {}", music::dump_json(op), failed.error().message);
        CHECK(failed.error().op_index == 0u);
    }
}

TEST("EditCodec/SelectorPitchAndMarkingErrorsNameTheirField") {
    const Json a = "A_A";
    const auto remove = [](Json target) { return json_obj({{"op", "remove"}, {"target", loia::move(target)}}); };
    const auto set_pitch = [&](Json pitch) { return json_obj({{"op", "set_pitch"}, {"note", a}, {"pitch", loia::move(pitch)}}); };
    const auto lyrics = [](Json verse) {
        return json_obj({{"op", "add_lyrics"}, {"at", selector(1)}, {"text", "la"}, {"verse", loia::move(verse)}});
    };
    const loia::Pair<Json, loia::StrView> cases[] = {
        {remove(with(with(selector(1), "note", 1), "pitch", 60)), "ops[0].target.pitch: conflicting note selectors"},
        {remove(with(selector(1), "extra", true)), "ops[0].target.extra: unknown field"},
        {remove(selector(0)), "ops[0].target.measure:"},
        {remove(json_obj({{"offset", "0"}})), "ops[0].target.measure: missing field"},
        {remove(with(selector(1), "note", 0)), "ops[0].target.note:"},
        {remove(with(with(selector(1), "type", "lyric"), "index", 0)), "ops[0].target.index:"},
        {remove(with(selector(1), "voice", 5)), "ops[0].target.voice:"},
        {remove(with(selector(1), "offset", "1/0")), "ops[0].target.offset:"},
        {remove(with(selector(1), "pitch", "d036")), "ops[0].target.pitch: invalid drum key"},
        {remove(with(selector(1), "pitch", "d-1")), "ops[0].target.pitch: invalid drum key"},
        {remove(with(selector(1), "pitch", "d128")), "ops[0].target.pitch: invalid drum key"},
        {remove(with(selector(1), "pitch", "d3x")), "ops[0].target.pitch: invalid drum key"},
        {set_pitch("d36"), "ops[0].pitch: invalid pitch"},
        {remove(with(selector(1), "pitch", 128)), "ops[0].target.pitch: invalid pitch"},
        {remove(with(selector(1), "pitch", true)), "ops[0].target.pitch:"},
        {with(set_pitch("Eb4"), "tpc", 9), "ops[0].pitch: conflicting spelling"},
        {set_pitch("H4"), "ops[0].pitch: invalid pitch"},
        {set_pitch("Eb"), "ops[0].pitch: invalid octave"},
        {set_pitch("Ebbbb4"), "ops[0].pitch: invalid pitch"},
        {set_pitch(128), "ops[0].pitch:"},
        {set_pitch(nullptr), "ops[0].pitch: wrong type"},
        {with(set_pitch(60), "pitch_mode", "sounding"), "ops[0].pitch_mode: invalid choice"},
        {json_obj({{"op", "remove_part"}, {"part", 0}}), "ops[0].part:"},
        {json_obj({{"op", "remove_part"}, {"part", selector(1)}}), "ops[0].part"},
        {json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({1, 0})}}), "ops[0].parts[1]:"},
        {json_obj({{"op", "set_key"}, {"measure", 1}, {"staff", selector(1)}, {"key", 0}}), "ops[0].staff"},
        {json_obj({{"op", "add"}, {"anchor", 1}, {"type", "StaffText"}}), "ops[0].anchor"},
        {with(marking("hairpin", "start", 1), "end", 2), "ops[0].start"},
        {marking("barline", "at", 0), "ops[0].at:"},
        {lyrics(0), "ops[0].verse:"},
        {lyrics(65), "ops[0].verse:"},
        {lyrics(2147483647), "ops[0].verse:"},
        {with(marking("clef", "at", selector(1)), "clef", 1), "ops[0].clef:"},
        {with(marking("lyric", "at", selector(1)), "text", "la"), "ops[0].type: use add_lyrics"},
        {with(marking("dynamic", "at", selector(1)), "niente", 1), "ops[0].niente: dynamic takes no such field"},
        {with(marking("hairpin", "start", selector(1)), "niente", 1), "ops[0].niente: wrong type"},
        {with(marking("dynamic", "at", selector(1)), "note", 1), "ops[0].note: dynamic takes no such field"},
        {json_obj({{"op", "add_mark"}, {"at", selector(1)}}), "ops[0].type: missing mark type"},
    };
    for (const auto &[op, field] : cases) {
        const auto decoded = decode_ops(music::json_array({op}));
        REQUIRE(!decoded, "{}", music::dump_json(op));
        CHECK(decoded.error().message.starts_with(field), "{} => {}", music::dump_json(op), decoded.error().message);
    }
}

TEST("HostApiTest/ScoreEditSpelledPitchesAndSelectorsEditLiveNotes") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    ok(api, "score_edit",
       edit_ops(doc,
                {enter_spelled(pos(1), music::json_array({"C4", "E4", "G4"})), enter_spelled(pos(1, "1/4"), music::json_array({"Eb4"})),
                 enter_spelled(pos(1, "1/2"), music::json_array({"D4"})), enter_spelled(pos(1, "3/4"), music::json_array({"D4"}))}));
    const Json range = json_obj({{"document", doc}, {"format", "both"}, {"count", 1}});
    auto window = api.read(range);
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    CHECK(chord_spelling(json_at(window, "measures")[0], "0") == "C4 E4 G4");
    CHECK(chord_spelling(json_at(window, "measures")[0], "1/4") == "Eb4");

    // A chord note by number or by pitch, the only note of a chord, and chords by their onset.
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_pitch"}, {"note", with(selector(1), "note", 2)}, {"pitch", "F4"}}),
                      json_obj({{"op", "set_pitch"}, {"note", with(selector(1), "pitch", "G4")}, {"pitch", 69}}),
                      json_obj({{"op", "set_pitch"}, {"note", selector(1, "1/4")}, {"pitch", "F#4"}}),
                      json_obj({{"op", "set_duration"}, {"chord_rest", selector(1, "3/4")}, {"duration", "1/8"}})}));
    window = api.read(range);
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    {
        const auto bar = json_at(window, "measures")[0];
        CHECK(chord_spelling(bar, "0") == "C4 F4 A4");
        CHECK(chord_spelling(bar, "1/4") == "F#4");
        const auto *shortened = event_at(bar, "3/4");
        REQUIRE(shortened != nullptr);
        CHECK(json_at(*shortened, "duration") == "1/8");
    }

    // A selector that cannot name one note is refused when its operation runs, and nothing changes.
    const auto revision = json_at(window, "revision");
    const Json unresolved[] = {
        selector(1),                        // three notes
        with(selector(1), "pitch", "E4"),   // no such pitch
        with(selector(1), "pitch", "Gbb4"), // F4 is not spelled this way
        with(selector(1), "note", 4),       // past the chord
        selector(2),                        // a rest
        selector(1, "1/8"),                 // no onset
    };
    for (const auto &note : unresolved) {
        const auto failed = json_at(
            error(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_pitch"}, {"note", note}, {"pitch", "B4"}})}), "EditRejected"),
            "error");
        CHECK(json_at(failed, "op_index") == 0, "{}", music::dump_json(note));
        CHECK(json_at(failed, "revision") == revision, "{}", music::dump_json(note));
    }
    // A position names no note, and a note selector names no chord.
    error(api, "score_edit",
          edit_ops(doc, {json_obj({{"op", "set_duration"}, {"chord_rest", with(selector(1), "note", 1)}, {"duration", "1/8"}})}),
          "InvalidArgument");
    error(api, "score_edit",
          edit_ops(doc, {json_obj({{"op", "add"}, {"anchor", with(selector(1), "type", "lyric")}, {"type", "StaffText"}})}),
          "InvalidArgument");

    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "remove"}, {"target", with(selector(1), "pitch", "F4")}}),
                      json_obj({{"op", "remove"}, {"target", selector(1, "1/4")}})}));
    window = api.read(range);
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    const auto bar = json_at(window, "measures")[0];
    CHECK(chord_spelling(bar, "0") == "C4 A4");
    const auto *emptied = event_at(bar, "1/4");
    REQUIRE(emptied != nullptr);
    CHECK(emptied->contains("rest"), "{}", music::dump_json(*emptied));
}

TEST("HostApiTest/PickupKeepsBothStavesInsideTheirBarsAndRejectsRawActualLength") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", json_obj({{"template_id", "Grand_Staff"}}));
    const auto doc = json_at(created, "document");
    const auto outlined = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"include_ids", true}}));
    const auto first = json_at(outlined["outline"]["measures"][0], "id");
    const auto structural =
        error(api, "score_edit",
              edit_ops(doc, {json_obj({{"op", "set_property"}, {"target", first}, {"property", "timesigActual"}, {"value", "1/4"}})}),
              "InvalidArgument");
    CHECK(structural["error"]["reason"].str_or() == "property_structural");
    const auto info = ok(api, "runtime", json_obj({{"scope", "type"}, {"type", "Measure"}}));
    const auto props = info["type"]["props"].elements();
    CHECK(loia::any_of(props.begin(), props.end(),
                       [](const Json &p) { return json_at(p, "name") == "timesigActual" && json_at(p, "mutation") == "structural"; }));
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_pickup"}, {"duration", "1/4"}})}));
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_duration"}, {"chord_rest", selector(1)}, {"duration", "1/4"}})}));
    const auto range = json_obj({{"document", doc}, {"format", "both"}, {"count", 2}});
    const auto before = ok(api, "score_read", range);
    for (int staff : loia::Array{1, 2}) {
        const auto *rest = event_at(before["measures"][0], "0", staff);
        REQUIRE((rest && rest->contains("rest")));
        CHECK(json_at(*rest, "duration") == "1/4");
    }
    const auto write = [&](int measure, const char *content) {
        ok(api, "score_edit", phrase_ops(doc, music::json_array({json_obj({{"measure", measure}, {"staff", 1}, {"content", content}})})));
    };
    write(1, "A4:e B4:e |");
    write(2, "C5:w |");
    const auto after = ok(api, "score_read", range);
    CHECK(chord_spelling(after["measures"][0], "0") == "A4");
    CHECK(chord_spelling(after["measures"][0], "1/8") == "B4");
    CHECK(chord_spelling(after["measures"][1], "0") == "C5");
    CHECK(after["measures"][1]["voices"][0]["events"][0]["duration"].str_or() == "1/1");
    error(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_pickup"}, {"measure", 2}, {"duration", "1/2"}})}), "EditRejected");
    CHECK(ok(api, "score_read", range) == after);
}

TEST("HostApiTest/OttavasChangeConcertAndMidiButKeepWrittenPitch") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    for (int bar : loia::Array{1, 2}) {
        const auto line = with(with(marking("ottava", "start", pos(bar)), "end", bar), "subtype", bar == 1 ? "8va" : "8vb");
        ok(api, "score_edit", edit_ops(doc, {enter_spelled(pos(bar), music::json_array({"F#5"})), line}));
    }
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"pitch_mode", "both"}, {"count", 2}}));
    for (int bar : loia::Array{0, 1}) {
        const auto note = window["measures"][bar]["voices"][0]["events"][0]["notes"][0];
        CHECK(json_at(note, "written") == "F#5");
        CHECK(json_at(note, "concert") == (bar == 0 ? "F#6" : "F#4"));
        CHECK(json_at(note, "midi") == (bar == 0 ? 90 : 66));
    }
}

TEST("HostApiTest/MusicWindowShowsNotePropertiesOnPitchedAndDrumNotes") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    ok(api, "score_edit",
       edit_ops(doc,
                {json_obj({{"op", "add_part"}, {"instrument_id", "drum-kit-5"}}), enter_spelled(pos(1), music::json_array({"C4"})),
                 enter_spelled(pos(1, "1/4"), music::json_array({"E4"})), enter_spelled(pos(1, "1/2"), music::json_array({"D4"})),
                 json_obj({{"op", "write_phrase"},
                           {"lanes", music::json_array({json_obj({{"measure", 1}, {"staff", 2}, {"content", "d38:1/4 d38:1/4"}})})}})}));
    const auto set = [](int staff, const char *offset, const char *property, Json value) {
        return json_obj({{"op", "set_property"},
                         {"target", with(pos(1, offset, staff), "note", 1)},
                         {"property", property},
                         {"value", loia::move(value)}});
    };
    // Ghost and dead are mutually exclusive note attacks; test both on pitched and drum notes.
    ok(api, "score_edit",
       edit_ops(doc,
                {set(1, "0", "ghost", true), set(1, "0", "head", "cross"), set(1, "1/4", "dead", true), set(1, "1/4", "head", "cross"),
                 set(2, "0", "ghost", true), set(2, "0", "head", "cross"), set(2, "1/4", "dead", true), set(2, "1/4", "head", "cross")}));
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
    const auto bar = json_at(window, "measures")[0];
    for (int staff = 1; staff <= 2; ++staff) {
        const auto *ghost_ev = event_at(bar, "0", staff);
        REQUIRE(ghost_ev);
        const auto ghost_note = json_at(*ghost_ev, "notes")[0];
        REQUIRE((ghost_note.contains("ghost") && !ghost_note.contains("dead") && ghost_note.contains("head")), "{}",
                music::dump_json(window));
        CHECK(json_at(ghost_note, "ghost") == true);
        CHECK(json_at(ghost_note, "head") == "cross");

        const auto *dead_ev = event_at(bar, "1/4", staff);
        REQUIRE(dead_ev);
        const auto dead_note = json_at(*dead_ev, "notes")[0];
        REQUIRE((!dead_note.contains("ghost") && dead_note.contains("dead") && dead_note.contains("head")), "{}", music::dump_json(window));
        CHECK(json_at(dead_note, "dead") == true);
        CHECK(json_at(dead_note, "head") == "cross");
    }
    const auto *plain = event_at(bar, "1/2");
    REQUIRE(plain);
    const auto normal = json_at(*plain, "notes")[0];
    CHECK(!normal.contains("ghost"));
    CHECK(!normal.contains("dead"));
    CHECK(!normal.contains("head"));
    const auto summary = music::json_sv(json_at(window, "summary"));
    CHECK(summary.contains("C4(ghost)(head=cross)"));
    CHECK(summary.contains("E4(dead)(head=cross)"));
    CHECK(summary.contains("d38(ghost)(head=cross)"));
    CHECK(summary.contains("d38(dead)(head=cross)"));
}

TEST("HostApiTest/ScoreEditPartNumbersDrumKeysAndWrittenPitches") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    const auto instrument = [&](loia::StrView query, auto &&wanted) -> loia::String {
        const auto found = ok(api, "runtime", json_obj({{"scope", "instruments"}, {"query", query}, {"include_drums", true}}));
        for (const auto &i : found["instruments"].elements()) {
            if (wanted(i)) return music::json_string(json_at(i, "id"));
        }
        return {};
    };
    const auto clarinet = instrument("clarinet", [](const Json &i) {
        return json_at(i, "uses_drumset") == false && json_at(json_at(i, "transpose"), "chromatic") == -2 && json_at(i, "staff_count") == 1;
    });
    const auto kit = instrument("drum", [](const Json &i) {
        if (json_at(i, "uses_drumset") != true) return false;
        const auto drums = i["drums"].elements();
        const auto has = [&](int key) {
            return loia::count_if(drums.begin(), drums.end(), [&](const Json &d) { return json_at(d, "key") == key; }) == 1u;
        };
        return has(36) && has(42);
    });
    REQUIRE((!clarinet.empty() && !kit.empty()), "clarinet '{}', kit '{}'", clarinet, kit);

    // Part numbers follow the batch: the clarinet becomes part 1, so the template's part is part 2 when it gains a staff.
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_part"}, {"instrument_id", clarinet}, {"before", 1}}),
                      json_obj({{"op", "add_part"}, {"instrument_id", kit}}), json_obj({{"op", "add_staff"}, {"part", 2}})}));
    auto outline = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "outline");
    {
        const auto parts = outline["parts"].elements();
        REQUIRE(parts.size() == 3u, "{}", music::dump_json(outline));
        CHECK(json_at(parts[0], "instrument_id") == clarinet);
        CHECK(json_at(parts[2], "instrument_id") == kit);
        int staff = 0;
        for (loia::usize p = 0; p < parts.size(); ++p) {
            CHECK(json_at(parts[p], "part") == static_cast<int>(p) + 1);
            for (const auto &s : parts[p]["staves"].elements()) {
                CHECK(json_at(s, "part") == static_cast<int>(p) + 1);
                CHECK(json_at(s, "staff") == ++staff);
            }
        }
        CHECK(json_at(parts[1], "staves").size() == 2u);
        CHECK(staff == 4);
    }

    // Written D4 on a B-flat clarinet sounds C4; the same spelling in concert pitch stays D4.
    ok(api, "score_edit",
       edit_ops(doc, {enter_spelled(pos(1), music::json_array({"D4"}), "1/4", "written"),
                      enter_spelled(pos(1, "1/4"), music::json_array({"D4"}), "1/4", "concert"),
                      json_obj({{"op", "set_pitch"}, {"note", selector(1, "1/4")}, {"pitch", "F#4"}, {"pitch_mode", "written"}}),
                      json_obj({{"op", "write_phrase"},
                                {"lanes", music::json_array({json_obj({{"measure", 1}, {"staff", 4}, {"content", "[d36 d42]:1/4"}})})}})}));
    const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"pitch_mode", "both"}, {"count", 1}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    const auto bar = json_at(window, "measures")[0];
    const auto *written = event_at(bar, "0");
    REQUIRE((written != nullptr && written->contains("notes")), "{}", music::dump_json(window));
    CHECK(json_at(json_at(*written, "notes")[0], "written") == "D4");
    CHECK(json_at(json_at(*written, "notes")[0], "concert") == "C4");
    const auto *respelled = event_at(bar, "1/4");
    REQUIRE((respelled != nullptr && respelled->contains("notes")), "{}", music::dump_json(window));
    CHECK(json_at(json_at(*respelled, "notes")[0], "written") == "F#4");
    CHECK(json_at(json_at(*respelled, "notes")[0], "concert") == "E4");
    const auto *hit = event_at(bar, "0", 4);
    REQUIRE((hit != nullptr && hit->contains("notes")), "{}", music::dump_json(window));
    const auto kick = with(pos(1, "0", 4), "pitch", "d36");
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_property"}, {"target", kick}, {"property", "ghost"}, {"value", true}})}));
    const auto props = ok(api, "score_read",
                          json_obj({{"document", doc}, {"mode", "properties"}, {"target", kick}, {"props", music::json_array({"ghost"})}}));
    CHECK(json_at(props["properties"][0], "value") == true);
    const auto struck = (*hit)["notes"].elements();
    REQUIRE(struck.size() == 2u);
    static constexpr int kit_keys[] = {36, 42};
    for (const int key : kit_keys) {
        CHECK(loia::count_if(struck.begin(), struck.end(),
                             [&](const Json &n) { return n.contains("drum") && json_at(n, "drum") == key; }) == 1u,
              "{}", key);
    }

    const auto missing =
        json_at(error(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_part"}, {"part", 4}})}), "EditRejected"), "error");
    CHECK(json_at(missing, "op_index") == 0);
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({1, 3})}}),
                      json_obj({{"op", "remove_part"}, {"part", 2}})}));
    outline = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "outline");
    REQUIRE(json_at(outline, "parts").size() == 2u, "{}", music::dump_json(outline));
    CHECK(json_at(json_at(outline, "parts")[0], "instrument_id") == clarinet);
    CHECK(json_at(json_at(outline, "parts")[1], "instrument_id") == kit);
    CHECK(json_at(json_at(outline, "parts")[1], "part") == 2);
    CHECK(json_at(outline, "excerpts").size() == 2u);
}

TEST("HostApiTest/ScoreEditAddMarkingCoversPointsLinesAndBarlines") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    const Json a = selector(1), b = selector(1, "1/4"), c = selector(1, "1/2"), d = selector(1, "3/4");
    const Json e = selector(2), f = selector(2, "1/4"), g = selector(2, "1/2");
    ok(api, "score_edit",
       edit_ops(doc, {enter_spelled(pos(1), music::json_array({"C4", "E4", "G4"})), enter_spelled(pos(1, "1/4"), music::json_array({"D4"})),
                      enter_spelled(pos(1, "1/2"), music::json_array({"E4"})), enter_spelled(pos(1, "3/4"), music::json_array({"F4"})),
                      enter_spelled(pos(2), music::json_array({"G4"})), enter_spelled(pos(2, "1/4"), music::json_array({"A4"})),
                      enter_spelled(pos(2, "1/2"), music::json_array({"B4"}), "1/2")}));
    auto request = edit_ops(doc, {marking("mf", "anchor", a),
                                  with(marking("dynamic", "anchor", b), "value", "p"),
                                  marking("staccato", "anchor", a),
                                  with(marking("ornament", "anchor", b), "symbol", "trill"),
                                  with(marking("fermata", "anchor", c), "symbol", "long"),
                                  with(marking("harmony", "anchor", a), "text", "Cm7"),
                                  with(marking("expression", "anchor", b), "text", "dolce"),
                                  with(with(marking("text", "anchor", c), "kind", "rehearsal_mark"), "text", "A"),
                                  json_obj({{"op", "add_lyrics"}, {"at", a}, {"text", "hel-lo"}, {"verse", 1}}),
                                  json_obj({{"op", "add_lyrics"}, {"at", a}, {"text", "two"}, {"verse", 2}}),
                                  with(marking("arpeggio", "anchor", a), "subtype", "up"),
                                  with(marking("tremolo", "anchor", b), "subtype", "r16"),
                                  with(with(marking("tremolo", "start", c), "end", d), "subtype", "c16"),
                                  with(marking("clef", "anchor", f), "clef", "F"),
                                  with(marking("barline", "anchor", 1), "subtype", "double"),
                                  with(marking("barline", "anchor", selector(2, "1/2")), "subtype", "dashed"),
                                  with(marking("slur", "start", a), "end", b),
                                  with(marking("crescendo", "start", a), "end", 1),
                                  with(with(marking("glissando", "start", with(selector(1), "pitch", "G4")), "end", b), "subtype", "wavy"),
                                  with(with(marking("trill", "start", e), "end", f), "subtype", "downprall"),
                                  with(with(marking("ottava", "start", f), "end", g), "subtype", "8vb"),
                                  with(marking("pedal", "start", e), "end", 2),
                                  with(with(marking("text_line", "start", c), "end", d), "begin_text", "rit.")});
    music::json_set(request, "include_ids", true);
    const auto marked = ok(api, "score_edit", request);
    REQUIRE(json_at(marked, "ok") == true, "{}", music::dump_json(marked));
    for (const auto &result : marked["ops"].elements()) CHECK(!json_at(result, "created").empty());

    auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 2}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    const auto expect_marks = [&]<loia::usize N>(int measure, const loia::Pair<loia::StrView, loia::StrView>(&wanted)[N]) {
        const auto bar = json_at(window, "measures")[static_cast<loia::usize>(measure - 1)];
        for (const auto &[key, value] : wanted) {
            CHECK(count_marks(bar, key, value) == 1u, "bar {} {}={}: {}", measure, key, value, music::dump_json(window));
        }
    };
    const loia::Pair<loia::StrView, loia::StrView> first_marks[] = {
        {"value", "mf"},
        {"value", "p"},
        {"symbol", "articStaccatoAbove"},
        {"symbol", "ornamentTrill"},
        {"symbol", "fermataLongAbove"},
        {"text", "Cm7"},
        {"text", "dolce"},
        {"text", "A"},
        {"text", "hel"},
        {"text", "two"},
        {"text", "lo"},
        {"subtype", "up"},
        {"subtype", "r16"},
        {"subtype", "c16"},
        {"subtype", "double"},
        {"kind", "rehearsal_mark"},
        {"kind", "expression"},
        {"syllabic", "end"},
    };
    const loia::Pair<loia::StrView, loia::StrView> second_marks[] = {{"clef", "F"}, {"subtype", "dashed"}};
    expect_marks(1, first_marks);
    expect_marks(2, second_marks);
    const auto line = [&](loia::StrView type) -> const Json * {
        for (const auto &s : window["spanners"].elements()) {
            if (json_at(s, "type") == type) return &s;
        }
        return nullptr;
    };
    static constexpr loia::StrView line_types[] = {"slur", "hairpin", "glissando", "trill", "ottava", "pedal", "text_line"};
    for (const auto type : line_types) REQUIRE(line(type) != nullptr, "{}: {}", type, music::dump_json(json_at(window, "spanners")));
    CHECK(json_at(window, "spanners").size() == 7u, "{}", music::dump_json(json_at(window, "spanners")));
    // A bar number as the end reaches the end of that bar.
    CHECK(json_at(json_at(*line("hairpin"), "end"), "measure") == 2);
    CHECK(json_at(json_at(*line("hairpin"), "end"), "offset") == "0");
    CHECK(json_at(json_at(*line("pedal"), "end"), "measure") == 2);
    CHECK(json_at(json_at(*line("pedal"), "end"), "offset") == "1/1");
    CHECK(json_at(*line("ottava"), "subtype") == "8vb");
    CHECK(json_at(*line("trill"), "subtype") == "downprall");
    CHECK(json_at(*line("glissando"), "subtype") == "wavy");

    // What a window shows is addressed by type, and by index where an onset carries several.
    const auto revision = json_at(window, "revision");
    const auto ambiguous =
        json_at(error(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove"}, {"target", with(selector(1), "type", "lyric")}})}),
                      "EditRejected"),
                "error");
    CHECK(music::json_sv(json_at(ambiguous, "message")).contains("index"), "{}", music::dump_json(ambiguous));
    CHECK(json_at(ambiguous, "revision") == revision);
    const auto lyric_text = [&](int index) {
        const auto read = ok(api, "score_read",
                             json_obj({{"document", doc},
                                       {"mode", "properties"},
                                       {"target", with(with(selector(1), "type", "lyric"), "index", index)},
                                       {"props", music::json_array({"text"})}}));
        return music::json_string(json_at(json_at(read, "properties")[0], "value"));
    };
    CHECK(lyric_text(1) == "hel");
    CHECK(lyric_text(2) == "two");
    const auto top = ok(api, "score_read",
                        json_obj({{"document", doc},
                                  {"mode", "properties"},
                                  {"target", with(selector(1), "note", 3)},
                                  {"props", music::json_array({"pitch"})}}));
    CHECK(json_at(json_at(top, "properties")[0], "value") == 67);
    const auto by_pitch = ok(api, "score_read",
                             json_obj({{"document", doc},
                                       {"mode", "properties"},
                                       {"target", json_obj({{"measure", 1}, {"offset", "1/4"}, {"staff", 1}, {"voice", 1}, {"pitch", 62}})},
                                       {"props", music::json_array({"pitch"})}}));
    CHECK(json_at(json_at(by_pitch, "properties")[0], "value") == 62);
    const loia::Pair<Json, loia::StrView> bad_targets[] = {
        {selector(0), "target.measure:"},
        {with(with(selector(1), "note", 1), "pitch", 60), "target.pitch: conflicting note selectors"},
        {with(selector(1), "pitch", "x"), "target.pitch: invalid pitch"},
        {with(selector(1), "extra", 1), "target.extra: unknown field"},
        {Json(1), "target: wrong type"},
    };
    for (const auto &[target, field] : bad_targets) {
        const auto failed =
            json_at(error(api, "score_read", json_obj({{"document", doc}, {"mode", "properties"}, {"target", target}}), "InvalidArgument"),
                    "error");
        CHECK(music::json_sv(json_at(failed, "message")).starts_with(field), "{}", music::dump_json(failed));
    }
    const auto past_chord =
        call(api, "score_read", json_obj({{"document", doc}, {"mode", "properties"}, {"target", with(selector(1), "note", 9)}}));
    CHECK(json_at(past_chord, "ok") == false, "{}", music::dump_json(past_chord));

    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "remove"}, {"target", with(with(selector(1), "type", "lyric"), "index", 2)}}),
                      json_obj({{"op", "remove"}, {"target", with(selector(1, "1/4"), "type", "dynamic")}}),
                      json_obj({{"op", "remove"}, {"target", with(selector(1, "1/2"), "type", "fermata")}}),
                      json_obj({{"op", "remove"}, {"target", with(selector(1), "type", "slur")}})}));
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_property"},
                                {"target", with(selector(1), "type", "articulation")},
                                {"property", "visible"},
                                {"value", false}})}));
    window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 2}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    const auto bar = json_at(window, "measures")[0];
    CHECK(count_marks(bar, "text", "two") == 0u);
    CHECK(count_marks(bar, "text", "hel") == 1u);
    CHECK(count_marks(bar, "value", "p") == 0u);
    CHECK(count_marks(bar, "value", "mf") == 1u);
    CHECK(count_marks(bar, "symbol", "fermataLongAbove") == 0u);
    CHECK(line("slur") == nullptr);
    CHECK(json_at(window, "spanners").size() == 6u);
    const auto hidden = ok(api, "score_read",
                           json_obj({{"document", doc},
                                     {"mode", "properties"},
                                     {"target", with(selector(1), "type", "articulation")},
                                     {"props", music::json_array({"visible"})}}));
    CHECK(json_at(json_at(hidden, "properties")[0], "value") == false);

    // Each family refuses the endpoint form of the other.
    const Json refused[] = {
        with(marking("mf", "start", a), "end", b), marking("slur", "anchor", a),
        marking("tremolo", "anchor", a),           with(marking("barline", "anchor", 1), "subtype", "end-repeat"),
        marking("nonsense", "anchor", a),
    };
    for (const auto &op : refused) {
        const auto failed = json_at(error(api, "score_edit", edit_ops(doc, {op}), "InvalidArgument"), "error");
        CHECK(json_at(failed, "op_index") == 0, "{}", music::dump_json(op));
    }
}

namespace {

loia::StrView message_of(const Json &failed) { return music::json_sv(json_at(json_at(failed, "error"), "message")); }

Json revision_of(HostApi &api, const Json &doc) {
    return json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision");
}

struct NamedProp {
    const char *name;
    Json value;
};

template <loia::usize N>
Json named_props(const NamedProp (&props)[N]) {
    loia::JsonArray out;
    for (const auto &prop : props) out.push_back(json_obj({{"name", prop.name}, {"value", prop.value}}));
    return Json(loia::move(out));
}

// One op is refused by its tool with `code` and a message holding `needle`, and the revision does not move.
void refuse(HostApi &api, const Json &doc, const Json &op, loia::StrView code, loia::StrView needle) {
    const auto before = revision_of(api, doc);
    const auto failed = error(api, "score_edit", edit_ops(doc, {op}), code);
    CHECK(message_of(failed).contains(needle), "{} => {}", music::dump_json(op), music::dump_json(failed));
    CHECK(revision_of(api, doc) == before, "{}", music::dump_json(op));
}

// The markings of a read_music bar of one type at one offset, in listing order.
loia::Vec<Json> marks_of(loia::JsonRef bar, loia::StrView type, loia::StrView offset) {
    loia::Vec<Json> out;
    if (!bar.contains("markings")) return out;
    for (const auto &mark : bar["markings"].elements()) {
        if (json_at(mark, "type") == type && json_at(mark, "offset") == offset) out.push_back(mark);
    }
    return out;
}

} // namespace

TEST("HostApiTest/MarkingScopeMapsToVoiceAssignment") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", json_obj({{"template_id", "Grand_Staff"}}));
    const auto doc = json_at(created, "document");
    const auto right = with(pos(1), "staff", 1), left = with(pos(1), "staff", 2);
    const auto edit =
        ok(api, "score_edit",
           with(edit_ops(doc, {with(marking("f", "anchor", right), "scope", "staff"), with(marking("p", "anchor", left), "scope", "staff"),
                               with(with(with(marking("text", "anchor", left), "kind", "expression"), "text", "dolce"), "scope", "staff"),
                               with(with(marking("hairpin", "start", right), "end", 1), "scope", "voice"),
                               with(marking("mf", "anchor", pos(2)), "scope", "instrument")}),
                "include_ids", true));
    REQUIRE(edit["ops"].size() == 5u);
    int i = 0;
    for (const auto *token : loia::Array{"allInStaff", "allInStaff", "allInStaff", "currentVoiceOnly", "allInInstrument"}) {
        const auto id = json_as<Json>(edit["ops"][i++]["created"][0]);
        const auto result =
            ok(api, "score_read",
               json_obj({{"document", doc}, {"mode", "properties"}, {"target", id}, {"props", music::json_array({"voiceAssignment"})}}));
        CHECK(json_at(result["properties"][0], "value") == token);
    }
    refuse(api, doc, with(marking("f", "anchor", right), "scope", "hand"), "InvalidArgument", "scope");
    refuse(api, doc, with(marking("fermata", "anchor", right), "scope", "staff"), "InvalidArgument", "scope");
}

TEST("HostApiTest/PhraseOverwriteReplacesAttachedGraceChords") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    const auto write = [&](const char *content) {
        ok(api, "score_edit", phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"content", content}})})));
        const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
        const auto *event = event_at(json_at(window, "measures")[0], "0");
        CHECK(event != nullptr);
        return event ? *event : Json(nullptr);
    };
    const auto first = write("acciac(C#5) D5:q");
    REQUIRE(first["grace_before"].size() == 1u);
    const auto plain = write("D5:q");
    CHECK(!plain.contains("grace_before"));
    CHECK(!plain.contains("grace_after"));
    write("acciac(C#5) D5:q after8(E5)");
    const auto replaced = write("appog(F5) D5:q");
    REQUIRE(replaced["grace_before"].size() == 1u);
    CHECK(replaced["grace_before"][0]["notes"][0]["concert"].str_or() == "F5");
    CHECK(!replaced.contains("grace_after"));
}

TEST("HostApiTest/ScoreEditRefusesGraceAnchorsAndOutOfRangeMarkingValues") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    ok(api, "score_edit",
       phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"content", "acciac(D5) [C4 E4] D4 E4 F4 | G4 A4 r:h"}})})));
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}, {"include_ids", true}}));
    const auto *graced = event_at(json_at(window, "measures")[0], "0");
    REQUIRE((graced != nullptr && graced->contains("grace_before")), "{}", music::dump_json(window));
    const Json grace = json_at(json_at(*graced, "grace_before")[0], "id");
    const Json a = selector(1), b = selector(1, "1/4"), c = selector(1, "1/2"), d = selector(1, "3/4");

    // A lyric lane, arpeggio or tremolo belongs to a principal chord; a grace chord refuses each without a crash.
    refuse(api, doc, json_obj({{"op", "add_lyrics"}, {"at", grace}, {"text", "la"}}), "EditRejected", "principal chord");
    refuse(api, doc, with(marking("lyric", "anchor", a), "text", "la"), "InvalidArgument", "use add_lyrics");
    refuse(api, doc, marking("arpeggio", "anchor", grace), "EditRejected", "grace chord");
    refuse(api, doc, with(marking("tremolo", "anchor", grace), "subtype", "r32"), "EditRejected", "grace chord");
    refuse(api, doc, json_obj({{"op", "add"}, {"anchor", grace}, {"type", "Arpeggio"}}), "InvalidArgument", "use add_mark arpeggio");
    refuse(api, doc, json_obj({{"op", "add"}, {"anchor", grace}, {"type", "TremoloSingleChord"}}), "InvalidArgument",
           "use add_mark tremolo");

    // An arpeggio spans at least its own voice.
    constexpr loia::StrView no_span = "arpeggioSpan must be at least one track";
    refuse(api, doc, json_obj({{"op", "add"}, {"anchor", a}, {"type", "Arpeggio"}, {"props", named_props({{"arpeggioSpan", 0}})}}),
           "InvalidArgument", "use add_mark arpeggio");
    ok(api, "score_edit",
       edit_ops(doc, {marking("arpeggio", "anchor", a), with(marking("ottava", "start", a), "end", b),
                      json_obj({{"op", "add_lyrics"}, {"at", a}, {"text", "la"}, {"verse", 64}})}));
    const auto set_property = [](Json target, const char *name, Json value) {
        return json_obj({{"op", "set_property"}, {"target", loia::move(target)}, {"property", name}, {"value", loia::move(value)}});
    };
    refuse(api, doc, set_property(with(a, "type", "arpeggio"), "arpeggioSpan", 0), "InvalidArgument", no_span);
    // An enumerated property refuses a number outside its values, on a live element and on one being created.
    refuse(api, doc, set_property(with(a, "type", "ottava"), "OTTAVA_TYPE", 100), "InvalidArgument", "invalid OTTAVA_TYPE");
    refuse(api, doc,
           json_obj({{"op", "add_spanner"}, {"type", "Ottava"}, {"start", c}, {"end", d}, {"props", named_props({{"OTTAVA_TYPE", 100}})}}),
           "InvalidArgument", "use add_mark ottava");
    const auto ottava = ok(api, "score_read",
                           json_obj({{"document", doc},
                                     {"mode", "properties"},
                                     {"target", with(a, "type", "ottava")},
                                     {"props", music::json_array({"OTTAVA_TYPE"})}}));
    CHECK(json_at(json_at(ottava, "properties")[0], "value") == 0, "{}", music::dump_json(ottava));

    // Verses stop at 64 in the wire decoder and in the engine's own property.
    refuse(api, doc, json_obj({{"op", "add_lyrics"}, {"at", b}, {"text", "la"}, {"verse", 65}}), "InvalidArgument", "ops[0].verse:");
    refuse(api, doc, set_property(with(a, "type", "lyric"), "no", 64), "InvalidArgument", "invalid no for Lyrics");
    const auto last = ok(
        api, "score_read",
        json_obj({{"document", doc}, {"mode", "properties"}, {"target", with(a, "type", "lyric")}, {"props", music::json_array({"no"})}}));
    CHECK(json_at(json_at(last, "properties")[0], "value") == 63);

    // The inline set object is distinct from the generic add props list.
    const auto paired = with(with(marking("tremolo", "start", c), "end", d), "subtype", "c8");
    const Json anchored[] = {paired, marking("mf", "anchor", a), with(marking("hairpin", "start", a), "end", b),
                             marking("staccato", "anchor", a)};
    for (const auto &op : anchored) {
        refuse(api, doc, with(op, "props", named_props({{"voice", 1}})), "InvalidArgument", "takes no such field");
    }
    ok(api, "score_edit", edit_ops(doc, {paired}));
    const auto after = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
    CHECK(count_marks(json_at(after, "measures")[0], "subtype", "c8") == 1u, "{}", music::dump_json(after));
}

TEST("HostApiTest/AddMarkRequiresTheAnchorsOfItsKindAndTremoloSubtype") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    const auto a = pos(1), b = pos(1, "1/4");
    const auto single = json_obj({{"op", "add_mark"}, {"type", "tremolo"}, {"subtype", "r16"}});
    const auto paired = with(single, "subtype", "c16");
    const loia::Pair<Json, loia::StrView> invalid[] = {
        {json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"value", "mf"}}), "ops[0].at:"},
        {marking("slur", "end", b), "ops[0].start:"},
        {marking("slur", "start", a), "ops[0].end:"},
        {single, "ops[0].at:"},
        {with(with(single, "start", a), "end", b), "ops[0].at:"},
        {with(paired, "at", a), "ops[0].start:"},
        {with(paired, "start", a), "ops[0].end:"},
        {with(paired, "end", b), "ops[0].start:"},
        {with(with(paired, "at", a), "end", b), "conflicting position"},
        {with(with(single, "end", b), "at", a), "conflicting position"},
        {with(with(single, "start", a), "at", a), "conflicting position"},
        {with(with(with(paired, "at", a), "start", a), "end", b), "conflicting position"},
    };
    for (const auto &[op, field] : invalid) refuse(api, doc, op, "InvalidArgument", field);
}

TEST("HostApiTest/ScoreEditAddMarkingChecksFieldsBarlinePropsAndLyricVerses") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 4);
    const Json a = selector(1), b = selector(1, "1/4");
    ok(api, "score_edit",
       edit_ops(doc, {enter_spelled(pos(1), music::json_array({"C4"})), enter_spelled(pos(1, "1/4"), music::json_array({"D4"})),
                      enter_spelled(pos(2), music::json_array({"E4"}))}));

    // Each kind takes only the fields its vocabulary lists.
    const loia::Pair<Json, loia::StrView> inapplicable[] = {
        {with(marking("barline", "anchor", 4), "value", "final"), "ops[0].value: barline takes no such field"},
        {with(with(marking("slur", "start", a), "end", b), "subtype", "up"), "ops[0].subtype: slur takes no such field"},
        {with(with(marking("pedal", "start", a), "end", b), "text", "Ped."), "ops[0].text: pedal takes no such field"},
        {with(with(marking("text", "anchor", a), "text", "x"), "syllabic", "end"), "ops[0].syllabic: text takes no such field"},
        {with(with(marking("dynamic", "anchor", a), "value", "p"), "clef", "F"), "ops[0].clef: dynamic takes no such field"},
        {with(with(marking("text_line", "anchor", a), "start", a), "end", b), "ops[0].at: text_line takes no such field"},
        {with(with(marking("fermata", "anchor", a), "start", b), "symbol", "fermata"), "ops[0].start: fermata takes no such field"},
    };
    for (const auto &[op, needle] : inapplicable) refuse(api, doc, op, "InvalidArgument", needle);

    // A clef names its type in clef; one at a bar boundary is anchored at the start of the bar it applies to.
    // A window lists that clef where it is drawn, at the end of the bar before.
    ok(api, "score_edit", edit_ops(doc, {with(marking("clef", "anchor", selector(2)), "clef", "F")}));
    auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 4}}));
    {
        const auto clefs = marks_of(json_at(window, "measures")[0], "clef", "1/1");
        REQUIRE(clefs.size() == 1u, "{}", music::dump_json(window));
        CHECK(json_at(clefs[0], "clef") == "F");
        CHECK(!json_at(window, "measures")[1].contains("markings"), "{}", music::dump_json(window));
        CHECK(music::json_sv(json_at(window, "summary")).contains("s1 @1/1 clef(F)"), "{}", music::json_sv(json_at(window, "summary")));
        const auto listed = ok(api, "score_read",
                               json_obj({{"document", doc},
                                         {"mode", "properties"},
                                         {"target", with(selector(1, "1/1"), "type", "clef")},
                                         {"props", music::json_array({"visible"})}}));
        CHECK(json_at(json_at(listed, "properties")[0], "value") == true, "{}", music::dump_json(listed));
    }

    // A barline's type is given once, and a plain barline leaves the bar's repeats alone.
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_repeat_barlines"}, {"measure", 3}, {"start", true}, {"end", true}, {"count", 3}})}));
    refuse(api, doc, with(marking("barline", "anchor", 3), "subtype", "start-repeat"), "InvalidArgument", "repeat");
    ok(api, "score_edit",
       edit_ops(doc,
                {with(marking("barline", "anchor", 3), "subtype", "double"), with(marking("barline", "anchor", 4), "subtype", "end")}));
    window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 4}}));
    const auto summary = music::json_sv(json_at(window, "summary"));
    CHECK(summary.contains("Bar 3 len=1/1 |:"), "{}", summary);
    CHECK(summary.contains(":|x3"), "{}", summary);
    CHECK(count_marks(json_at(window, "measures")[3], "subtype", "end") == 1u, "{}", music::dump_json(window));

    // Without a verse add_lyrics takes the lowest verse its chord has free; explicit verse overwrites in v5.
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_lyrics"}, {"at", b}, {"text", "three"}, {"verse", 3}}),
                      json_obj({{"op", "add_lyrics"}, {"at", b}, {"text", "one"}, {"verse", 1}}),
                      json_obj({{"op", "add_lyrics"}, {"at", b}, {"text", "two"}}),
                      json_obj({{"op", "add_lyrics"}, {"at", b}, {"text", "four"}}),
                      json_obj({{"op", "add_lyrics"}, {"at", b}, {"text", "five"}})}));
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "add_lyrics"}, {"at", b}, {"text", "again"}, {"verse", 2}})}));
    window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
    const auto lyrics = marks_of(json_at(window, "measures")[0], "lyric", "1/4");
    static constexpr loia::StrView words[] = {"one", "again", "three", "four", "five"};
    REQUIRE(lyrics.size() == 5u, "{}", music::dump_json(window));
    for (int i = 0; i < 5; ++i) {
        CHECK(json_at(lyrics[i], "verse") == i + 1, "{}", music::dump_json(window));
        CHECK(json_at(lyrics[i], "text") == words[i], "{}", music::dump_json(window));
    }
}

TEST("HostApiTest/SetPitchReadsWrittenSelectorsAndNamesTheNotesOfAChord") {
    HostApiTest fx;
    auto &api = fx.session();
    constexpr loia::StrView clarinet_score = R"(<museScore version="4.70"><Score><Division>480</Division>
<Part id="1"><Staff/><trackName>Clarinet</trackName><Instrument id="clarinet"><longName>Clarinet</longName>
<transposeDiatonic>-1</transposeDiatonic><transposeChromatic>-2</transposeChromatic></Instrument></Part>
<Staff id="1">
<Measure><voice><TimeSig><sigN>4</sigN><sigD>4</sigD></TimeSig><Rest><durationType>measure</durationType></Rest></voice></Measure>
</Staff></Score></museScore>)";
    const auto doc = json_at(ok(api, "score_open", json_obj({{"data", b64(clarinet_score)}, {"format", "mscx"}})), "document");
    ok(api, "score_edit",
       edit_ops(doc, {enter_spelled(pos(1), music::json_array({"C5"}), "1/4", "written"),
                      enter_spelled(pos(1, "1/4"), music::json_array({"Bb3", "G4"}))}));
    const auto set_pitch = [](Json note, Json pitch) {
        return json_obj({{"op", "set_pitch"}, {"note", loia::move(note)}, {"pitch", loia::move(pitch)}});
    };

    // Written C5 sounds Bb4, so the concert reading of the same selector finds no note.
    refuse(api, doc, set_pitch(with(selector(1), "pitch", "C5"), "E5"), "EditRejected", "no note with the selected pitch");
    ok(api, "score_edit", edit_ops(doc, {with(set_pitch(with(selector(1), "pitch", "C5"), "E5"), "pitch_mode", "written")}));
    auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"pitch_mode", "both"}, {"count", 1}}));
    {
        const auto *moved = event_at(json_at(window, "measures")[0], "0");
        REQUIRE((moved != nullptr && moved->contains("notes")), "{}", music::dump_json(window));
        CHECK(json_at(json_at(*moved, "notes")[0], "written") == "E5");
        CHECK(json_at(json_at(*moved, "notes")[0], "concert") == "D5");
    }
    // A MIDI selector is the sounding pitch in either mode.
    ok(api, "score_edit", edit_ops(doc, {with(set_pitch(with(selector(1), "pitch", 74), "F5"), "pitch_mode", "written")}));
    window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
    CHECK(chord_spelling(json_at(window, "measures")[0], "0") == "Eb5", "{}", music::dump_json(window));

    // A chord of several notes needs note or pitch, and the refusal lists what it holds.
    const auto before = revision_of(api, doc);
    const auto ambiguous = error(api, "score_edit", edit_ops(doc, {set_pitch(selector(1, "1/4"), 61)}), "EditRejected");
    const auto message = message_of(ambiguous);
    CHECK(message.contains("note (1-based)"), "{}", message);
    CHECK(message.contains("pitch"), "{}", message);
    CHECK(message.contains("[Bb3, G4]"), "{}", message);
    CHECK(!message.contains("note_index"), "{}", message);
    CHECK(revision_of(api, doc) == before);
    refuse(api, doc, set_pitch(with(selector(1, "1/4"), "note", 3), 61), "EditRejected", "note (1-based) must be in 1..2");
    ok(api, "score_edit",
       edit_ops(doc, {set_pitch(with(selector(1, "1/4"), "note", 1), "A3"), set_pitch(with(selector(1, "1/4"), "pitch", "G4"), "F4")}));
    window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
    CHECK(chord_spelling(json_at(window, "measures")[0], "1/4") == "A3 F4", "{}", music::dump_json(window));
}

TEST("HostApiTest/MeasureEndSelectorsNameOnlyBoundaryElements") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    ok(api, "score_edit",
       edit_ops(doc, {enter_spelled(pos(2), music::json_array({"G4"})), enter_spelled(pos(2, "1/4"), music::json_array({"A4"})),
                      with(marking("hairpin", "start", selector(2)), "end", selector(2, "1/4")),
                      with(marking("barline", "anchor", 1), "subtype", "double")}));
    const auto hairpins = [&] {
        const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 2}}));
        const auto lines = window["spanners"].elements();
        return loia::count_if(lines.begin(), lines.end(), [](const Json &s) { return json_at(s, "type") == "hairpin"; });
    };
    const auto remove = [](Json target) { return json_obj({{"op", "remove"}, {"target", loia::move(target)}}); };
    const Json bar_end = selector(1, "1/1");

    // The end of bar 1 is not the start of bar 2: only a barline or clef lives on the boundary.
    refuse(api, doc, remove(with(bar_end, "type", "hairpin")), "EditRejected", "offset is outside the measure");
    refuse(api, doc, remove(bar_end), "EditRejected", "offset is outside the measure");
    refuse(api, doc, remove(with(bar_end, "type", "dynamic")), "EditRejected", "offset is outside the measure");
    CHECK(hairpins() == 1u);
    const auto read_type = [&](Json target) {
        const auto read = ok(api, "score_read",
                             json_obj({{"document", doc},
                                       {"mode", "properties"},
                                       {"target", loia::move(target)},
                                       {"props", music::json_array({"BARLINE_TYPE"})}}));
        return json_at(json_at(read, "properties")[0], "value");
    };
    CHECK(read_type(with(bar_end, "type", "barline")) == "double");
    CHECK(read_type(with(selector(1), "type", "barline")) == "double");

    ok(api, "score_edit", edit_ops(doc, {remove(with(selector(2), "type", "hairpin"))}));
    CHECK(hairpins() == 0u);
}

TEST("HostApiTest/ScoreEditOrdinalsFollowStructuralStepsInTheBatch") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 3);
    const auto original = json_at(
        json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"include_ids", true}})), "outline"), "measures");
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "insert_measures"}, {"before", 2}, {"count", 1}}), enter_at(pos(2), 62), enter_at(pos(3), 64),
                      with(marking("hairpin", "start", pos(2)), "end", pos(3))}));
    const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 4}, {"include_ids", true}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    const auto &bars = json_at(window, "measures");
    CHECK(json_at(bars[0], "id") == json_at(original[0], "id"));
    for (const auto &old : original.elements()) CHECK(json_at(bars[1], "id") != json_at(old, "id"));
    CHECK(json_at(bars[2], "id") == json_at(original[1], "id"));
    CHECK(json_at(bars[3], "id") == json_at(original[2], "id"));
    CHECK(chord_pitch(bars[1], 1, 1, "0") == 62);
    CHECK(chord_pitch(bars[2], 1, 1, "0") == 64);
    REQUIRE(json_at(window, "spanners").size() == 1u);
    const auto hairpin = window["spanners"][0];
    CHECK(json_at(hairpin, "type") == "hairpin");
    CHECK(json_at(json_at(hairpin, "start"), "measure_id") == json_at(bars[1], "id"));
    CHECK(json_at(json_at(hairpin, "end"), "measure_id") == json_at(original[1], "id"));
    CHECK(json_at(json_at(hairpin, "end"), "offset") == "0");

    // Bars 2 and 3 are now the inserted bar and original bar 2, so bar 2 afterwards is original bar 3.
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_measures"}, {"first", 2}, {"last", 3}}), enter_at(pos(2, "1/4"), 67)}));
    const auto shortened = api.read(json_obj({{"document", doc}, {"format", "both"}, {"include_ids", true}}));
    REQUIRE(json_at(shortened, "ok") == true, "{}", music::dump_json(shortened));
    REQUIRE(json_at(shortened, "measures").size() == 2u);
    CHECK(json_at(json_at(shortened, "measures")[1], "id") == json_at(original[2], "id"));
    CHECK(chord_pitch(json_at(shortened, "measures")[1], 1, 1, "1/4") == 67);
    CHECK(json_at(shortened, "spanners").empty());
}

TEST("HostApiTest/ScoreEditOffsetsAndOrdinalsResolveAgainstTheLiveScore") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto first_bar = [&](const Json &doc) {
        return json_at(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "outline"), "measures");
    };

    const auto widened = short_score(api, 1);
    ok(api, "score_edit",
       edit_ops(widened, {json_obj({{"op", "set_meter"}, {"measure", 1}, {"sig", "5/4"}}), enter_at(pos(1, "1/1"), 70)}));
    CHECK(json_at(first_bar(widened)[0], "duration") == "5/4");
    const auto wide = api.read(json_obj({{"document", widened}, {"format", "both"}}));
    REQUIRE(json_at(wide, "ok") == true, "{}", music::dump_json(wide));
    CHECK(chord_pitch(json_at(wide, "measures")[0], 1, 1, "1/1") == 70);

    // Each second step names an onset or bar that exists only before the first step runs.
    const auto shrink = json_obj({{"op", "set_meter"}, {"measure", 1}, {"sig", "3/4"}});
    const auto drop = json_obj({{"op", "remove_measures"}, {"first", 2}, {"last", 2}});

    struct RejectCase {
        Json first;
        Json second;
        const char *field;
        int bars;
        const char *before;
        const char *after;
    };

    const auto tempo_at = [](Json position) { return json_obj({{"op", "set_tempo"}, {"at", loia::move(position)}, {"bpm", 120.0}}); };
    const RejectCase reject_cases[] = {
        {shrink, tempo_at(pos(1, "3/4")), "at:", 1, "1/1", "3/4"},
        {drop, tempo_at(pos(2)), "at:", 2, "2", "1"},
    };
    static constexpr bool atomic_modes[] = {true, false};
    for (const bool atomic : atomic_modes) {
        for (const auto &[first, second, field, bars, before, after] : reject_cases) {
            const auto doc = short_score(api, bars);
            const auto rev_res =
                music::api::decode_revision(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision"));
            REQUIRE(rev_res);
            const auto revision = *rev_res;
            auto request = edit_ops(doc, {first, second});
            music::json_set(request, "atomic", atomic);
            const auto rejected = json_at(error(api, "score_edit", request, "EditRejected"), "error");
            CHECK(json_at(rejected, "op_index") == 1);
            const auto msg = music::json_sv(json_at(rejected, "message"));
            CHECK(msg.starts_with(field), "{}", msg);
            CHECK(!rejected.contains("poisoned"));
            CHECK(json_at(rejected, "applied") == (atomic ? 0 : 1));
            CHECK(json_at(rejected, "revision") == loia::format("{}", revision + (atomic ? 0 : 1)));
            const auto measures = first_bar(doc);
            const auto shape = bars == 1 ? music::json_string(json_at(measures[0], "duration")) : loia::format("{}", measures.size());
            CHECK(shape == (atomic ? before : after));
            ok(api, "score_edit", edit_ops(doc, {enter_at(pos(1, "1/4"), 65)}));
            const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
            CHECK(chord_pitch(json_at(window, "measures")[0], 1, 1, "1/4") == 65);
        }
    }
}

TEST("HostApiTest/ScoreEditStaffOrdinalsFollowAddedPartsAndStaves") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto part = json_at(json_at(json_at(created, "outline"), "parts")[0], "id");
    const auto staff = json_at(json_at(json_at(json_at(created, "outline"), "parts")[0], "staves")[0], "id");
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_part"}, {"instrument_id", "violin"}, {"before", part}}),
                      json_obj({{"op", "add_staff"}, {"part", opref(0, 0)}}),
                      json_obj({{"op", "set_key"}, {"measure", 1}, {"staff", 3}, {"key", 2}}), enter_at(pos(1, "0", 3), 68),
                      enter_at(pos(1, "0", 2), 72)}));
    const auto staff_number = [&](const Json &outline, const Json &id) {
        for (const auto &p : outline["parts"].elements()) {
            for (const auto &s : p["staves"].elements()) {
                if (json_at(s, "id") == id) return json_as<int>(json_at(s, "staff"));
            }
        }
        return 0;
    };
    const auto outline = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "outline");
    CHECK(staff_number(outline, staff) == 3);
    const auto signatures = outline["signatures"].elements();
    CHECK(loia::count_if(signatures.begin(), signatures.end(),
                         [](const Json &s) { return json_at(s, "type") == "KeySig" && json_at(s, "key") == 2; }) == 1u);
    CHECK(loia::count_if(signatures.begin(), signatures.end(), [](const Json &s) {
              return json_at(s, "type") == "KeySig" && json_at(s, "key") == 2 && json_at(s, "staff") == 3;
          }) == 1u);
    const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    CHECK(chord_pitch(json_at(window, "measures")[0], 3, 1, "0") == 68);
    CHECK(chord_pitch(json_at(window, "measures")[0], 2, 1, "0") == 72);
    CHECK(chord_pitch(json_at(window, "measures")[0], 1, 1, "0") == -1);

    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_staff"}, {"staff", 2}})}));
    CHECK(staff_number(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "outline"), staff) == 2);
}

TEST("HostApiTest/ScoreEditExcerptScopesOrdinalsStylesAndOperands") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto part = json_at(json_at(json_at(created, "outline"), "parts")[0], "id");
    const auto master_bar = json_at(
        json_at(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"include_ids", true}})), "outline"),
                "measures")[0],
        "id");
    auto setup = edit_ops(doc, {json_obj({{"op", "add_part"}, {"instrument_id", "violin"}}),
                                json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({opref(0, 0)})}}),
                                json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({part})}})});
    music::json_set(setup, "include_ids", true);
    const auto generated = ok(api, "score_edit", setup);
    const auto violin = json_as<Json>(generated["ops"][1]["created"][0]);
    const auto treble = json_as<Json>(generated["ops"][2]["created"][0]);
    const auto outline = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "outline");
    const auto excerpts = outline["excerpts"].elements();
    const Json excerpt_ids[] = {violin, treble};
    for (const auto &id : excerpt_ids) {
        CHECK(loia::count_if(excerpts.begin(), excerpts.end(), [&](const Json &e) { return json_at(e, "id") == id; }) == 1u, "{}",
              music::dump_json(id));
    }

    // Excerpt staff 1 is the violin, which is master staff 2.
    const auto scoped = [&]<loia::usize N>(const Json(&ops)[N], loia::Optional<bool> atomic = {}) {
        auto request = edit_ops(doc, ops);
        music::json_set(request, "excerpt", violin);
        if (atomic.has_value()) music::json_set(request, "atomic", *atomic);
        return request;
    };
    const auto style = [](loia::Optional<Json> excerpt, double width) {
        Json op = json_obj({{"op", "set_style"}, {"style", "pageWidth"}, {"value", width}});
        if (excerpt) music::json_set(op, "excerpt", *excerpt);
        return op;
    };
    ok(api, "score_edit", scoped({enter_at(pos(1), 69)}));
    ok(api, "score_edit", scoped({style({}, 9.0), style(violin, 9.5)}));
    const auto part_window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"excerpt", violin}, {"count", 1}}));
    REQUIRE(json_at(part_window, "ok") == true, "{}", music::dump_json(part_window));
    CHECK(chord_pitch(json_at(part_window, "measures")[0], 1, 1, "0") == 69);
    const auto master_window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
    CHECK(chord_pitch(json_at(master_window, "measures")[0], 1, 1, "0") == -1);
    CHECK(chord_pitch(json_at(master_window, "measures")[0], 2, 1, "0") == 69);

    const auto revision = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision");
    const Json refused_ops[] = {
        json_obj({{"op", "set_break"}, {"measure", master_bar}, {"kind", "line"}, {"on", true}}),
        json_obj({{"op", "insert_measures"}, {"count", 1}}),
        json_obj({{"op", "remove_measures"}, {"first", 1}, {"last", 1}}),
        json_obj({{"op", "add_part"}, {"instrument_id", "violin"}}),
        json_obj({{"op", "remove_part"}, {"part", part}}),
        json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({part})}}),
        json_obj({{"op", "set_meter"}, {"measure", 1}, {"sig", "3/4"}}),
        json_obj({{"op", "set_repeat_barlines"}, {"measure", 1}, {"end", true}}),
    };
    static constexpr bool atomic_modes[] = {true, false};
    for (const auto &refused : refused_ops) {
        // Preflight refuses the batch before the valid first operation runs, in either mode.
        for (const bool atomic : atomic_modes) {
            const auto failed =
                json_at(error(api, "score_edit", scoped({enter_at(pos(1), 71), refused}, atomic), "InvalidArgument"), "error");
            CHECK(json_at(failed, "op_index") == 1, "{}", music::dump_json(refused));
            CHECK(json_at(failed, "applied") == 0, "{}", music::dump_json(refused));
            CHECK(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision") == revision);
        }
    }
    for (const bool atomic : atomic_modes) {
        const auto failed =
            json_at(error(api, "score_edit", scoped({style({}, 11.0), style(treble, 10.0)}, atomic), "InvalidArgument"), "error");
        CHECK(json_at(failed, "op_index") == 1);
        CHECK(json_at(failed, "applied") == 0);
        CHECK(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision") == revision);
    }
    auto not_an_excerpt = edit_ops(doc, {style({}, 9.0)});
    const Json bad_selectors[] = {master_bar, Json("not-an-eid"), Json("")};
    for (const Json &selector : bad_selectors) {
        music::json_set(not_an_excerpt, "excerpt", selector);
        error(api, "score_edit", not_an_excerpt, "InvalidArgument");
        error(api, "score_edit", edit_ops(doc, {style(selector, 9.0)}), "InvalidArgument");
    }
    CHECK(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision") == revision);
    ok(api, "score_edit", edit_ops(doc, {style(treble, 9.0)}));

    // The scoped batch's last set_style wins on the violin part; the treble part
    // got its own width, and the master was never styled.
    CHECK(exported_page_width(api, doc, violin) == 9.5);
    CHECK(exported_page_width(api, doc, treble) == 9.0);
    const auto master_width = exported_page_width(api, doc);
    CHECK(master_width != 9.5);
    CHECK(master_width != 9.0);
}

TEST("HostApiTest/ScoreEditBoundaryOperandsAndOneBasedDiagnostics") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    const auto revision = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision");
    const loia::i64 int32_max = 2147483647;
    const auto layout_break = [](const Json &measure) {
        return json_obj({{"op", "set_break"}, {"measure", measure}, {"kind", "line"}, {"on", true}});
    };
    const auto key_sig = [](const Json &staff) { return json_obj({{"op", "set_key"}, {"measure", 1}, {"staff", staff}, {"key", 1}}); };
    const auto bar_end = [](const Json &end) {
        return json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"start", pos(1)}, {"end", end}});
    };
    const auto at = [](Json position) { return json_obj({{"op", "set_tempo"}, {"at", loia::move(position)}, {"bpm", 120.0}}); };

    // The two-bar, one-staff score has neither the named bar nor the named staff.
    const loia::Pair<Json, loia::StrView> out_of_range_cases[] = {
        {layout_break(3), "measure: the score has no measure 3 (2 available)"},
        {layout_break(int32_max), "measure: the score has no measure 2147483647 (2 available)"},
        {key_sig(2), "staff: the score has no staff 2 (1 available)"},
        {key_sig(int32_max), "staff: the score has no staff 2147483647 (1 available)"},
        {at(json_obj({{"measure", 3}})), "at: the score has no measure 3 (2 available)"},
        {at(json_obj({{"measure", 1}, {"staff", 2}})), "at: the score has no staff 2 (1 available)"},
        {bar_end(5), "end: the score has no measure 5 (2 available)"},
    };
    for (const auto &[op, message] : out_of_range_cases) {
        const auto failed = json_at(error(api, "score_edit", edit_ops(doc, {op}), "EditRejected"), "error");
        CHECK(json_at(failed, "message") == message, "{}", music::dump_json(op));
        CHECK(json_at(failed, "op_index") == 0, "{}", music::dump_json(op));
        CHECK(json_at(failed, "applied") == 0, "{}", music::dump_json(op));
    }

    // Out-of-domain wire values never reach the engine.
    const loia::Pair<Json, loia::StrView> invalid_domain_cases[] = {
        {layout_break(int32_max + 1), "ops[0].measure:"},
        {layout_break(1.5), "ops[0].measure:"},
        {layout_break(0), "ops[0].measure:"},
        {key_sig(int32_max + 1), "ops[0].staff:"},
        {key_sig(1.5), "ops[0].staff:"},
        {bar_end(int32_max + 1), "ops[0].end:"},
        {at(json_obj({{"measure", int32_max + 1}})), "ops[0].at.measure:"},
        {at(json_obj({{"measure", 1.5}})), "ops[0].at.measure:"},
        {at(json_obj({{"measure", 1}, {"offset", "1/0"}})), "ops[0].at.offset:"},
        {at(json_obj({{"measure", 1}, {"extra", true}})), "ops[0].at.extra:"},
    };
    for (const auto &[op, field] : invalid_domain_cases) {
        const auto failed = json_at(error(api, "score_edit", edit_ops(doc, {op}), "InvalidArgument"), "error");
        const auto msg = music::json_sv(json_at(failed, "message"));
        CHECK(msg.starts_with(field), "{}", msg);
    }
    // A negative offset is well-formed on the wire, so the engine refuses it before the batch runs.
    const auto negative = error(api, "score_edit", edit_ops(doc, {at(json_obj({{"measure", 1}, {"offset", "-1/4"}}))}), "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(negative, "error"), "message")).starts_with("at:"), "{}", music::dump_json(negative));
    CHECK(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision") == revision);
}

TEST("HostApiTest/ScoreEditPositionalAnchorsReachTheirOnsets") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    auto request =
        edit_ops(doc, {enter_at(pos(1), 60), enter_at(pos(1, "1/4"), 62), with(marking("slur", "start", pos(1)), "end", pos(1, "1/4")),
                       with(marking("hairpin", "start", pos(1)), "end", pos(1, "1/4")), json_obj({{"op", "insert_measures"}, {"count", 1}}),
                       with(marking("text_line", "start", pos(1)), "end", 3), with(marking("pedal", "start", pos(1, "1/4")), "end", 3)});
    music::json_set(request, "include_ids", true);
    const auto edited = ok(api, "score_edit", request);
    const auto first_chord = json_as<Json>(edited["ops"][0]["created"][0]);
    const auto appended = json_as<Json>(edited["ops"][4]["created"][0]);
    ok(api, "score_edit",
       edit_ops(doc,
                {with(marking("articulation", "at", pos(1)), "symbol", "staccato"), with(marking("dynamic", "at", pos(1)), "value", "ff"),
                 with(marking("fermata", "at", pos(1, "1/4")), "symbol", "fermataAbove"),
                 with(marking("harmony", "at", pos(1)), "text", "Dm")}));

    const auto marks_resp =
        ok(api, "score_read",
           json_obj({{"document", doc},
                     {"mode", "elements"},
                     {"query", json_obj({{"types", music::json_array({"Articulation", "Dynamic", "Fermata", "Harmony"})}})}}));
    const auto marks = marks_resp["elements"].elements();
    REQUIRE(marks.size() == 4u);
    const loia::Pair<const char *, const char *> mark_cases[] = {
        {"Articulation", "0"}, {"Dynamic", "0"}, {"Fermata", "1/4"}, {"Harmony", "0"}};
    for (const auto &[type, tick] : mark_cases) {
        const auto found = loia::find_if(marks.begin(), marks.end(), [&](const Json &e) { return json_at(e, "type") == type; });
        REQUIRE(found != marks.end(), "{}", type);
        CHECK(json_at(*found, "measure_number") == 1, "{}", type);
        CHECK(json_at(*found, "tick") == tick, "{}", type);
        CHECK(json_at(*found, "staff") == 1, "{}", type);
        if (loia::StrView(type) == "Articulation") CHECK(json_at(*found, "parent") == first_chord);
    }

    const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 3}, {"include_ids", true}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    CHECK(json_at(json_at(window, "measures")[2], "id") == appended);
    const auto lines = window["spanners"].elements();
    REQUIRE(lines.size() == 4u, "{}", music::dump_json(json_at(window, "spanners")));

    struct SpannerCase {
        const char *type;
        const char *start;
        int end_measure;
        const char *end;
    };

    const SpannerCase spanner_cases[] = {
        {"slur", "0", 1, "1/4"}, {"hairpin", "0", 1, "1/4"}, {"text_line", "0", 3, "1/1"}, {"pedal", "1/4", 3, "1/1"}};
    for (const auto &[type, start, end_measure, end] : spanner_cases) {
        const auto found = loia::find_if(lines.begin(), lines.end(), [&](const Json &s) { return json_at(s, "type") == type; });
        REQUIRE(found != lines.end(), "{}", type);
        CHECK(json_at(json_at(*found, "start"), "measure") == 1, "{}", type);
        CHECK(json_at(json_at(*found, "start"), "offset") == start, "{}", type);
        CHECK(json_at(json_at(*found, "end"), "measure") == end_measure, "{}", type);
        CHECK(json_at(json_at(*found, "end"), "offset") == end, "{}", type);
    }
}

TEST("HostApiTest/ScoreEditSegmentAddressesMixWithCompactEndpoints") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    const auto bar = music::json_string(json_at(
        json_at(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"include_ids", true}})), "outline"),
                "measures")[0],
        "id"));
    // Segment address ticks are score positions; bar 1 starts at 0, so they equal the bar offsets here.
    auto request = edit_ops(doc, {enter_at(pos(1), 60), enter_at(pos(1, "1/4"), 62), enter_at(pos(1, "1/2"), 64),
                                  with(marking("slur", "start", address(bar, "0", "1")), "end", pos(1, "1/4")),
                                  with(marking("hairpin", "start", pos(1, "1/4")), "end", address(bar, "1", "2")),
                                  with(marking("pedal", "start", address(bar, "1", "2")), "end", 2)});
    music::json_set(request, "include_ids", true);
    const auto edited = api.edit(request);
    REQUIRE(edited["ok"].bool_or(), "{}", music::dump_json(edited));
    const auto first_chord = json_as<Json>(edited["ops"][0]["created"][0]);
    ok(api, "score_edit",
       edit_ops(doc, {with(marking("articulation", "at", pos(1)), "symbol", "accent"),
                      with(marking("dynamic", "at", pos(1, "1/4")), "value", "mf")}));

    const auto marks_resp = ok(
        api, "score_read",
        json_obj(
            {{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Articulation", "Dynamic"})}})}}));
    const auto marks = marks_resp["elements"].elements();
    REQUIRE(marks.size() == 2u);
    const loia::Pair<const char *, const char *> mark_cases[] = {{"Articulation", "0"}, {"Dynamic", "1/4"}};
    for (const auto &[type, tick] : mark_cases) {
        const auto found = loia::find_if(marks.begin(), marks.end(), [&](const Json &e) { return json_at(e, "type") == type; });
        REQUIRE(found != marks.end(), "{}", type);
        CHECK(json_at(*found, "measure_number") == 1, "{}", type);
        CHECK(json_at(*found, "tick") == tick, "{}", type);
        CHECK(json_at(*found, "staff") == 1, "{}", type);
        if (loia::StrView(type) == "Articulation") CHECK(json_at(*found, "parent") == first_chord);
    }

    const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 2}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    const auto lines = window["spanners"].elements();
    REQUIRE(lines.size() == 3u, "{}", music::dump_json(json_at(window, "spanners")));

    struct SpannerCase {
        const char *type;
        const char *start;
        int end_measure;
        const char *end;
    };

    const SpannerCase spanner_cases[] = {{"slur", "0", 1, "1/4"}, {"hairpin", "1/4", 1, "1/2"}, {"pedal", "1/2", 2, "1/1"}};
    for (const auto &[type, start, end_measure, end] : spanner_cases) {
        const auto found = loia::find_if(lines.begin(), lines.end(), [&](const Json &s) { return json_at(s, "type") == type; });
        REQUIRE(found != lines.end(), "{}", type);
        CHECK(json_at(*found, "start") == json_obj({{"bar", 1}, {"measure", 1}, {"offset", start}, {"staff", 1}, {"voice", 1}}), "{}",
              type);
        CHECK(json_at(json_at(*found, "end"), "measure") == end_measure, "{}", type);
        CHECK(json_at(json_at(*found, "end"), "offset") == end, "{}", type);
    }
}

TEST("HostApiTest/ScoreEditRefusesAReversedPositionalSlur") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto reversed = json_obj({{"op", "add_mark"}, {"type", "slur"}, {"start", pos(1, "1/4")}, {"end", pos(1)}});
    static constexpr bool atomic_modes[] = {true, false};
    for (const bool atomic : atomic_modes) {
        INFO("{}", atomic ? "atomic" : "prefix");
        const auto doc = short_score(api, 2);
        ok(api, "score_edit", edit_ops(doc, {enter_at(pos(1), 60), enter_at(pos(1, "1/4"), 62)}));
        const auto rev_res =
            music::api::decode_revision(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision"));
        REQUIRE(rev_res);
        const auto revision = *rev_res;
        auto request = edit_ops(doc, {enter_at(pos(2), 64), reversed});
        music::json_set(request, "atomic", atomic);
        const auto rejected = json_at(error(api, "score_edit", request, "EditRejected"), "error");
        CHECK(json_at(rejected, "op_index") == 1);
        const auto msg = music::json_sv(json_at(rejected, "message"));
        CHECK(msg.starts_with("end:"), "{}", msg);
        CHECK(json_at(rejected, "applied") == (atomic ? 0 : 1));
        CHECK(json_at(rejected, "revision") == loia::format("{}", revision + (atomic ? 0 : 1)));
        const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 2}}));
        CHECK(json_at(window, "spanners").empty(), "{}", music::dump_json(json_at(window, "spanners")));
        CHECK(chord_pitch(json_at(window, "measures")[1], 1, 1, "0") == (atomic ? -1 : 64));
    }
}

TEST("HostApiTest/SourceReadsAndEditsRefuseLayoutAddresses") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    const auto bar = json_at(
        json_at(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"include_ids", true}})), "outline"),
                "measures")[0],
        "id");
    const auto revision = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision");
    const Json layout_targets[] = {json_obj({{"kind", "page"}, {"index", 1}}), json_obj({{"kind", "system"}, {"page", 1}, {"index", 1}}),
                                   json_obj({{"kind", "spanner_segment"}, {"spanner", bar}, {"index", 1}})};
    for (const auto &layout : layout_targets) {
        INFO("{}", music::dump_json(layout));
        const loia::Pair<Json, loia::StrView> layout_op_cases[] = {
            {json_obj({{"op", "set_property"}, {"target", layout}, {"property", "visible"}, {"value", false}}), "ops[0].target.kind:"},
            {json_obj({{"op", "remove"}, {"target", layout}}), "ops[0].target.kind:"},
            {json_obj({{"op", "add"}, {"anchor", layout}, {"type", "StaffText"}}), "ops[0].anchor.kind:"},
            {json_obj({{"op", "add_spanner"}, {"type", "LetRing"}, {"start", layout}, {"end", pos(1)}}), "ops[0].start.kind:"},
            {json_obj({{"op", "add_spanner"}, {"type", "LetRing"}, {"start", pos(1)}, {"end", layout}}), "ops[0].end.kind:"},
            {json_obj({{"op", "set_tempo"}, {"at", layout}, {"bpm", 120.0}}), "ops[0].at.kind:"},
            {json_obj({{"op", "set_duration"}, {"chord_rest", layout}, {"duration", "1/4"}}), "ops[0].chord_rest.kind:"},
            {json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({layout})}}), "ops[0].parts[0].kind:"},
        };
        for (const auto &[op, field] : layout_op_cases) {
            const auto failed = json_at(error(api, "score_edit", edit_ops(doc, {op}), "InvalidArgument"), "error");
            const auto msg = music::json_sv(json_at(failed, "message"));
            CHECK(msg.starts_with(field), "{}", msg);
        }
        error(api, "score_read", json_obj({{"document", doc}, {"mode", "properties"}, {"target", layout}}), "InvalidArgument");
    }
    CHECK(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision") == revision);
}

TEST("EditCodec/EngineErrorCodesKeepTheirWireNames") {
    using engrave::ErrorCode;
    static constexpr ErrorCode codes[] = {
        ErrorCode::INVALID_ARGUMENT,  ErrorCode::INVALID_INPUT,  ErrorCode::UNSUPPORTED_FORMAT, ErrorCode::NOT_FOUND,
        ErrorCode::STALE_HANDLE,      ErrorCode::RESOURCE_LIMIT, ErrorCode::UNSUPPORTED,        ErrorCode::IO,
        ErrorCode::REVISION_CONFLICT, ErrorCode::EDIT_REJECTED,  ErrorCode::POISONED,           ErrorCode::CANCELLED};
    for (const auto code : codes) {
        CHECK(music::json_enum_name(music::api::api_error(engrave::Error{code, "x"}).code) == engrave::to_string(code));
    }
}

TEST("EditCodec/PositionErrorsCountVoicesFromOne") {
    engrave::Error engine{engrave::ErrorCode::EDIT_REJECTED, "the score has no voice at index 4"};
    engine.position = engrave::PositionError{engrave::PositionError::Kind::VOICE, "at", 4, 4};
    const auto wire = music::api::api_error(engine);
    CHECK(wire.code == HostErrorCode::EDIT_REJECTED);
    CHECK(wire.message == "at: the score has no voice 5 (4 available)");

    engine.position->field.clear();
    engine.at = engrave::Position{};
    const auto failure = json_at(music::api::error_envelope(music::api::api_error(engine)), "error");
    CHECK(!failure.contains("field"));
    CHECK(json_at(failure["at"], "measure_id").is_null());
}

TEST("EditCodec/MixWithoutMatchingTrackHasNoPartNumber") {
    engrave::DocumentMix mix;
    mix.tracks.push_back({.track = {.part = {1, 2}, .instrument_id = "violin"}});
    const auto encoded = music::api::encode(mix, engrave::AudioTracks{});
    CHECK(json_at(encoded["tracks"][0], "part").is_null());
}

TEST("HostApiTest/SetMixResolvesPartsAfterPartEdits") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    const auto tracks = [&] { return ok(api, "score_read", json_obj({{"document", doc}, {"mode", "audio_mix"}})); };
    const auto mute = [](const Json &part) {
        return json_obj({{"op", "set_mix"}, {"tracks", music::json_array({json_obj({{"part", part}, {"mute", true}})})}});
    };
    const auto add = json_obj({{"op", "add_part"}, {"instrument_id", "violin"}, {"before", 1}});
    const auto original = json_at(tracks()["audio_tracks"]["tracks"][0], "part_eid");
    ok(api, "score_edit", edit_ops(doc, {add, mute(1), mute(opref(0, 0))}));
    const auto after = tracks();
    const auto &parts = json_at(after["audio_tracks"], "tracks");
    REQUIRE(parts.size() == 2u);
    CHECK(json_at(parts[0]["mix"], "mute") == true);
    CHECK(json_at(parts[1], "part_eid") == original);
    CHECK(json_at(parts[1], "part") == 2);
    CHECK(json_at(parts[1]["mix"], "mute") == false);
    ok(api, "score_edit", edit_ops(doc, {mute(original)}));
    CHECK(json_at(tracks()["audio_tracks"]["tracks"][1]["mix"], "mute") == true);
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_part"}, {"part", 1}}), mute(1)}));
}

TEST("HostApiTest/MixLocksAuthoredTargetsAndStructuredErrors") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 4);
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "add_part"}, {"instrument_id", "violin"}})}));

    // set_mix saves the mix by part and instrument; audio_mix reads it back with the same selectors.
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_mix"},
                                {"master", json_obj({{"volume_db", -3.0}})},
                                {"tracks", music::json_array({json_obj({{"part", 1}, {"volume_db", -6.0}, {"mute", true}}),
                                                              json_obj({{"part", 2}, {"balance", 0.5}})})},
                                {"reverb", false}})}));
    const auto mix = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "audio_mix"}})), "audio_mix");
    CHECK(json_as<double>(json_at(json_at(mix, "master"), "volume_db")) == -3.0);
    CHECK(json_at(mix, "reverb") == false);
    REQUIRE(json_at(mix, "tracks").size() == 2u, "{}", music::dump_json(mix));
    CHECK(json_at(mix["tracks"][0], "part") == 1);
    CHECK(json_as<double>(json_at(mix["tracks"][0], "volume_db")) == -6.0);
    CHECK(json_at(mix["tracks"][0], "mute") == true);
    CHECK(json_at(mix["tracks"][1], "part") == 2);
    CHECK(json_at(mix["tracks"][1], "instrument_id") == "violin");
    CHECK(json_as<double>(json_at(mix["tracks"][1], "balance")) == 0.5);
    const auto refuse_mix = [&](Json track, loia::StrView code, loia::StrView needle) {
        const auto failed = error(api, "score_edit",
                                  edit_ops(doc, {json_obj({{"op", "set_mix"}, {"tracks", music::json_array({loia::move(track)})}})}), code);
        CHECK(music::json_sv(json_at(json_at(failed, "error"), "message")).contains(needle), "{}", music::dump_json(failed));
    };
    refuse_mix(json_obj({{"part", 9}}), "EditRejected", "part index outside the score");
    refuse_mix(json_obj({{"part", 1}, {"soundfont", "default"}}), "NotFound", "SoundFont 'default'");
    refuse_mix(json_obj({{"part", 1}, {"preset", "piano"}}), "InvalidArgument", "ops[0].tracks[0].preset: unknown field");

    // Explicit system locks never lay out; an out-of-range bar reports its 1-based range and field.
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "lock_systems"},
                                {"mode", "explicit"},
                                {"groups",
                                 music::json_array({json_obj({{"first", 1}, {"last", 2}}), json_obj({{"first", 3}, {"last", 4}})})}})}));
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "lock_systems"}, {"unlock", true}, {"first", 1}, {"last", 4}})}));
    const auto far =
        json_at(error(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_break"}, {"measure", 9}, {"kind", "line"}, {"on", true}})}),
                      "EditRejected"),
                "error");
    CHECK(json_at(far, "field") == "measure", "{}", music::dump_json(far));
    CHECK(json_at(far, "range") == json_obj({{"kind", "measure"}, {"index", 9}, {"count", 4}}), "{}", music::dump_json(far));

    // A tweak reaches an authored sub-element of a chord, here its stem, without an EID of its own.
    const auto entered = ok(api, "score_edit", with(edit_ops(doc, {enter_at(pos(1), 60)}), "include_ids", true));
    const auto stem =
        json_obj({{"owner", json_as<Json>(entered["ops"][0]["created"][0])}, {"role", "stem"}, {"ordinal", 1}, {"subordinal", 1}});
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_property"}, {"target", stem}, {"property", "visible"}, {"value", false}})}));
    const auto read =
        ok(api, "score_read",
           json_obj({{"document", doc}, {"mode", "properties"}, {"target", stem}, {"props", music::json_array({"visible"})}}));
    CHECK(json_at(read["properties"][0], "value") == false);
    error(api, "score_edit",
          edit_ops(doc, {json_obj({{"op", "reset_property"}, {"target", with(stem, "ordinal", 0)}, {"property", "visible"}})}),
          "InvalidArgument");

    const auto removed = ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove"}, {"target", json_at(stem, "owner")}})}));
    REQUIRE(json_at(removed, "dropped_overrides").size() == 1u, "{}", music::dump_json(removed));
    for (const auto *key : loia::Array{"owner", "ordinal", "subordinal"}) {
        CHECK(json_at(removed["dropped_overrides"][0], key) == json_at(stem, key));
    }

    // Unified score_layout(lint): layout: false runs source-only lint; default runs source + geometry lint.
    const auto lint = ok(api, "score_layout", json_obj({{"document", doc}, {"mode", "lint"}, {"layout", false}}));
    CHECK((lint.contains("findings") && lint.contains("skipped_rules")));
    const auto saved = ok(api, "score_checkpoint", json_obj({{"document", doc}, {"action", "save"}, {"name", "before"}}));
    const auto geometry = ok(api, "score_layout", json_obj({{"document", doc}, {"mode", "lint"}}));
    CHECK(geometry.contains("findings"));
    const auto request = json_obj({{"document", doc}, {"mode", "drift"}, {"checkpoint", "before"}});
    const auto drift = ok(api, "score_layout", request);
    CHECK(json_at(drift["layout_drift"], "baseline_revision") == json_at(saved, "revision"));
    CHECK(ok(api, "score_layout", request) == drift);
    error(api, "score_layout", with(request, "rebase", true), "InvalidArgument");
    error(api, "score_layout", json_obj({{"document", doc}, {"mode", "drift"}}), "InvalidArgument");
    error(api, "score_read", json_obj({{"document", doc}, {"mode", "lint"}}), "InvalidArgument");
    error(api, "score_layout", json_obj({{"document", doc}, {"mode", "lint"}, {"geometry", true}}), "InvalidArgument");
    const auto note = json_at(ok(api, "runtime", json_obj({{"scope", "type"}, {"type", "Note"}})), "type");
    for (const auto &prop : note["props"].elements()) {
        const auto mutation = music::json_sv(json_at(prop, "mutation"));
        CHECK((json_at(prop, "settable") == (mutation == "independent" || mutation == "style_override")), "{}", music::dump_json(prop));
    }
}

TEST("HostApiTest/LivePhraseAndPropertyReferencesShareOneBatch") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created =
        ok(api, "score_create",
           json_obj({{"parts", music::json_array({"violin"})}, {"meter", "3/4"}, {"key", -2}, {"tempo", 90}, {"measures", 8}}));
    const auto doc = json_at(created, "document");
    CHECK(created["outline"]["measures"].size() == 8u);
    const auto insert = json_obj({{"op", "insert_measures"}, {"count", 1}});
    const auto write =
        json_obj({{"op", "write_phrase"},
                  {"lanes", music::json_array({json_obj({{"measure", opref(0, 0)}, {"offset", "0"}, {"content", "C4 D4 E4 |"}})})}});
    const auto lyrics = json_obj({{"op", "add_lyrics"}, {"at", pos(9)}, {"verse", 2}, {"text", "Hel-lo _"}});
    const auto mark = json_obj(
        {{"op", "add_mark"}, {"type", "dynamic"}, {"at", pos(9)}, {"custom_text", "dolce"}, {"set", json_obj({{"visible", false}})}});
    const auto style = json_obj({{"op", "set_property"},
                                 {"target", opref(4, 0)},
                                 {"property", "color"},
                                 {"value", json_obj({{"r", 1}, {"g", 2}, {"b", 3}, {"a", 255}})}});
    const auto tempo = json_obj({{"op", "set_tempo"}, {"at", pos(9)}, {"bpm", 100}, {"set", json_obj({{"visible", false}})}});
    const auto info = json_obj({{"op", "set_score_info"},
                                {"title", "月 & 星"},
                                {"subtitle", "<night>"},
                                {"composer", "Ada"},
                                {"lyricist", "Li"},
                                {"copyright", "© 2026"}});
    auto request = with(edit_ops(doc, {insert, write, lyrics, tempo, mark, style, info}), "expected_revision", "1");
    music::json_set(request, "include_ids", true);
    const auto edited = ok(api, "score_edit", request);
    REQUIRE(edited["ok"].bool_or(), "{}", music::dump_json(edited));
    CHECK(json_at(edited, "applied") == 7);
    REQUIRE(edited["ops"].size() == 7u);
    CHECK(json_at(edited, "revision") == "2");
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "events"}}));
    REQUIRE(window["measures"].size() == 9u);
    CHECK(chord_pitch(window["measures"][8], 1, 1, "0") == 60);
    const auto syllables = marks_of(window["measures"][8], "lyric", "0");
    REQUIRE(syllables.size() == 1u);
    CHECK(json_at(syllables[0], "verse") == 2);
    CHECK(json_at(syllables[0], "text") == "Hel");
    for (const int index : loia::Array{3, 4}) {
        const auto properties = ok(api, "score_read",
                                   json_obj({{"document", doc},
                                             {"mode", "properties"},
                                             {"target", json_as<Json>(edited["ops"][index]["created"][0])},
                                             {"props", music::json_array({"visible"})}}));
        CHECK(json_at(properties["properties"][0], "value") == false);
    }
    const auto outline = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));
    CHECK(json_at(outline["outline"], "title") == "月 & 星");
    const auto missing = json_obj({{"op", "set_break"}, {"measure", 999}, {"kind", "line"}});
    const auto rejected = json_at(error(api, "score_edit", edit_ops(doc, {with(tempo, "at", pos(2)), missing}), "EditRejected"), "error");
    CHECK(json_at(rejected, "op_index") == 1);
    CHECK(json_at(rejected, "applied") == 0);
    CHECK(json_at(rejected, "revision") == "2");
    const auto nulls = api.edit(json_obj(
        {{"document", doc},
         {"expected_revision", 2},
         {"atomic", nullptr},
         {"excerpt", nullptr},
         {"ops", music::json_array(
                     {insert,
                      json_obj({{"op", "write_phrase"},
                                {"lanes",
                                 music::json_array({json_obj(
                                     {{"measure", 10}, {"staff", nullptr}, {"pitch_mode", nullptr}, {"offset", 0}, {"content", "G4"}})})}}),
                      json_obj({{"op", "set_break"}, {"measure", 2}, {"kind", "line"}, {"on", nullptr}})})}}));
    REQUIRE(nulls["ok"].bool_or(), "{}", music::dump_json(nulls));
    const auto last = api.read(json_obj({{"document", doc}, {"count", nullptr}, {"format", "events"}, {"measure", 10}}));
    CHECK(chord_pitch(last["measures"][0], 1, 1, "0") == 67);
}

TEST("HostApiTest/SourceModesNeverPrepareGeometry") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    ok(api, "score_edit", edit_ops(doc, {enter_at(pos(1), 60)}));
    const auto passes = [&] {
        loia::u64 count = 0;
        const auto read = api.with_document(music::json_sv(doc), {}, [&](engrave::Document &d) -> music::api::Result<void> {
            const auto stats = d.layout_stats();
            if (!stats) return loia::Unexpected(music::api::api_error(stats.error()));
            count = stats->whole_layout_count + stats->range_layout_count;
            return {};
        });
        CHECK(read.has_value());
        return count;
    };
    const auto before = passes();
    for (const auto mode : loia::Array{"elements", "audio_mix", "styles"}) {
        ok(api, "score_read", json_obj({{"document", doc}, {"mode", mode}}));
    }
    ok(api, "score_read",
       json_obj({{"document", doc}, {"mode", "properties"}, {"target", pos(1)}, {"props", music::json_array({"visible"})}}));
    ok(api, "score_layout", json_obj({{"document", doc}, {"mode", "lint"}, {"layout", false}}));
    error(api, "score_read", json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"layout_boxes", true}})}}),
          "InvalidArgument");
    for (const auto mode : loia::Array{"lint", "describe", "layout", "page_count", "audio_tracks", "layout_drift"}) {
        error(api, "score_read", json_obj({{"document", doc}, {"mode", mode}}), "InvalidArgument");
    }
    CHECK(passes() == before);
    const auto boxes = ok(api, "score_layout",
                          json_obj({{"document", doc}, {"mode", "boxes"}, {"query", json_obj({{"types", music::json_array({"Note"})}})}}));
    CHECK(json_at(boxes["elements"][0]["box"], "page") == 1);
}

TEST("HostApiTest/ScoreCheckpointLifecycleAndSessionRecoverability") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto first_created = ok(api, "score_create", json_obj({{"title", "First Score"}, {"measures", 2}}));
    const auto doc_a = json_at(first_created, "document");
    const auto second_created = ok(api, "score_create", json_obj({{"title", "Second Score"}, {"measures", 2}}));
    const auto doc_b = json_at(second_created, "document");

    // Validation: list rejects name; save/restore/drop require name.
    error(api, "score_checkpoint", json_obj({{"document", doc_a}, {"action", "list"}, {"name", "bad"}}), "InvalidArgument");
    for (const auto *action : loia::Array{"save", "restore", "drop"}) {
        error(api, "score_checkpoint", json_obj({{"document", doc_a}, {"action", action}}), "InvalidArgument");
    }

    // Initially no checkpoints exist; both score_checkpoint list and score_read(outline) report [].
    CHECK(json_at(ok(api, "score_checkpoint", json_obj({{"document", doc_a}, {"action", "list"}})), "checkpoints") == music::make_array());
    CHECK(json_at(ok(api, "score_read", json_obj({{"document", doc_a}, {"mode", "outline"}})), "checkpoints") == music::make_array());

    // Save two checkpoints, edit, restore the first, and drop the second.
    ok(api, "score_checkpoint", json_obj({{"document", doc_a}, {"action", "save"}, {"name", "cp_one"}}));
    ok(api, "score_edit", phrase_ops(doc_a, music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4"}})})));
    ok(api, "score_checkpoint", json_obj({{"document", doc_a}, {"action", "save"}, {"name", "cp_two"}}));
    const auto listed = ok(api, "score_checkpoint", json_obj({{"document", doc_a}, {"action", "list"}}));
    const auto outline_a = ok(api, "score_read", json_obj({{"document", doc_a}, {"mode", "outline"}}));
    CHECK(json_at(listed, "checkpoints").size() == 2u);
    CHECK(json_at(outline_a, "checkpoints") == json_at(listed, "checkpoints"));

    // runtime(scope: "overview") lists all open documents sorted by document token with title, revision, and checkpoints.
    const auto overview = ok(api, "runtime", json_obj({{"scope", "overview"}}));
    const auto docs = json_at(overview, "documents").elements();
    REQUIRE(docs.size() == 2u, "{}", music::dump_json(overview));
    CHECK(music::json_sv(json_at(docs[0], "document")) < music::json_sv(json_at(docs[1], "document")));
    const auto find_doc = [&](const Json &token) -> const Json * {
        for (const auto &entry : docs) {
            if (json_at(entry, "document") == token) return &entry;
        }
        return nullptr;
    };
    const auto *entry_a = find_doc(doc_a);
    const auto *entry_b = find_doc(doc_b);
    REQUIRE((entry_a != nullptr && entry_b != nullptr));
    CHECK(json_at(*entry_a, "title") == "First Score");
    CHECK(json_at(*entry_a, "revision") == json_at(outline_a, "revision"));
    CHECK(json_at(*entry_a, "checkpoints") == json_at(listed, "checkpoints"));
    CHECK(json_at(*entry_b, "title") == "Second Score");
    CHECK(json_at(*entry_b, "revision") == "1");
    CHECK(json_at(*entry_b, "checkpoints") == music::make_array());

    // Restore reverts to cp_one (empty measure rest), drop removes cp_two.
    const auto restored = ok(api, "score_checkpoint", json_obj({{"document", doc_a}, {"action", "restore"}, {"name", "cp_one"}}));
    CHECK(json_at(restored, "revision") != json_at(outline_a, "revision"));
    const auto after_restore = ok(api, "score_read", json_obj({{"document", doc_a}, {"format", "events"}, {"count", 1}}));
    CHECK(chord_pitch(json_at(after_restore, "measures")[0], 1, 1, "0") == -1);
    ok(api, "score_checkpoint", json_obj({{"document", doc_a}, {"action", "drop"}, {"name", "cp_two"}}));
    CHECK(json_at(ok(api, "score_checkpoint", json_obj({{"document", doc_a}, {"action", "list"}})), "checkpoints") ==
          music::json_array("cp_one"));
    CHECK(json_at(ok(api, "score_read", json_obj({{"document", doc_a}, {"mode", "outline"}})), "checkpoints") ==
          music::json_array("cp_one"));
}

TEST("HostApiTest/AddSpannerSupportsBarEndAndOnsetEnd") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 3);
    ok(api, "score_edit",
       phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4 | G4 A4 B4 C5 | D5:w"}})})));
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_spanner"}, {"type", "PalmMute"}, {"start", pos(1)}, {"end", 2}}),
                      json_obj({{"op", "add_spanner"}, {"type", "LetRing"}, {"start", pos(2, "1/4")}, {"end", pos(3)}})}));
    const auto queried = ok(
        api, "score_read",
        json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"PalmMute", "LetRing"})}})}}));
    const auto elements = json_at(queried, "elements").elements();
    REQUIRE(elements.size() == 2u, "{}", music::dump_json(queried));
    CHECK(loia::count_if(elements.begin(), elements.end(), [](const Json &e) { return json_at(e, "type") == "PalmMute"; }) == 1u);
    CHECK(loia::count_if(elements.begin(), elements.end(), [](const Json &e) { return json_at(e, "type") == "LetRing"; }) == 1u);
}

TEST("HostApiTest/SetTempoAcceptsEidOpRefAndSelector") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 3);
    const auto written =
        ok(api, "score_edit",
           with(edit_ops(doc,
                         {json_obj({{"op", "write_phrase"},
                                    {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4 | G4:w | A4:w"}})})}}),
                          json_obj({{"op", "set_tempo"}, {"at", opref(0, 0)}, {"bpm", 90.0}, {"text", "FromOpRef"}})}),
                "include_ids", true));
    REQUIRE(json_at(written, "applied") == 2);
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "events"}, {"count", 3}, {"include_ids", true}}));
    const auto bar2_chord = json_at(json_at(json_at(json_at(window, "measures")[1], "voices")[0], "events")[0], "id");
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_tempo"}, {"at", bar2_chord}, {"bpm", 112.0}, {"text", "FromEid"}}),
                      json_obj({{"op", "set_tempo"}, {"at", pos(3)}, {"bpm", 132.0}, {"text", "FromSelector"}})}));
    const auto outline = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));
    const auto signatures = json_at(outline["outline"], "signatures").elements();
    const auto has_tempo = [&](int measure, loia::StrView label) {
        return loia::any_of(signatures.begin(), signatures.end(), [&](const Json &s) {
            return json_at(s, "type") == "Tempo" && json_at(s, "measure") == measure && json_at(s, "text") == label;
        });
    };
    CHECK(has_tempo(1, "FromOpRef"), "{}", music::dump_json(outline));
    CHECK(has_tempo(2, "FromEid"), "{}", music::dump_json(outline));
    CHECK(has_tempo(3, "FromSelector"), "{}", music::dump_json(outline));
}

TEST("HostApiTest/AddMarkRejectsLyricAndAcceptsCustomDynamicWithoutValue") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    ok(api, "score_edit", phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4"}})})));

    const auto lyric_err =
        error(api, "score_edit", edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "lyric"}, {"at", pos(1)}, {"text", "la"}})}),
              "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(lyric_err, "error"), "message")).contains("use add_lyrics"), "{}", music::dump_json(lyric_err));

    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"at", pos(1)}, {"custom_text", "p dolce"}})}));
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
    const auto dynamics = marks_of(json_at(window, "measures")[0], "dynamic", "0");
    REQUIRE(dynamics.size() == 1u, "{}", music::dump_json(window));
    CHECK(json_at(dynamics[0], "value") == "p dolce");
}

TEST("HostApiTest/V5SetTempoUpsertInheritBpmAndStack") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = json_at(ok(api, "score_create", json_obj({{"measures", 2}, {"tempo", 108}})), "document");
    const auto tempos_at_bar1 = [&] {
        const auto outline = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));
        loia::Vec<Json> found;
        for (const auto &s : outline["outline"]["signatures"].elements()) {
            if (json_at(s, "type") == "Tempo" && json_at(s, "measure") == 1) found.push_back(s);
        }
        return found;
    };
    REQUIRE(tempos_at_bar1().size() == 1u);

    // Default stack=false upserts existing tempo at bar 1 and inherits active BPM when bpm is omitted.
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_tempo"}, {"at", pos(1)}, {"text", "Andante"}})}));
    {
        const auto list = tempos_at_bar1();
        REQUIRE(list.size() == 1u);
        CHECK(json_at(list[0], "text") == "Andante");
        CHECK(json_as<double>(json_at(list[0], "bpm")) > 107.9);
        CHECK(json_as<double>(json_at(list[0], "bpm")) < 108.1);
    }

    // Explicit bpm replaces existing tempo at bar 1.
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "set_tempo"}, {"at", pos(1)}, {"bpm", 132.0}, {"text", "Allegro"}})}));
    {
        const auto list = tempos_at_bar1();
        REQUIRE(list.size() == 1u);
        CHECK(json_at(list[0], "text") == "Allegro");
        CHECK(json_as<double>(json_at(list[0], "bpm")) > 131.9);
        CHECK(json_as<double>(json_at(list[0], "bpm")) < 132.1);
    }

    // stack: true preserves the existing tempo and adds a second one at the same onset.
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_tempo"}, {"at", pos(1)}, {"bpm", 132.0}, {"text", "con brio"}, {"stack", true}})}));
    CHECK(tempos_at_bar1().size() == 2u);
}

TEST("HostApiTest/V5AddMarkSingletonUpsertAndStack") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    ok(api, "score_edit", phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4"}})})));

    // Singleton dynamic upserts by default; stack: true keeps both.
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"value", "p"}, {"at", pos(1)}})}));
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"value", "ff"}, {"at", pos(1)}})}));
    auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "events"}, {"count", 1}}));
    auto dynamics = marks_of(json_at(window, "measures")[0], "dynamic", "0");
    REQUIRE(dynamics.size() == 1u, "{}", music::dump_json(window));
    CHECK(json_at(dynamics[0], "value") == "ff");

    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"value", "sfz"}, {"at", pos(1)}, {"stack", true}})}));
    window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "events"}, {"count", 1}}));
    dynamics = marks_of(json_at(window, "measures")[0], "dynamic", "0");
    CHECK(dynamics.size() == 2u, "{}", music::dump_json(window));

    // Harmony and rehearsal_mark also upsert by default.
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "harmony"}, {"text", "Cm7"}, {"at", pos(1)}}),
                      json_obj({{"op", "add_mark"}, {"type", "harmony"}, {"text", "Fm7"}, {"at", pos(1)}}),
                      json_obj({{"op", "add_mark"}, {"type", "text"}, {"kind", "rehearsal_mark"}, {"text", "A"}, {"at", pos(1)}}),
                      json_obj({{"op", "add_mark"}, {"type", "text"}, {"kind", "rehearsal_mark"}, {"text", "B"}, {"at", pos(1)}})}));
    window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "events"}, {"count", 1}}));
    const auto harmonies = marks_of(json_at(window, "measures")[0], "harmony", "0");
    REQUIRE(harmonies.size() == 1u, "{}", music::dump_json(window));
    CHECK(json_at(harmonies[0], "text") == "Fm7");
    const auto texts = marks_of(json_at(window, "measures")[0], "text", "0");
    REQUIRE(texts.size() == 1u, "{}", music::dump_json(window));
    CHECK(json_at(texts[0], "text") == "B");
}

TEST("HostApiTest/V5HexColorsBarSelectorsKeyStringsAndExcerptsCreated") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created =
        ok(api, "score_create",
           json_obj({{"parts", music::json_array({"violin", "cello"})}, {"measures", 3}, {"pickup", "1/4"}, {"key", "C"}}));
    const auto doc = json_at(created, "document");

    // Printed bar selectors across write_phrase, set_key (key string), set_meter, set_break, set_repeat_barlines, add_mark, set_property.
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "write_phrase"},
                                {"lanes", music::json_array({json_obj({{"bar", 0}, {"staff", 1}, {"content", "G4:q"}}),
                                                             json_obj({{"bar", 1}, {"staff", 1}, {"content", "C4:q D4:q E4:q F4:q"}})})}}),
                      json_obj({{"op", "set_key"}, {"bar", 1}, {"key", "Eb"}}), json_obj({{"op", "set_meter"}, {"bar", 2}, {"sig", "3/4"}}),
                      json_obj({{"op", "set_break"}, {"bar", 1}, {"kind", "line"}, {"on", true}}),
                      json_obj({{"op", "set_repeat_barlines"}, {"bar", 1}, {"start", true}}),
                      json_obj({{"op", "set_property"},
                                {"target", json_obj({{"bar", 0}, {"staff", 1}, {"note", 1}})},
                                {"property", "color"},
                                {"value", "#112233"}}),
                      json_obj({{"op", "set_property"},
                                {"target", json_obj({{"bar", 1}, {"staff", 1}, {"note", 1}})},
                                {"property", "color"},
                                {"value", "#44556677"}}),
                      json_obj({{"op", "set_property"},
                                {"target", json_obj({{"bar", 1}, {"offset", "1/4"}, {"staff", 1}, {"note", 1}})},
                                {"property", "color"},
                                {"value", json_obj({{"r", 7}, {"g", 8}, {"b", 9}})}}),
                      json_obj({{"op", "add_mark"},
                                {"type", "dynamic"},
                                {"value", "mf"},
                                {"at", json_obj({{"bar", 1}, {"staff", 1}})},
                                {"set", json_obj({{"color", "#AABBCC"}})}})}));

    const auto read_color = [&](Json target) {
        const auto res = ok(
            api, "score_read",
            json_obj({{"document", doc}, {"mode", "properties"}, {"target", loia::move(target)}, {"props", music::json_array({"color"})}}));
        return json_at(res["properties"][0], "value");
    };
    CHECK(read_color(json_obj({{"bar", 0}, {"staff", 1}, {"note", 1}})) == json_obj({{"r", 0x11}, {"g", 0x22}, {"b", 0x33}, {"a", 255}}));
    CHECK(read_color(json_obj({{"bar", 1}, {"staff", 1}, {"note", 1}})) == json_obj({{"r", 0x44}, {"g", 0x55}, {"b", 0x66}, {"a", 0x77}}));
    CHECK(read_color(json_obj({{"bar", 1}, {"offset", "1/4"}, {"staff", 1}, {"note", 1}})) ==
          json_obj({{"r", 7}, {"g", 8}, {"b", 9}, {"a", 255}}));
    CHECK(read_color(json_obj({{"bar", 1}, {"staff", 1}, {"type", "dynamic"}})) ==
          json_obj({{"r", 0xAA}, {"g", 0xBB}, {"b", 0xCC}, {"a", 255}}));

    // Verify set_key("Eb"), set_meter("3/4"), set_break, set_repeat_barlines landed on printed bars 1 & 2 (physical measures 2 & 3).
    const auto bar1 = ok(api, "score_read", json_obj({{"document", doc}, {"bar", 1}, {"count", 2}, {"format", "events"}}));
    REQUIRE(bar1["measures"].size() == 2u);
    CHECK(json_at(bar1["measures"][0], "repeat_start") == true);
    CHECK(json_at(bar1["measures"][0], "layout_break") == "line");
    CHECK(json_at(bar1["measures"][1], "duration") == "3/4");
    bool saw_eb = false;
    for (const auto &s : bar1["measures"][0]["signature_changes"].elements()) {
        if (json_at(s, "type") == "KeySig" && json_at(s, "key") == -3) saw_eb = true;
    }
    CHECK(saw_eb);

    // generate_excerpts returns excerpts_created: [{id, name, part}] even without include_ids.
    const auto gen = ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({1, 2})}})}));
    REQUIRE(gen.contains("excerpts_created"), "{}", music::dump_json(gen));
    const auto &created_excerpts = json_at(gen, "excerpts_created");
    REQUIRE(created_excerpts.size() == 2u, "{}", music::dump_json(gen));
    CHECK(created_excerpts[0]["id"].is_string());
    CHECK(!music::json_sv(created_excerpts[0]["name"]).empty());
    CHECK(json_at(created_excerpts[0], "part") == 1);
    CHECK(created_excerpts[1]["id"].is_string());
    CHECK(json_at(created_excerpts[1], "part") == 2);
}

TEST("HostApiTest/DogfoodWritePhraseReplaceTupletsAndDiagnostics") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = json_at(ok(api, "score_create", json_obj({{"parts", music::json_array({"piano"})}, {"measures", 2}})), "document");

    // 1. write_phrase.replace_tuplets (P2 #7)
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "write_phrase"},
                                {"lanes",
                                 music::json_array({json_obj({{"measure", 1}, {"content", "3:2(C4:e D4:e E4:e) F4:q G4:q A4:q |"}})})}})}));
    const auto rejected =
        error(api, "score_edit",
              edit_ops(doc, {json_obj({{"op", "write_phrase"},
                                       {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4:q D4:q E4:q F4:q |"}})})}})}),
              "InvalidArgument");
    const auto msg = music::json_sv(json_at(json_at(rejected, "error"), "message"));
    CHECK(msg.contains("tuplet"), "{}", msg);
    CHECK(msg.contains("replace_tuplets"), "{}", msg);

    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "write_phrase"},
                                {"replace_tuplets", true},
                                {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4:q D4:q E4:q F4:q |"}})})}})}));
    const auto tuplets =
        ok(api, "score_read",
           json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Tuplet"})}})}}));
    CHECK(tuplets["elements"].empty(), "{}", music::dump_json(tuplets));

    // runtime(scope: "ops", op: "write_phrase") exposes replace_tuplets.
    const auto op_info = ok(api, "runtime", json_obj({{"scope", "ops"}, {"op", "write_phrase"}}));
    REQUIRE(op_info["ops"].size() == 1u);
    CHECK(json_at(json_at(op_info["ops"][0], "schema"), "properties").contains("replace_tuplets"));

    // 2. Dropped slur diagnostic surfaced in score_edit diagnostics (P1 #3).
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "slur"}, {"start", pos(1, "0")}, {"end", pos(1, "1/4")}})}));
    const auto overwritten =
        ok(api, "score_edit",
           edit_ops(doc, {json_obj({{"op", "write_phrase"},
                                    {"lanes", music::json_array({json_obj({{"measure", 1}, {"offset", "1/4"}, {"content", "r:q"}})})}})}));
    REQUIRE(!overwritten["diagnostics"].empty(), "{}", music::dump_json(overwritten));
    const auto wrapped = music::make_tool_result(overwritten);
    REQUIRE(wrapped);
    CHECK((*wrapped)["content"][0]["text"].str_or().contains("diagnostics="));
}
