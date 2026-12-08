#include <initializer_list>

#include <loia/algo.h>
#include <loia/array.h>
#include <loia/expected.h>
#include <loia/utility.h>

#include "engine_eh_bridge.h"
#include "tests/host_api_test_support.h"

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

TEST_F(HostApiTest, QueryReportsNullCoordinatesForElementsOffTheStaves) {
    auto &api = session();
    const auto doc = short_score(api, 1);
    const auto elements_json = json_at(
        ok(api, "score_query",
           json_obj({{"document", doc}, {"mode", "elements"}, {"query", json_obj({{"types", music::json_array({"Part", "Rest"})}})}})),
        "elements");
    const auto elements = elements_json.elements();
    const auto of_type = [&](const char *type) {
        const auto found = loia::find_if(elements.begin(), elements.end(), [&](const Json &e) { return json_at(e, "type") == type; });
        return found == elements.end() ? Json(nullptr) : *found;
    };
    // A part sits in no measure and on no track.
    const auto part = of_type("Part");
    ASSERT_FALSE(part.is_null()) << music::dump_json(elements_json);
    EXPECT_TRUE(json_at(part, "measure_number").is_null());
    EXPECT_TRUE(json_at(part, "staff").is_null());
    EXPECT_TRUE(json_at(part, "voice").is_null());
    const auto rest = of_type("Rest");
    ASSERT_FALSE(rest.is_null()) << music::dump_json(elements_json);
    EXPECT_EQ(json_at(rest, "measure_number"), 1);
    EXPECT_EQ(json_at(rest, "staff"), 1);
    EXPECT_EQ(json_at(rest, "voice"), 1);
}

TEST_F(HostApiTest, NarrowReadSkipsLaterBarsAndClampsOnlyTheDefaultCount) {
    auto &api = session();
    const auto doc = short_score(api, 1);
    // Engine text handling grows quadratically with one text's length, so the texts stay short.
    loia::String words;
    for (int i = 0; i < 1024; ++i) words += "\xe4\xb8\x80";
    Json ops = music::json_array({json_obj({{"op", "insert_measures"}, {"count", 48}})});
    for (int bar = 2; bar <= 49; ++bar) {
        music::json_push(ops, json_obj({{"op", "add_text"}, {"at", pos(bar)}, {"style", "tempo"}, {"text", words}}));
    }
    // Not through ok(): it would echo the 147 KiB request into the test log.
    const auto edited = api.edit(json_obj({{"document", doc}, {"ops", ops}}));
    ASSERT_EQ(json_at(edited, "ok"), true) << music::dump_json(json_at(edited, "error"));

    const auto first = api.read_music(json_obj({{"document", doc}, {"count", 1}}));
    ASSERT_EQ(json_at(first, "ok"), true) << music::dump_json(json_at(first, "error"));
    ASSERT_EQ(json_at(first, "measures").size(), 1u);
    EXPECT_FALSE(music::json_sv(json_at(first, "summary")).contains("\xe4\xb8\x80"));
    const auto second = api.read_music(json_obj({{"document", doc}, {"measure", 2}, {"count", 1}}));
    ASSERT_EQ(json_at(second, "ok"), true) << music::dump_json(json_at(second, "error"));
    EXPECT_TRUE(music::json_sv(json_at(second, "summary")).contains(words));

    // Only an omitted count stops at the last bar.
    const auto last = api.read_music(json_obj({{"document", doc}, {"measure", 48}}));
    ASSERT_EQ(json_at(last, "ok"), true) << music::dump_json(json_at(last, "error"));
    ASSERT_EQ(json_at(last, "measures").size(), 2u);
    EXPECT_EQ(json_at(json_at(last, "measures")[1], "measure"), 49);
    const auto past = api.read_music(json_obj({{"document", doc}, {"measure", 48}, {"count", 3}}));
    EXPECT_EQ(json_at(json_at(past, "error"), "code"), "InvalidArgument");
    EXPECT_TRUE(music::json_sv(json_at(json_at(past, "error"), "message")).starts_with("count:"))
        << music::dump_json(json_at(past, "error"));
    const auto beyond = api.read_music(json_obj({{"document", doc}, {"measure", 50}}));
    EXPECT_EQ(json_at(json_at(beyond, "error"), "code"), "InvalidArgument");
    EXPECT_TRUE(music::json_sv(json_at(json_at(beyond, "error"), "message")).starts_with("measure:"))
        << music::dump_json(json_at(beyond, "error"));
}

