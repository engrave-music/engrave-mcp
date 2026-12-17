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
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

namespace {

// The marking of a read_music bar whose `key` field equals `value`, or null.
const Json *find_marking(loia::JsonRef bar, loia::StrView key, loia::StrView value) {
    if (!bar.contains("markings")) return nullptr;
    for (const auto &mark : bar["markings"].elements()) {
        if (mark.contains(key) && json_at(mark, key) == value) return &mark;
    }
    return nullptr;
}

// Two piano staves whose first bar carries one marking of every family; eids name the elements the tests check.
constexpr loia::StrView expressive_score = R"(<museScore version="5.00"><Score><Division>480</Division>
<Part id="1"><Staff/><trackName>Upper</trackName><Instrument id="piano"><longName>Upper</longName></Instrument></Part>
<Part id="2"><Staff/><trackName>Lower</trackName><Instrument id="piano"><longName>Lower</longName></Instrument></Part>
<Staff id="1">
<Measure><startRepeat/><voice>
<BarLine><subtype>start-repeat</subtype></BarLine>
<Clef><eid>B_A</eid><concertClefType>G</concertClefType><transposingClefType>G</transposingClefType><isHeader>1</isHeader></Clef>
<TimeSig><eid>B_B</eid><sigN>4</sigN><sigD>4</sigD></TimeSig>
<KeySig><eid>B_C</eid><concertKey>-2</concertKey></KeySig>
<Tempo><eid>B_D</eid><tempo>2</tempo><text>Andante</text></Tempo>
<SystemText><eid>B_E</eid><text>With motion</text></SystemText>
<RehearsalMark><eid>B_F</eid><text>A</text></RehearsalMark>
<StaffText><eid>B_G</eid><text><b>leggiero</b> &amp; clear</text></StaffText>
<Expression><eid>B_H</eid><text>dolce</text></Expression>
<Harmony><eid>B_I</eid><harmonyInfo><root>14</root><name>m7</name></harmonyInfo></Harmony>
<Dynamic><eid>B_J</eid><subtype>p</subtype></Dynamic>
<Fermata><eid>B_K</eid><subtype>fermataAbove</subtype></Fermata>
<Chord><eid>B_L</eid><durationType>16th</durationType><acciaccatura/>
<Note><pitch>62</pitch><tpc>16</tpc></Note><Articulation><eid>B_M</eid><subtype>articStaccatoAbove</subtype></Articulation></Chord>
<Chord><eid>B_N</eid><durationType>16th</durationType><acciaccatura/>
<Note><pitch>64</pitch><tpc>18</tpc></Note><Ornament><eid>B_O</eid><subtype>ornamentTurn</subtype></Ornament></Chord>
<Chord><eid>B_i</eid><durationType>eighth</durationType><grace8after/>
<Note><pitch>67</pitch><tpc>15</tpc></Note><Articulation><eid>B_j</eid><subtype>articTenutoAbove</subtype></Articulation></Chord>
<Chord><eid>B_P</eid><durationType>quarter</durationType>
<Note><pitch>65</pitch><tpc>13</tpc></Note><Note><pitch>69</pitch><tpc>17</tpc></Note>
<Articulation><eid>B_Q</eid><subtype>articAccentAbove</subtype></Articulation>
<Ornament><eid>B_R</eid><subtype>ornamentMordent</subtype></Ornament>
<Lyrics><eid>B_S</eid><syllabic>begin</syllabic><ticks_f>1/4</ticks_f><text>glo</text></Lyrics>
<Lyrics><eid>B_T</eid><no>1</no><text>light</text></Lyrics>
<Arpeggio><eid>B_U</eid><subtype>1</subtype></Arpeggio>
<TremoloSingleChord><eid>B_V</eid><subtype>r16</subtype></TremoloSingleChord>
</Chord>
<BarLine><subtype>normal</subtype></BarLine>
<Clef><eid>B_W</eid><concertClefType>F</concertClefType><transposingClefType>F</transposingClefType></Clef>
<Dynamic><eid>B_X</eid><subtype>mf</subtype><text>mezzoforte</text></Dynamic>
<Chord><durationType>quarter</durationType><Note><pitch>60</pitch><tpc>14</tpc></Note>
<Lyrics><eid>B_Y</eid><syllabic>middle</syllabic><text>ri</text></Lyrics></Chord>
<Chord><durationType>half</durationType><Note><pitch>62</pitch><tpc>16</tpc></Note>
<Lyrics><eid>B_Z</eid><syllabic>end</syllabic><text>a</text></Lyrics></Chord>
<BarLine><eid>B_a</eid><subtype>double</subtype></BarLine>
</voice><voice>
<Dynamic><eid>B_b</eid><subtype>sfz</subtype><voiceAssignment>currentVoiceOnly</voiceAssignment></Dynamic>
<Chord><durationType>whole</durationType><Note><pitch>55</pitch><tpc>15</tpc></Note></Chord>
</voice></Measure>
<Measure><endRepeat>2</endRepeat><voice>
<Dynamic><eid>B_c</eid><subtype>other</subtype><text>quasi niente</text></Dynamic>
<Chord><eid>B_d</eid><durationType>whole</durationType><duration>1/2</duration><Note><pitch>64</pitch><tpc>18</tpc></Note>
<TremoloTwoChord><eid>B_e</eid><subtype>c16</subtype></TremoloTwoChord></Chord>
<Chord><eid>B_f</eid><durationType>whole</durationType><duration>1/2</duration><Note><eid>B_k</eid><pitch>67</pitch><tpc>15</tpc></Note></Chord>
<BarLine><subtype>end-repeat</subtype></BarLine>
</voice></Measure>
<Measure><voice><Chord><durationType>whole</durationType><Note><eid>B_l</eid><pitch>67</pitch><tpc>15</tpc>
<Glissando><eid>B_m</eid><startElement>B_k</startElement><endElement>B_l</endElement><track>0</track><diagonal>1</diagonal></Glissando>
</Note></Chord></voice></Measure></Staff>
<Staff id="2"><Measure><voice><StaffText><eid>B_h</eid><text>bass only</text></StaffText>
<Rest><durationType>measure</durationType><duration>1/1</duration></Rest></voice></Measure>
<Measure><voice><Rest><durationType>measure</durationType><duration>1/1</duration></Rest></voice></Measure>
<Measure><voice><Rest><durationType>measure</durationType><duration>1/1</duration></Rest></voice></Measure></Staff>
</Score></museScore>)";

} // namespace

TEST("HostApiTest/QueryReportsNullCoordinatesForElementsOffTheStaves") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    const auto elements_json = json_at(
        ok(api, "score_read",
           json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Part", "Rest"})}})}})),
        "elements");
    const auto elements = elements_json.elements();
    const auto of_type = [&](const char *type) {
        const auto found = loia::find_if(elements.begin(), elements.end(), [&](const Json &e) { return json_at(e, "type") == type; });
        return found == elements.end() ? Json(nullptr) : *found;
    };
    // A part sits in no measure and on no track.
    const auto part = of_type("Part");
    REQUIRE(!part.is_null(), "{}", music::dump_json(elements_json));
    CHECK(!part.contains("bar"));
    CHECK(json_at(part, "measure_number").is_null());
    CHECK(json_at(part, "staff").is_null());
    CHECK(json_at(part, "voice").is_null());
    const auto rest = of_type("Rest");
    REQUIRE(!rest.is_null(), "{}", music::dump_json(elements_json));
    CHECK(json_at(rest, "bar") == 1);
    CHECK(json_at(rest, "measure_number") == 1);
    CHECK(json_at(rest, "staff") == 1);
    CHECK(json_at(rest, "voice") == 1);
}

TEST("HostApiTest/NarrowReadSkipsLaterBarsAndClampsOnlyTheDefaultCount") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    // Engine text handling grows quadratically with one text's length, so the texts stay short.
    loia::String words;
    for (int i = 0; i < 1024; ++i) words += "\xe4\xb8\x80";
    Json ops = music::json_array({json_obj({{"op", "insert_measures"}, {"count", 48}})});
    for (int bar = 2; bar <= 49; ++bar) {
        music::json_push(ops, json_obj({{"op", "set_tempo"}, {"at", pos(bar)}, {"text", words}}));
    }
    // Not through ok(): it would echo the 147 KiB request into the test log.
    const auto edited = api.edit(json_obj({{"document", doc}, {"ops", ops}}));
    REQUIRE(json_at(edited, "ok") == true, "{}", music::dump_json(json_at(edited, "error")));

    const auto first = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 1}}));
    REQUIRE(json_at(first, "ok") == true, "{}", music::dump_json(json_at(first, "error")));
    REQUIRE(json_at(first, "measures").size() == 1u);
    CHECK(!music::json_sv(json_at(first, "summary")).contains("\xe4\xb8\x80"));
    const auto second = api.read(json_obj({{"document", doc}, {"format", "both"}, {"measure", 2}, {"count", 1}}));
    REQUIRE(json_at(second, "ok") == true, "{}", music::dump_json(json_at(second, "error")));
    CHECK(music::json_sv(json_at(second, "summary")).contains(words));

    // Only an omitted count stops at the last bar.
    const auto last = api.read(json_obj({{"document", doc}, {"format", "both"}, {"measure", 48}}));
    REQUIRE(json_at(last, "ok") == true, "{}", music::dump_json(json_at(last, "error")));
    REQUIRE(json_at(last, "measures").size() == 2u);
    CHECK(json_at(json_at(last, "measures")[1], "measure") == 49);
    const auto past = api.read(json_obj({{"document", doc}, {"format", "both"}, {"measure", 48}, {"count", 3}}));
    CHECK(json_at(json_at(past, "error"), "code") == "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(past, "error"), "message")).starts_with("count:"), "{}", music::dump_json(json_at(past, "error")));
    const auto beyond = api.read(json_obj({{"document", doc}, {"format", "both"}, {"measure", 50}}));
    CHECK(json_at(json_at(beyond, "error"), "code") == "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(beyond, "error"), "message")).starts_with("measure:"), "{}",
          music::dump_json(json_at(beyond, "error")));
}

TEST("HostApiTest/SparseMusicPageCrossesEngineWindowBoundary") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = json_at(ok(api, "score_create", json_obj({{"measures", 160}})), "document");
    const auto line = json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"subtype", "crescendo"}, {"start", pos(127)}, {"end", 130}});
    ok(api, "score_edit", edit_ops(doc, {line}));
    const auto page = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}}));
    REQUIRE(page["measures"].size() == 160u);
    REQUIRE(page["spanners"].size() == 1u);
    CHECK(page["spanners"][0]["type"].str_or() == "hairpin");
    CHECK(page["summary"].str_or().contains("Bar 160"));
    CHECK(!page.contains("next_measure"));
}

TEST("HostApiTest/ReadMusicPagesStopOnBarsAndConcatenateToTheWholeRead") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    loia::String words;
    for (int i = 0; i < 800; ++i) words += "\xe4\xb8\x80";
    Json ops = music::json_array({json_obj({{"op", "insert_measures"}, {"count", 23}})});
    for (int bar = 1; bar <= 24; ++bar) music::json_push(ops, json_obj({{"op", "set_tempo"}, {"at", pos(bar)}, {"text", words}}));
    REQUIRE(json_at(api.edit(json_obj({{"document", doc}, {"ops", ops}})), "ok") == true);

    // Each page ends on a bar boundary and names the bar the next one starts from.
    const auto body = [](loia::StrView text) { return text.substr(*text.find("Bar ")); };
    Json request = json_obj({{"document", doc}, {"format", "both"}, {"measure", 1}});
    loia::String text;
    Json measures = music::make_array();
    int pages = 0;
    for (;;) {
        const auto page = api.read(request);
        REQUIRE(json_at(page, "ok") == true, "{}", music::dump_json(json_at(page, "error")));
        ++pages;
        const auto summary = music::json_sv(json_at(page, "summary"));
        CHECK(summary.size() <= 32768u);
        CHECK(!summary.contains("[truncated]"));
        auto page_body = body(summary);
        if (page.contains("next_measure")) {
            CHECK(json_at(page, "truncated") == true);
            const auto trailer_pos = page_body.find("\ntruncated; next bar:");
            REQUIRE(trailer_pos.has_value(), "{}", page_body);
            page_body = page_body.substr(0, *trailer_pos);
        } else {
            CHECK(!page.contains("truncated"));
        }
        if (!text.empty()) text += "\n";
        text += page_body;
        for (const auto &bar : page["measures"].elements()) music::json_push(measures, bar);
        if (!page.contains("next_measure")) break;
        CHECK(json_at(page, "next_measure") == json_as<int>(json_at(measures.elements()[measures.size() - 1], "measure")) + 1);
        music::json_set(request, "measure", json_at(page, "next_measure"));
    }
    CHECK(pages > 1);
    REQUIRE(measures.size() == 24u);
    REQUIRE(api.with_document(music::json_sv(doc), {}, [&](engrave::Document &d) -> music::api::Result<void> {
        const auto window = d.read_music({.measure_count = 24});
        if (!window) return loia::Unexpected(music::api::api_error(window.error()));
        CHECK(text == body(engrave::print_window(*window).text));
        CHECK(measures == json_at(music::api::music_events(*window, false), "measures"));
        return {};
    }));

    music::json_set(request, "cursor", 2);
    CHECK(api.read(request)["error"]["code"].str_or() == "InvalidArgument");
    // The text summary is the default; events come with format events or both.
    const auto plain = api.read(json_obj({{"document", doc}, {"count", 1}}));
    CHECK((plain.contains("summary") && !plain.contains("measures")));
    const auto events = api.read(json_obj({{"document", doc}, {"count", 1}, {"format", "events"}}));
    CHECK((events["summary"].str_or().starts_with("bar 1 (") && events.contains("measures")));
    const auto result = music::make_tool_result(events);
    REQUIRE(result);
    CHECK((*result)["content"][0]["text"].str_or().size() < 80u);
    CHECK(!(*result)["structuredContent"].contains("summary"));
    CHECK((*result)["structuredContent"]["measures"].size() == 1u);
}

