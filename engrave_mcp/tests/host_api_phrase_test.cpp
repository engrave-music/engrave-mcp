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

// The phrase grammar and its corpus are the engine's (engrave/tests/phrase_codec_test.cpp); these cases cover the
// write_phrase op on the wire: its paths, its bar binding, its batch and its round trip through a music window.

using namespace host_api_test;
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

namespace {

Json lane(int measure, loia::StrView content) { return json_obj({{"measure", measure}, {"content", content}}); }

// The phrase line of one staff and voice ("  s1v1 ") in a summary.
loia::String voice_line(loia::StrView summary, loia::StrView prefix = "  s1v1 ") {
    for (loia::usize pos = 0; pos < summary.size();) {
        const auto end = summary.find('\n', pos).value_or(summary.size());
        const auto line = summary.substr(pos, end - pos);
        if (line.starts_with(prefix)) return loia::String(line.substr(prefix.size()));
        pos = end + 1;
    }
    return {};
}

loia::String summary_line(music::api::HostApi &api, const Json &doc, int measure, loia::StrView prefix = "  s1v1 ") {
    const auto read = ok(api, "score_read", json_obj({{"document", doc}, {"measure", measure}, {"count", 1}}));
    return voice_line(music::json_sv(json_at(read, "summary")), prefix);
}

} // namespace

TEST("Phrase/WriteOpNamesLaneContentErrorsByPath") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    const auto rejects = [&](loia::StrView content, loia::StrView location, loia::StrView expected) {
        const auto failed =
            json_at(error(api, "score_edit", phrase_ops(doc, music::json_array({lane(1, content)})), "InvalidArgument"), "error");
        const auto message = music::json_sv(json_at(failed, "message"));
        CHECK(message.starts_with(loia::format("ops[0].lanes[0].content ({}): ", location)), "{}", message);
        CHECK(message.contains(expected), "{}", message);
        CHECK(json_at(failed, "op_index") == 0);
    };
    rejects("C4 q4", "item 1, token 'q4'", "expected a spelled pitch such as Eb4, drum d36, or rest r");
    rejects("3:2(A4:e |", "item 0, member 1, token '|'", "a note, chord, or rest");
    rejects("C4 after8(D5", "item 0, end of content", "expected ')'");
    rejects("repeat(1):1/1", "item 0, token 'repeat('", "cannot be written by write_phrase");
    rejects("s1v1 C4:1/4", "item 0, token 's1v1'", "voice prefix belongs on the lane's staff and voice fields");
    rejects("C4 :|x3", "item 1, token ':|'", "repeat barlines use score_edit set_repeat_barlines");

    loia::String long_token;
    for (int i = 0; i < 40; ++i) long_token += "\xc3\xa9";
    const auto failed = error(api, "score_edit", phrase_ops(doc, music::json_array({lane(1, long_token)})), "InvalidArgument");
    const auto message = music::json_sv(json_at(json_at(failed, "error"), "message"));
    constexpr loia::StrView prefix = "ops[0].lanes[0].content (item 0, token '";
    REQUIRE(message.starts_with(prefix), "{}", message);
    const auto end = message.find("'): ", prefix.size());
    REQUIRE(end.has_value(), "{}", message);
    const auto snippet = message.substr(prefix.size(), *end - prefix.size());
    CHECK(snippet.size() <= 32u);
    CHECK(snippet.contains("..."));
    CHECK(music::valid_utf8(snippet));

    const auto oversized = error(
        api, "score_edit", phrase_ops(doc, music::json_array({lane(1, loia::String::repeated(' ', 65535) + "C4")})), "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(oversized, "error"), "message")).starts_with("ops[0].lanes[0].content:"));
    const auto unknown =
        error(api, "score_edit", phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"events", 1}})})), "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(unknown, "error"), "message")).starts_with("ops[0].lanes[0]"));
    error(api, "score_edit", phrase_ops(doc, music::make_array()), "InvalidArgument");
}

TEST("HostApiTest/PhraseParsesAllLanesBeforeResolvingBars") {
    HostApiTest fx;
    auto &host = fx.session();
    const auto document = json_at(ok(host, "score_create", music::make_object()), "document");
    const auto write = [&](Json lanes) { return host.edit(phrase_ops(document, loia::move(lanes))); };
    const auto range = json_obj({{"document", document}, {"format", "events"}, {"measure", 2}, {"count", 1}});
    const auto before = host.read(range);
    const auto invalid = write(music::json_array(lane(2147483647, "C4"), lane(2, "?")));
    CHECK(invalid["error"]["code"].str_or() == "InvalidArgument");
    CHECK(invalid["error"]["message"].str_or().starts_with("ops[0].lanes[1].content"));
    const auto bad_bar = write(music::json_array(lane(2, "D4"), lane(2147483647, "C4")));
    CHECK(bad_bar["error"]["code"].str_or() == "EditRejected");
    CHECK(bad_bar["error"]["message"].str_or().contains("lane 1: start_measure"), "{}", music::dump_json(bad_bar));
    CHECK(host.read(range) == before);
    const auto written = write(music::json_array(lane(2, "D4")));
    REQUIRE(written["ok"].bool_or(), "{}", music::dump_json(written));
    const auto after = host.read(range);
    CHECK(after["measures"][0]["voices"][0]["events"][0]["notes"][0]["concert"].str_or() == "D4");
}

