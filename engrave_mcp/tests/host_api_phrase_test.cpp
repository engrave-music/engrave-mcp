#include <initializer_list>

#include <loia/array.h>
#include <loia/fmt.h>
#include <loia/limits.h>
#include <loia/optional.h>
#include <loia/span.h>
#include <loia/variant.h>

#include "engine_eh_bridge.h"
#include "music_window.h"
#include "phrase.h"
#include "tests/host_api_test_support.h"

using namespace host_api_test;
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

namespace {

music::api::Result<engrave::Phrase> decode_lanes(const Json &lanes, const engrave::Outline &outline, engrave::ScoreSel score) {
    return music::api::decode_phrase(lanes.elements(), outline, score);
}

} // namespace

TEST(Phrase, CompactEntryAtPickupBoundary) {
    engrave::Outline outline{};
    outline.measure_count = 2;
    outline.measures =
        loia::Vec<engrave::MeasureInfo>::of(engrave::MeasureInfo{{}, 0, {0, 1}, {1, 4}}, engrave::MeasureInfo{{}, 1, {1, 4}, {1, 1}});
    const auto textual =
        music::parse_json(R"dsl([{"measure":1,"content":"acciac([D5 F#5]:e) [Eb4~ B#3]:q | 3:2([d36 d42]:e r:e Cb4:e)"}])dsl");
    ASSERT_TRUE(textual);
    auto phrase = decode_lanes(*textual, outline, {});
    ASSERT_TRUE(phrase) << phrase.error().message.c_str();
    ASSERT_EQ(phrase->lanes.size(), 1u);
    const auto &items = phrase->lanes.front().items;
    ASSERT_EQ(items.size(), 3u);
    const auto &chord = loia::get<engrave::PhraseEvent>(items[0]);
    ASSERT_EQ(chord.notes.size(), 2u);
    EXPECT_TRUE(chord.notes[0].tie_to_next);
    EXPECT_FALSE(chord.notes[1].tie_to_next);
    EXPECT_EQ(loia::get<engrave::SpelledPitch>(chord.notes[0].pitch).alter, -1);
    EXPECT_EQ(loia::get<engrave::SpelledPitch>(chord.notes[1].pitch).step, engrave::StepName::B);
    ASSERT_EQ(chord.before.size(), 1u);
    EXPECT_EQ(chord.before.front().kind, engrave::GraceKind::Acciaccatura);
    EXPECT_EQ(chord.before.front().notes.size(), 2u);
    EXPECT_TRUE(loia::holds_alternative<engrave::BarCheck>(items[1]));
    const auto &tuplet = loia::get<engrave::TupletGroup>(items[2]);
    EXPECT_EQ(tuplet.actual, 3);
    EXPECT_EQ(tuplet.normal, 2);
    ASSERT_EQ(tuplet.members.size(), 3u);
    ASSERT_EQ(tuplet.members[0].notes.size(), 2u);
    EXPECT_EQ(loia::get<engrave::DrumKey>(tuplet.members[0].notes[1].pitch).key, 42);
    EXPECT_TRUE(tuplet.members[1].notes.empty());
}

TEST(Phrase, BadTokensIdentifyTheirLaneAndExpectedSyntax) {
    const engrave::Outline outline{.measure_count = 1,
                                   .measures = loia::Vec<engrave::MeasureInfo>::of(engrave::MeasureInfo{{}, 0, {0, 1}, {1, 1}})};
    auto decode = [&](loia::StrView content) {
        return decode_lanes(music::json_array({json_obj({{"measure", 1}, {"content", content}})}), outline, {});
    };
    auto rejects = [&](loia::StrView content, loia::StrView location, loia::StrView expected) {
        const auto decoded = decode(content);
        ASSERT_FALSE(decoded) << content;
        const auto &message = decoded.error().message;
        EXPECT_TRUE(message.starts_with(loia::format("lanes[0].content ({}): ", location))) << message.c_str();
        EXPECT_TRUE(message.contains(expected)) << message.c_str();
    };
    rejects("C4 q4", "item 1, token 'q4'", "expected a spelled pitch such as Eb4, drum d36, or rest r");
    rejects("C4:q D4:q [C4 q]", "item 2, token 'q'", "expected a spelled pitch such as Eb4, drum d36, or rest r");
    rejects("C0004", "item 0, token 'C0004'", "canonical decimal integer");
    rejects("C-0", "item 0, token 'C-0'", "canonical decimal integer");
    rejects("d128", "item 0, token 'd128'", "d0 to d127");
    rejects("[C4 d36]", "item 0, token 'd36'", "all spelled pitches or all drum keys");
    rejects("D4:q...", "item 0, token 'q...'", "at most two duration dots");
    rejects("D4:01/8", "item 0, token '01/8'", "canonical decimal terms");
    rejects("3:02(A4:e G4:e F4:e)", "item 0, token '02'", "positive canonical decimal integer");
    rejects("3:2(A4:e |", "item 0, member 1, token '|'", "a note, chord, or rest");
    rejects("acciac D5", "item 0, token 'D5'", "expected '('");
    rejects("C4 after8(D5", "item 0, end of content", "expected ')'");
    rejects("r~", "item 0, token '~'", "rests cannot be tied");
    rejects("r:q~", "item 0, token '~'", "rests cannot be tied");
    rejects("acciac(D5~) C4", "item 0, token '~'", "no tie on a grace note or chord");
    rejects("acciac([D5 E5]~) C4", "item 0, token '~'", "no tie on a grace note or chord");
    rejects("acciac(D5:e~) C4", "item 0, token '~'", "no tie on a grace note or chord");
    rejects(loia::String("C4 ") + loia::String("\0oops", 5), "item 1, token '\\u0000oops'",
            "expected a spelled pitch such as Eb4, drum d36, or rest r");

    loia::String long_token;
    for (int i = 0; i < 40; ++i) long_token += "\xc3\xa9";
    const auto decoded = decode(long_token);
    ASSERT_FALSE(decoded);
    const auto &message = decoded.error().message;
    const loia::StrView prefix = "lanes[0].content (item 0, token '";
    ASSERT_TRUE(message.starts_with(prefix)) << message.c_str();
    const auto end = message.find("'): ", prefix.size());
    ASSERT_TRUE(end.has_value()) << message.c_str();
    const auto snippet = message.view().substr(prefix.size(), *end - prefix.size());
    EXPECT_LE(snippet.size(), 32u);
    EXPECT_TRUE(snippet.contains("..."));
    EXPECT_TRUE(music::valid_utf8(snippet));

    EXPECT_TRUE(decode(loia::String::repeated(' ', 65534) + "C4"));
    const auto oversized = decode(loia::String::repeated(' ', 65535) + "C4");
    ASSERT_FALSE(oversized);
    EXPECT_TRUE(oversized.error().message.contains("65536 Unicode characters"));
}

TEST(Phrase, AllGraceDefaultsAndDurationSuffixes) {
    using namespace engrave;
    const Outline outline{.measure_count = 1, .measures = loia::Vec<MeasureInfo>::of(MeasureInfo{{}, 0, {0, 1}, {1, 1}})};
    const auto lanes = music::parse_json(
        R"dsl([{"measure":1,"content":"acciac(D5) appog(E5) grace4(F5) grace16(G5) grace32(A5) [Cbbb4 C###5]~:h.. after8(B4) after16(A4) after32(G4) r:3/8 r:w r:q. r:e r:s r:32 r:64"}])dsl");
    ASSERT_TRUE(lanes);
    const auto phrase = decode_lanes(*lanes, outline, {});
    ASSERT_TRUE(phrase) << phrase.error().message.c_str();
    const auto &items = phrase->lanes[0].items;
    const auto &chord = loia::get<PhraseEvent>(items[0]);
    ASSERT_EQ(chord.notes.size(), 2u);
    EXPECT_TRUE(chord.notes[0].tie_to_next);
    EXPECT_TRUE(chord.notes[1].tie_to_next);
    EXPECT_EQ(loia::get<SpelledPitch>(chord.notes[0].pitch).alter, -3);
    EXPECT_EQ(loia::get<SpelledPitch>(chord.notes[1].pitch).alter, 3);
    const auto check_graces = [](const auto &graces, std::initializer_list<int> denominators) {
        ASSERT_EQ(graces.size(), denominators.size());
        loia::usize i = 0;
        for (const auto denominator : denominators) {
            EXPECT_EQ(graces[i].written_duration.num, 1);
            EXPECT_EQ(graces[i].written_duration.den, denominator);
            ++i;
        }
    };
    check_graces(chord.before, {8, 8, 4, 16, 32});
    check_graces(chord.after, {8, 16, 32});
    constexpr loia::Array expected = {Fraction{7, 8}, Fraction{3, 8},  Fraction{1, 1},  Fraction{3, 8},
                                      Fraction{1, 8}, Fraction{1, 16}, Fraction{1, 32}, Fraction{1, 64}};
    ASSERT_EQ(items.size(), expected.size());
    for (loia::usize i = 0; i < items.size(); ++i) {
        const auto actual = loia::get<PhraseEvent>(items[i]).written_duration;
        EXPECT_EQ(actual.num, expected[i].num);
        EXPECT_EQ(actual.den, expected[i].den);
    }
}

TEST(Phrase, AtomicWritesPreserveNotation) {
    ASSERT_FALSE(g_args.empty());
    engrave::EngineOptions options;
    options.resources = require_fs(engrave::fs::absolute(g_args.front()), "absolute resources");
    auto engine_bridged = music::api::engine_eh::create_engine(options);
    ASSERT_TRUE(engine_bridged) << engine_bridged.error().message.c_str();
    ASSERT_TRUE(*engine_bridged) << engine_bridged->error().message.c_str();
    auto &engine = **engine_bridged;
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
    auto check_readback = [&](loia::StrView source, const char *content, bool drums) {
        auto bytes = loia::as_bytes(loia::Span<const char>(source.data(), source.size()));
        auto doc_bridged = music::api::engine_eh::open(*engine, bytes, {.format = engrave::Format::MSCX});
        ASSERT_TRUE(doc_bridged) << doc_bridged.error().message.c_str();
        ASSERT_TRUE(*doc_bridged) << doc_bridged->error().message.c_str();
        auto &doc = **doc_bridged;
        auto outline_bridged = music::api::engine_eh::outline(*doc);
        ASSERT_TRUE(outline_bridged) << outline_bridged.error().message.c_str();
        ASSERT_TRUE(*outline_bridged) << outline_bridged->error().message.c_str();
        auto &outline = **outline_bridged;
        const Json lane = json_obj({{"measure", 1}, {"pitch_mode", "written"}, {"content", content}});
        auto phrase = decode_lanes(music::json_array({lane}), outline, {});
        ASSERT_TRUE(phrase) << phrase.error().message.c_str();
        auto edit_bridged = music::api::engine_eh::write_phrase(*doc, *phrase, {1, engrave::EditMode::Atomic});
        ASSERT_TRUE(edit_bridged) << edit_bridged.error().message.c_str();
        ASSERT_TRUE(*edit_bridged) << edit_bridged->error().message.c_str();
        ASSERT_FALSE((*edit_bridged)->rejection) << (*edit_bridged)->rejection->error.message.c_str();
        auto read_bridged = music::api::engine_eh::read_music(*doc, {.measure_count = outline.measure_count});
        ASSERT_TRUE(read_bridged) << read_bridged.error().message.c_str();
        ASSERT_TRUE(*read_bridged) << read_bridged->error().message.c_str();
        auto window = music::api::music_result(**read_bridged, false);
        const auto note = window["measures"][0]["voices"][0]["events"][0]["notes"][0];
        if (drums) {
            EXPECT_EQ(json_at(note, "drum"), 36);
            EXPECT_EQ(json_at(note, "kit_name"), "Custom low drum");
        } else {
            EXPECT_EQ(json_at(note, "written"), "B#3");
            EXPECT_NE(json_at(note, "concert"), json_at(note, "written"));
            EXPECT_EQ(json_at(window, "tuplets").size(), 1u);
            const auto principal = window["measures"][1]["voices"][0]["events"][4];
            EXPECT_EQ(json_at(principal["grace_before"][0], "duration"), "1/8");
            EXPECT_EQ(json_at(principal["grace_before"][1], "duration"), "1/16");
            EXPECT_EQ(json_at(principal["grace_after"][0], "duration"), "1/16");
        }
    };
    check_readback(clarinet, "[B#3 Eb4~]:e | [Cb4 Eb4] 3:2(A4:e G4:e F4:e) acciac(D5) grace16(F5) C4 after16(E5)", false);
    check_readback(kit, "d36:e r:e", true);
}

TEST_F(HostApiTest, HostTripleAccidentalsAndBarDiagnostics) {
    auto &host = session();
    const auto document = json_at(ok(host, "score_create", music::make_object()), "document");
    auto write = [&](loia::StrView content, loia::StrView offset = "0") {
        return host.write_phrase(
            json_obj({{"document", document},
                      {"lanes", music::json_array({json_obj({{"measure", 1}, {"offset", offset}, {"content", content}})})}}));
    };
    const auto legacy = host.write_phrase(
        json_obj({{"document", document}, {"lanes", *music::parse_json(R"([{"measure":1,"events":[{"pitches":["C4"]}]}])")}}));
    ASSERT_FALSE(json_as<bool>(json_at(legacy, "ok")));
    EXPECT_EQ(json_at(json_at(legacy, "error"), "code"), "InvalidArgument");
    EXPECT_TRUE(music::json_sv(json_at(json_at(legacy, "error"), "message")).starts_with("lanes[0].events:"));
    const auto bad_token = write("C4 q4");
    ASSERT_FALSE(json_as<bool>(json_at(bad_token, "ok")));
    EXPECT_EQ(json_at(json_at(bad_token, "error"), "code"), "InvalidArgument");
    EXPECT_EQ(json_at(json_at(bad_token, "error"), "message"),
              "lanes[0].content (item 1, token 'q4'): invalid pitch; expected a spelled pitch such as Eb4, drum d36, or rest r");

    const auto bad = write("C###4:w | C4:1/3");
    ASSERT_FALSE(json_as<bool>(json_at(bad, "ok")));
    EXPECT_TRUE(music::json_sv(json_at(json_at(bad, "error"), "message")).starts_with("lane 0, item 2: "));
    EXPECT_FALSE(json_at(bad, "error").contains("op_index"));
    const auto entry = write("C###4");
    ASSERT_TRUE(json_as<bool>(json_at(entry, "ok"))) << music::dump_json(entry);
    const auto inside_note = write("F4", "1/8");
    ASSERT_FALSE(json_as<bool>(json_at(inside_note, "ok")));
    const auto &rejection = json_at(inside_note, "error");
    EXPECT_TRUE(music::json_sv(json_at(rejection, "message")).starts_with("lane 0, item 0: "));
    EXPECT_TRUE(music::json_sv(json_at(rejection, "message")).contains("inside a sounding event"));
    EXPECT_FALSE(rejection.contains("op_index"));

    const auto next_entry = write("C###4", "1/4");
    ASSERT_TRUE(json_as<bool>(json_at(next_entry, "ok"))) << music::dump_json(next_entry);
    auto read_first = [&] { return host.read_music(json_obj({{"document", document}, {"count", 1}, {"include_ids", true}})); };
    const auto window = read_first();
    EXPECT_EQ(json_at(window, "score"), "master");
    EXPECT_TRUE(json_at(window, "excerpt").is_null());
    const auto &events = json_at(json_at(json_at(window, "measures")[0], "voices")[0], "events");
    EXPECT_EQ(json_at(events[1]["notes"][0], "concert"), "C###4");
    const auto note = events[0]["notes"][0];
    ASSERT_EQ(json_at(note, "concert"), "C###4");
    auto set_pitch = [&](int pitch, int tpc) {
        ok(host, "score_edit",
           json_obj({{"document", document},
                     {"ops", music::json_array(
                                 {json_obj({{"op", "set_pitch"}, {"note", json_at(note, "id")}, {"pitch", pitch}, {"tpc", tpc}})})}}));
    };
    set_pitch(60, 14);
    set_pitch(63, 35);
    const auto edited = read_first();
    EXPECT_EQ(json_at(json_at(json_at(json_at(json_at(edited, "measures")[0], "voices")[0], "events")[0], "notes")[0], "concert"), "C###4");
}

TEST(MusicWindow, NestedGroupsGapsAndNotation) {
    using namespace engrave;
    const ElementId bar_id{0, 1}, first_group{0, 2}, inner_group{0, 3}, excerpt{0, 4};
    const ElementId event_id{0, 5}, note_id{0, 6}, spanner_id{0, 7}, volta_id{0, 8}, tie_id{0, 9}, hairpin_id{0, 10}, coda_id{0, 11};
    const MeasureInfo bar{bar_id, 0, {0, 1}, {1, 1}};
    auto note = [](StepName step, int octave, ElementId id = {}) {
        const SpelledPitch pitch{step, 0, octave};
        return NoteMusic{id, PitchedNote{0, pitch, pitch}};
    };
    auto tied = note(StepName::E, 4, note_id);
    tied.outgoing = TieLink{tie_id};
    const ChordMusic main{
        loia::Vec<NoteMusic>::of(tied),
        loia::Vec<GraceMusic>::of(GraceMusic{ElementId{}, GraceKind::Acciaccatura, {1, 8}, loia::Vec<NoteMusic>::of(note(StepName::D, 5))}),
        loia::Vec<GraceMusic>::of(
            GraceMusic{ElementId{}, GraceKind::Grace16After, {1, 16}, loia::Vec<NoteMusic>::of(note(StepName::D, 5))})};
    const ChordMusic drums{loia::Vec<NoteMusic>::of(NoteMusic{{}, DrumNote{36}}, NoteMusic{{}, DrumNote{42}})};
    const Position start{bar_id, {1, 8}, 0, 0, 0}, end{bar_id, {1, 1}, 0, 0, 0};
    MusicWindow window{
        .score = {excerpt},
        .revision = 7,
        .measures = loia::Vec<MeasureMusic>::of(MeasureMusic{
            bar,
            true,
            true,
            3,
            loia::Vec<SignatureInfo>::of(SignatureInfo{"TimeSig", {0, 1}, 0, Fraction{4, 4}}, SignatureInfo{"KeySig", {0, 1}, 0, {}, -2},
                                         SignatureInfo{"Tempo", {1, 4}, -1, {}, 0, 96}),
            loia::Vec<VoiceEvents>::of(
                VoiceEvents{0, 0,
                            loia::Vec<MusicEvent>::of(
                                MusicEvent{event_id, {1, 8}, {1, 8}, {1, 12}, loia::Vec<ElementId>::of(first_group), main},
                                MusicEvent{{}, {5, 24}, {1, 8}, {1, 20}, loia::Vec<ElementId>::of(first_group, inner_group), drums},
                                MusicEvent{{}, {1, 2}, {1, 4}, {1, 4}, {}, RestMusic{true, 2}})}),
            {}}),
        .tuplets = loia::Vec<TupletMusic>::of(TupletMusic{first_group, 3, 2, {1, 8}}, TupletMusic{inner_group, 5, 3, {1, 8}}),
        .spanners =
            loia::Vec<SpanMusic>::of(SpanMusic{spanner_id, "Slur", {}, start, end},
                                     SpanMusic{hairpin_id, "HairPin", "crescendo", start, end, {}, {}, SpanDetail{.text = "poco a poco"}}),
        .voltas = loia::Vec<VoltaMusic>::of(VoltaMusic{SpanMusic{volta_id, "Volta", {}, start, end}, loia::Vec<int>::of(1, 2), true},
                                            VoltaMusic{SpanMusic{coda_id, "Volta", {}, end, end}, loia::Vec<int>::of(3), false})};
    const auto result = music::api::music_result(window, false);
    EXPECT_EQ(json_at(result, "score"), "excerpt");
    EXPECT_EQ(json_at(result, "excerpt"), to_string(excerpt));
    const auto summary = music::json_sv(json_at(result, "summary"));
    EXPECT_TRUE(summary.starts_with(loia::format("Excerpt {}\nBar 1 len=1/1 |:", to_string(excerpt))));
    EXPECT_TRUE(summary.contains("time(s1)=4/4@0 key(s1)=-2@0 tempo=96bpm@1/4"));
    EXPECT_TRUE(summary.contains("s1v1 @1/8 3:2(acciac(D5:1/8) E4~:1/8 after16(D5:1/16) 5:3([d36 d42]:1/8)) "
                                 "@1/2 repeat(2):1/4 :|x3"));
    EXPECT_TRUE(summary.contains(
        "\nSpanners: Slur 1@1/8(s1v1)-1@1/1(s1v1) \xc2\xb7 HairPin(crescendo) 1@1/8(s1v1)-1@1/1(s1v1) text=\"poco a poco\"\n"
        "Voltas: Volta 1@1/8(s1v1)-1@1/1(s1v1) endings=[1,2] closed \xc2\xb7 Volta 1@1/1(s1v1)-1@1/1(s1v1) endings=[3] open"));
    const auto tagged = music::json_string(json_at(music::api::music_result(window, true), "summary"));
    for (auto id : {bar_id, first_group, inner_group, event_id, note_id, tie_id, spanner_id, volta_id, hairpin_id, coda_id}) {
        EXPECT_TRUE(tagged.contains(loia::format("#{}", to_string(id))));
    }

    window.measures[0].voices[0].events[0].elapsed_duration = {1, 24};
    const auto stretched = music::json_string(json_at(music::api::music_result(window, false), "summary"));
    EXPECT_TRUE(stretched.contains("after16(D5:1/16)(elapsed=1/24)"));

    auto &events = window.measures[0].voices[0].events;
    events.reserve(4000);
    while (events.size() < 4000) events.push_back(MusicEvent{{}, {}, {1, 4}, {1, 4}, {}, main});
    const auto truncated = music::api::music_result(window, true);
    const auto text = music::json_sv(json_at(truncated, "summary"));
    EXPECT_LE(text.size(), 32768u);
    EXPECT_TRUE(text.ends_with("\n... [truncated]"));
    EXPECT_EQ(json_at(json_at(json_at(truncated, "measures")[0], "voices")[0], "events").size(), 4000u);
}

TEST(MusicWindow, SummaryEscapesAuthoredTextAndKeepsItsCap) {
    using namespace engrave;
    const ElementId bar_id{0, 1}, later_id{0, 2}, missing{0, 99}, event_id{0, 3}, grace_id{0, 4}, mark_id{0, 5}, tempo_id{0, 6},
        span_id{0, 7};
    const MeasureInfo bar{bar_id, 0, {0, 1}, {1, 1}}, later{later_id, 1, {1, 1}, {1, 1}};
    MusicWindow window{
        .staves = loia::Vec<StaffContext>::of(StaffContext{0, "Pi\nano", "piano", {4, 4}, 0, {}, false, "G"}),
        .measures = loia::Vec<MeasureMusic>::of(
            MeasureMusic{
                bar,
                false,
                false,
                2,
                loia::Vec<SignatureInfo>::of(SignatureInfo{"Tempo", {0, 1}, -1, {}, 0, 90, "Allegro\r\t\"vivo\"", tempo_id}),
                {},
                loia::Vec<MarkMusic>::of(
                    MarkMusic{
                        mark_id, {0, 1}, MarkScope::STAFF, 0, -1, loia::nullopt, TextMark{TextMark::Kind::STAFF, "x\nBar 99 len=4/4"}},
                    MarkMusic{{},
                              {1, 4},
                              MarkScope::VOICE,
                              0,
                              0,
                              MarkAttachment{event_id, GraceAttachment{true, 1, grace_id}},
                              LyricMark{0, "say \"hi\" \\ bye", "single"}},
                    MarkMusic{{},
                              {1, 2},
                              MarkScope::VOICE,
                              0,
                              1,
                              MarkAttachment{event_id},
                              TremoloMark{"c8", true, loia::nullopt, Position{missing, {1, 2}, 0, 0}}},
                    MarkMusic{{}, {1, 2}, MarkScope::SYSTEM, -1, -1, loia::nullopt, HarmonyMark{"C\x01"}})},
            MeasureMusic{later}),
        .spanners = loia::Vec<SpanMusic>::of(SpanMusic{span_id,
                                                       "TextLine",
                                                       {},
                                                       {bar_id, {0, 1}, 0, 0, 0},
                                                       {missing, {0, 1}},
                                                       {},
                                                       {},
                                                       SpanDetail{.begin_text = "a\xe2\x80\xa8"
                                                                                "Bar 98"}})};

    const auto plain = music::api::music_result(window, false);
    const auto text = music::json_sv(json_at(plain, "summary"));
    for (loia::usize start = 0; start < text.size();) {
        const auto end = text.find('\n', start).value_or(text.size());
        const auto line = text.substr(start, end - start);
        EXPECT_TRUE(line.starts_with("Staff ") || line.starts_with("Bar ") || line.starts_with("  ") || line.starts_with("Spanners:"))
            << line;
        start = end + 1;
    }
    for (const auto *part :
         {R"(Staff 1 Pi\nano clef=G time=4/4 key=0)", R"(tempo="Allegro\r\t\"vivo\"" 90bpm@0)", R"(s1 @0 staff_text "x\nBar 99 len=4/4")",
          R"(s1v1 @1/4 grace(after:2) lyric[1] "say \"hi\" \\ bye")", R"(s1v2 @1/2 tremolo(c8)-?@1/2(s1v1))", R"(@1/2 harmony "C\u0001")",
          R"(TextLine 1@0(s1v1)-?@0(s1v1) begin_text="a\u2028Bar 98")"}) {
        EXPECT_TRUE(text.contains(part)) << part << "\n" << text;
    }
    const auto &marks = json_at(json_at(plain, "measures")[0], "markings");
    EXPECT_EQ(json_at(marks[0], "text"), "x\nBar 99 len=4/4");
    EXPECT_FALSE(marks[0].contains("id"));
    EXPECT_EQ(json_at(marks[1], "attachment"), json_obj({{"grace", json_obj({{"side", "after"}, {"ordinal", 2}})}}));
    EXPECT_FALSE(marks[1].contains("syllabic"));
    EXPECT_FALSE(marks[2].contains("attachment"));
    EXPECT_TRUE(json_at(json_at(marks[2], "end"), "measure").is_null());
    EXPECT_EQ(marks.elements()[3], json_obj({{"offset", "1/2"}, {"scope", "system"}, {"type", "harmony"}, {"text", "C\x01"}}));
    EXPECT_FALSE(json_at(plain, "measures")[1].contains("markings"));
    EXPECT_TRUE(json_at(json_at(json_at(plain, "spanners")[0], "end"), "measure").is_null());
    EXPECT_EQ(json_at(json_at(plain, "spanners")[0], "begin_text"), "a\xe2\x80\xa8"
                                                                    "Bar 98");

    const auto tagged = music::api::music_result(window, true);
    const auto &tagged_marks = json_at(json_at(tagged, "measures")[0], "markings");
    EXPECT_EQ(
        json_at(tagged_marks[1], "attachment"),
        json_obj({{"event", to_string(event_id)}, {"grace", json_obj({{"side", "after"}, {"ordinal", 2}, {"id", to_string(grace_id)}})}}));
    EXPECT_EQ(json_at(tagged_marks[2], "attachment"), json_obj({{"event", to_string(event_id)}}));
    const auto ids = music::json_sv(json_at(tagged, "summary"));
    EXPECT_TRUE(ids.contains(loia::format(R"(staff_text "x\nBar 99 len=4/4"#{})", to_string(mark_id)))) << ids;
    EXPECT_TRUE(ids.contains(loia::format("90bpm@0#{}", to_string(tempo_id)))) << ids;

    auto &dense = window.measures[0].markings;
    dense.reserve(4000);
    while (dense.size() < 4000) {
        dense.push_back(MarkMusic{
            {}, {0, 1}, MarkScope::STAFF, 0, -1, loia::nullopt, TextMark{TextMark::Kind::EXPRESSION, "\xc3\xa9\xc3\xa9\xc3\xa9"}});
    }
    const auto truncated = music::api::music_result(window, false);
    const auto capped = music::json_sv(json_at(truncated, "summary"));
    EXPECT_LE(capped.size(), 32768u);
    EXPECT_TRUE(capped.ends_with("\n... [truncated]"));
    EXPECT_TRUE(music::valid_utf8(capped));
    EXPECT_EQ(json_at(json_at(truncated, "measures")[0], "markings").size(), 4000u);
}

TEST(MusicWindow, TracklessRowsInstrumentScopeAndVoicelessRepeatEnd) {
    using namespace engrave;
    const ElementId bar_id{0, 1}, span_id{0, 2};
    const MeasureInfo bar{bar_id, 0, {0, 1}, {1, 1}};
    const MusicWindow window{
        .staves = loia::Vec<StaffContext>::of(StaffContext{1, "Piano", "piano", {4, 4}, 0, {}, false, "F"}),
        .measures = loia::Vec<MeasureMusic>::of(
            MeasureMusic{bar,
                         false,
                         true,
                         2,
                         loia::Vec<SignatureInfo>::of(SignatureInfo{"Tempo", {0, 1}, -1, {}, 0, 72}),
                         {},
                         loia::Vec<MarkMusic>::of(
                             MarkMusic{{}, {0, 1}, MarkScope::INSTRUMENT, 0, -1, loia::nullopt, DynamicMark{"p"}},
                             MarkMusic{{}, {1, 2}, MarkScope::SYSTEM, -1, -1, loia::nullopt, TextMark{TextMark::Kind::REHEARSAL, "B"}})}),
        .spanners = loia::Vec<SpanMusic>::of(SpanMusic{span_id, "TextLine", {}, {bar_id, {0, 1}, -1, -1, 0}, {bar_id, {1, 2}, 1, -1, 0}})};
    const auto result = music::api::music_result(window, false);

    const auto row = result["measures"][0];
    EXPECT_TRUE(json_at(row["signature_changes"][0], "staff").is_null()) << music::dump_json(*row.ptr());
    EXPECT_EQ(row["markings"].elements()[0],
              json_obj({{"offset", "0"}, {"scope", "instrument"}, {"staff", 1}, {"type", "dynamic"}, {"value", "p"}}));
    EXPECT_EQ(json_at(json_at(result, "spanners")[0], "start"),
              json_obj({{"measure", 1}, {"offset", "0"}, {"staff", nullptr}, {"voice", nullptr}}));
    EXPECT_EQ(json_at(json_at(result, "spanners")[0], "end"),
              json_obj({{"measure", 1}, {"offset", "1/2"}, {"staff", 2}, {"voice", nullptr}}));

    const auto text = music::json_sv(json_at(result, "summary"));
    EXPECT_EQ(text, "Staff 2 Piano clef=F time=4/4 key=0\n"
                    "Bar 1 len=1/1 tempo=72bpm@0 :|\n"
                    "  marks: inst(s1) @0 p \xc2\xb7 @1/2 rehearsal_mark \"B\"\n"
                    "Spanners: TextLine 1@0-1@1/2(s2)");
}

TEST(MusicWindow, LastLyricVerseNumbersPastInt32) {
    using namespace engrave;
    const MeasureInfo bar{ElementId{0, 1}, 0, {0, 1}, {1, 1}};
    const MusicWindow window{
        .measures = loia::Vec<MeasureMusic>::of(
            MeasureMusic{bar,
                         false,
                         false,
                         2,
                         {},
                         {},
                         loia::Vec<MarkMusic>::of(MarkMusic{
                             {}, {0, 1}, MarkScope::VOICE, 0, 0, loia::nullopt, LyricMark{loia::max_value<int>(), "la", "single"}})})};
    const auto result = music::api::music_result(window, false);
    EXPECT_EQ(json_at(json_at(json_at(result, "measures")[0], "markings")[0], "verse"), Json(loia::i64{2147483648}));
    const auto summary = music::json_sv(json_at(result, "summary"));
    EXPECT_TRUE(summary.contains("s1v1 @0 lyric[2147483648] \"la\"")) << summary;
}

TEST(MusicWindow, SummaryRepairsInvalidUtf8BeforeItsCap) {
    using namespace engrave;
    const ElementId bar_id{0, 1};
    const MeasureInfo bar{bar_id, 0, {0, 1}, {1, 1}};
    const auto text_mark = [](loia::StrView text) {
        return MarkMusic{{}, {0, 1}, MarkScope::SYSTEM, -1, -1, loia::nullopt, TextMark{TextMark::Kind::SYSTEM, loia::String(text)}};
    };
    // Each invalid byte serializes as a 3-byte U+FFFD; the long run straddles the 32,768-byte cut.
    const loia::String bad_cases[] = {loia::String("x\xff\xc3y"), loia::String::repeated('\xff', 40000),
                                      loia::String::repeated('a', 32700) + loia::String::repeated('\xfe', 200)};
    for (const auto &bad : bad_cases) {
        MusicWindow window{
            .measures = loia::Vec<MeasureMusic>::of(MeasureMusic{bar, false, false, 2, {}, {}, loia::Vec<MarkMusic>::of(text_mark(bad))})};
        const auto result = music::api::music_result(window, false);
        const auto wire = music::parse_json(music::dump_json(result));
        ASSERT_TRUE(wire);
        const auto summary = music::json_sv(json_at(*wire, "summary"));
        EXPECT_TRUE(music::valid_utf8(summary));
        EXPECT_LE(summary.size(), 32768u);
        EXPECT_EQ(summary, music::json_sv(json_at(result, "summary")));
        if (bad.size() < 10) {
            EXPECT_TRUE(summary.contains("system_text \"x\xef\xbf\xbd\xef\xbf\xbdy\"")) << summary;
        } else {
            EXPECT_TRUE(summary.ends_with("\n... [truncated]"));
        }
    }
}