TEST("HostApiTest/HairpinSubtypesInToolReadback") {
    HostApiTest fx;
    auto &host = fx.session();
    const auto document = json_at(ok(host, "score_create", music::make_object()), "document");
    const auto written = host.edit(phrase_ops(document, music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4"}})})));
    REQUIRE(json_as<bool>(json_at(written, "ok")), "{}", music::dump_json(written));
    const Json range = json_obj({{"document", document}, {"format", "both"}, {"count", 1}, {"include_ids", true}});
    const auto source = host.read(range);
    const auto &events = json_at(json_at(json_at(source, "measures")[0], "voices")[0], "events");
    auto hairpin = [&](int start, int end, int kind) -> Json {
        return json_obj({{"op", "add_mark"},
                         {"type", "hairpin"},
                         {"start", json_at(events[start], "id")},
                         {"end", json_at(events[end], "id")},
                         {"subtype", kind == 0 ? "crescendo" : "diminuendo"}});
    };
    ok(host, "score_edit", json_obj({{"document", document}, {"ops", music::json_array({hairpin(0, 1, 0), hairpin(1, 2, 1)})}}));
    const auto window = host.read(range);
    REQUIRE(json_as<bool>(json_at(window, "ok")), "{}", music::dump_json(window));
    const auto &spanners = json_at(window, "spanners");
    REQUIRE(spanners.size() == 2u);
    CHECK(json_at(spanners[0], "type") == "hairpin");
    CHECK(json_at(spanners[0], "subtype") == "crescendo");
    CHECK(json_at(spanners[1], "type") == "hairpin");
    CHECK(json_at(spanners[1], "subtype") == "diminuendo");
    const auto summary = music::json_sv(json_at(window, "summary"));
    CHECK(summary.contains("HairPin(crescendo)#" + music::json_string(json_at(spanners[0], "id"))));
    CHECK(summary.contains("HairPin(diminuendo)#" + music::json_string(json_at(spanners[1], "id"))));
}

TEST("HostApiTest/ExpressiveReadbackAcrossMarkingFamilies") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = json_at(ok(api, "score_open", json_obj({{"data", b64(expressive_score)}, {"format", "mscx"}})), "document");
    const auto plain = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 3}}));
    const auto tagged = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 3}, {"include_ids", true}}));
    REQUIRE(json_at(plain, "ok") == true, "{}", music::dump_json(plain));
    REQUIRE(json_at(tagged, "ok") == true, "{}", music::dump_json(tagged));
    CHECK(json_at(json_at(tagged, "staves")[0], "clef") == "G");

    const auto bar = tagged["measures"][0];
    const auto second = tagged["measures"][1];
    const auto by = [](loia::JsonRef in, const char *key, const char *value) {
        const auto *found = find_marking(in, key, value);
        return found ? *found : Json(nullptr);
    };
    const auto mark = [&](loia::JsonRef in, const char *id) { return by(in, "id", id); };
    const auto voice_one = [](Json fields) {
        music::json_merge(fields, json_obj({{"scope", "voice"}, {"staff", 1}, {"voice", 1}}));
        return fields;
    };
    // Dynamics and expressions default to the whole instrument; their staff is the anchor.
    CHECK(mark(bar, "B_J") ==
          json_obj({{"offset", "0"}, {"scope", "instrument"}, {"staff", 1}, {"id", "B_J"}, {"type", "dynamic"}, {"value", "p"}}));
    CHECK(mark(bar, "B_X") == json_obj({{"offset", "1/4"},
                                        {"scope", "instrument"},
                                        {"staff", 1},
                                        {"id", "B_X"},
                                        {"type", "dynamic"},
                                        {"value", "mf"},
                                        {"custom_text", "mezzoforte"}}));
    CHECK(
        mark(bar, "B_b") ==
        json_obj({{"offset", "0"}, {"scope", "voice"}, {"staff", 1}, {"voice", 2}, {"id", "B_b"}, {"type", "dynamic"}, {"value", "sfz"}}));
    CHECK(mark(bar, "B_K") ==
          json_obj({{"offset", "0"}, {"scope", "staff"}, {"staff", 1}, {"id", "B_K"}, {"type", "fermata"}, {"symbol", "fermataAbove"}}));
    CHECK(mark(bar, "B_I") ==
          json_obj({{"offset", "0"}, {"scope", "staff"}, {"staff", 1}, {"id", "B_I"}, {"type", "harmony"}, {"text", "Cm7"}}));
    CHECK(mark(bar, "B_E") ==
          json_obj(
              {{"offset", "0"}, {"scope", "system"}, {"id", "B_E"}, {"type", "text"}, {"kind", "system_text"}, {"text", "With motion"}}));
    CHECK(mark(bar, "B_F") ==
          json_obj({{"offset", "0"}, {"scope", "system"}, {"id", "B_F"}, {"type", "text"}, {"kind", "rehearsal_mark"}, {"text", "A"}}));
    CHECK(mark(bar, "B_G") == json_obj({{"offset", "0"},
                                        {"scope", "staff"},
                                        {"staff", 1},
                                        {"id", "B_G"},
                                        {"type", "text"},
                                        {"kind", "staff_text"},
                                        {"text", "leggiero & clear"}}));
    CHECK(mark(bar, "B_H") == json_obj({{"offset", "0"},
                                        {"scope", "instrument"},
                                        {"staff", 1},
                                        {"id", "B_H"},
                                        {"type", "text"},
                                        {"kind", "expression"},
                                        {"text", "dolce"}}));
    CHECK(mark(bar, "B_h") == json_obj({{"offset", "0"},
                                        {"scope", "staff"},
                                        {"staff", 2},
                                        {"id", "B_h"},
                                        {"type", "text"},
                                        {"kind", "staff_text"},
                                        {"text", "bass only"}}));
    CHECK(mark(bar, "B_M") ==
          voice_one(json_obj(
              {{"offset", "0"},
               {"id", "B_M"},
               {"attachment", json_obj({{"event", "B_P"}, {"grace", json_obj({{"side", "before"}, {"ordinal", 1}, {"id", "B_L"}})}})},
               {"type", "articulation"},
               {"symbol", "articStaccatoAbove"}})));
    CHECK(mark(bar, "B_O") ==
          voice_one(json_obj(
              {{"offset", "0"},
               {"id", "B_O"},
               {"attachment", json_obj({{"event", "B_P"}, {"grace", json_obj({{"side", "before"}, {"ordinal", 2}, {"id", "B_N"}})}})},
               {"type", "ornament"},
               {"symbol", "ornamentTurn"}})));
    CHECK(mark(bar, "B_j") ==
          voice_one(json_obj(
              {{"offset", "0"},
               {"id", "B_j"},
               {"attachment", json_obj({{"event", "B_P"}, {"grace", json_obj({{"side", "after"}, {"ordinal", 1}, {"id", "B_i"}})}})},
               {"type", "articulation"},
               {"symbol", "articTenutoAbove"}})));
    CHECK(mark(bar, "B_R") == voice_one(json_obj({{"offset", "0"},
                                                  {"id", "B_R"},
                                                  {"attachment", json_obj({{"event", "B_P"}})},
                                                  {"type", "ornament"},
                                                  {"symbol", "ornamentMordent"}})));
    CHECK(mark(bar, "B_S") == voice_one(json_obj({{"offset", "0"},
                                                  {"id", "B_S"},
                                                  {"attachment", json_obj({{"event", "B_P"}})},
                                                  {"type", "lyric"},
                                                  {"verse", 1},
                                                  {"text", "glo"},
                                                  {"syllabic", "begin"},
                                                  {"melisma", "1/4"}})));
    CHECK(mark(bar, "B_T") == voice_one(json_obj({{"offset", "0"},
                                                  {"id", "B_T"},
                                                  {"attachment", json_obj({{"event", "B_P"}})},
                                                  {"type", "lyric"},
                                                  {"verse", 2},
                                                  {"text", "light"}})));
    CHECK(json_at(mark(bar, "B_Z"), "syllabic") == "end");
    CHECK(json_at(mark(bar, "B_Z"), "offset") == "1/2");
    CHECK(mark(bar, "B_U") ==
          voice_one(json_obj(
              {{"offset", "0"}, {"id", "B_U"}, {"attachment", json_obj({{"event", "B_P"}})}, {"type", "arpeggio"}, {"subtype", "up"}})));
    CHECK(mark(bar, "B_V") ==
          voice_one(json_obj(
              {{"offset", "0"}, {"id", "B_V"}, {"attachment", json_obj({{"event", "B_P"}})}, {"type", "tremolo"}, {"subtype", "r16"}})));
    // The opening header clef is reported in staves[].clef only; a later clef change remains a marking.
    CHECK(mark(bar, "B_A") == Json(nullptr));
    CHECK(by(bar, "clef", "G") == Json(nullptr));
    CHECK(mark(bar, "B_W") ==
          json_obj({{"offset", "1/4"}, {"scope", "staff"}, {"staff", 1}, {"id", "B_W"}, {"type", "clef"}, {"clef", "F"}}));
    CHECK(mark(bar, "B_a") ==
          json_obj({{"offset", "1/1"}, {"scope", "staff"}, {"staff", 1}, {"id", "B_a"}, {"type", "barline"}, {"subtype", "double"}}));
    const auto bar_markings = bar["markings"].elements();
    CHECK(loia::count_if(bar_markings.begin(), bar_markings.end(), [](const Json &m) { return json_at(m, "type") == "barline"; }) == 1u);
    CHECK(
        mark(second, "B_c") ==
        json_obj({{"offset", "0"}, {"scope", "instrument"}, {"staff", 1}, {"id", "B_c"}, {"type", "dynamic"}, {"value", "quasi niente"}}));
    CHECK(
        mark(second, "B_e") ==
        voice_one(json_obj(
            {{"offset", "0"},
             {"id", "B_e"},
             {"attachment", json_obj({{"event", "B_d"}})},
             {"type", "tremolo"},
             {"subtype", "c16"},
             {"two_chord", true},
             {"end",
              json_obj({{"bar", 2}, {"measure", 2}, {"offset", "1/2"}, {"staff", 1}, {"voice", 1}, {"measure_id", json_at(second, "id")}})},
             {"end_event", "B_f"}})));
    const auto signatures = bar["signature_changes"].elements();

    // A tempo belongs to the whole system, so it has no staff.
    struct ExpectedSig {
        const char *type;
        const char *id;
        Json staff;
    };

    const ExpectedSig expected_signatures[] = {{"TimeSig", "B_B", Json(1)}, {"KeySig", "B_C", Json(1)}, {"Tempo", "B_D", Json(nullptr)}};
    const auto outline_resp = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));
    const auto outline = outline_resp["outline"]["signatures"].elements();
    for (const auto &[type, id, staff] : expected_signatures) {
        const auto found = loia::find_if(signatures.begin(), signatures.end(), [&](const Json &s) { return json_at(s, "type") == type; });
        REQUIRE(found != signatures.end(), "{}", type);
        CHECK(json_at(*found, "id") == id, "{}", type);
        CHECK(json_at(*found, "staff") == staff, "{}", type);
        const auto listed =
            loia::find_if(outline.begin(), outline.end(), [&](const Json &s) { return s.contains("id") && json_at(s, "id") == id; });
        REQUIRE(listed != outline.end(), "{}", id);
        CHECK(json_at(*listed, "staff") == staff, "{}", id);
    }

    const auto plain_bar = plain["measures"][0];
    CHECK(by(plain_bar, "symbol", "articAccentAbove") ==
          voice_one(json_obj({{"offset", "0"}, {"type", "articulation"}, {"symbol", "articAccentAbove"}})));
    CHECK(by(plain_bar, "symbol", "articStaccatoAbove") ==
          voice_one(json_obj({{"offset", "0"},
                              {"attachment", json_obj({{"grace", json_obj({{"side", "before"}, {"ordinal", 1}})}})},
                              {"type", "articulation"},
                              {"symbol", "articStaccatoAbove"}})));
    for (const auto &m : plain["measures"].elements()) {
        if (!m.contains("markings")) continue;
        for (const auto &row : m["markings"].elements()) CHECK(!row.contains("id"), "{}", music::dump_json(row));
        for (const auto &s : m["signature_changes"].elements()) CHECK(!s.contains("id"), "{}", music::dump_json(s));
    }
    CHECK(!json_at(plain, "measures")[2].contains("markings"));

    const auto text = music::json_sv(json_at(plain, "summary"));
    CHECK(text.starts_with("Staff 1 Upper clef=G time=4/4 key=-2\n"), "{}", text);
    static constexpr const char *plain_parts[] = {"time(s1)=4/4@0",
                                                  "key(s1)=-2@0",
                                                  "tempo=\"Andante\" 120bpm@0\n  marks: ",
                                                  "@0 system_text \"With motion\"",
                                                  "@0 rehearsal_mark \"A\"",
                                                  "inst(s1) @0 p \xc2\xb7 ",
                                                  "inst(s1) @0 expression \"dolce\"",
                                                  "s1 @0 harmony \"Cm7\"",
                                                  "s1 @0 fermata(fermataAbove)",
                                                  "s1 @0 staff_text \"leggiero & clear\"",
                                                  "s1v1 @0 grace(before:1) artic(articStaccatoAbove)",
                                                  "s1v1 @0 grace(before:2) ornament(ornamentTurn)",
                                                  "s1v1 @0 grace(after:1) artic(articTenutoAbove)",
                                                  "s1v1 @0 ornament(ornamentMordent)",
                                                  "s1v1 @0 lyric[1] \"glo\" begin melisma=1/4",
                                                  "s1v1 @0 lyric[2] \"light\"",
                                                  "s1v1 @0 arpeggio(up)",
                                                  "s1v1 @0 tremolo(r16)",
                                                  "s1v2 @0 sfz",
                                                  "inst(s1) @1/4 mf \"mezzoforte\"",
                                                  "s1 @1/4 clef(F)",
                                                  "s1v1 @1/4 lyric[1] \"ri\" middle",
                                                  "s1 @1/1 barline(double)",
                                                  "s2 @0 staff_text \"bass only\"",
                                                  "Bar 2 len=1/1 :|\n  marks: ",
                                                  "inst(s1) @0 dynamic \"quasi niente\"",
                                                  "s1v1 @0 tremolo(c16)-2@1/2(s1v1)"};
    for (const auto *part : plain_parts) {
        CHECK(text.contains(part), "{}\n{}", part, text);
    }
    CHECK(!text.contains("clef(G)"), "{}", text);
    CHECK(!text.contains("#B_"), "{}", text);
    const auto bar3 = text.find("Bar 3");
    REQUIRE(bar3.has_value(), "{}", text);
    CHECK(!text.find("marks:", *bar3).has_value(), "{}", text);

    const auto ids = music::json_sv(json_at(tagged, "summary"));
    static constexpr const char *id_parts[] = {"time(s1)=4/4@0#B_B",
                                               "key(s1)=-2@0#B_C",
                                               "tempo=\"Andante\" 120bpm@0#B_D",
                                               "inst(s1) @0 p#B_J",
                                               "s1v1 @0 grace(before:1) artic(articStaccatoAbove)#B_M",
                                               "lyric[1] \"glo\" begin melisma=1/4#B_S",
                                               "s1v1 @0 tremolo(c16)-2@1/2(s1v1)#B_e",
                                               "s1 @1/1 barline(double)#B_a"};
    for (const auto *part : id_parts) {
        CHECK(ids.contains(part), "{}\n{}", part, ids);
    }

    const auto line = [](const char *type, Json fields) {
        music::json_merge(fields, json_obj({{"op", "add_mark"}, {"type", type}, {"start", pos(1, "1/4")}, {"end", pos(3)}}));
        return fields;
    };
    ok(api, "score_edit",
       edit_ops(doc,
                {line("slur", json_obj({{"direction", "down"}})), line("hairpin", json_obj({{"subtype", "crescendo"}, {"niente", true}})),
                 line("ottava", json_obj({{"subtype", "15ma"}})), line("trill", json_obj({{"subtype", "prallprall"}})),
                 line("pedal", json_obj({{"begin_text", "Ped."},
                                         {"continue_text", "hold"},
                                         {"end_text", "release"},
                                         {"begin_hook", "hook_90"},
                                         {"end_hook", "hook_45"}})),
                 line("text_line", json_obj({{"begin_text", "sul pont."},
                                             {"continue_text", "(sul pont.)"},
                                             {"end_text", "ord."},
                                             {"begin_hook", "hook_45"},
                                             {"end_hook", "hook_90"}})),
                 json_obj({{"op", "set_property"}, {"target", "B_m"}, {"property", "GLISS_TYPE"}, {"value", "1"}}),
                 json_obj({{"op", "set_property"}, {"target", "B_m"}, {"property", "GLISS_TEXT"}, {"value", "glide"}})}));
    const auto crossing = api.read(json_obj({{"document", doc}, {"format", "both"}, {"measure", 2}, {"count", 2}}));
    REQUIRE(json_at(crossing, "ok") == true, "{}", music::dump_json(crossing));
    const auto lines = crossing["spanners"].elements();
    REQUIRE(lines.size() == 7u, "{}", music::dump_json(json_at(crossing, "spanners")));
    const auto span = [&](const char *type) {
        const auto found = loia::find_if(lines.begin(), lines.end(), [&](const Json &s) { return json_at(s, "type") == type; });
        return found == lines.end() ? Json(nullptr) : *found;
    };
    const Json from = json_obj({{"bar", 1}, {"measure", 1}, {"offset", "1/4"}, {"staff", 1}, {"voice", 1}});
    const Json to = json_obj({{"bar", 3}, {"measure", 3}, {"offset", "0"}, {"staff", 1}, {"voice", 1}});
    CHECK(span("slur") == json_obj({{"type", "slur"}, {"start", from}, {"end", to}, {"direction", "down"}}));
    CHECK(span("hairpin") == json_obj({{"type", "hairpin"}, {"subtype", "crescendo"}, {"start", from}, {"end", to}, {"niente", true}}));
    CHECK(span("ottava") == json_obj({{"type", "ottava"}, {"subtype", "15ma"}, {"start", from}, {"end", to}}));
    CHECK(span("trill") == json_obj({{"type", "trill"}, {"subtype", "prallprall"}, {"start", from}, {"end", to}}));
    CHECK(span("pedal") == json_obj({{"type", "pedal"},
                                     {"start", from},
                                     {"end", to},
                                     {"begin_text", "Ped."},
                                     {"continue_text", "hold"},
                                     {"end_text", "release"},
                                     {"begin_hook", "hook_90"},
                                     {"end_hook", "hook_45"}}));
    CHECK(span("text_line") == json_obj({{"type", "text_line"},
                                         {"start", from},
                                         {"end", to},
                                         {"begin_text", "sul pont."},
                                         {"continue_text", "(sul pont.)"},
                                         {"end_text", "ord."},
                                         {"begin_hook", "hook_45"},
                                         {"end_hook", "hook_90"}}));
    CHECK(span("glissando") == json_obj({{"type", "glissando"},
                                         {"subtype", "wavy"},
                                         {"start", json_obj({{"bar", 2}, {"measure", 2}, {"offset", "1/2"}, {"staff", 1}, {"voice", 1}})},
                                         {"end", to},
                                         {"text", "glide"}}));
    const auto spans = music::json_sv(json_at(crossing, "summary"));
    static constexpr const char *span_parts[] = {" \xe2\x86\x90Slur 1@1/4(s1v1)-3@0(s1v1) down",
                                                 " \xe2\x86\x90HairPin(crescendo) 1@1/4(s1v1)-3@0(s1v1) niente",
                                                 " \xe2\x86\x90Ottava(15ma) 1@1/4(s1v1)-3@0(s1v1)",
                                                 " \xe2\x86\x90Pedal 1@1/4(s1v1)-3@0(s1v1) begin_text=\"Ped.\" continue_text=\"hold\" "
                                                 "end_text=\"release\" begin_hook=hook_90 end_hook=hook_45",
                                                 " Glissando(wavy) 2@1/2(s1v1)-3@0(s1v1) text=\"glide\""};
    for (const auto *part : span_parts) {
        CHECK(spans.contains(part), "{}\n{}", part, spans);
    }
    const auto tagged_spans =
        api.read(json_obj({{"document", doc}, {"format", "both"}, {"measure", 2}, {"count", 2}, {"include_ids", true}}));
    const auto tagged_spanners = tagged_spans["spanners"].elements();
    const auto slur_id =
        loia::find_if(tagged_spanners.begin(), tagged_spanners.end(), [](const Json &s) { return json_at(s, "type") == "slur"; });
    REQUIRE(slur_id != tagged_spanners.end());
    CHECK(music::json_sv(json_at(tagged_spans, "summary"))
              .contains("\xe2\x86\x90Slur#" + music::json_string(json_at(*slur_id, "id")) + " 1@1/4"));
}

