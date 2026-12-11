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

TEST("HostApiTest/ScoreEditRollsBackMidBatchByDefaultAndWhenExplicit") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto revision = json_at(created, "revision");
    const Json range = json_obj({{"document", doc}, {"count", 1}, {"include_ids", true}});
    const auto before = api.read_music(range);
    REQUIRE(json_at(before, "ok") == true, "{}", music::dump_json(before));
    const auto enter = [](loia::StrView offset, int pitch) {
        return json_obj({{"op", "enter_notes"},
                         {"at", json_obj({{"measure", 1}, {"offset", offset}})},
                         {"duration", "1/4"},
                         {"pitches", music::json_array({json_obj({{"pitch", pitch}})})}});
    };
    Json batch = json_obj({{"document", doc}, {"ops", music::json_array({enter("0", 60), enter("1/8", 62)})}});
    static constexpr bool explicit_modes[] = {false, true};
    for (bool explicit_atomic : explicit_modes) {
        if (explicit_atomic) music::json_set(batch, "atomic", true);
        const auto failed = json_at(error(api, "score_edit", batch, "InvalidArgument"), "error");
        CHECK(json_at(failed, "op_index") == 1);
        CHECK(json_at(failed, "applied") == 0);
        CHECK(json_at(failed, "revision") == revision);
        CHECK(api.read_music(range) == before);
    }
}

TEST("HostApiTest/PresetCancellationStopsSnapshotCaptureAndLeavesTheScoreEditable") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto revision = json_at(created, "revision");
    const Json range = json_obj({{"document", doc}, {"count", 1}});
    const auto before = api.read_music(range);
    REQUIRE(json_at(before, "ok") == true, "{}", music::dump_json(before));

    loia::Atomic<bool> cancelled{true};
    const auto expect_cancelled = [&](const Json &out, loia::StrView message) {
        REQUIRE(json_at(out, "ok") == false, "{}", music::dump_json(out));
        const auto &e = json_at(out, "error");
        CHECK(json_at(e, "code") == "Cancelled", "{}", music::dump_json(out));
        CHECK(music::json_sv(json_at(e, "message")).contains(message), "{}", music::dump_json(out));
        CHECK(!e.contains("poisoned"), "{}", music::dump_json(out));
        CHECK(api.read_music(range) == before);
    };
    auto batch = edit_ops(doc, {enter_at(pos(1), 60)});
    expect_cancelled(api.edit(batch, &cancelled), "cancelled");
    music::json_set(batch, "atomic", false);
    expect_cancelled(api.edit(batch, &cancelled), "batch cancelled before edit");
    const Json phrase = json_obj({{"document", doc}, {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "Eb4"}})})}});
    expect_cancelled(api.write_phrase(phrase, &cancelled), "cancelled");
    const Json saved = json_obj({{"document", doc}, {"name", "draft"}});
    expect_cancelled(api.checkpoint(saved, &cancelled), "snapshot capture cancelled");
    error(api, "restore_checkpoint", saved, "NotFound");

    cancelled = false;
    music::json_set(batch, "atomic", true);
    const auto edited = api.edit(batch, &cancelled);
    REQUIRE(json_at(edited, "ok") == true, "{}", music::dump_json(edited));
    CHECK(json_at(edited, "revision") != revision);
    CHECK(!edited.contains("ops"));
    CHECK(!edited["created"].elements().empty());
    const auto checkpointed = api.checkpoint(saved, &cancelled);
    REQUIRE(json_at(checkpointed, "ok") == true, "{}", music::dump_json(checkpointed));
    const auto written = api.write_phrase(phrase, &cancelled);
    REQUIRE(json_at(written, "ok") == true, "{}", music::dump_json(written));
    CHECK(chord_pitch(json_at(api.read_music(range), "measures")[0], 1, 1, "0") == 63);
    ok(api, "restore_checkpoint", saved);
    CHECK(chord_pitch(json_at(api.read_music(range), "measures")[0], 1, 1, "0") == 60);
}