TEST("HostApiTest/PhraseWritesWrittenPitchAndDrumsThroughTheScore") {
    HostApiTest fx;
    auto &api = fx.session();
    constexpr loia::StrView clarinet = R"(<museScore version="4.70"><Score><Division>480</Division>
<Part id="1"><Staff/><trackName>Clarinet</trackName><Instrument id="clarinet">
<transposeDiatonic>-1</transposeDiatonic><transposeChromatic>-2</transposeChromatic></Instrument></Part>
<Staff id="1"><Measure len="1/8"><voice><TimeSig><sigN>4</sigN><sigD>4</sigD></TimeSig>
<Rest><durationType>eighth</durationType></Rest></voice></Measure>
<Measure><voice><Rest><durationType>measure</durationType></Rest></voice></Measure></Staff></Score></museScore>)";
    constexpr loia::StrView kit = R"(<museScore version="4.70"><Score><Division>480</Division>
<Part id="1"><Staff><StaffType group="percussion"/></Staff><trackName>Kit</trackName><Instrument id="drumset"><useDrumset>1</useDrumset>
<Drum pitch="36"><name>Custom low drum</name><head>normal</head><line>4</line><stem>1</stem><voice>0</voice></Drum></Instrument></Part>
<Staff id="1"><Measure><voice><Rest><durationType>measure</durationType></Rest></voice></Measure></Staff></Score></museScore>)";
    const auto check_readback = [&](loia::StrView source, const char *content, bool drums) {
        const auto doc = json_at(ok(api, "score_open", json_obj({{"data", b64(source)}, {"format", "mscx"}})), "document");
        ok(api, "score_edit",
           phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"pitch_mode", "written"}, {"content", content}})})));
        const auto window =
            ok(api, "score_read", json_obj({{"document", doc}, {"format", "events"}, {"pitch_mode", "both"}, {"count", drums ? 1 : 2}}));
        const auto note = window["measures"][0]["voices"][0]["events"][0]["notes"][0];
        if (drums) {
            CHECK(json_at(note, "drum") == 36);
            CHECK(json_at(note, "kit_name") == "Custom low drum");
        } else {
            CHECK(json_at(note, "written") == "B#3");
            CHECK(json_at(note, "concert") != json_at(note, "written"));
            CHECK(json_at(window, "tuplets").size() == 1u);
            const auto principal = window["measures"][1]["voices"][0]["events"][4];
            CHECK(json_at(principal["grace_before"][0], "duration") == "1/8");
            CHECK(json_at(principal["grace_before"][1], "duration") == "1/16");
            CHECK(json_at(principal["grace_after"][0], "duration") == "1/16");
        }
    };
    check_readback(clarinet, "[B#3 Eb4~]:e | [Cb4 Eb4] 3:2(A4:e G4:e F4:e) acciac(D5) grace16(F5) C4 after16(E5)", false);
    check_readback(kit, "d36:e r:e", true);
}

TEST("HostApiTest/SummaryLinesRoundTripThroughWritePhrase") {
    HostApiTest fx;
    auto &api = fx.session();
    // Ties across and within bars: rewriting bar 2 alone from its summary restores the tie from bar 1.
    const auto doc = short_score(api, 2);
    ok(api, "score_edit", phrase_ops(doc, music::json_array({lane(1, "C4:h. [C4~ E4]:q | [~C4~ E4]:q ~C4:q D4:h")})));
    const auto bar2 = summary_line(api, doc, 2);
    REQUIRE(bar2 == "[~C4~ E4]:1/4 ~C4:1/4 D4:1/2", "{}", bar2);
    ok(api, "score_edit", phrase_ops(doc, music::json_array({lane(2, bar2)})));
    CHECK(summary_line(api, doc, 2) == bar2);

    // Note attributes, offset seeks and nested tuplets read back as the text that wrote them.
    static constexpr const char *lines[] = {
        "acciac(D5(ghost):1/8) [C4(ghost) E4(head=cross)]:1/4 G4(dead):1/4 r:1/2",
        "3:2(C4:1/4 3:2(D4:1/8 E4:1/8 F4:1/8) G4:1/4) A4:1/2",
    };
    for (const auto *line : lines) {
        const auto copy = short_score(api, 1);
        ok(api, "score_edit", phrase_ops(copy, music::json_array({lane(1, line)})));
        CHECK(summary_line(api, copy, 1) == line, "{}", line);
    }
    const auto seek = short_score(api, 1);
    ok(api, "score_edit",
       phrase_ops(seek, music::json_array({lane(1, "C4 D4 E4 F4"), json_obj({{"measure", 1}, {"voice", 2}, {"content", "E3 F3 A3 B3"}})})));
    ok(api, "score_edit", phrase_ops(seek, music::json_array({json_obj({{"measure", 1}, {"voice", 2}, {"content", "@1/4 G3 @3/4 C4"}})})));
    CHECK(summary_line(api, seek, 1, "  s1v2 ") == "E3:1/4 G3:1/4 A3:1/4 C4:1/4");
}