namespace {

Json at_onset(int measure, const char *offset = nullptr) {
    Json out = json_obj({{"measure", measure}});
    if (offset) music::json_set(out, "offset", offset);
    return out;
}

Json plus(Json object, const char *key, Json value) {
    music::json_set(object, key, loia::move(value));
    return object;
}

// One property of the element a selector or EID names, or null when the target names nothing.
Json property_of(music::api::HostApi &api, const Json &doc, const Json &target, const char *name) {
    const auto read = call(api, "score_read",
                           json_obj({{"document", doc}, {"mode", "properties"}, {"target", target}, {"props", music::json_array({name})}}));
    if (json_at(read, "ok") != true) return Json(nullptr);
    return json_at(json_at(read, "properties")[0], "value");
}

// The index-th selector of a type must name the index-th marking the window lists at that onset: `listed` holds the
// listing's markings in order, and each is read back through its EID and through its 1-based index.
void expect_listing_order(music::api::HostApi &api, const Json &doc, const Json &onset, const char *type, const char *property,
                          loia::Span<const Json> listed) {
    for (loia::usize i = 0; i < listed.size(); ++i) {
        const auto by_id = property_of(api, doc, json_at(listed[i], "id"), property);
        const auto by_index = property_of(api, doc, plus(plus(onset, "type", type), "index", static_cast<int>(i) + 1), property);
        CHECK(!by_id.is_null(), "{} {}", type, i);
        CHECK(by_index == by_id, "{} {}: {} != {}", type, i, music::dump_json(by_index), music::dump_json(by_id));
    }
    const auto past = call(api, "score_read",
                           json_obj({{"document", doc},
                                     {"mode", "properties"},
                                     {"target", plus(plus(onset, "type", type), "index", static_cast<int>(listed.size()) + 1)}}));
    CHECK(json_at(past, "ok") == false, "{} lists {} but index {} resolves", type, listed.size(), listed.size() + 1);
}

template <class Keep>
loia::Vec<Json> listed_marks(loia::JsonRef bar, Keep &&keep) {
    loia::Vec<Json> out;
    if (!bar.contains("markings")) return out;
    for (const auto &mark : bar["markings"].elements()) {
        if (keep(mark)) out.push_back(mark);
    }
    return out;
}

bool is_mark(const Json &mark, loia::StrView type, loia::StrView offset) {
    return json_at(mark, "type") == type && json_at(mark, "offset") == offset;
}

} // namespace

TEST("HostApiTest/SelectorIndexFollowsTheReadMusicListing") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    ok(api, "score_edit",
       phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4 | G4:w"}}),
                                          json_obj({{"measure", 1}, {"voice", 2}, {"content", "E3:h G3:h"}})})));
    const Json a = at_onset(1), b = at_onset(1, "1/4"), c = at_onset(1, "1/2");
    // A mark by kind, or the articulation, ornament or text kind its vocabulary token names.
    const auto add = [](const char *type, const Json &anchor) {
        const loia::StrView token = type;
        Json out = json_obj({{"op", "add_mark"}, {"type", type}, {"at", anchor}});
        if (token == "staccato" || token == "accent" || token == "mordent") {
            music::json_set(out, "type", token == "mordent" ? "ornament" : "articulation");
            music::json_set(out, "symbol", token);
        } else if (token == "staff_text") {
            music::json_set(out, "type", "text");
            music::json_set(out, "kind", token);
        }
        return out;
    };
    // Entered against the order a window lists them in: verse 2 before verse 1, and texts out of alphabet order.
    ok(api, "score_edit",
       edit_ops(doc, {add("staccato", a), add("mordent", a), add("accent", a),
                      json_obj({{"op", "add_lyrics"}, {"at", a}, {"text", "two"}, {"verse", 2}}),
                      json_obj({{"op", "add_lyrics"}, {"at", a}, {"text", "one"}, {"verse", 1}}),
                      plus(add("staff_text", a), "text", "zeta"), plus(add("staff_text", a), "text", "alpha"), add("mordent", b),
                      add("accent", b), plus(add("staff_text", pos(1, "1/2", 1, 2)), "text", "low")}));
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}, {"include_ids", true}}));
    const auto bar = json_at(window, "measures")[0];

    const auto articulations = listed_marks(bar, [&](const Json &m) { return is_mark(m, "articulation", "0"); });
    const auto ornaments = listed_marks(bar, [&](const Json &m) { return is_mark(m, "ornament", "0"); });
    const auto lyrics = listed_marks(bar, [](const Json &m) { return is_mark(m, "lyric", "0"); });
    const auto texts = listed_marks(bar, [](const Json &m) { return is_mark(m, "text", "0"); });
    REQUIRE((articulations.size() == 2u && ornaments.size() == 1u && lyrics.size() == 2u && texts.size() == 2u), "{}",
            music::dump_json(window));
    CHECK(json_at(lyrics[0], "verse") == 1);
    CHECK(json_at(lyrics[1], "verse") == 2);
    expect_listing_order(api, doc, a, "articulation", "symbol", articulations);
    expect_listing_order(api, doc, a, "ornament", "symbol", ornaments);
    expect_listing_order(api, doc, a, "lyric", "text", lyrics);
    expect_listing_order(api, doc, a, "staff_text", "text", texts);
    CHECK(property_of(api, doc, plus(plus(a, "type", "lyric"), "index", 1), "text") == "one");
    CHECK(property_of(api, doc, plus(plus(a, "type", "lyric"), "index", 2), "text") == "two");

    // An articulation and an ornament on one chord are separate types, so neither needs an index.
    CHECK(property_of(api, doc, plus(b, "type", "articulation"), "symbol") == "articAccentAbove");
    CHECK(property_of(api, doc, plus(b, "type", "ornament"), "symbol") == "ornamentMordent");
    const auto ambiguous = error(
        api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove"}, {"target", plus(a, "type", "articulation")}})}), "EditRejected");
    CHECK(music::json_sv(json_at(json_at(ambiguous, "error"), "message")).contains("2 matching 'articulation' elements"), "{}",
          music::dump_json(ambiguous));
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove"}, {"target", plus(b, "type", "articulation")}})}));
    CHECK(property_of(api, doc, plus(b, "type", "articulation"), "symbol").is_null());
    CHECK(property_of(api, doc, plus(b, "type", "ornament"), "symbol") == "ornamentMordent");

    // A staff marking is found from any voice of its staff unless the selector names a voice.
    CHECK(property_of(api, doc, plus(c, "type", "staff_text"), "text") == "low");
    CHECK(property_of(api, doc, plus(plus(c, "type", "staff_text"), "voice", 2), "text") == "low");
    CHECK(property_of(api, doc, plus(plus(c, "type", "staff_text"), "voice", 1), "text").is_null());
}