TEST("HostApiTest/ScoreEditResolvesOneBasedPositions") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", json_obj({{"template_id", "Piano"}}));
    const auto doc = json_at(created, "document");
    const auto &bars = json_at(json_at(created, "outline"), "measures");
    REQUIRE(bars.size() >= 4u);
    const auto bar_two = json_at(bars[1], "id");
    const auto bar_three = json_at(bars[2], "id");
    const auto enter = json_obj({{"op", "enter_notes"},
                                 {"at", json_obj({{"measure", 2}, {"offset", "1/4"}, {"staff", 2}, {"voice", 2}})},
                                 {"duration", "1/4"},
                                 {"pitches", music::json_array({json_obj({{"pitch", 60}})})}});
    ok(api, "score_edit",
       json_obj(
           {{"document", doc},
            {"ops",
             music::json_array(
                 {enter, json_obj({{"op", "set_key_sig"}, {"measure", 2}, {"staff", 2}, {"key", 2}}),
                  json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "HairPin"}, {"start", opref(0, 0)}, {"end", 3}}),
                  json_obj({{"op", "add_volta"}, {"first_measure", 2}, {"last_measure", 3}, {"endings", music::json_array({1})}})})}}));
    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 4}, {"include_ids", true}}));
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
    const auto shifted = api.read_music(json_obj({{"document", doc}, {"count", 4}, {"include_ids", true}}));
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
    const auto entered =
        loia::get<engrave::EnterNotes>(decode(enter_at(json_obj({{"measure", 3}, {"staff", 2}, {"voice", 4}, {"offset", "3/8"}}), 60)));
    const auto &relative = loia::get<engrave::RelativePosition>(entered.at);
    CHECK(relative.measure.index == 2);
    CHECK(relative.staff == 1);
    CHECK(relative.voice == 3);
    CHECK(relative.offset.num == 3);
    CHECK(relative.offset.den == 8);
    const auto defaults =
        loia::get<engrave::RelativePosition>(loia::get<engrave::EnterNotes>(decode(enter_at(json_obj({{"measure", 1}}), 60))).at);
    CHECK(defaults.measure.index == 0);
    CHECK(defaults.staff == 0);
    CHECK(defaults.voice == 0);
    CHECK(defaults.offset.num == 0);

    const auto segment =
        json_obj({{"kind", "segment"}, {"measure", "A_A"}, {"staff", 2}, {"voice", 3}, {"tick", "1/2"}, {"segment_kind", "ChordRest"}});
    const auto explicit_at = loia::get<engrave::EnterNotes>(decode(enter_at(segment, 60))).at;
    const auto &address = loia::get<engrave::SegmentAddress>(loia::get<engrave::Address>(explicit_at));
    CHECK(engrave::to_string(address.measure) == "A_A");
    CHECK(address.staff == 1);
    CHECK(address.voice == 2);
    CHECK(address.tick.num == 1);
    CHECK(address.tick.den == 2);
    CHECK(address.kind == "ChordRest");

    const auto key = loia::get<engrave::SetKeySig>(decode(json_obj({{"op", "set_key_sig"}, {"measure", 5}, {"staff", 2}, {"key", 1}})));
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
    const auto meter = loia::get<engrave::SetTimeSig>(decode(json_obj({{"op", "set_time_sig"}, {"measure", 7}, {"sig", "3/4"}})));
    CHECK(loia::get<engrave::MeasureIndex>(meter.measure).index == 6);
    const auto line_break =
        loia::get<engrave::SetLayoutBreak>(decode(json_obj({{"op", "set_layout_break"}, {"measure", 7}, {"kind", "line"}, {"on", true}})));
    CHECK(loia::get<engrave::MeasureIndex>(line_break.measure).index == 6);
    const auto repeat = loia::get<engrave::SetRepeatBarlines>(decode(json_obj({{"op", "set_repeat_barlines"}, {"measure", 7}})));
    CHECK(loia::get<engrave::MeasureIndex>(repeat.measure).index == 6);

    const auto bar_end = loia::get<engrave::AddSpannerToBarEnd>(
        decode(json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "Pedal"}, {"start", pos(2, "1/4", 1, 2)}, {"end", 3}})));
    const auto &start = loia::get<engrave::RelativePosition>(bar_end.start);
    CHECK(start.measure.index == 1);
    CHECK(start.voice == 1);
    CHECK(start.offset.den == 4);
    CHECK(loia::get<engrave::MeasureIndex>(bar_end.end.measure).index == 2);
    const auto appended = decode_ops(
        music::json_array({json_obj({{"op", "insert_measures"}, {"count", 1}}),
                           json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "Pedal"}, {"start", "A_A"}, {"end", opref(0, 0)}})}),
        catalogue);
    REQUIRE(appended, "{}", appended.error().message.c_str());
    CHECK(loia::holds_alternative<engrave::OpRef>(loia::get<engrave::AddSpannerToBarEnd>(appended->ops[1]).end.measure));
    const auto spanner =
        loia::get<engrave::AddSpanner>(decode(json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", pos(1)}, {"end", pos(2)}})));
    CHECK(loia::get<engrave::RelativePosition>(spanner.end).measure.index == 1);
    const auto added =
        loia::get<engrave::Add>(decode(json_obj({{"op", "add"}, {"anchor", json_obj({{"measure", 4}})}, {"type", "Fermata"}})));
    CHECK(loia::get<engrave::RelativePosition>(added.anchor).measure.index == 3);

    const auto inherited = loia::get<engrave::SetStyle>(decode(json_obj({{"op", "set_style"}, {"style", "pageWidth"}, {"value", 9.0}})));
    CHECK(!inherited.score);
    const auto selected =
        loia::get<engrave::SetStyle>(decode(json_obj({{"op", "set_style"}, {"excerpt", "A_B"}, {"style", "pageWidth"}, {"value", 9.0}})));
    REQUIRE((selected.score && selected.score->excerpt));
    CHECK(engrave::to_string(*selected.score->excerpt) == "A_B");

    const Json invalid_ops[] = {
        json_obj({{"op", "set_time_sig"}, {"measure", 0}, {"sig", "3/4"}}),
        json_obj({{"op", "remove_staff"}, {"staff", -1}}),
        json_obj({{"op", "insert_measures"}, {"before", segment}, {"count", 1}}),
        json_obj({{"op", "set_key_sig"}, {"measure", 1}, {"staff", segment}, {"key", 0}}),
        enter_at(json_obj({{"measure", 0}}), 60),
        enter_at(json_obj({{"measure", 1}, {"staff", 0}}), 60),
        enter_at(json_obj({{"measure", 1}, {"voice", 5}}), 60),
        json_obj({{"op", "add"}, {"anchor", json_obj({{"measure", 0}})}, {"type", "Fermata"}}),
        json_obj({{"op", "add"}, {"anchor", 1}, {"type", "Fermata"}}),
        json_obj({{"op", "add_part"}, {"instrument_id", "violin"}, {"before", 1}}),
        json_obj({{"op", "set_pitch"}, {"note", json_obj({{"measure", 1}})}, {"pitch", 60}}),
        json_obj({{"op", "add_tie"}, {"note", 1}}),
        json_obj({{"op", "add_tuplet"}, {"first", json_obj({{"measure", 1}})}, {"last", "A_A"}}),
        json_obj({{"op", "remove"}, {"target", json_obj({{"measure", 1}})}}),
    };
    for (const auto &invalid : invalid_ops) {
        CHECK(!decode_ops(music::json_array({invalid}), catalogue), "{}", music::dump_json(invalid));
    }
}

TEST("HostApiTest/ScoreEditOrdinalsFollowStructuralStepsInTheBatch") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 3);
    const auto original = json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures");
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "insert_measures"}, {"before", 2}, {"count", 1}}), enter_at(pos(2), 62), enter_at(pos(3), 64),
                      json_obj({{"op", "add_spanner"}, {"type", "HairPin"}, {"start", pos(2)}, {"end", pos(3)}})}));
    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 4}, {"include_ids", true}}));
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
    CHECK(json_at(hairpin, "type") == "HairPin");
    CHECK(json_at(json_at(hairpin, "start"), "measure_id") == json_at(bars[1], "id"));
    CHECK(json_at(json_at(hairpin, "end"), "measure_id") == json_at(original[1], "id"));
    CHECK(json_at(json_at(hairpin, "end"), "offset") == "0");

    // Bars 2 and 3 are now the inserted bar and original bar 2, so bar 2 afterwards is original bar 3.
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_measures"}, {"first", 2}, {"last", 3}}), enter_at(pos(2, "1/4"), 67)}));
    const auto shortened = api.read_music(json_obj({{"document", doc}, {"include_ids", true}}));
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
        return json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures");
    };

    const auto widened = short_score(api, 1);
    ok(api, "score_edit",
       edit_ops(widened, {json_obj({{"op", "set_time_sig"}, {"measure", 1}, {"sig", "5/4"}}), enter_at(pos(1, "1/1"), 70)}));
    CHECK(json_at(first_bar(widened)[0], "duration") == "5/4");
    const auto wide = api.read_music(json_obj({{"document", widened}}));
    REQUIRE(json_at(wide, "ok") == true, "{}", music::dump_json(wide));
    CHECK(chord_pitch(json_at(wide, "measures")[0], 1, 1, "1/1") == 70);

    // Each second step names an onset or bar that exists only before the first step runs.
    const auto shrink = json_obj({{"op", "set_time_sig"}, {"measure", 1}, {"sig", "3/4"}});
    const auto drop = json_obj({{"op", "remove_measures"}, {"first", 2}, {"last", 2}});

    struct RejectCase {
        Json first;
        Json second;
        const char *field;
        int bars;
        const char *before;
        const char *after;
    };

    const RejectCase reject_cases[] = {
        {shrink, enter_at(pos(1, "3/4"), 62), "at:", 1, "1/1", "3/4"},
        {drop, enter_at(pos(2), 62), "at:", 2, "2", "1"},
    };
    static constexpr bool atomic_modes[] = {true, false};
    for (const bool atomic : atomic_modes) {
        for (const auto &[first, second, field, bars, before, after] : reject_cases) {
            const auto doc = short_score(api, bars);
            const auto rev_res = music::api::decode_revision(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision"));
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
            const auto window = api.read_music(json_obj({{"document", doc}, {"count", 1}}));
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
                      json_obj({{"op", "set_key_sig"}, {"measure", 1}, {"staff", 3}, {"key", 2}}), enter_at(pos(1, "0", 3), 68),
                      enter_at(pos(1, "0", 2), 72)}));
    const auto staff_number = [&](const Json &outline, const Json &id) {
        for (const auto &p : outline["parts"].elements()) {
            for (const auto &s : p["staves"].elements()) {
                if (json_at(s, "id") == id) return json_as<int>(json_at(s, "staff"));
            }
        }
        return 0;
    };
    const auto outline = json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline");
    CHECK(staff_number(outline, staff) == 3);
    const auto signatures = outline["signatures"].elements();
    CHECK(loia::count_if(signatures.begin(), signatures.end(),
                         [](const Json &s) { return json_at(s, "type") == "KeySig" && json_at(s, "key") == 2; }) == 1u);
    CHECK(loia::count_if(signatures.begin(), signatures.end(), [](const Json &s) {
              return json_at(s, "type") == "KeySig" && json_at(s, "key") == 2 && json_at(s, "staff") == 3;
          }) == 1u);
    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 1}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    CHECK(chord_pitch(json_at(window, "measures")[0], 3, 1, "0") == 68);
    CHECK(chord_pitch(json_at(window, "measures")[0], 2, 1, "0") == 72);
    CHECK(chord_pitch(json_at(window, "measures")[0], 1, 1, "0") == -1);

    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_staff"}, {"staff", 2}})}));
    CHECK(staff_number(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), staff) == 2);
}