TEST_F(HostApiTest, HairpinSubtypesInToolReadback) {
    auto &host = session();
    const auto document = json_at(ok(host, "score_create", music::make_object()), "document");
    const auto written = host.write_phrase(
        json_obj({{"document", document}, {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4"}})})}}));
    ASSERT_TRUE(json_as<bool>(json_at(written, "ok"))) << music::dump_json(written);
    const Json range = json_obj({{"document", document}, {"count", 1}, {"include_ids", true}});
    const auto source = host.read_music(range);
    const auto &events = json_at(json_at(json_at(source, "measures")[0], "voices")[0], "events");
    auto hairpin = [&](int start, int end, int kind) -> Json {
        return json_obj({{"op", "add_spanner"},
                         {"type", "HairPin"},
                         {"start", json_at(events[start], "id")},
                         {"end", json_at(events[end], "id")},
                         {"props", music::json_array({json_obj({{"name", "HAIRPIN_TYPE"}, {"value", kind}})})}});
    };
    ok(host, "score_edit", json_obj({{"document", document}, {"ops", music::json_array({hairpin(0, 1, 0), hairpin(1, 2, 1)})}}));
    const auto window = host.read_music(range);
    ASSERT_TRUE(json_as<bool>(json_at(window, "ok"))) << music::dump_json(window);
    const auto &spanners = json_at(window, "spanners");
    ASSERT_EQ(spanners.size(), 2u);
    EXPECT_EQ(json_at(spanners[0], "type"), "HairPin");
    EXPECT_EQ(json_at(spanners[0], "subtype"), "crescendo");
    EXPECT_EQ(json_at(spanners[1], "type"), "HairPin");
    EXPECT_EQ(json_at(spanners[1], "subtype"), "diminuendo");
    const auto summary = music::json_sv(json_at(window, "summary"));
    EXPECT_TRUE(summary.contains("HairPin(crescendo)#" + music::json_string(json_at(spanners[0], "id"))));
    EXPECT_TRUE(summary.contains("HairPin(diminuendo)#" + music::json_string(json_at(spanners[1], "id"))));
}

TEST_F(HostApiTest, ExpressiveReadbackAcrossMarkingFamilies) {
    auto &api = session();
    const auto doc = json_at(ok(api, "score_open", json_obj({{"data", b64(expressive_score)}, {"format", "mscx"}})), "document");
    const auto plain = api.read_music(json_obj({{"document", doc}, {"count", 3}}));
    const auto tagged = api.read_music(json_obj({{"document", doc}, {"count", 3}, {"include_ids", true}}));
    ASSERT_EQ(json_at(plain, "ok"), true) << music::dump_json(plain);
    ASSERT_EQ(json_at(tagged, "ok"), true) << music::dump_json(tagged);
    EXPECT_EQ(json_at(json_at(tagged, "staves")[0], "clef"), "G");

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
    EXPECT_EQ(mark(bar, "B_J"),
              json_obj({{"offset", "0"}, {"scope", "instrument"}, {"staff", 1}, {"id", "B_J"}, {"type", "dynamic"}, {"value", "p"}}));
    EXPECT_EQ(mark(bar, "B_X"), json_obj({{"offset", "1/4"},
                                          {"scope", "instrument"},
                                          {"staff", 1},
                                          {"id", "B_X"},
                                          {"type", "dynamic"},
                                          {"value", "mf"},
                                          {"custom_text", "mezzoforte"}}));
    EXPECT_EQ(
        mark(bar, "B_b"),
        json_obj({{"offset", "0"}, {"scope", "voice"}, {"staff", 1}, {"voice", 2}, {"id", "B_b"}, {"type", "dynamic"}, {"value", "sfz"}}));
    EXPECT_EQ(
        mark(bar, "B_K"),
        json_obj({{"offset", "0"}, {"scope", "staff"}, {"staff", 1}, {"id", "B_K"}, {"type", "fermata"}, {"symbol", "fermataAbove"}}));
    EXPECT_EQ(mark(bar, "B_I"),
              json_obj({{"offset", "0"}, {"scope", "staff"}, {"staff", 1}, {"id", "B_I"}, {"type", "harmony"}, {"text", "Cm7"}}));
    EXPECT_EQ(
        mark(bar, "B_E"),
        json_obj(
            {{"offset", "0"}, {"scope", "system"}, {"id", "B_E"}, {"type", "text"}, {"kind", "system_text"}, {"text", "With motion"}}));
    EXPECT_EQ(mark(bar, "B_F"),
              json_obj({{"offset", "0"}, {"scope", "system"}, {"id", "B_F"}, {"type", "text"}, {"kind", "rehearsal_mark"}, {"text", "A"}}));
    EXPECT_EQ(mark(bar, "B_G"), json_obj({{"offset", "0"},
                                          {"scope", "staff"},
                                          {"staff", 1},
                                          {"id", "B_G"},
                                          {"type", "text"},
                                          {"kind", "staff_text"},
                                          {"text", "leggiero & clear"}}));
    EXPECT_EQ(mark(bar, "B_H"), json_obj({{"offset", "0"},
                                          {"scope", "instrument"},
                                          {"staff", 1},
                                          {"id", "B_H"},
                                          {"type", "text"},
                                          {"kind", "expression"},
                                          {"text", "dolce"}}));
    EXPECT_EQ(mark(bar, "B_h"), json_obj({{"offset", "0"},
                                          {"scope", "staff"},
                                          {"staff", 2},
                                          {"id", "B_h"},
                                          {"type", "text"},
                                          {"kind", "staff_text"},
                                          {"text", "bass only"}}));
    EXPECT_EQ(mark(bar, "B_M"),
              voice_one(json_obj(
                  {{"offset", "0"},
                   {"id", "B_M"},
                   {"attachment", json_obj({{"event", "B_P"}, {"grace", json_obj({{"side", "before"}, {"ordinal", 1}, {"id", "B_L"}})}})},
                   {"type", "articulation"},
                   {"symbol", "articStaccatoAbove"}})));
    EXPECT_EQ(mark(bar, "B_O"),
              voice_one(json_obj(
                  {{"offset", "0"},
                   {"id", "B_O"},
                   {"attachment", json_obj({{"event", "B_P"}, {"grace", json_obj({{"side", "before"}, {"ordinal", 2}, {"id", "B_N"}})}})},
                   {"type", "articulation"},
                   {"symbol", "ornamentTurn"},
                   {"ornament", true}})));
    EXPECT_EQ(mark(bar, "B_j"),
              voice_one(json_obj(
                  {{"offset", "0"},
                   {"id", "B_j"},
                   {"attachment", json_obj({{"event", "B_P"}, {"grace", json_obj({{"side", "after"}, {"ordinal", 1}, {"id", "B_i"}})}})},
                   {"type", "articulation"},
                   {"symbol", "articTenutoAbove"}})));
    EXPECT_EQ(mark(bar, "B_R"), voice_one(json_obj({{"offset", "0"},
                                                    {"id", "B_R"},
                                                    {"attachment", json_obj({{"event", "B_P"}})},
                                                    {"type", "articulation"},
                                                    {"symbol", "ornamentMordent"},
                                                    {"ornament", true}})));
    EXPECT_EQ(mark(bar, "B_S"), voice_one(json_obj({{"offset", "0"},
                                                    {"id", "B_S"},
                                                    {"attachment", json_obj({{"event", "B_P"}})},
                                                    {"type", "lyric"},
                                                    {"verse", 1},
                                                    {"text", "glo"},
                                                    {"syllabic", "begin"},
                                                    {"melisma", "1/4"}})));
    EXPECT_EQ(mark(bar, "B_T"), voice_one(json_obj({{"offset", "0"},
                                                    {"id", "B_T"},
                                                    {"attachment", json_obj({{"event", "B_P"}})},
                                                    {"type", "lyric"},
                                                    {"verse", 2},
                                                    {"text", "light"}})));
    EXPECT_EQ(json_at(mark(bar, "B_Z"), "syllabic"), "end");
    EXPECT_EQ(json_at(mark(bar, "B_Z"), "offset"), "1/2");
    EXPECT_EQ(
        mark(bar, "B_U"),
        voice_one(json_obj(
            {{"offset", "0"}, {"id", "B_U"}, {"attachment", json_obj({{"event", "B_P"}})}, {"type", "arpeggio"}, {"subtype", "up"}})));
    EXPECT_EQ(
        mark(bar, "B_V"),
        voice_one(json_obj(
            {{"offset", "0"}, {"id", "B_V"}, {"attachment", json_obj({{"event", "B_P"}})}, {"type", "tremolo"}, {"subtype", "r16"}})));
    // The opening header clef is reported in staves[].clef only; a later clef change remains a marking.
    EXPECT_EQ(mark(bar, "B_A"), Json(nullptr));
    EXPECT_EQ(by(bar, "clef", "G"), Json(nullptr));
    EXPECT_EQ(mark(bar, "B_W"),
              json_obj({{"offset", "1/4"}, {"scope", "staff"}, {"staff", 1}, {"id", "B_W"}, {"type", "clef"}, {"clef", "F"}}));
    EXPECT_EQ(mark(bar, "B_a"),
              json_obj({{"offset", "1/1"}, {"scope", "staff"}, {"staff", 1}, {"id", "B_a"}, {"type", "barline"}, {"subtype", "double"}}));
    const auto bar_markings = bar["markings"].elements();
    EXPECT_EQ(loia::count_if(bar_markings.begin(), bar_markings.end(), [](const Json &m) { return json_at(m, "type") == "barline"; }), 1u);
    EXPECT_EQ(
        mark(second, "B_c"),
        json_obj({{"offset", "0"}, {"scope", "instrument"}, {"staff", 1}, {"id", "B_c"}, {"type", "dynamic"}, {"value", "quasi niente"}}));
    EXPECT_EQ(
        mark(second, "B_e"),
        voice_one(json_obj(
            {{"offset", "0"},
             {"id", "B_e"},
             {"attachment", json_obj({{"event", "B_d"}})},
             {"type", "tremolo"},
             {"subtype", "c16"},
             {"two_chord", true},
             {"end", json_obj({{"measure", 2}, {"offset", "1/2"}, {"staff", 1}, {"voice", 1}, {"measure_id", json_at(second, "id")}})},
             {"end_event", "B_f"}})));
    const auto signatures = bar["signature_changes"].elements();

    // A tempo belongs to the whole system, so it has no staff.
    struct ExpectedSig {
        const char *type;
        const char *id;
        Json staff;
    };

    const ExpectedSig expected_signatures[] = {{"TimeSig", "B_B", Json(1)}, {"KeySig", "B_C", Json(1)}, {"Tempo", "B_D", Json(nullptr)}};
    const auto outline_resp = ok(api, "score_outline", json_obj({{"document", doc}}));
    const auto outline = outline_resp["outline"]["signatures"].elements();
    for (const auto &[type, id, staff] : expected_signatures) {
        const auto found = loia::find_if(signatures.begin(), signatures.end(), [&](const Json &s) { return json_at(s, "type") == type; });
        ASSERT_NE(found, signatures.end()) << type;
        EXPECT_EQ(json_at(*found, "id"), id) << type;
        EXPECT_EQ(json_at(*found, "staff"), staff) << type;
        const auto listed =
            loia::find_if(outline.begin(), outline.end(), [&](const Json &s) { return s.contains("id") && json_at(s, "id") == id; });
        ASSERT_NE(listed, outline.end()) << id;
        EXPECT_EQ(json_at(*listed, "staff"), staff) << id;
    }

    const auto plain_bar = plain["measures"][0];
    EXPECT_EQ(by(plain_bar, "symbol", "articAccentAbove"),
              voice_one(json_obj({{"offset", "0"}, {"type", "articulation"}, {"symbol", "articAccentAbove"}})));
    EXPECT_EQ(by(plain_bar, "symbol", "articStaccatoAbove"),
              voice_one(json_obj({{"offset", "0"},
                                  {"attachment", json_obj({{"grace", json_obj({{"side", "before"}, {"ordinal", 1}})}})},
                                  {"type", "articulation"},
                                  {"symbol", "articStaccatoAbove"}})));
    for (const auto &m : plain["measures"].elements()) {
        if (!m.contains("markings")) continue;
        for (const auto &row : m["markings"].elements()) EXPECT_FALSE(row.contains("id")) << music::dump_json(row);
        for (const auto &s : m["signature_changes"].elements()) EXPECT_FALSE(s.contains("id")) << music::dump_json(s);
    }
    EXPECT_FALSE(json_at(plain, "measures")[2].contains("markings"));

    const auto text = music::json_sv(json_at(plain, "summary"));
    EXPECT_TRUE(text.starts_with("Staff 1 Upper clef=G time=4/4 key=-2\n")) << text;
    for (const auto *part : {"time(s1)=4/4@0",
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
                             "Bar 2 len=1/1\n  marks: ",
                             "inst(s1) @0 dynamic \"quasi niente\"",
                             "s1v1 @0 tremolo(c16)-2@1/2(s1v1)"}) {
        EXPECT_TRUE(text.contains(part)) << part << "\n" << text;
    }
    EXPECT_FALSE(text.contains("clef(G)")) << text;
    EXPECT_FALSE(text.contains("#B_")) << text;
    const auto bar3 = text.find("Bar 3");
    ASSERT_TRUE(bar3.has_value()) << text;
    EXPECT_FALSE(text.find("marks:", *bar3).has_value()) << text;

    const auto ids = music::json_sv(json_at(tagged, "summary"));
    for (const auto *part : {"time(s1)=4/4@0#B_B", "key(s1)=-2@0#B_C", "tempo=\"Andante\" 120bpm@0#B_D", "inst(s1) @0 p#B_J",
                             "s1v1 @0 grace(before:1) artic(articStaccatoAbove)#B_M", "lyric[1] \"glo\" begin melisma=1/4#B_S",
                             "s1v1 @0 tremolo(c16)-2@1/2(s1v1)#B_e", "s1 @1/1 barline(double)#B_a"}) {
        EXPECT_TRUE(ids.contains(part)) << part << "\n" << ids;
    }

    const auto props = [](std::initializer_list<loia::Pair<const char *, Json>> values) {
        Json list = music::make_array();
        for (const auto &[name, value] : values) music::json_push(list, json_obj({{"name", name}, {"value", value}}));
        return list;
    };
    const auto line = [](const char *type, Json values) {
        return json_obj({{"op", "add_spanner"}, {"type", type}, {"start", pos(1, "1/4")}, {"end", pos(3)}, {"props", loia::move(values)}});
    };
    ok(api, "score_edit",
       edit_ops(doc, {line("Slur", props({{"up", "down"}})), line("HairPin", props({{"HAIRPIN_TYPE", 0}, {"hairpinCircledTip", true}})),
                      line("Ottava", props({{"OTTAVA_TYPE", 2}})), line("Trill", props({{"TRILL_TYPE", 3}})),
                      line("Pedal", props({{"beginText", "Ped."},
                                           {"continueText", "hold"},
                                           {"endText", "release"},
                                           {"beginHookType", "1"},
                                           {"endHookType", "2"}})),
                      line("TextLine", props({{"beginText", "sul pont."},
                                              {"continueText", "(sul pont.)"},
                                              {"endText", "ord."},
                                              {"beginHookType", "2"},
                                              {"endHookType", "1"}})),
                      json_obj({{"op", "set_property"}, {"target", "B_m"}, {"property", "GLISS_TYPE"}, {"value", "1"}}),
                      json_obj({{"op", "set_property"}, {"target", "B_m"}, {"property", "GLISS_TEXT"}, {"value", "glide"}})}));
    const auto crossing = api.read_music(json_obj({{"document", doc}, {"measure", 2}, {"count", 2}}));
    ASSERT_EQ(json_at(crossing, "ok"), true) << music::dump_json(crossing);
    const auto lines = crossing["spanners"].elements();
    ASSERT_EQ(lines.size(), 7u) << music::dump_json(json_at(crossing, "spanners"));
    const auto span = [&](const char *type) {
        const auto found = loia::find_if(lines.begin(), lines.end(), [&](const Json &s) { return json_at(s, "type") == type; });
        return found == lines.end() ? Json(nullptr) : *found;
    };
    const Json from = json_obj({{"measure", 1}, {"offset", "1/4"}, {"staff", 1}, {"voice", 1}});
    const Json to = json_obj({{"measure", 3}, {"offset", "0"}, {"staff", 1}, {"voice", 1}});
    EXPECT_EQ(span("Slur"), json_obj({{"type", "Slur"}, {"start", from}, {"end", to}, {"direction", "down"}}));
    EXPECT_EQ(span("HairPin"), json_obj({{"type", "HairPin"}, {"subtype", "crescendo"}, {"start", from}, {"end", to}, {"niente", true}}));
    EXPECT_EQ(span("Ottava"), json_obj({{"type", "Ottava"}, {"subtype", "15ma"}, {"start", from}, {"end", to}}));
    EXPECT_EQ(span("Trill"), json_obj({{"type", "Trill"}, {"subtype", "prallprall"}, {"start", from}, {"end", to}}));
    EXPECT_EQ(span("Pedal"), json_obj({{"type", "Pedal"},
                                       {"start", from},
                                       {"end", to},
                                       {"begin_text", "Ped."},
                                       {"continue_text", "hold"},
                                       {"end_text", "release"},
                                       {"begin_hook", "hook_90"},
                                       {"end_hook", "hook_45"}}));
    EXPECT_EQ(span("TextLine"), json_obj({{"type", "TextLine"},
                                          {"start", from},
                                          {"end", to},
                                          {"begin_text", "sul pont."},
                                          {"continue_text", "(sul pont.)"},
                                          {"end_text", "ord."},
                                          {"begin_hook", "hook_45"},
                                          {"end_hook", "hook_90"}}));
    EXPECT_EQ(span("Glissando"), json_obj({{"type", "Glissando"},
                                           {"subtype", "wavy"},
                                           {"start", json_obj({{"measure", 2}, {"offset", "1/2"}, {"staff", 1}, {"voice", 1}})},
                                           {"end", to},
                                           {"text", "glide"}}));
    const auto spans = music::json_sv(json_at(crossing, "summary"));
    for (const auto *part : {" \xe2\x86\x90Slur 1@1/4(s1v1)-3@0(s1v1) down", " \xe2\x86\x90HairPin(crescendo) 1@1/4(s1v1)-3@0(s1v1) niente",
                             " \xe2\x86\x90Ottava(15ma) 1@1/4(s1v1)-3@0(s1v1)",
                             " \xe2\x86\x90Pedal 1@1/4(s1v1)-3@0(s1v1) begin_text=\"Ped.\" continue_text=\"hold\" end_text=\"release\" "
                             "begin_hook=hook_90 end_hook=hook_45",
                             " Glissando(wavy) 2@1/2(s1v1)-3@0(s1v1) text=\"glide\""}) {
        EXPECT_TRUE(spans.contains(part)) << part << "\n" << spans;
    }
    const auto tagged_spans = api.read_music(json_obj({{"document", doc}, {"measure", 2}, {"count", 2}, {"include_ids", true}}));
    const auto tagged_spanners = tagged_spans["spanners"].elements();
    const auto slur_id =
        loia::find_if(tagged_spanners.begin(), tagged_spanners.end(), [](const Json &s) { return json_at(s, "type") == "Slur"; });
    ASSERT_NE(slur_id, tagged_spanners.end());
    EXPECT_TRUE(music::json_sv(json_at(tagged_spans, "summary"))
                    .contains("\xe2\x86\x90Slur#" + music::json_string(json_at(*slur_id, "id")) + " 1@1/4"));
}

TEST_F(HostApiTest, InstrumentDynamicReachesTheOtherPianoStaff) {
    auto &api = session();
    constexpr loia::StrView grand = R"(<museScore version="5.00"><Score><Division>480</Division>
<Part id="1"><Staff/><Staff/><trackName>Piano</trackName><Instrument id="piano"><longName>Piano</longName></Instrument></Part>
<Staff id="1"><Measure><voice><Dynamic><eid>P_A</eid><subtype>mp</subtype></Dynamic>
<Chord><durationType>whole</durationType><Note><pitch>72</pitch><tpc>14</tpc></Note></Chord></voice></Measure></Staff>
<Staff id="2"><Measure><voice><Rest><durationType>measure</durationType><duration>1/1</duration></Rest></voice></Measure></Staff>
</Score></museScore>)";
    const auto doc = json_at(ok(api, "score_open", json_obj({{"data", b64(grand)}, {"format", "mscx"}})), "document");
    const Json expected =
        json_obj({{"offset", "0"}, {"scope", "instrument"}, {"staff", 1}, {"id", "P_A"}, {"type", "dynamic"}, {"value", "mp"}});
    for (const auto &staves : {music::json_array({2}), music::json_array({1, 2})}) {
        SCOPED_TRACE(music::dump_json(staves));
        const auto window = api.read_music(json_obj({{"document", doc}, {"staves", staves}, {"include_ids", true}}));
        ASSERT_EQ(json_at(window, "ok"), true) << music::dump_json(window);
        const auto bar = window["measures"][0];
        ASSERT_TRUE(bar.contains("markings")) << music::dump_json(window);
        EXPECT_EQ(bar["markings"].size(), 1u) << music::dump_json(json_at(bar, "markings"));
        EXPECT_EQ(bar["markings"].elements()[0], expected);
        const auto summary = music::json_sv(json_at(window, "summary"));
        EXPECT_TRUE(summary.contains("  marks: inst(s1) @0 mp#P_A")) << summary;
    }
}

TEST_F(HostApiTest, PositionalMarkingsEditAndReopenThroughReturnedIds) {
    auto &api = session();
    const auto doc = short_score(api, 2);
    const auto phrase = api.write_phrase(
        json_obj({{"document", doc}, {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4 | G4:w"}})})}}));
    ASSERT_EQ(json_at(phrase, "ok"), true) << music::dump_json(phrase);
    const auto add = [](const Json &anchor, const char *type, const char *name, const char *value) {
        return json_obj({{"op", "add"},
                         {"anchor", anchor},
                         {"type", type},
                         {"props", music::json_array({json_obj({{"name", name}, {"value", value}})})}});
    };
    ok(api, "score_edit",
       edit_ops(doc, {add(pos(1), "Dynamic", "DYNAMIC_TYPE", "p"), add(pos(1, "1/4"), "Articulation", "symbol", "articStaccatoAbove"),
                      add(pos(1, "1/2"), "Harmony", "text", "Am"), add(pos(2), "Dynamic", "DYNAMIC_TYPE", "f"),
                      add(pos(2), "Fermata", "symbol", "fermataAbove"),
                      json_obj({{"op", "add_text"}, {"at", pos(1, "3/4")}, {"style", "lyrics_odd"}, {"text", "la"}}),
                      json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", pos(1)}, {"end", pos(1, "3/4")}}),
                      json_obj({{"op", "add_spanner"}, {"type", "HairPin"}, {"start", pos(1, "1/4")}, {"end", pos(2)}})}));

    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 2}, {"include_ids", true}}));
    ASSERT_EQ(json_at(window, "ok"), true) << music::dump_json(window);
    const auto &bars = json_at(window, "measures");
    const auto *piano = find_marking(bars[0], "value", "p");
    const auto *staccato = find_marking(bars[0], "symbol", "articStaccatoAbove");
    const auto *harmony = find_marking(bars[0], "text", "Am");
    const auto *lyric = find_marking(bars[0], "text", "la");
    const auto *forte = find_marking(bars[1], "value", "f");
    const auto *fermata = find_marking(bars[1], "symbol", "fermataAbove");
    for (const auto *found : {piano, staccato, harmony, lyric, forte, fermata}) {
        ASSERT_NE(found, nullptr) << music::dump_json(window);
        ASSERT_TRUE(found->contains("id")) << music::dump_json(*found);
    }
    EXPECT_EQ(json_at(*piano, "offset"), "0");
    EXPECT_EQ(json_at(*staccato, "offset"), "1/4");
    EXPECT_EQ(json_at(json_at(*staccato, "attachment"), "event"), json_at(json_at(json_at(bars[0], "voices")[0], "events")[1], "id"));
    EXPECT_EQ(json_at(*harmony, "offset"), "1/2");
    EXPECT_EQ(json_at(*lyric, "type"), "lyric");
    EXPECT_EQ(json_at(*lyric, "verse"), 1);
    EXPECT_EQ(json_at(*lyric, "offset"), "3/4");
    EXPECT_EQ(json_at(*fermata, "offset"), "0");
    const auto id_of = [](const Json *found) { return music::json_string(json_at(*found, "id")); };
    const auto piano_id = id_of(piano), fermata_id = id_of(fermata);
    const loia::Array survivors = {loia::Pair{id_of(staccato), "articStaccatoAbove"}, loia::Pair{id_of(harmony), "Am"},
                                   loia::Pair{id_of(lyric), "la"}, loia::Pair{id_of(forte), "f"}};

    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_property"}, {"target", idref(piano_id)}, {"property", "DYNAMIC_TYPE"}, {"value", "mp"}}),
                      json_obj({{"op", "remove"}, {"target", idref(fermata_id)}})}));
    const loia::Pair<engrave::Format, const char *> format_cases[] = {{engrave::Format::MSCX, "mscx"}, {engrave::Format::MSCZ, "mscz"}};
    for (const auto &[format, name] : format_cases) {
        SCOPED_TRACE(name);
        loia::String bytes;
        const auto saved = api.with_document(music::json_sv(doc), {}, [&](engrave::Document &d) -> music::api::Result<void> {
            auto bridged = music::api::engine_eh::export_score(d, {.format = format});
            if (!bridged) return loia::Unexpected(loia::move(bridged.error()));
            if (!*bridged) return loia::Unexpected(music::api::api_error(bridged->error()));
            bytes.assign(reinterpret_cast<const char *>((*bridged)->data()), (*bridged)->size());
            return {};
        });
        ASSERT_TRUE(saved) << saved.error().message.c_str();
        const auto reopened = json_at(ok(api, "score_open", json_obj({{"data", b64(bytes)}, {"format", name}})), "document");
        const auto after = api.read_music(json_obj({{"document", reopened}, {"count", 2}, {"include_ids", true}}));
        ASSERT_EQ(json_at(after, "ok"), true) << music::dump_json(after);
        const auto &restored = json_at(after, "measures");
        const auto *edited = find_marking(restored[0], "id", piano_id);
        ASSERT_NE(edited, nullptr) << music::dump_json(after);
        EXPECT_EQ(json_at(*edited, "value"), "mp");
        for (const auto &b : restored.elements()) {
            EXPECT_EQ(find_marking(b, "id", fermata_id), nullptr);
            EXPECT_EQ(find_marking(b, "symbol", "fermataAbove"), nullptr);
        }
        for (const auto &[id, value] : survivors) {
            const auto *kept = find_marking(restored[0], "id", id);
            if (!kept) kept = find_marking(restored[1], "id", id);
            ASSERT_NE(kept, nullptr) << id.c_str();
            const auto field = kept->contains("symbol") ? "symbol" : kept->contains("value") ? "value" : "text";
            EXPECT_EQ(json_at(*kept, field), value) << id.c_str();
        }
        const auto lines = after["spanners"].elements();
        EXPECT_EQ(loia::count_if(lines.begin(), lines.end(), [](const Json &s) { return json_at(s, "type") == "Slur"; }), 1u);
        EXPECT_EQ(loia::count_if(lines.begin(), lines.end(), [](const Json &s) { return json_at(s, "type") == "HairPin"; }), 1u);
        ok(api, "score_close", json_obj({{"document", reopened}}));
    }
}