TEST("HostApiTest/LowerStaffTextExcludesSystemMarks") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = json_at(ok(api, "score_create", json_obj({{"template_id", "Grand_Staff"}})), "document");
    const auto lower = plus(at_onset(1, "0"), "staff", 2);
    ok(api, "score_edit",
       edit_ops(
           doc,
           {json_obj({{"op", "add_mark"}, {"type", "text"}, {"kind", "rehearsal_mark"}, {"at", pos(1)}, {"text", "H"}}),
            json_obj(
                {{"op", "add_mark"}, {"type", "text"}, {"kind", "expression"}, {"scope", "staff"}, {"at", lower}, {"text", "con ped."}})}));
    const auto text = plus(lower, "type", "text");
    CHECK(property_of(api, doc, text, "text") == "con ped.");
    CHECK(property_of(api, doc, plus(plus(text, "voice", 1), "index", 1), "text") == "con ped.");
    CHECK(property_of(api, doc, plus(text, "index", 2), "text").is_null());
    CHECK(property_of(api, doc, plus(at_onset(1, "0"), "type", "text"), "text") == "H");
    CHECK(property_of(api, doc, plus(text, "staff", 1), "text") == "H");
}

TEST("HostApiTest/LyricSyllablesReadBackThroughMusicAndProperties") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 1);
    ok(api, "score_edit", phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4"}})})));
    constexpr const char *offsets[] = {"0", "1/4", "1/2", "3/4"};
    constexpr const char *names[] = {"begin", "middle", "end", "single"};
    constexpr int values[] = {1, 3, 2, 0};
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_lyrics"}, {"at", pos(1)}, {"text", "begin-middle-end single"}, {"verse", 1}})}));
    for (int i = 0; i < 4; ++i) {
        CHECK(property_of(api, doc, plus(at_onset(1, offsets[i]), "type", "lyric"), "syllabic") == names[i]);
    }
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_lyrics"}, {"at", pos(1)}, {"text", "begin-middle-end single"}, {"verse", 2}})}));
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}, {"include_ids", true}}));
    const auto bar = json_at(window, "measures")[0];
    for (int i = 0; i < 4; ++i) {
        const auto marks = listed_marks(bar, [&](const Json &m) { return is_mark(m, "lyric", offsets[i]); });
        REQUIRE(marks.size() == 2u);
        for (const auto &mark : marks) {
            if (values[i] == 0) {
                CHECK(!mark.contains("syllabic"));
            } else {
                CHECK(json_at(mark, "syllabic") == names[i]);
            }
            CHECK(property_of(api, doc, json_at(mark, "id"), "syllabic") == names[i]);
        }
    }
}

TEST("HostApiTest/SelectorsMatchMarkingsByScopeAcrossStavesAndVoices") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = json_at(ok(api, "score_open", json_obj({{"data", b64(expressive_score)}, {"format", "mscx"}})), "document");
    const Json first = at_onset(1), lower = plus(at_onset(1), "staff", 2);

    // System markings are reachable from every staff and voice.
    CHECK(property_of(api, doc, plus(lower, "type", "rehearsal_mark"), "text") == property_of(api, doc, Json("B_F"), "text"));
    CHECK(property_of(api, doc, plus(plus(lower, "voice", 3), "type", "rehearsal_mark"), "text") ==
          property_of(api, doc, Json("B_F"), "text"));
    CHECK(property_of(api, doc, plus(lower, "type", "system_text"), "text") == property_of(api, doc, Json("B_E"), "text"));
    CHECK(property_of(api, doc, plus(lower, "type", "tempo"), "text") == property_of(api, doc, Json("B_D"), "text"));
    CHECK(!property_of(api, doc, Json("B_F"), "text").is_null());

    // Staff markings belong to their staff, and an explicit voice narrows them to that voice.
    CHECK(property_of(api, doc, plus(first, "type", "staff_text"), "text") == property_of(api, doc, Json("B_G"), "text"));
    CHECK(property_of(api, doc, plus(lower, "type", "staff_text"), "text") == property_of(api, doc, Json("B_h"), "text"));
    CHECK(property_of(api, doc, plus(plus(first, "voice", 1), "type", "staff_text"), "text") == property_of(api, doc, Json("B_G"), "text"));
    static constexpr const char *voice_one_marks[] = {"staff_text", "fermata", "expression", "harmony"};
    for (const auto *type : voice_one_marks) {
        CHECK(!property_of(api, doc, plus(first, "type", type), "visible").is_null(), "{}", type);
        CHECK(property_of(api, doc, plus(plus(first, "voice", 4), "type", type), "visible").is_null(), "{}", type);
    }
    // Bar 1 holds an instrument dynamic on voice 1 and a voice-only one on voice 2.
    const auto dynamic = [&](Json selector) {
        return property_of(api, doc, plus(loia::move(selector), "type", "dynamic"), "DYNAMIC_TYPE");
    };
    CHECK(dynamic(first).is_null());
    CHECK(dynamic(plus(first, "voice", 1)) == "p");
    CHECK(dynamic(plus(first, "voice", 2)) == "sfz");

    // Every family lists in the order its index counts, grace attachments after the principal chord's own.
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 1}, {"include_ids", true}}));
    const auto bar = json_at(window, "measures")[0];
    const auto upper = [](const Json &mark) { return !mark.contains("staff") || json_at(mark, "staff") == 1; };
    const auto articulations = listed_marks(bar, [&](const Json &m) { return is_mark(m, "articulation", "0"); });
    const auto ornaments = listed_marks(bar, [&](const Json &m) { return is_mark(m, "ornament", "0"); });
    const auto lyrics = listed_marks(bar, [](const Json &m) { return is_mark(m, "lyric", "0"); });
    const auto texts = listed_marks(bar, [&](const Json &m) { return is_mark(m, "text", "0") && upper(m); });
    const auto dynamics = listed_marks(bar, [&](const Json &m) { return is_mark(m, "dynamic", "0"); });
    CHECK(articulations.size() == 3u);
    CHECK(ornaments.size() == 2u);
    CHECK(lyrics.size() == 2u);
    CHECK(texts.size() == 4u);
    CHECK(dynamics.size() == 2u);
    expect_listing_order(api, doc, first, "articulation", "symbol", articulations);
    expect_listing_order(api, doc, first, "ornament", "symbol", ornaments);
    expect_listing_order(api, doc, first, "lyric", "text", lyrics);
    expect_listing_order(api, doc, first, "text", "text", texts);
    expect_listing_order(api, doc, first, "dynamic", "DYNAMIC_TYPE", dynamics);
}

TEST("HostApiTest/InstrumentDynamicReachesTheOtherPianoStaff") {
    HostApiTest fx;
    auto &api = fx.session();
    constexpr loia::StrView grand = R"(<museScore version="5.00"><Score><Division>480</Division>
<Part id="1"><Staff/><Staff/><trackName>Piano</trackName><Instrument id="piano"><longName>Piano</longName></Instrument></Part>
<Staff id="1"><Measure><voice><Dynamic><eid>P_A</eid><subtype>mp</subtype></Dynamic>
<Chord><durationType>whole</durationType><Note><pitch>72</pitch><tpc>14</tpc></Note></Chord></voice></Measure></Staff>
<Staff id="2"><Measure><voice><Rest><durationType>measure</durationType><duration>1/1</duration></Rest></voice></Measure></Staff>
</Score></museScore>)";
    const auto doc = json_at(ok(api, "score_open", json_obj({{"data", b64(grand)}, {"format", "mscx"}})), "document");
    const Json expected =
        json_obj({{"offset", "0"}, {"scope", "instrument"}, {"staff", 1}, {"id", "P_A"}, {"type", "dynamic"}, {"value", "mp"}});
    const Json staff_filters[] = {music::json_array({2}), music::json_array({1, 2})};
    for (const auto &staves : staff_filters) {
        INFO("{}", music::dump_json(staves));
        const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"staves", staves}, {"include_ids", true}}));
        REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
        const auto bar = window["measures"][0];
        REQUIRE(bar.contains("markings"), "{}", music::dump_json(window));
        CHECK(bar["markings"].size() == 1u, "{}", music::dump_json(json_at(bar, "markings")));
        CHECK(bar["markings"].elements()[0] == expected);
        const auto summary = music::json_sv(json_at(window, "summary"));
        CHECK(summary.contains("  marks: inst(s1) @0 mp#P_A"), "{}", summary);
    }
}

TEST("HostApiTest/PositionalMarkingsEditAndReopenThroughReturnedIds") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    const auto phrase = api.edit(phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4 | G4:w"}})})));
    REQUIRE(json_at(phrase, "ok") == true, "{}", music::dump_json(phrase));
    const auto add = [](const Json &anchor, const char *type, const char *name, const char *value) {
        return json_obj({{"op", "add_mark"}, {"at", anchor}, {"type", type}, {name, value}});
    };
    ok(api, "score_edit",
       edit_ops(doc, {add(pos(1), "dynamic", "value", "p"), add(pos(1, "1/4"), "articulation", "symbol", "articStaccatoAbove"),
                      add(pos(1, "1/2"), "harmony", "text", "Am"), add(pos(2), "dynamic", "value", "f"),
                      add(pos(2), "fermata", "symbol", "fermataAbove"),
                      json_obj({{"op", "add_mark"}, {"type", "slur"}, {"start", pos(1)}, {"end", pos(1, "3/4")}}),
                      json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"start", pos(1, "1/4")}, {"end", pos(2)}}),
                      json_obj({{"op", "add_lyrics"}, {"at", pos(1, "3/4")}, {"text", "la"}})}));

    const auto window = api.read(json_obj({{"document", doc}, {"format", "both"}, {"count", 2}, {"include_ids", true}}));
    REQUIRE(json_at(window, "ok") == true, "{}", music::dump_json(window));
    const auto &bars = json_at(window, "measures");
    const auto *piano = find_marking(bars[0], "value", "p");
    const auto *staccato = find_marking(bars[0], "symbol", "articStaccatoAbove");
    const auto *harmony = find_marking(bars[0], "text", "Am");
    const auto *lyric = find_marking(bars[0], "text", "la");
    const auto *forte = find_marking(bars[1], "value", "f");
    const auto *fermata = find_marking(bars[1], "symbol", "fermataAbove");
    const Json *const found_markings[] = {piano, staccato, harmony, lyric, forte, fermata};
    for (const auto *found : found_markings) {
        REQUIRE(found != nullptr, "{}", music::dump_json(window));
        REQUIRE(found->contains("id"), "{}", music::dump_json(*found));
    }
    CHECK(json_at(*piano, "offset") == "0");
    CHECK(json_at(*staccato, "offset") == "1/4");
    CHECK(json_at(json_at(*staccato, "attachment"), "event") == json_at(json_at(json_at(bars[0], "voices")[0], "events")[1], "id"));
    CHECK(json_at(*harmony, "offset") == "1/2");
    CHECK(json_at(*lyric, "type") == "lyric");
    CHECK(json_at(*lyric, "verse") == 1);
    CHECK(json_at(*lyric, "offset") == "3/4");
    CHECK(json_at(*fermata, "offset") == "0");
    const auto id_of = [](const Json *found) { return music::json_string(json_at(*found, "id")); };
    const auto piano_id = id_of(piano), fermata_id = id_of(fermata);
    const loia::Array survivors = {loia::Pair{id_of(staccato), "articStaccatoAbove"}, loia::Pair{id_of(harmony), "Am"},
                                   loia::Pair{id_of(lyric), "la"}, loia::Pair{id_of(forte), "f"}};

    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_property"}, {"target", idref(piano_id)}, {"property", "DYNAMIC_TYPE"}, {"value", "mp"}})}));
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove"}, {"target", idref(fermata_id)}})}));
    const loia::Pair<engrave::Format, const char *> format_cases[] = {{engrave::Format::MSCX, "mscx"}, {engrave::Format::MSCZ, "mscz"}};
    for (const auto &[format, name] : format_cases) {
        INFO("{}", name);
        loia::String bytes;
        const auto saved = api.with_document(music::json_sv(doc), {}, [&](engrave::Document &d) -> music::api::Result<void> {
            auto exported = d.export_score({.format = format});
            if (!exported) return loia::Unexpected(music::api::api_error(exported.error()));
            bytes.assign(reinterpret_cast<const char *>(exported->data()), exported->size());
            return {};
        });
        REQUIRE(saved, "{}", saved.error().message.c_str());
        const auto reopened = json_at(ok(api, "score_open", json_obj({{"data", b64(bytes)}, {"format", name}})), "document");
        const auto after = api.read(json_obj({{"document", reopened}, {"format", "both"}, {"count", 2}, {"include_ids", true}}));
        REQUIRE(json_at(after, "ok") == true, "{}", music::dump_json(after));
        const auto &restored = json_at(after, "measures");
        const auto *edited = find_marking(restored[0], "id", piano_id);
        REQUIRE(edited != nullptr, "{}", music::dump_json(after));
        CHECK(json_at(*edited, "value") == "mp");
        for (const auto &b : restored.elements()) {
            CHECK(find_marking(b, "id", fermata_id) == nullptr);
            CHECK(find_marking(b, "symbol", "fermataAbove") == nullptr);
        }
        for (const auto &[id, value] : survivors) {
            const auto *kept = find_marking(restored[0], "id", id);
            if (!kept) kept = find_marking(restored[1], "id", id);
            REQUIRE(kept != nullptr, "{}", id.c_str());
            const auto field = kept->contains("symbol") ? "symbol" : kept->contains("value") ? "value" : "text";
            CHECK(json_at(*kept, field) == value, "{}", id.c_str());
        }
        const auto lines = after["spanners"].elements();
        CHECK(loia::count_if(lines.begin(), lines.end(), [](const Json &s) { return json_at(s, "type") == "slur"; }) == 1u);
        CHECK(loia::count_if(lines.begin(), lines.end(), [](const Json &s) { return json_at(s, "type") == "hairpin"; }) == 1u);
        ok(api, "score_close", json_obj({{"document", reopened}}));
    }
}