TEST("HostApiTest/ScoreEditExcerptScopesOrdinalsStylesAndOperands") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto part = json_at(json_at(json_at(created, "outline"), "parts")[0], "id");
    const auto master_bar = json_at(json_at(json_at(created, "outline"), "measures")[0], "id");
    auto setup = edit_ops(doc, {json_obj({{"op", "add_part"}, {"instrument_id", "violin"}}),
                                json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({opref(0, 0)})}}),
                                json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({part})}})});
    music::json_set(setup, "detail", true);
    const auto generated = ok(api, "score_edit", setup);
    const auto violin = json_as<Json>(generated["ops"][1]["created"][0]);
    const auto treble = json_as<Json>(generated["ops"][2]["created"][0]);
    const auto outline = json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline");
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
    ok(api, "score_edit", scoped({enter_at(pos(1), 69), style({}, 9.0), style(violin, 9.5)}));
    const auto part_window = api.read_music(json_obj({{"document", doc}, {"excerpt", violin}, {"count", 1}}));
    REQUIRE(json_at(part_window, "ok") == true, "{}", music::dump_json(part_window));
    CHECK(chord_pitch(json_at(part_window, "measures")[0], 1, 1, "0") == 69);
    const auto master_window = api.read_music(json_obj({{"document", doc}, {"count", 1}}));
    CHECK(chord_pitch(json_at(master_window, "measures")[0], 1, 1, "0") == -1);
    CHECK(chord_pitch(json_at(master_window, "measures")[0], 2, 1, "0") == 69);

    const auto revision = json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision");
    const Json refused_ops[] = {
        style(treble, 10.0),
        json_obj({{"op", "set_layout_break"}, {"measure", master_bar}, {"kind", "line"}, {"on", true}}),
        json_obj({{"op", "insert_measures"}, {"count", 1}}),
        json_obj({{"op", "remove_measures"}, {"first", 1}, {"last", 1}}),
        json_obj({{"op", "add_part"}, {"instrument_id", "violin"}}),
        json_obj({{"op", "remove_part"}, {"part", part}}),
        json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({part})}}),
        json_obj({{"op", "set_time_sig"}, {"measure", 1}, {"sig", "3/4"}}),
        json_obj({{"op", "set_repeat_barlines"}, {"measure", 1}, {"end", true}}),
    };
    static constexpr bool atomic_modes[] = {true, false};
    for (const auto &refused : refused_ops) {
        // Preflight refuses the batch before the valid first operation runs, in either mode.
        for (const bool atomic : atomic_modes) {
            const auto failed = json_at(error(api, "score_edit", scoped({style({}, 11.0), refused}, atomic), "InvalidArgument"), "error");
            CHECK(json_at(failed, "op_index") == 1, "{}", music::dump_json(refused));
            CHECK(json_at(failed, "applied") == 0, "{}", music::dump_json(refused));
            CHECK(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision") == revision);
        }
    }
    auto not_an_excerpt = edit_ops(doc, {style({}, 9.0)});
    const Json bad_selectors[] = {master_bar, Json("not-an-eid"), Json(nullptr), Json("")};
    for (const Json &selector : bad_selectors) {
        music::json_set(not_an_excerpt, "excerpt", selector);
        error(api, "score_edit", not_an_excerpt, "InvalidArgument");
        error(api, "score_edit", edit_ops(doc, {style(selector, 9.0)}), "InvalidArgument");
    }
    CHECK(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision") == revision);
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
    const auto revision = json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision");
    const loia::i64 int32_max = 2147483647;
    const auto layout_break = [](const Json &measure) {
        return json_obj({{"op", "set_layout_break"}, {"measure", measure}, {"kind", "line"}, {"on", true}});
    };
    const auto key_sig = [](const Json &staff) { return json_obj({{"op", "set_key_sig"}, {"measure", 1}, {"staff", staff}, {"key", 1}}); };
    const auto bar_end = [](const Json &end) {
        return json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "HairPin"}, {"start", pos(1)}, {"end", end}});
    };
    const auto at = [](Json position) { return enter_at(position, 60); };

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
    CHECK(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision") == revision);
}