TEST("HostApiTest/PhraseAndMarksShareOneAtomicBatch") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    const auto phrase = json_obj({{"op", "write_phrase"}, {"lanes", music::json_array({lane(1, "C4:q D4:q [E4 G4]:q F4:q | G4:h A4:h")})}});
    const auto mark = [](const char *type, Json at) { return json_obj({{"op", "add_mark"}, {"type", type}, {"at", loia::move(at)}}); };
    const auto with = [](Json object, const char *key, Json value) {
        music::json_set(object, key, loia::move(value));
        return object;
    };
    const auto written = ok(api, "score_edit",
                            edit_ops(doc, {phrase, with(mark("dynamic", pos(1)), "value", "mf"),
                                           json_obj({{"op", "add_lyrics"}, {"at", pos(1)}, {"text", "glo"}}),
                                           with(mark("arpeggio", pos(1, "1/2")), "subtype", "up"),
                                           json_obj({{"op", "add_mark"}, {"type", "slur"}, {"start", pos(1)}, {"end", pos(1, "1/2")}})}));
    CHECK(json_at(written, "applied") == 5);
    const auto rev = json_at(written, "revision");
    const auto read = ok(api, "score_read", json_obj({{"document", doc}, {"count", 2}, {"include_ids", true}}));
    const auto summary = music::json_sv(json_at(read, "summary"));
    static constexpr const char *expected[] = {"inst(s1) @0 mf#", "s1v1 @0 lyric[1] \"glo\"", "s1v1 @1/2 arpeggio(up)", "Slur#"};
    for (const auto *part : expected) CHECK(summary.contains(part), "{}\n{}", part, summary);

    // A mark the engine refuses after the phrase rolls the whole batch back and names its operation.
    const auto rollback = error(api, "score_edit",
                                edit_ops(doc, {json_obj({{"op", "write_phrase"}, {"lanes", music::json_array({lane(1, "B4:w")})}}),
                                               mark("arpeggio", pos(1)), mark("arpeggio", pos(1))}),
                                "EditRejected");
    CHECK(json_at(json_at(rollback, "error"), "op_index") == 2);
    CHECK(json_at(json_at(rollback, "error"), "applied") == 0);
    const auto after = ok(api, "score_read", json_obj({{"document", doc}, {"format", "events"}, {"count", 1}}));
    CHECK(json_at(after, "revision") == rev);
    CHECK(after["measures"][0]["voices"][0]["events"][0]["notes"][0]["concert"].str_or() == "C4");
}

TEST("HostApiTest/PhraseTieRefusalsComeFromTheEngineWithTheirLane") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 3);
    const auto write = [&](int measure, loia::StrView content, const char *offset = nullptr) {
        Json lane_json = lane(measure, content);
        if (offset) music::json_set(lane_json, "offset", offset);
        return phrase_ops(doc, music::json_array({lane_json}));
    };
    const auto refused = [&](const Json &request, loia::StrView needle) {
        const auto before = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision");
        const auto failed = json_at(error(api, "score_edit", request, "InvalidArgument"), "error");
        CHECK(music::json_sv(json_at(failed, "message")).contains(needle), "{}", music::dump_json(failed));
        CHECK(json_at(failed, "op_index") == 0);
        CHECK(json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision") == before);
    };
    ok(api, "score_edit", write(1, "[C4 E4] ~C4 r:h"));
    CHECK(summary_line(api, doc, 1) == "[C4~ E4]:1/4 ~C4:1/4 r:1/2");
    refused(write(2, "r ~C4"), "lane 0, item 1: the preceding event lacks the tied pitch");
    refused(write(2, "~D4"), "lane 0, item 0: tie_from_prev needs a contiguous preceding note of the same pitch");
    ok(api, "score_edit", write(3, "[G4 B4]:h r:h"));
    refused(write(2, "E4~", "3/4"), "lane 0, item 0: the next chord has no note of the same pitch");
}