TEST("HostApiTest/ScoreQueryBarOffsetsWindowEveryMeasure") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto doc = short_score(api, 2);
    ok(api, "score_edit",
       edit_ops(doc, {enter_at(pos(1), 60), enter_at(pos(1, "1/4"), 62), enter_at(pos(1, "1/2"), 64), enter_at(pos(2), 65),
                      enter_at(pos(2, "1/4"), 67)}));
    const auto chords = [&](Json filter) {
        music::json_set(filter, "types", music::json_array({"Chord"}));
        return ok(api, "score_read", json_obj({{"document", doc}, {"mode", "elements"}, {"query", loia::move(filter)}}));
    };

    struct Onset {
        int measure;
        const char *offset;
        const char *tick;
    };

    const auto expect = [&]<loia::usize N>(const Json &result, const Onset(&onsets)[N]) {
        const auto found = result["elements"].elements();
        REQUIRE(found.size() == N, "{}", music::dump_json(result));
        for (loia::usize i = 0; i < N; ++i) {
            CHECK(json_at(found[i], "measure_number") == onsets[i].measure, "{}", music::dump_json(found[i]));
            CHECK(json_at(found[i], "offset") == onsets[i].offset, "{}", music::dump_json(found[i]));
            CHECK(json_at(found[i], "tick") == onsets[i].tick, "{}", music::dump_json(found[i]));
        }
    };

    // Every element reports its bar-local offset beside the score-wide tick.
    const Onset all[] = {{1, "0", "0"}, {1, "1/4", "1/4"}, {1, "1/2", "1/2"}, {2, "0", "1/1"}, {2, "1/4", "5/4"}};
    expect(chords(music::make_object()), all);
    // The half-open offset window repeats in each bar, alone or inside a bar range.
    const Onset second_beats[] = {{1, "1/4", "1/4"}, {2, "1/4", "5/4"}};
    expect(chords(json_obj({{"from_offset", "1/4"}, {"to_offset", "1/2"}})), second_beats);
    const Onset late[] = {{1, "1/2", "1/2"}};
    expect(chords(json_obj({{"from_offset", "1/2"}})), late);
    const Onset downbeats[] = {{1, "0", "0"}, {2, "0", "1/1"}};
    expect(chords(json_obj({{"to_offset", "1/4"}})), downbeats);
    const Onset one_bar[] = {{2, "1/4", "5/4"}};
    expect(chords(json_obj({{"measure", 2}, {"count", 1}, {"from_offset", "1/4"}})), one_bar);
    const auto bars =
        ok(api, "score_read",
           json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Measure"})}})}}));
    REQUIRE(json_at(bars, "elements").size() == 2u);
    for (const auto &bar : bars["elements"].elements()) CHECK(json_at(bar, "offset") == "0");

    const loia::Pair<Json, loia::StrView> refused[] = {
        {json_obj({{"from_offset", "0"}, {"to_tick", "1/1"}}), "query.to_tick: unknown field"},
        {json_obj({{"to_offset", "1/4"}, {"from_tick", "0"}}), "query.from_tick: unknown field"},
        {json_obj({{"from_measure", 1}}), "query.from_measure: unknown field"},
        {json_obj({{"to_measure", 2}}), "query.to_measure: unknown field"},
        {json_obj({{"measure", 1}, {"bar", 1}}), "query.bar: conflicting measure selectors"},
        {json_obj({{"from_offset", "1/0"}}), "query.from_offset:"},
        {json_obj({{"to_offset", 1.5}}), "query.to_offset:"},
        {json_obj({{"from_offset", "1/2"}, {"to_offset", "1/4"}}), ""},
        {json_obj({{"from_offset", "-1/4"}}), ""},
    };
    for (const auto &[filter, field] : refused) {
        const auto failed = json_at(
            error(api, "score_read", json_obj({{"document", doc}, {"mode", "elements"}, {"query", filter}}), "InvalidArgument"), "error");
        CHECK(music::json_sv(json_at(failed, "message")).starts_with(field), "{}", music::dump_json(failed));
    }
}

TEST("HostApiTest/ScoreOutlineNumbersPartsAndLocatesSignatures") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", json_obj({{"template_id", "Piano"}}));
    const auto doc = json_at(created, "document");
    {
        const auto parts = created["outline"]["parts"].elements();
        REQUIRE(parts.size() == 1u);
        CHECK(json_at(parts[0], "part") == 1);
        const auto staves = parts[0]["staves"].elements();
        REQUIRE(staves.size() == 2u);
        for (loia::usize i = 0; i < staves.size(); ++i) {
            CHECK(json_at(staves[i], "staff") == static_cast<int>(i) + 1);
            CHECK(json_at(staves[i], "part") == 1);
        }
        // The opening signatures sit at the start of bar 1.
        REQUIRE(!created["outline"]["signatures"].elements().empty());
        for (const auto &s : created["outline"]["signatures"].elements()) {
            CHECK(json_at(s, "measure") == 1, "{}", music::dump_json(s));
            CHECK(json_at(s, "offset") == "0", "{}", music::dump_json(s));
            CHECK(json_at(s, "tick") == "0", "{}", music::dump_json(s));
        }
    }

    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "add_part"}, {"instrument_id", "violin"}}),
                      json_obj({{"op", "set_meter"}, {"measure", 3}, {"sig", "3/4"}}),
                      json_obj({{"op", "set_key"}, {"measure", 2}, {"staff", 3}, {"key", 2}}), enter_at(pos(1, "1/2"), 60),
                      enter_at(pos(4, "1/4"), 62), json_obj({{"op", "set_tempo"}, {"at", pos(1, "1/2")}, {"text", "Allegro"}}),
                      json_obj({{"op", "set_tempo"}, {"at", pos(4, "1/4")}, {"text", "Largo"}})}));
    const auto outline = json_at(ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "outline");
    const auto parts = outline["parts"].elements();
    REQUIRE(parts.size() == 2u);
    CHECK(json_at(parts[1], "part") == 2);
    REQUIRE(json_at(parts[1], "staves").size() == 1u);
    CHECK(json_at(json_at(parts[1], "staves")[0], "part") == 2);
    CHECK(json_at(json_at(parts[1], "staves")[0], "staff") == 3);

    const auto measures = outline["measures"].elements();
    const auto signatures = outline["signatures"].elements();
    const auto find = [&](auto &&wanted) -> const Json * {
        const auto found = loia::find_if(signatures.begin(), signatures.end(), wanted);
        return found == signatures.end() ? nullptr : &*found;
    };
    // Every signature names a bar of the outline, and one at a bar's start carries that bar's tick.
    for (const auto &s : signatures) {
        const auto measure = json_as<loia::usize>(json_at(s, "measure"));
        REQUIRE((measure >= 1 && measure <= measures.size()), "{}", music::dump_json(s));
        if (json_at(s, "offset") == "0") CHECK(json_at(s, "tick") == json_at(measures[measure - 1], "tick"), "{}", music::dump_json(s));
    }
    const auto *meter = find([](const Json &s) { return json_at(s, "type") == "TimeSig" && json_at(s, "timesig") == "3/4"; });
    REQUIRE(meter != nullptr, "{}", music::dump_json(outline));
    CHECK(json_at(*meter, "measure") == 3);
    CHECK(json_at(*meter, "offset") == "0");
    CHECK(json_at(*meter, "tick") == "2/1");
    const auto *key = find([](const Json &s) { return json_at(s, "type") == "KeySig" && json_at(s, "key") == 2; });
    REQUIRE(key != nullptr, "{}", music::dump_json(outline));
    CHECK(json_at(*key, "measure") == 2);
    CHECK(json_at(*key, "offset") == "0");
    CHECK(json_at(*key, "staff") == 3);
    const auto *allegro = find([](const Json &s) { return json_at(s, "type") == "Tempo" && json_at(s, "text") == "Allegro"; });
    REQUIRE(allegro != nullptr, "{}", music::dump_json(outline));
    CHECK(json_at(*allegro, "measure") == 1);
    CHECK(json_at(*allegro, "offset") == "1/2");
    CHECK(json_at(*allegro, "tick") == "1/2");
    // Bar 4 follows two 4/4 bars and one 3/4 bar.
    const auto *largo = find([](const Json &s) { return json_at(s, "type") == "Tempo" && json_at(s, "text") == "Largo"; });
    REQUIRE(largo != nullptr, "{}", music::dump_json(outline));
    CHECK(json_at(*largo, "measure") == 4);
    CHECK(json_at(*largo, "offset") == "1/4");
    CHECK(json_at(*largo, "tick") == "3/1");
}

TEST("HostApiTest/ReadMusicRepeatHeaderSignatureOffsetHyphenatedBarlinesAndTranspose") {
    HostApiTest fx;
    auto &api = fx.session();
    constexpr loia::StrView clarinet_score = R"(<museScore version="4.70"><Score><Division>480</Division>
<Part id="1"><Staff/><trackName>Clarinet</trackName><Instrument id="clarinet"><longName>Clarinet</longName>
<transposeDiatonic>-1</transposeDiatonic><transposeChromatic>-2</transposeChromatic></Instrument></Part>
<Staff id="1">
<Measure><voice><TimeSig><sigN>4</sigN><sigD>4</sigD></TimeSig><Rest><durationType>measure</durationType></Rest></voice></Measure>
<Measure><voice><Rest><durationType>measure</durationType></Rest></voice></Measure>
</Staff></Score></museScore>)";
    const auto doc = json_at(ok(api, "score_open", json_obj({{"data", b64(clarinet_score)}, {"format", "mscx"}})), "document");
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "write_phrase"},
                                {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4:w | D4:q E4:q F4:h"}})})}}),
                      json_obj({{"op", "add_mark"}, {"type", "barline"}, {"at", 1}, {"subtype", "reverse-end"}}),
                      json_obj({{"op", "add_mark"}, {"type", "barline"}, {"at", pos(2, "1/4")}, {"subtype", "double-heavy"}})}));
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_repeat_barlines"}, {"measure", 2}, {"start", true}, {"end", true}, {"count", 3}}),
                      json_obj({{"op", "set_tempo"}, {"at", pos(2, "1/4")}, {"text", "Vivace"}})}));
    const auto window = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}, {"count", 2}}));
    const auto summary = music::json_sv(json_at(window, "summary"));
    CHECK(summary.starts_with("Staff 1 Clarinet clef=G time=4/4 key=0 transpose=-2\n"), "{}", summary);
    CHECK(summary.contains("s1 @1/1 barline(reverse-end)"), "{}", summary);
    CHECK(summary.contains("s1 @1/4 barline(double-heavy)"), "{}", summary);
    CHECK(summary.contains("Bar 2 len=1/1 |: tempo=\"Vivace\""), "{}", summary);
    CHECK(summary.contains(":|x3\n  marks:"), "{}", summary);
    CHECK(summary.contains("\n  s1v1 D4:1/4 E4:1/4 F4:1/2"), "{}", summary);
    CHECK(!summary.contains("F4:1/2 :|x3"), "{}", summary);

    const auto &bar2_sigs = json_at(json_at(window, "measures")[1], "signature_changes");
    REQUIRE(bar2_sigs.size() == 1u);
    CHECK(json_at(bar2_sigs[0], "type") == "Tempo");
    CHECK(json_at(bar2_sigs[0], "tick") == "5/4");
    CHECK(json_at(bar2_sigs[0], "offset") == "1/4");

    const auto *rev_end = find_marking(window["measures"][0], "subtype", "reverse-end");
    const auto *dbl_heavy = find_marking(window["measures"][1], "subtype", "double-heavy");
    REQUIRE(rev_end != nullptr);
    REQUIRE(dbl_heavy != nullptr);
}