TEST("HostApiTest/ScoreEditPositionalAnchorsReachTheirOnsets") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    const auto prop = [](const char *name, const char *value) { return music::json_array({json_obj({{"name", name}, {"value", value}})}); };
    auto request = edit_ops(
        doc, {enter_at(pos(1), 60), enter_at(pos(1, "1/4"), 62),
              json_obj({{"op", "add"}, {"anchor", pos(1)}, {"type", "Articulation"}, {"props", prop("symbol", "articStaccatoAbove")}}),
              json_obj({{"op", "add"}, {"anchor", pos(1)}, {"type", "Dynamic"}, {"props", prop("DYNAMIC_TYPE", "ff")}}),
              json_obj({{"op", "add"}, {"anchor", pos(1, "1/4")}, {"type", "Fermata"}, {"props", prop("symbol", "fermataAbove")}}),
              json_obj({{"op", "add"}, {"anchor", pos(1)}, {"type", "Harmony"}, {"props", prop("text", "Dm")}}),
              json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", pos(1)}, {"end", pos(1, "1/4")}}),
              json_obj({{"op", "add_spanner"}, {"type", "HairPin"}, {"start", pos(1)}, {"end", pos(1, "1/4")}}),
              json_obj({{"op", "insert_measures"}, {"count", 1}}),
              json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "TextLine"}, {"start", pos(1)}, {"end", 3}}),
              json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "Pedal"}, {"start", pos(1, "1/4")}, {"end", opref(8, 0)}})});
    music::json_set(request, "detail", true);
    const auto edited = ok(api, "score_edit", request);
    const auto first_chord = json_as<Json>(edited["ops"][0]["created"][0]);
    const auto appended = json_as<Json>(edited["ops"][8]["created"][0]);

    const auto marks_resp =
        ok(api, "score_query",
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

    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 3}, {"include_ids", true}}));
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
        {"Slur", "0", 1, "1/4"}, {"HairPin", "0", 1, "1/4"}, {"TextLine", "0", 3, "1/1"}, {"Pedal", "1/4", 3, "1/1"}};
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
    const auto bar = music::json_string(
        json_at(json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures")[0], "id"));
    const auto prop = [](const char *name, const char *value) { return music::json_array({json_obj({{"name", name}, {"value", value}})}); };
    // Segment address ticks are score positions; bar 1 starts at 0, so they equal the bar offsets here.
    auto request = edit_ops(
        doc,
        {enter_at(pos(1), 60), enter_at(pos(1, "1/4"), 62), enter_at(pos(1, "1/2"), 64),
         json_obj(
             {{"op", "add"}, {"anchor", address(bar, "0", "1")}, {"type", "Articulation"}, {"props", prop("symbol", "articAccentAbove")}}),
         json_obj({{"op", "add"}, {"anchor", address(bar, "1", "4")}, {"type", "Dynamic"}, {"props", prop("DYNAMIC_TYPE", "mf")}}),
         json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", address(bar, "0", "1")}, {"end", pos(1, "1/4")}}),
         json_obj({{"op", "add_spanner"}, {"type", "HairPin"}, {"start", pos(1, "1/4")}, {"end", address(bar, "1", "2")}}),
         json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "Pedal"}, {"start", address(bar, "1", "2")}, {"end", 2}})});
    music::json_set(request, "detail", true);
    const auto edited = ok(api, "score_edit", request);
    const auto first_chord = json_as<Json>(edited["ops"][0]["created"][0]);

    const auto marks_resp = ok(
        api, "score_query",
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

    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 2}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    const auto lines = window["spanners"].elements();
    REQUIRE(lines.size() == 3u, "{}", music::dump_json(json_at(window, "spanners")));

    struct SpannerCase {
        const char *type;
        const char *start;
        int end_measure;
        const char *end;
    };

    const SpannerCase spanner_cases[] = {{"Slur", "0", 1, "1/4"}, {"HairPin", "1/4", 1, "1/2"}, {"Pedal", "1/2", 2, "1/1"}};
    for (const auto &[type, start, end_measure, end] : spanner_cases) {
        const auto found = loia::find_if(lines.begin(), lines.end(), [&](const Json &s) { return json_at(s, "type") == type; });
        REQUIRE(found != lines.end(), "{}", type);
        CHECK(json_at(*found, "start") == json_obj({{"measure", 1}, {"offset", start}, {"staff", 1}, {"voice", 1}}), "{}", type);
        CHECK(json_at(json_at(*found, "end"), "measure") == end_measure, "{}", type);
        CHECK(json_at(json_at(*found, "end"), "offset") == end, "{}", type);
    }
}