TEST("HostApiTest/ReadWindowBudgetFillParityAcrossChunksSpansVoltasAndTuplets") {
    HostApiTest fx;
    auto &api = fx.session();

    // 1. Exact 128-bar chunk boundary with omitted count stops cleanly at EOF.
    {
        const auto doc = json_at(ok(api, "score_create", json_obj({{"measures", 128}})), "document");
        const auto page = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}}));
        REQUIRE(page["measures"].size() == 128u);
        CHECK(!page.contains("next_measure"));
        CHECK(page["summary"].str_or().contains("Bar 128"));
    }

    // 2. Sparse multi-chunk score with spanners and voltas in both chunks and crossing bar 128.
    {
        const auto doc = json_at(ok(api, "score_create", json_obj({{"measures", 200}})), "document");
        ok(api, "score_edit",
           edit_ops(doc,
                    {json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"subtype", "crescendo"}, {"start", pos(10)}, {"end", 12}}),
                     json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"subtype", "diminuendo"}, {"start", pos(127)}, {"end", 130}}),
                     json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"subtype", "crescendo"}, {"start", pos(180)}, {"end", 184}}),
                     json_obj({{"op", "add_volta"}, {"first_measure", 4}, {"last_measure", 5}, {"endings", music::json_array(1)}}),
                     json_obj({{"op", "add_volta"}, {"first_measure", 150}, {"last_measure", 152}, {"endings", music::json_array(2)}})}));
        const auto page_both = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}}));
        const auto page_text = ok(api, "score_read", json_obj({{"document", doc}, {"format", "text"}}));
        const auto page_events = ok(api, "score_read", json_obj({{"document", doc}, {"format", "events"}}));
        CHECK(!page_both.contains("next_measure"));
        CHECK(json_at(page_both, "summary") == json_at(page_text, "summary"));
        CHECK(json_at(page_both, "measures").size() == 200u);
        CHECK(json_at(page_both, "spanners").size() == 3u);
        CHECK(json_at(page_both, "voltas").size() == 2u);
        CHECK(json_at(page_events, "measures") == json_at(page_both, "measures"));
        CHECK(json_at(page_events, "spanners") == json_at(page_both, "spanners"));
        CHECK(json_at(page_events, "voltas") == json_at(page_both, "voltas"));

        // Compare against direct two-chunk merge + whole-window print_window.
        REQUIRE(api.with_document(music::json_sv(doc), {}, [&](engrave::Document &d) -> music::api::Result<void> {
            auto c1 = d.read_music({.first_measure = 0, .measure_count = 128});
            auto c2 = d.read_music({.first_measure = 128, .measure_count = 72});
            if (!c1) return loia::Unexpected(music::api::api_error(c1.error()));
            if (!c2) return loia::Unexpected(music::api::api_error(c2.error()));
            for (auto &bar : c2->measures) c1->measures.push_back(loia::move(bar));
            for (auto &t : c2->tuplets) c1->tuplets.push_back(loia::move(t));
            for (auto &s : c2->spanners) {
                if (s.start.at.measure_index >= 128) c1->spanners.push_back(loia::move(s));
            }
            for (auto &v : c2->voltas) {
                if (v.start.measure_index >= 128) c1->voltas.push_back(loia::move(v));
            }
            const auto whole = engrave::print_window(*c1, {.ids = false, .max_bytes = 32768});
            CHECK(!whole.next_measure.has_value());
            CHECK(page_both["summary"].str_or() == whole.text.view());
            return {};
        }));
    }

    // 3. Populated 256-bar 4-part score truncating mid-chunk-2 with tuplets, spanners, and voltas
    // both before and after next_measure.
    {
        const auto doc =
            json_at(ok(api, "score_create",
                       json_obj({{"parts", music::json_array("violin", "violin", "viola", "violoncello")}, {"measures", 256}})),
                    "document");
        loia::String bar_pattern;
        for (int i = 0; i < 16; ++i) {
            if (i) bar_pattern += " ";
            bar_pattern += "C4:1/4 D4:1/4 E4:1/4 F4:1/4";
        }
        Json ops = music::make_array();
        for (int staff = 1; staff <= 4; ++staff) {
            for (int bar = 1; bar <= 256; bar += 16) {
                music::json_push(ops,
                                 json_obj({{"op", "write_phrase"},
                                           {"lanes", music::json_array(json_obj(
                                                         {{"measure", bar}, {"staff", staff}, {"voice", 1}, {"content", bar_pattern}}))}}));
            }
        }
        // Tuplet before truncation and tuplet after truncation (bar 240).
        music::json_push(
            ops,
            json_obj(
                {{"op", "write_phrase"},
                 {"lanes",
                  music::json_array(json_obj(
                      {{"measure", 2}, {"staff", 1}, {"voice", 1}, {"content", "3:2(C4:1/8 D4:1/8 E4:1/8) F4:1/4 G4:1/4 A4:1/4"}}))}}));
        music::json_push(
            ops,
            json_obj(
                {{"op", "write_phrase"},
                 {"lanes",
                  music::json_array(json_obj(
                      {{"measure", 240}, {"staff", 1}, {"voice", 1}, {"content", "3:2(G4:1/8 A4:1/8 B4:1/8) C5:1/4 D5:1/4 E5:1/4"}}))}}));
        // Spanners and voltas in chunk 1, chunk 2 before cutoff, and chunk 2 after cutoff.
        music::json_push(ops, json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"subtype", "crescendo"}, {"start", pos(1)}, {"end", 3}}));
        music::json_push(ops,
                         json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"subtype", "diminuendo"}, {"start", pos(140)}, {"end", 145}}));
        music::json_push(ops,
                         json_obj({{"op", "add_mark"}, {"type", "hairpin"}, {"subtype", "crescendo"}, {"start", pos(240)}, {"end", 245}}));
        music::json_push(ops,
                         json_obj({{"op", "add_volta"}, {"first_measure", 10}, {"last_measure", 11}, {"endings", music::json_array(1)}}));
        music::json_push(ops,
                         json_obj({{"op", "add_volta"}, {"first_measure", 242}, {"last_measure", 243}, {"endings", music::json_array(2)}}));
        REQUIRE(json_at(api.edit(json_obj({{"document", doc}, {"ops", loia::move(ops)}})), "ok") == true);

        const auto p_text = ok(api, "score_read", json_obj({{"document", doc}, {"format", "text"}}));
        const auto p_events = ok(api, "score_read", json_obj({{"document", doc}, {"format", "events"}}));
        const auto p_both = ok(api, "score_read", json_obj({{"document", doc}, {"format", "both"}}));

        REQUIRE(p_text.contains("next_measure"));
        CHECK(json_at(p_text, "truncated") == true);
        CHECK(json_at(p_events, "truncated") == true);
        CHECK(json_at(p_both, "truncated") == true);
        CHECK(json_at(p_events, "next_measure") == json_at(p_text, "next_measure"));
        CHECK(json_at(p_both, "next_measure") == json_at(p_text, "next_measure"));
        CHECK(json_at(p_text, "next_bar") == json_at(p_text, "next_measure"));
        CHECK(json_at(p_events, "next_bar") == json_at(p_text, "next_bar"));
        CHECK(json_at(p_both, "next_bar") == json_at(p_text, "next_bar"));
        CHECK(json_at(p_both, "summary") == json_at(p_text, "summary"));
        CHECK(p_events["summary"].str_or().contains("truncated; next bar:"));
        CHECK(json_at(p_events, "measures") == json_at(p_both, "measures"));
        CHECK(json_at(p_events, "tuplets") == json_at(p_both, "tuplets"));
        CHECK(json_at(p_events, "spanners") == json_at(p_both, "spanners"));
        CHECK(json_at(p_events, "voltas") == json_at(p_both, "voltas"));

        const int next_bar = json_as<int>(json_at(p_both, "next_measure"));
        REQUIRE(next_bar > 129);
        REQUIRE(next_bar < 240);
        CHECK(json_at(p_both, "measures").size() == static_cast<loia::usize>(next_bar - 1));
        CHECK(json_at(p_both, "tuplets").size() == 1u);
        CHECK(json_at(p_both, "spanners").size() == 2u);
        CHECK(json_at(p_both, "voltas").size() == 1u);

        // Verify exact match against direct doc.read_music on [0, next_bar - 1) and whole-window print_window.
        REQUIRE(api.with_document(music::json_sv(doc), {}, [&](engrave::Document &d) -> music::api::Result<void> {
            auto c1 = d.read_music({.first_measure = 0, .measure_count = 128});
            auto c2 = d.read_music({.first_measure = 128, .measure_count = 128});
            if (!c1) return loia::Unexpected(music::api::api_error(c1.error()));
            if (!c2) return loia::Unexpected(music::api::api_error(c2.error()));
            for (auto &bar : c2->measures) c1->measures.push_back(loia::move(bar));
            for (auto &t : c2->tuplets) c1->tuplets.push_back(loia::move(t));
            for (auto &s : c2->spanners) {
                if (s.start.at.measure_index >= 128) c1->spanners.push_back(loia::move(s));
            }
            for (auto &v : c2->voltas) {
                if (v.start.measure_index >= 128) c1->voltas.push_back(loia::move(v));
            }
            const auto whole = engrave::print_window(*c1, {.ids = false, .max_bytes = 32768});
            CHECK(whole.next_measure.has_value());
            if (whole.next_measure) CHECK(*whole.next_measure + 1 == next_bar);
            CHECK(p_both["summary"].str_or().starts_with(whole.text.view()));
            CHECK(p_both["summary"].str_or().contains(loia::format("truncated; next bar: {} (measure: {})", next_bar, next_bar)));

            auto r1 = d.read_music({.first_measure = 0, .measure_count = 128});
            auto r2 = d.read_music({.first_measure = 128, .measure_count = next_bar - 1 - 128});
            if (!r1) return loia::Unexpected(music::api::api_error(r1.error()));
            if (!r2) return loia::Unexpected(music::api::api_error(r2.error()));
            for (auto &bar : r2->measures) r1->measures.push_back(loia::move(bar));
            for (auto &t : r2->tuplets) r1->tuplets.push_back(loia::move(t));
            for (auto &s : r2->spanners) {
                if (s.start.at.measure_index >= 128) r1->spanners.push_back(loia::move(s));
            }
            for (auto &v : r2->voltas) {
                if (v.start.measure_index >= 128) r1->voltas.push_back(loia::move(v));
            }
            const auto expected = music::api::music_events(*r1, false);
            CHECK(json_at(p_both, "measures") == json_at(expected, "measures"));
            CHECK(json_at(p_both, "tuplets") == json_at(expected, "tuplets"));
            CHECK(json_at(p_both, "spanners") == json_at(expected, "spanners"));
            CHECK(json_at(p_both, "voltas") == json_at(expected, "voltas"));
            return {};
        }));
    }
}