TEST("HostApiTest/ScoreEditRefusesAReversedPositionalSlur") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto reversed = json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", pos(1, "1/4")}, {"end", pos(1)}});
    static constexpr bool atomic_modes[] = {true, false};
    for (const bool atomic : atomic_modes) {
        INFO("{}", atomic ? "atomic" : "prefix");
        const auto doc = short_score(api, 2);
        ok(api, "score_edit", edit_ops(doc, {enter_at(pos(1), 60), enter_at(pos(1, "1/4"), 62)}));
        const auto rev_res = music::api::decode_revision(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision"));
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
        const auto window = api.read_music(json_obj({{"document", doc}, {"count", 2}}));
        CHECK(json_at(window, "spanners").empty(), "{}", music::dump_json(json_at(window, "spanners")));
        CHECK(chord_pitch(json_at(window, "measures")[1], 1, 1, "0") == (atomic ? -1 : 64));
    }
}

TEST("HostApiTest/EditOperandsRefuseLayoutAddressesThatQueriesAccept") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    const auto bar = json_at(json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures")[0], "id");
    const auto revision = json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision");
    const Json layout_targets[] = {json_obj({{"kind", "page"}, {"index", 0}}), json_obj({{"kind", "system"}, {"page", 0}, {"index", 0}}),
                                   json_obj({{"kind", "spanner_segment"}, {"spanner", bar}, {"index", 0}})};
    for (const auto &layout : layout_targets) {
        INFO("{}", music::dump_json(layout));
        const loia::Pair<Json, loia::StrView> layout_op_cases[] = {
            {json_obj({{"op", "set_property"}, {"target", layout}, {"property", "visible"}, {"value", false}}), "ops[0].target.kind:"},
            {json_obj({{"op", "remove"}, {"target", layout}}), "ops[0].target.kind:"},
            {json_obj({{"op", "add"}, {"anchor", layout}, {"type", "Fermata"}}), "ops[0].anchor.kind:"},
            {json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", layout}, {"end", pos(1)}}), "ops[0].start.kind:"},
            {json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", pos(1)}, {"end", layout}}), "ops[0].end.kind:"},
            {enter_at(layout, 60), "ops[0].at.kind:"},
            {json_obj({{"op", "add_tuplet"}, {"first", layout}, {"last", layout}}), "ops[0].first.kind:"},
            {json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({layout})}}), "ops[0].parts[0].kind:"},
        };
        for (const auto &[op, field] : layout_op_cases) {
            const auto failed = json_at(error(api, "score_edit", edit_ops(doc, {op}), "InvalidArgument"), "error");
            const auto msg = music::json_sv(json_at(failed, "message"));
            CHECK(msg.starts_with(field), "{}", msg);
        }
        const auto query =
            music::api::detail::decode_score_query(json_obj({{"document", doc}, {"mode", "properties"}, {"target", layout}}));
        CHECK(query.has_value(), "{}", query.error().message.c_str());
        if (query) CHECK(query->target.has_value());
    }
    CHECK(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision") == revision);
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
}