TEST("HostApiTest/V5ScoreCreatePickupKeyStringsAliasesAndReadPitchModeBar") {
    HostApiTest fx;
    auto &api = fx.session();

    // Musical key strings (major & minor), instrument aliases ("cello", "drums"), and pickup measure.
    const auto created = ok(api, "score_create",
                            json_obj({{"parts", music::json_array({"bb-clarinet", "cello", "drums"})},
                                      {"key", "Eb"},
                                      {"meter", "4/4"},
                                      {"tempo", 110},
                                      {"measures", 3},
                                      {"pickup", "1/4"}}));
    const auto doc = json_at(created, "document");
    const auto &outline = json_at(created, "outline");
    REQUIRE(outline["parts"].size() == 3u, "{}", music::dump_json(outline));
    REQUIRE(outline["measures"].size() == 4u, "{}", music::dump_json(outline));
    // Default outline omits per-measure IDs and exposes printed_measure and pickup.
    for (loia::usize i = 0; i < 4u; ++i) {
        const auto m = outline["measures"][i];
        CHECK(!m.contains("id"), "{}", music::dump_json(outline));
        CHECK(json_at(m, "measure") == static_cast<int>(i + 1));
        CHECK(json_at(m, "printed_measure") == static_cast<int>(i));
        CHECK(json_at(m, "pickup") == (i == 0u));
    }
    CHECK(json_at(outline["measures"][0], "duration") == "1/4");
    CHECK(json_at(outline["measures"][1], "duration") == "1/1");

    // KeySig signatures include written_key (Bb clarinet in concert Eb = -3 writes in F = -1).
    bool saw_clarinet_key = false;
    for (const auto &s : outline["signatures"].elements()) {
        if (json_at(s, "type") == "KeySig" && json_at(s, "staff") == 1) {
            saw_clarinet_key = true;
            CHECK(json_at(s, "key") == -3);
            REQUIRE(s.contains("written_key"), "{}", music::dump_json(s));
            CHECK(json_at(s, "written_key") == -1);
        }
    }
    CHECK(saw_clarinet_key);

    // score_read(mode: "outline") omits measure IDs by default and includes them with include_ids: true.
    const auto outline_no_ids = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"include_ids", false}}));
    CHECK(!outline_no_ids["outline"]["measures"][0].contains("id"));
    const auto outline_with_ids = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "outline"}, {"include_ids", true}}));
    CHECK(outline_with_ids["outline"]["measures"][0]["id"].is_string());

    // Write into pickup (bar 0) and first full bar (bar 1) on the Bb clarinet staff.
    ok(api, "score_edit",
       phrase_ops(doc, music::json_array({json_obj({{"bar", 0}, {"staff", 1}, {"content", "C4:q"}}),
                                          json_obj({{"bar", 1}, {"staff", 1}, {"content", "Eb4:w"}})})));

    // score_read(bar: 0) reads the pickup; score_read(bar: 1) reads printed bar 1 (physical measure 2).
    const auto pickup_read = ok(api, "score_read", json_obj({{"document", doc}, {"bar", 0}, {"count", 1}, {"format", "both"}}));
    REQUIRE(pickup_read["measures"].size() == 1u);
    CHECK(json_at(pickup_read["measures"][0], "measure") == 1);
    CHECK(json_at(pickup_read["measures"][0], "printed_measure") == 0);
    CHECK(json_at(pickup_read["measures"][0], "pickup") == true);
    CHECK(json_at(pickup_read["staves"][0], "written_key") == -1);
    CHECK(music::json_sv(json_at(pickup_read, "summary")).contains("Bar 0 (pickup, m1)"), "{}",
          music::json_sv(json_at(pickup_read, "summary")));

    const auto bar1_concert = ok(
        api, "score_read", json_obj({{"document", doc}, {"bar", 1}, {"count", 1}, {"staves", music::json_array({1})}, {"format", "both"}}));
    REQUIRE(bar1_concert["measures"].size() == 1u);
    CHECK(json_at(bar1_concert["measures"][0], "measure") == 2);
    CHECK(json_at(bar1_concert["measures"][0], "printed_measure") == 1);
    CHECK(json_at(bar1_concert["measures"][0], "pickup") == false);
    CHECK(music::json_sv(json_at(bar1_concert, "summary")).contains("Bar 1 (m2)"), "{}", music::json_sv(json_at(bar1_concert, "summary")));
    CHECK(music::json_sv(json_at(bar1_concert, "summary")).contains("Eb4"));
    {
        const auto concert_note = bar1_concert["measures"][0]["voices"][0]["events"][0]["notes"][0];
        CHECK(json_at(concert_note, "concert") == "Eb4");
        CHECK(concert_note.contains("midi"));
        CHECK(!concert_note.contains("written"), "{}", music::dump_json(bar1_concert));
    }

    const auto bar1_written = ok(api, "score_read",
                                 json_obj({{"document", doc},
                                           {"bar", 1},
                                           {"count", 1},
                                           {"staves", music::json_array({1})},
                                           {"pitch_mode", "written"},
                                           {"format", "both"}}));
    CHECK(music::json_sv(json_at(bar1_written, "summary")).contains("F4"), "{}", music::json_sv(json_at(bar1_written, "summary")));
    {
        const auto written_note = bar1_written["measures"][0]["voices"][0]["events"][0]["notes"][0];
        CHECK(json_at(written_note, "written") == "F4");
        CHECK(!written_note.contains("concert"), "{}", music::dump_json(bar1_written));
        CHECK(!written_note.contains("midi"), "{}", music::dump_json(bar1_written));
    }

    const auto bar1_both = ok(
        api, "score_read",
        json_obj(
            {{"document", doc}, {"bar", 1}, {"count", 1}, {"staves", music::json_array({1})}, {"pitch_mode", "both"}, {"format", "both"}}));
    const auto both_summary = music::json_sv(json_at(bar1_both, "summary"));
    CHECK((both_summary.contains("Eb4") && both_summary.contains("F4")), "{}", both_summary);
    {
        const auto both_note = bar1_both["measures"][0]["voices"][0]["events"][0]["notes"][0];
        CHECK(json_at(both_note, "concert") == "Eb4");
        CHECK(json_at(both_note, "written") == "F4");
        CHECK(both_note.contains("midi"));
    }

    // score_layout(mode: "pages") emits printed first_bar/last_bar alongside physical first_measure/last_measure.
    const auto pages_out = ok(api, "score_layout", json_obj({{"document", doc}, {"mode", "pages"}}));
    REQUIRE(!pages_out["pages"].empty());
    const auto first_sys = pages_out["pages"][0]["systems"][0];
    CHECK(json_at(first_sys, "first_measure") == 1);
    CHECK(json_at(first_sys, "first_bar") == 0);
    CHECK(json_at(first_sys, "last_bar") == json_as<int>(json_at(first_sys, "last_measure")) - 1);

    // score_read(mode: "elements") emits printed bar alongside physical measure_number.
    const auto bar1_notes = ok(api, "score_read",
                               json_obj({{"document", doc},
                                         {"mode", "elements"},
                                         {"query", json_obj({{"bar", 1}, {"count", 1}, {"types", music::json_array({"Note"})}})}}));
    REQUIRE(bar1_notes["elements"].size() == 1u, "{}", music::dump_json(bar1_notes));
    CHECK(json_at(bar1_notes["elements"][0], "bar") == 1);
    CHECK(json_at(bar1_notes["elements"][0], "measure_number") == 2);

    // Minor key strings ("F#m" -> 3 sharps, "Dm" -> 1 flat).
    const auto fsharp_minor = ok(api, "score_create", json_obj({{"key", "F#m"}, {"measures", 2}}));
    CHECK(json_at(fsharp_minor["outline"], "key") == 3);
    const auto d_minor = ok(api, "score_create", json_obj({{"key", "Dm"}, {"measures", 2}}));
    CHECK(json_at(d_minor["outline"], "key") == -1);

    // bar: 0 on a score without a pickup is rejected.
    const auto no_pickup = error(api, "score_read", json_obj({{"document", json_at(d_minor, "document")}, {"bar", 0}}), "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(no_pickup, "error"), "message")).contains("no pickup"));

    // Fuzzy suggestions on unknown template_id and unknown instrument in score_create.
    const auto bad_tpl = error(api, "score_create", json_obj({{"template_id", "Treble_Cle"}}), "NotFound");
    CHECK(music::json_sv(json_at(json_at(bad_tpl, "error"), "message")).contains("Treble_Clef"));
    const auto bad_inst = error(api, "score_create", json_obj({{"parts", music::json_array({"violn"})}}), "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(bad_inst, "error"), "message")).contains("violin"));
}

TEST("HostApiTest/V5ScoreReadElementsAliasesFuzzyErrorsAndStyles") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", json_obj({{"measures", 2}, {"pickup", "1/4"}}));
    const auto doc = json_at(created, "document");
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "write_phrase"},
                                {"lanes", music::json_array({json_obj({{"bar", 0}, {"content", "C4:q"}}),
                                                             json_obj({{"bar", 1}, {"content", "D4:q E4:q F4:h"}})})}}),
                      json_obj({{"op", "set_tempo"}, {"at", json_obj({{"bar", 1}})}, {"bpm", 104.0}, {"text", "Moderato"}}),
                      json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"value", "mf"}, {"at", json_obj({{"bar", 1}})}}),
                      json_obj({{"op", "add_mark"},
                                {"type", "hairpin"},
                                {"subtype", "crescendo"},
                                {"start", json_obj({{"bar", 1}})},
                                {"end", json_obj({{"bar", 1}, {"offset", "1/2"}})}}),
                      json_obj({{"op", "set_style"}, {"style", "staffDistance"}, {"value", 9.25}})}));

    // Type aliases normalize case-insensitively on score_read(mode: "elements").
    const auto aliased = ok(api, "score_read",
                            json_obj({{"document", doc},
                                      {"mode", "elements"},
                                      {"query", json_obj({{"types", music::json_array({"TempoText", "Hairpin", "dynamic"})}})}}));
    const auto elems = aliased["elements"].elements();
    REQUIRE(elems.size() == 3u, "{}", music::dump_json(aliased));
    const auto has_type = [&](loia::StrView t) {
        return loia::any_of(elems.begin(), elems.end(), [&](const Json &e) { return json_at(e, "type") == t; });
    };
    CHECK(has_type("Tempo"));
    CHECK(has_type("HairPin"));
    CHECK(has_type("Dynamic"));

    // Printed bar filter on score_read(mode: "elements").
    const auto pickup_notes = ok(api, "score_read",
                                 json_obj({{"document", doc},
                                           {"mode", "elements"},
                                           {"query", json_obj({{"bar", 0}, {"count", 1}, {"types", music::json_array({"note"})}})}}));
    REQUIRE(pickup_notes["elements"].size() == 1u, "{}", music::dump_json(pickup_notes));
    CHECK(json_at(pickup_notes["elements"][0], "bar") == 0);
    CHECK(json_at(pickup_notes["elements"][0], "measure_number") == 1);

    // Fuzzy suggestions on unknown type and unknown property.
    const auto bad_type =
        error(api, "score_read",
              json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"TempoTex"})}})}}),
              "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(bad_type, "error"), "message")).contains("Tempo"));
    const auto bad_prop = error(
        api, "score_read",
        json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"props", music::json_array({"visibl"})}})}}), "NotFound");
    CHECK(music::json_sv(json_at(json_at(bad_prop, "error"), "message")).contains("visible"));
    const auto bad_target_prop = error(
        api, "score_read",
        json_obj({{"document", doc}, {"mode", "properties"}, {"target", json_obj({{"bar", 1}})}, {"props", music::json_array({"visibl"})}}),
        "NotFound");
    CHECK(music::json_sv(json_at(json_at(bad_target_prop, "error"), "message")).contains("visible"));

    // score_read(mode: "styles"): omitted names returns non-default styles; explicit names returns requested ones.
    const auto non_default = ok(api, "score_read", json_obj({{"document", doc}, {"mode", "styles"}}));
    CHECK(json_at(non_default, "mode") == "styles");
    const auto nd_list = non_default["styles"].elements();
    const auto found_sd =
        loia::find_if(nd_list.begin(), nd_list.end(), [](const Json &s) { return json_at(s, "name") == "staffDistance"; });
    REQUIRE(found_sd != nd_list.end(), "{}", music::dump_json(non_default));
    CHECK(json_at(*found_sd, "value") == 9.25);

    const auto named = ok(api, "score_read",
                          json_obj({{"document", doc}, {"mode", "styles"}, {"names", music::json_array({"staffDistance", "pageWidth"})}}));
    REQUIRE(named["styles"].size() == 2u, "{}", music::dump_json(named));
    CHECK(json_at(named["styles"][0], "name") == "staffDistance");
    CHECK(json_at(named["styles"][0], "value") == 9.25);
    CHECK(json_at(named["styles"][1], "name") == "pageWidth");

    const auto bad_style = error(
        api, "score_read", json_obj({{"document", doc}, {"mode", "styles"}, {"names", music::json_array({"staffDistanc"})}}), "NotFound");
    CHECK(music::json_sv(json_at(json_at(bad_style, "error"), "message")).contains("staffDistance"));
}

TEST("HostApiTest/LintReportsLyricCrowding") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto created = ok(api, "score_create", json_obj({{"parts", music::json_array({"voice"})}, {"measures", 2}}));
    const auto doc = json_at(created, "document");
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "write_phrase"},
                                {"lanes",
                                 music::json_array({json_obj(
                                     {{"measure", 1},
                                      {"content", "C4:s D4:s E4:s F4:s G4:s A4:s B4:s C5:s D5:s E5:s F5:s G5:s A5:s B5:s C5:s D5:s"}})})}}),
                      json_obj({{"op", "add_lyrics"},
                                {"at", pos(1)},
                                {"text", "Strengths strengths strengths strengths strengths strengths strengths strengths "
                                         "strengths strengths strengths strengths strengths strengths strengths strengths"}})}));
    const auto source_only = ok(api, "score_layout", json_obj({{"document", doc}, {"mode", "lint"}, {"layout", false}}));
    const auto skipped = source_only["skipped_rules"].elements();
    CHECK(loia::find(skipped.begin(), skipped.end(), Json("lyric_crowding")) != skipped.end(), "{}", music::dump_json(source_only));
    const auto full = ok(api, "score_layout", json_obj({{"document", doc}, {"mode", "lint"}}));
    const auto findings = full["findings"].elements();
    const auto crowding =
        loia::find_if(findings.begin(), findings.end(), [](const Json &f) { return json_at(f, "rule") == "lyric_crowding"; });
    REQUIRE(crowding != findings.end(), "{}", music::dump_json(full));
    CHECK(json_at(json_at(*crowding, "at"), "bar") == 1);
    CHECK(json_at(json_at(*crowding, "at"), "measure") == 1);
    CHECK(crowding->contains("gap_sp"));
    CHECK(crowding->contains("threshold_sp"));
    CHECK(json_as<int>(json_at(*crowding, "page")) >= 1);
    CHECK(json_as<int>(json_at(*crowding, "system")) >= 1);
}

TEST("HostApiTest/DogfoodPrintedSummariesPaginationLyricsLintAndBoxes") {
    HostApiTest fx;
    auto &api = fx.session();

    // 1. Printed-first bar summaries on pickup vs non-pickup scores (P1 #2).
    const auto pickup_doc = json_at(
        ok(api, "score_create", json_obj({{"parts", music::json_array({"voice"})}, {"measures", 6}, {"pickup", "1/2"}})), "document");
    const auto ev0 = ok(api, "score_read", json_obj({{"document", pickup_doc}, {"bar", 0}, {"count", 1}, {"format", "events"}}));
    CHECK(ev0["summary"].str_or() == "bar 0 (measure 1) (1 staff, 1 measure)", "{}", ev0["summary"].str_or());
    CHECK(!ev0.contains("truncated"));
    const auto ev5 = ok(api, "score_read", json_obj({{"document", pickup_doc}, {"bar", 5}, {"count", 1}, {"format", "events"}}));
    CHECK(ev5["summary"].str_or() == "bar 5 (measure 6) (1 staff, 1 measure)", "{}", ev5["summary"].str_or());
    const auto ev_range = ok(api, "score_read", json_obj({{"document", pickup_doc}, {"bar", 0}, {"count", 6}, {"format", "events"}}));
    CHECK(ev_range["summary"].str_or() == "bars 0-5 (measures 1-6) (1 staff, 6 measures)", "{}", ev_range["summary"].str_or());

    const auto plain_doc =
        json_at(ok(api, "score_create", json_obj({{"parts", music::json_array({"voice"})}, {"measures", 4}})), "document");
    const auto plain1 = ok(api, "score_read", json_obj({{"document", plain_doc}, {"bar", 1}, {"count", 1}, {"format", "events"}}));
    CHECK(plain1["summary"].str_or() == "bar 1 (1 staff, 1 measure)", "{}", plain1["summary"].str_or());
    const auto plain_all = ok(api, "score_read", json_obj({{"document", plain_doc}, {"bar", 1}, {"count", 4}, {"format", "events"}}));
    CHECK(plain_all["summary"].str_or() == "bars 1-4 (1 staff, 4 measures)", "{}", plain_all["summary"].str_or());

    // 2. Explicit pagination with pickup shift (P2 #5).
    const auto big_pickup = json_at(
        ok(api, "score_create", json_obj({{"parts", music::json_array({"piano", "violin"})}, {"measures", 160}, {"pickup", "1/2"}})),
        "document");
    loia::String dense_chunk;
    for (int i = 0; i < 16; ++i) {
        if (i) dense_chunk += " | ";
        dense_chunk += "C4:e D4:e E4:e F4:e G4:e A4:e B4:e C5:e";
    }
    Json fill_ops = music::make_array();
    for (int staff = 1; staff <= 3; ++staff) {
        for (int b = 1; b <= 160; b += 16) {
            music::json_push(
                fill_ops, json_obj({{"op", "write_phrase"},
                                    {"lanes", music::json_array({json_obj({{"bar", b}, {"staff", staff}, {"content", dense_chunk}})})}}));
        }
    }
    ok(api, "score_edit", json_obj({{"document", big_pickup}, {"ops", loia::move(fill_ops)}}));
    const auto trunc_ev =
        ok(api, "score_read", json_obj({{"document", big_pickup}, {"bar", 0}, {"format", "events"}, {"include_ids", true}}));
    REQUIRE(json_at(trunc_ev, "truncated") == true, "{}", music::dump_json(trunc_ev));
    const int next_bar = json_as<int>(json_at(trunc_ev, "next_bar"));
    const int next_measure = json_as<int>(json_at(trunc_ev, "next_measure"));
    CHECK(next_measure == next_bar + 1);
    const auto expected_trailer = loia::format("truncated; next bar: {} (measure: {})", next_bar, next_measure);
    CHECK(trunc_ev["summary"].str_or().contains(expected_trailer), "{}", trunc_ev["summary"].str_or());
    const auto trunc_wrapped = music::make_tool_result(trunc_ev);
    REQUIRE(trunc_wrapped);
    CHECK((*trunc_wrapped)["content"][0]["text"].str_or().contains(expected_trailer));
    const auto resumed = ok(api, "score_read", json_obj({{"document", big_pickup}, {"bar", next_bar}, {"count", 1}, {"format", "events"}}));
    CHECK(json_at(resumed["measures"][0], "printed_measure") == next_bar);
    CHECK(json_at(resumed["measures"][0], "measure") == next_measure);

    // Mid-score excluded (irregular) measure at next_measure omits next_bar to avoid bar: 0 infinite loop.
    ok(api, "score_edit",
       edit_ops(big_pickup, {json_obj({{"op", "set_property"},
                                       {"target", json_obj({{"measure", next_measure}, {"type", "Measure"}})},
                                       {"property", "irregular"},
                                       {"value", true}})}));
    const auto trunc_irreg =
        ok(api, "score_read", json_obj({{"document", big_pickup}, {"bar", 0}, {"format", "events"}, {"include_ids", true}}));
    REQUIRE(json_at(trunc_irreg, "truncated") == true, "{}", music::dump_json(trunc_irreg));
    CHECK(json_as<int>(json_at(trunc_irreg, "next_measure")) == next_measure);
    CHECK(!trunc_irreg.contains("next_bar"), "{}", music::dump_json(trunc_irreg));
    CHECK(trunc_irreg["summary"].str_or().contains(loia::format("truncated; next measure: {}", next_measure)), "{}",
          trunc_irreg["summary"].str_or());
    CHECK(!trunc_irreg["summary"].str_or().contains("next bar:"), "{}", trunc_irreg["summary"].str_or());
    const auto resumed_irreg =
        ok(api, "score_read", json_obj({{"document", big_pickup}, {"measure", next_measure}, {"count", 1}, {"format", "events"}}));
    CHECK(json_at(resumed_irreg["measures"][0], "measure") == next_measure);
    CHECK(json_at(resumed_irreg["measures"][0], "printed_measure") == 0);

    // 3. Lyric property & selector ergonomics (P2 #6) + boxes visible/units/spanner (P2 #9).
    ok(api, "score_edit",
       edit_ops(pickup_doc,
                {json_obj({{"op", "write_phrase"},
                           {"lanes", music::json_array({json_obj({{"bar", 1}, {"content", "C4:q D4:q E4:q F4:q |"}})})}}),
                 json_obj({{"op", "add_lyrics"}, {"at", json_obj({{"bar", 1}, {"offset", "0"}})}, {"verse", 1}, {"text", "Hel-lo"}}),
                 json_obj({{"op", "add_lyrics"}, {"at", json_obj({{"bar", 1}, {"offset", "1/4"}})}, {"verse", 2}, {"text", "two"}}),
                 json_obj({{"op", "add_mark"},
                           {"type", "slur"},
                           {"start", json_obj({{"bar", 1}, {"offset", "0"}})},
                           {"end", json_obj({{"bar", 1}, {"offset", "3/4"}})}})}));

    // "lyric" type alias + 1-based "verse" + string "syllabic" on elements & properties.
    const auto lyric_elems = ok(api, "score_read",
                                json_obj({{"document", pickup_doc},
                                          {"mode", "elements"},
                                          {"query", json_obj({{"bar", 1},
                                                              {"count", 1},
                                                              {"types", music::json_array({"lyric"})},
                                                              {"props", music::json_array({"text", "verse", "syllabic"})}})}}));
    REQUIRE(lyric_elems["elements"].size() == 3u, "{}", music::dump_json(lyric_elems));
    CHECK(json_at(lyric_elems["elements"][0], "type") == "Lyrics");
    const auto &p0 = lyric_elems["elements"][0]["props"];
    REQUIRE(p0.size() == 3u);
    CHECK(json_at(p0[0], "name") == "text");
    CHECK(json_at(p0[0], "value") == "Hel");
    CHECK(json_at(p0[1], "name") == "verse");
    CHECK(json_at(p0[1], "value") == 1);
    CHECK(json_at(p0[2], "name") == "syllabic");
    CHECK(json_at(p0[2], "value") == "begin");

    // Find the verse-2 lyric ("two") deterministically.
    Json lyric_id;
    for (const auto &el : lyric_elems["elements"].elements()) {
        if (json_at(el["props"][0], "value") == "two") lyric_id = json_at(el, "id");
    }
    REQUIRE(lyric_id.is_string(), "{}", music::dump_json(lyric_elems));
    const auto both_props = ok(api, "score_read",
                               json_obj({{"document", pickup_doc},
                                         {"mode", "properties"},
                                         {"target", lyric_id},
                                         {"props", music::json_array({"no", "verse", "syllabic"})}}));
    REQUIRE(both_props["properties"].size() == 3u, "{}", music::dump_json(both_props));
    CHECK(json_at(both_props["properties"][0], "name") == "no");
    CHECK(json_at(both_props["properties"][0], "value") == 1);
    CHECK(json_at(both_props["properties"][1], "name") == "syllabic");
    CHECK(json_at(both_props["properties"][1], "value") == "single");
    CHECK(json_at(both_props["properties"][2], "name") == "verse");
    CHECK(json_at(both_props["properties"][2], "value") == 2);

    // Omitted props on Lyrics includes both "no" and 1-based "verse".
    const auto all_lyric_props = ok(api, "score_read", json_obj({{"document", pickup_doc}, {"mode", "properties"}, {"target", lyric_id}}));
    const auto &all_arr = all_lyric_props["properties"].elements();
    CHECK(loia::any_of(all_arr.begin(), all_arr.end(),
                       [](const Json &p) { return json_at(p, "name") == "verse" && json_at(p, "value") == 2; }));
    CHECK(
        loia::any_of(all_arr.begin(), all_arr.end(), [](const Json &p) { return json_at(p, "name") == "no" && json_at(p, "value") == 1; }));

    // Requesting or setting "verse" on a non-Lyrics target reports 'verse' cleanly.
    const auto non_lyric_verse = error(api, "score_read",
                                       json_obj({{"document", pickup_doc},
                                                 {"mode", "properties"},
                                                 {"target", json_obj({{"bar", 1}, {"offset", "0"}, {"note", 1}})},
                                                 {"props", music::json_array({"verse"})}}),
                                       "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(non_lyric_verse, "error"), "message")).contains("'verse'"));
    const auto non_lyric_set_verse = error(api, "score_edit",
                                           edit_ops(pickup_doc, {json_obj({{"op", "set_property"},
                                                                           {"target", json_obj({{"bar", 1}, {"offset", "0"}, {"note", 1}})},
                                                                           {"property", "verse"},
                                                                           {"value", 2}})}),
                                           "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(non_lyric_set_verse, "error"), "message")).contains("'verse'"));

    // set_property accepts 1-based verse and human-readable syllabic tokens + numeric 0..3.
    const auto first_lyric_id = json_at(lyric_elems["elements"][0], "id");
    ok(api, "score_edit",
       edit_ops(pickup_doc,
                {json_obj({{"op", "set_property"}, {"target", first_lyric_id}, {"property", "verse"}, {"value", 3}}),
                 json_obj({{"op", "set_property"}, {"target", first_lyric_id}, {"property", "syllabic"}, {"value", "middle"}})}));
    const auto after_str = ok(api, "score_read",
                              json_obj({{"document", pickup_doc},
                                        {"mode", "properties"},
                                        {"target", first_lyric_id},
                                        {"props", music::json_array({"verse", "no", "syllabic"})}}));
    CHECK(json_at(after_str["properties"][0], "name") == "no");
    CHECK(json_at(after_str["properties"][0], "value") == 2);
    CHECK(json_at(after_str["properties"][1], "name") == "syllabic");
    CHECK(json_at(after_str["properties"][1], "value") == "middle");
    CHECK(json_at(after_str["properties"][2], "name") == "verse");
    CHECK(json_at(after_str["properties"][2], "value") == 3);

    ok(api, "score_edit",
       edit_ops(pickup_doc, {json_obj({{"op", "set_property"}, {"target", first_lyric_id}, {"property", "syllabic"}, {"value", 2}})}));
    CHECK(property_of(api, pickup_doc, first_lyric_id, "syllabic") == "end");

    error(api, "score_edit",
          edit_ops(pickup_doc, {json_obj({{"op", "set_property"}, {"target", first_lyric_id}, {"property", "verse"}, {"value", 0}})}),
          "InvalidArgument");
    const auto bad_syl = error(
        api, "score_edit",
        edit_ops(pickup_doc, {json_obj({{"op", "set_property"}, {"target", first_lyric_id}, {"property", "syllabic"}, {"value", "bad"}})}),
        "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(bad_syl, "error"), "message")).contains("middle"));

    // runtime(scope: "type", type: "lyric") resolves to Lyrics with verse and syllabic enum_tokens.
    const auto lyric_type = ok(api, "runtime", json_obj({{"scope", "type"}, {"type", "lyric"}}));
    CHECK(json_at(json_at(lyric_type, "type"), "type") == "Lyrics");
    const auto &tprops = json_at(json_at(lyric_type, "type"), "props").elements();
    CHECK(loia::any_of(tprops.begin(), tprops.end(), [](const Json &p) { return json_at(p, "name") == "verse"; }));
    const auto syl_info = loia::find_if(tprops.begin(), tprops.end(), [](const Json &p) { return json_at(p, "name") == "syllabic"; });
    REQUIRE(syl_info != tprops.end());
    CHECK(json_at(*syl_info, "enum_tokens").size() == 4u);

    // Source-only lint catches lyric_on_tied_note without geometry.
    static constexpr const char *tied_lyric_mscx = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<museScore version="4.60"><Score><eid>A_A</eid>
<Part id="1"><Staff><eid>A_B</eid><StaffType group="pitched"/></Staff><Instrument id="voice"><Channel/></Instrument></Part>
<Staff id="1"><Measure><eid>A_C</eid><voice>
<TimeSig><eid>A_D</eid><sigN>4</sigN><sigD>4</sigD></TimeSig>
<Chord><eid>A_E</eid><durationType>half</durationType><Lyrics><eid>A_F</eid><text>Ah</text></Lyrics>
  <Note><eid>A_G</eid><Spanner type="Tie"><Tie><eid>A_H</eid></Tie><next><location><fractions>1/2</fractions></location></next></Spanner><pitch>60</pitch><tpc>14</tpc></Note></Chord>
<Chord><eid>A_I</eid><durationType>half</durationType><Lyrics><eid>A_J</eid><text>cruel,</text></Lyrics>
  <Note><eid>A_K</eid><Spanner type="Tie"><prev><location><fractions>-1/2</fractions></location></prev></Spanner><pitch>60</pitch><tpc>14</tpc></Note></Chord>
</voice></Measure></Staff></Score></museScore>)xml";
    const auto tied_doc = json_at(ok(api, "score_open", json_obj({{"data", b64(tied_lyric_mscx)}, {"format", "mscx"}})), "document");
    const auto tied_lint = ok(api, "score_layout", json_obj({{"document", tied_doc}, {"mode", "lint"}, {"layout", false}}));
    const auto &tied_findings = tied_lint["findings"].elements();
    CHECK(
        loia::any_of(tied_findings.begin(), tied_findings.end(), [](const Json &f) { return json_at(f, "rule") == "lyric_on_tied_note"; }),
        "{}", music::dump_json(tied_lint));

    // boxes exposes units_per_inch=1200, visible flag, and non-null spanner box.
    ok(api, "score_edit",
       edit_ops(pickup_doc, {json_obj({{"op", "set_property"}, {"target", lyric_id}, {"property", "visible"}, {"value", false}})}));
    const auto boxes = ok(api, "score_layout",
                          json_obj({{"document", pickup_doc},
                                    {"mode", "boxes"},
                                    {"query", json_obj({{"bar", 1}, {"count", 1}, {"types", music::json_array({"lyric", "Slur"})}})}}));
    CHECK(json_at(boxes, "units_per_inch") == 1200);
    bool saw_hidden_lyric = false;
    bool saw_slur_box = false;
    for (const auto &el : boxes["elements"].elements()) {
        CHECK(el.contains("visible"));
        if (json_at(el, "id") == lyric_id) saw_hidden_lyric = (json_at(el, "visible") == false);
        if (json_at(el, "type") == "Slur" && !json_at(el, "box").is_null()) {
            saw_slur_box = json_as<double>(json_at(json_at(el, "box"), "width")) > 0.0;
        }
    }
    CHECK(saw_hidden_lyric, "{}", music::dump_json(boxes));
    CHECK(saw_slur_box, "{}", music::dump_json(boxes));
}
