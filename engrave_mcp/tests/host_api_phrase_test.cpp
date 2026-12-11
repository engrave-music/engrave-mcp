#include <loia/macros/test.h>

import engrave;
import engrave.fs;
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

TEST("Phrase/CompactEntryAtPickupBoundary") {
    const auto textual =
        music::parse_json(R"dsl([{"measure":1,"content":"acciac([D5 F#5]:e) [Eb4~ B#3]:q | 3:2([d36 d42]:e r:e Cb4:e)"}])dsl");
    REQUIRE(textual);
    auto phrase = music::api::decode_phrase(textual->elements(), {});
    REQUIRE(phrase, "{}", phrase.error().message.c_str());
    REQUIRE(phrase->lanes.size() == 1u);
    const auto &items = phrase->lanes.front().items;
    REQUIRE(items.size() == 3u);
    const auto &chord = loia::get<engrave::PhraseEvent>(items[0]);
    REQUIRE(chord.notes.size() == 2u);
    CHECK(chord.notes[0].tie_to_next);
    CHECK(!chord.notes[1].tie_to_next);
    CHECK(loia::get<engrave::SpelledPitch>(chord.notes[0].pitch).alter == -1);
    CHECK(loia::get<engrave::SpelledPitch>(chord.notes[1].pitch).step == engrave::StepName::B);
    REQUIRE(chord.before.size() == 1u);
    CHECK(chord.before.front().kind == engrave::GraceKind::Acciaccatura);
    CHECK(chord.before.front().notes.size() == 2u);
    CHECK(loia::holds_alternative<engrave::BarCheck>(items[1]));
    const auto &tuplet = loia::get<engrave::TupletGroup>(items[2]);
    CHECK(tuplet.actual == 3);
    CHECK(tuplet.normal == 2);
    REQUIRE(tuplet.members.size() == 3u);
    REQUIRE(tuplet.members[0].notes.size() == 2u);
    CHECK(loia::get<engrave::DrumKey>(tuplet.members[0].notes[1].pitch).key == 42);
    CHECK(tuplet.members[1].notes.empty());
}

TEST("Phrase/BadTokensIdentifyTheirLaneAndExpectedSyntax") {
    auto decode = [&](loia::StrView content) {
        const auto lanes = music::json_array({json_obj({{"measure", 1}, {"content", content}})});
        return music::api::decode_phrase(lanes.elements(), {});
    };
    auto rejects = [&](loia::StrView content, loia::StrView location, loia::StrView expected) {
        const auto decoded = decode(content);
        REQUIRE(!decoded, "{}", content);
        const auto &message = decoded.error().message;
        CHECK(message.starts_with(loia::format("lanes[0].content ({}): ", location)), "{}", message.c_str());
        CHECK(message.contains(expected), "{}", message.c_str());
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
    REQUIRE(!decoded);
    const auto &message = decoded.error().message;
    const loia::StrView prefix = "lanes[0].content (item 0, token '";
    REQUIRE(message.starts_with(prefix), "{}", message.c_str());
    const auto end = message.find("'): ", prefix.size());
    REQUIRE(end.has_value(), "{}", message.c_str());
    const auto snippet = message.view().substr(prefix.size(), *end - prefix.size());
    CHECK(snippet.size() <= 32u);
    CHECK(snippet.contains("..."));
    CHECK(music::valid_utf8(snippet));

    CHECK(decode(loia::String::repeated(' ', 65534) + "C4"));
    const auto oversized = decode(loia::String::repeated(' ', 65535) + "C4");
    REQUIRE(!oversized);
    CHECK(oversized.error().message.contains("65536 Unicode characters"));
}

TEST("Phrase/AllGraceDefaultsAndDurationSuffixes") {
    using namespace engrave;
    const auto lanes = music::parse_json(
        R"dsl([{"measure":1,"content":"acciac(D5) appog(E5) grace4(F5) grace16(G5) grace32(A5) [Cbbb4 C###5]~:h.. after8(B4) after16(A4) after32(G4) r:3/8 r:w r:q. r:e r:s r:32 r:64"}])dsl");
    REQUIRE(lanes);
    const auto phrase = music::api::decode_phrase(lanes->elements(), {});
    REQUIRE(phrase, "{}", phrase.error().message.c_str());
    const auto &items = phrase->lanes[0].items;
    const auto &chord = loia::get<PhraseEvent>(items[0]);
    REQUIRE(chord.notes.size() == 2u);
    CHECK(chord.notes[0].tie_to_next);
    CHECK(chord.notes[1].tie_to_next);
    CHECK(loia::get<SpelledPitch>(chord.notes[0].pitch).alter == -3);
    CHECK(loia::get<SpelledPitch>(chord.notes[1].pitch).alter == 3);
    const auto check_graces = []<loia::usize N>(const auto &graces, const int (&denominators)[N]) {
        REQUIRE(graces.size() == N);
        loia::usize i = 0;
        for (const auto denominator : denominators) {
            CHECK(graces[i].written_duration.num == 1);
            CHECK(graces[i].written_duration.den == denominator);
            ++i;
        }
    };
    check_graces(chord.before, {8, 8, 4, 16, 32});
    check_graces(chord.after, {8, 16, 32});
    constexpr loia::Array expected = {Fraction{7, 8}, Fraction{3, 8},  Fraction{1, 1},  Fraction{3, 8},
                                      Fraction{1, 8}, Fraction{1, 16}, Fraction{1, 32}, Fraction{1, 64}};
    REQUIRE(items.size() == expected.size());
    for (loia::usize i = 0; i < items.size(); ++i) {
        const auto actual = loia::get<PhraseEvent>(items[i]).written_duration;
        CHECK(actual.num == expected[i].num);
        CHECK(actual.den == expected[i].den);
    }
}

TEST("Phrase/AtomicWritesPreserveNotation") {
    REQUIRE(!g_args.empty());
    engrave::EngineOptions options;
    options.resources = require_fs(engrave::fs::absolute(g_args.front()), "absolute resources");
    auto engine_res = engrave::Engine::create(options);
    REQUIRE(engine_res, "{}", engine_res.error().message.c_str());
    auto &engine = *engine_res;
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
        auto doc_res = engine->open(bytes, {.format = engrave::Format::MSCX});
        REQUIRE(doc_res, "{}", doc_res.error().message.c_str());
        auto &doc = *doc_res;
        const auto ids = doc->measure_ids();
        REQUIRE(ids, "{}", ids.error().message);
        const Json lanes = music::json_array(json_obj({{"measure", 1}, {"pitch_mode", "written"}, {"content", content}}));
        auto phrase = music::api::decode_phrase(lanes.elements(), {});
        REQUIRE(phrase, "{}", phrase.error().message.c_str());
        REQUIRE(music::api::resolve_phrase_measures(*phrase, *ids));
        auto edit_res = doc->write_phrase(*phrase, {1, engrave::EditMode::Atomic});
        REQUIRE(edit_res, "{}", edit_res.error().message.c_str());
        REQUIRE(!edit_res->rejection, "{}", edit_res->rejection->error.message.c_str());
        auto read_res = doc->read_music({.measure_count = static_cast<loia::i32>(ids->size())});
        REQUIRE(read_res, "{}", read_res.error().message.c_str());
        auto window = music::api::music_result(*read_res, false);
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

TEST("HostApiTest/PhraseParsesAllLanesBeforeResolvingBars") {
    HostApiTest fx;
    auto &host = fx.session();
    const auto document = json_at(ok(host, "score_create", music::make_object()), "document");
    const auto lane = [](int bar, loia::StrView content) { return json_obj({{"measure", bar}, {"content", content}}); };
    const auto write = [&](Json lanes) { return host.write_phrase(json_obj({{"document", document}, {"lanes", loia::move(lanes)}})); };
    const auto range = json_obj({{"document", document}, {"measure", 2}, {"count", 1}});
    const auto before = host.read_music(range);
    const auto invalid = write(music::json_array(lane(2147483647, "C4"), lane(2, "?")));
    CHECK(invalid["error"]["code"].str_or() == "InvalidArgument");
    CHECK(invalid["error"]["message"].str_or().starts_with("lanes[1].content"));
    const auto bad_bar = write(music::json_array(lane(2, "D4"), lane(2147483647, "C4")));
    CHECK(bad_bar["error"]["message"].str_or().starts_with("lanes[1].measure"));
    CHECK(host.read_music(range) == before);
    const auto written = write(music::json_array(lane(2, "D4")));
    REQUIRE(written["ok"].bool_or(), "{}", music::dump_json(written));
    const auto after = host.read_music(range);
    CHECK(after["measures"][0]["voices"][0]["events"][0]["notes"][0]["concert"].str_or() == "D4");
}

TEST("HostApiTest/HostTripleAccidentalsAndBarDiagnostics") {
    HostApiTest fx;
    auto &host = fx.session();
    const auto document = json_at(ok(host, "score_create", music::make_object()), "document");
    auto write = [&](loia::StrView content, loia::StrView offset = "0") {
        return host.write_phrase(
            json_obj({{"document", document},
                      {"lanes", music::json_array({json_obj({{"measure", 1}, {"offset", offset}, {"content", content}})})}}));
    };
    const auto legacy = host.write_phrase(
        json_obj({{"document", document}, {"lanes", *music::parse_json(R"([{"measure":1,"events":[{"pitches":["C4"]}]}])")}}));
    REQUIRE(!(json_as<bool>(json_at(legacy, "ok"))));
    CHECK(json_at(json_at(legacy, "error"), "code") == "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(legacy, "error"), "message")).starts_with("lanes[0].events:"));
    const auto bad_token = write("C4 q4");
    REQUIRE(!(json_as<bool>(json_at(bad_token, "ok"))));
    CHECK(json_at(json_at(bad_token, "error"), "code") == "InvalidArgument");
    CHECK(json_at(json_at(bad_token, "error"), "message") ==
          "lanes[0].content (item 1, token 'q4'): invalid pitch; expected a spelled pitch such as Eb4, drum d36, or rest r");

    const auto bad = write("C###4:w | C4:1/3");
    REQUIRE(!(json_as<bool>(json_at(bad, "ok"))));
    CHECK(music::json_sv(json_at(json_at(bad, "error"), "message")).starts_with("lane 0, item 2: "));
    CHECK(!json_at(bad, "error").contains("op_index"));
    const auto entry = write("C###4");
    REQUIRE(json_as<bool>(json_at(entry, "ok")), "{}", music::dump_json(entry));
    const auto inside_note = write("F4", "1/8");
    REQUIRE(!(json_as<bool>(json_at(inside_note, "ok"))));
    const auto &rejection = json_at(inside_note, "error");
    CHECK(music::json_sv(json_at(rejection, "message")).starts_with("lane 0, item 0: "));
    CHECK(music::json_sv(json_at(rejection, "message")).contains("inside a sounding event"));
    CHECK(!rejection.contains("op_index"));

    const auto next_entry = write("C###4", "1/4");
    REQUIRE(json_as<bool>(json_at(next_entry, "ok")), "{}", music::dump_json(next_entry));
    auto read_first = [&] { return host.read_music(json_obj({{"document", document}, {"count", 1}, {"include_ids", true}})); };
    const auto window = read_first();
    CHECK(json_at(window, "score") == "master");
    CHECK(json_at(window, "excerpt").is_null());
    const auto &events = json_at(json_at(json_at(window, "measures")[0], "voices")[0], "events");
    CHECK(json_at(events[1]["notes"][0], "concert") == "C###4");
    const auto note = events[0]["notes"][0];
    REQUIRE(json_at(note, "concert") == "C###4");
    auto set_pitch = [&](int pitch, int tpc) {
        ok(host, "score_edit",
           json_obj({{"document", document},
                     {"ops", music::json_array(
                                 {json_obj({{"op", "set_pitch"}, {"note", json_at(note, "id")}, {"pitch", pitch}, {"tpc", tpc}})})}}));
    };
    set_pitch(60, 14);
    set_pitch(63, 35);
    const auto edited = read_first();
    CHECK(json_at(json_at(json_at(json_at(json_at(edited, "measures")[0], "voices")[0], "events")[0], "notes")[0], "concert") == "C###4");
}

TEST("MusicWindow/NestedGroupsGapsAndNotation") {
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
    CHECK(json_at(result, "score") == "excerpt");
    CHECK(json_at(result, "excerpt") == to_string(excerpt));
    const auto summary = music::json_sv(json_at(result, "summary"));
    CHECK(summary.starts_with(loia::format("Excerpt {}\nBar 1 len=1/1 |:", to_string(excerpt))));
    CHECK(summary.contains("time(s1)=4/4@0 key(s1)=-2@0 tempo=96bpm@1/4"));
    CHECK(summary.contains("s1v1 @1/8 3:2(acciac(D5:1/8) E4~:1/8 after16(D5:1/16) 5:3([d36 d42]:1/8)) "
                           "@1/2 repeat(2):1/4 :|x3"));
    CHECK(summary.contains(
        "\nSpanners: Slur 1@1/8(s1v1)-1@1/1(s1v1) \xc2\xb7 HairPin(crescendo) 1@1/8(s1v1)-1@1/1(s1v1) text=\"poco a poco\"\n"
        "Voltas: Volta 1@1/8(s1v1)-1@1/1(s1v1) endings=[1,2] closed \xc2\xb7 Volta 1@1/1(s1v1)-1@1/1(s1v1) endings=[3] open"));
    const auto tagged = music::json_string(json_at(music::api::music_result(window, true), "summary"));
    const loia::Array expected_ids = {bar_id, first_group, inner_group, event_id,   note_id,
                                      tie_id, spanner_id,  volta_id,    hairpin_id, coda_id};
    for (auto id : expected_ids) {
        CHECK(tagged.contains(loia::format("#{}", to_string(id))));
    }

    window.measures[0].voices[0].events[0].elapsed_duration = {1, 24};
    const auto stretched = music::json_string(json_at(music::api::music_result(window, false), "summary"));
    CHECK(stretched.contains("after16(D5:1/16)(elapsed=1/24)"));

    auto &events = window.measures[0].voices[0].events;
    events.reserve(4000);
    while (events.size() < 4000) events.push_back(MusicEvent{{}, {}, {1, 4}, {1, 4}, {}, main});
    const auto truncated = music::api::music_result(window, true);
    const auto text = music::json_sv(json_at(truncated, "summary"));
    CHECK(text.size() <= 32768u);
    CHECK(text.ends_with("\n... [truncated]"));
    CHECK(json_at(json_at(json_at(truncated, "measures")[0], "voices")[0], "events").size() == 4000u);
}

TEST("MusicWindow/SummaryEscapesAuthoredTextAndKeepsItsCap") {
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
        CHECK((line.starts_with("Staff ") || line.starts_with("Bar ") || line.starts_with("  ") || line.starts_with("Spanners:")), "{}",
              line);
        start = end + 1;
    }
    static constexpr const char *expected_parts[] = {R"(Staff 1 Pi\nano clef=G time=4/4 key=0)",
                                                     R"(tempo="Allegro\r\t\"vivo\"" 90bpm@0)",
                                                     R"(s1 @0 staff_text "x\nBar 99 len=4/4")",
                                                     R"(s1v1 @1/4 grace(after:2) lyric[1] "say \"hi\" \\ bye")",
                                                     R"(s1v2 @1/2 tremolo(c8)-?@1/2(s1v1))",
                                                     R"(@1/2 harmony "C\u0001")",
                                                     R"(TextLine 1@0(s1v1)-?@0(s1v1) begin_text="a\u2028Bar 98")"};
    for (const auto *part : expected_parts) {
        CHECK(text.contains(part), "{}\n{}", part, text);
    }
    const auto &marks = json_at(json_at(plain, "measures")[0], "markings");
    CHECK(json_at(marks[0], "text") == "x\nBar 99 len=4/4");
    CHECK(!marks[0].contains("id"));
    CHECK(json_at(marks[1], "attachment") == json_obj({{"grace", json_obj({{"side", "after"}, {"ordinal", 2}})}}));
    CHECK(!marks[1].contains("syllabic"));
    CHECK(!marks[2].contains("attachment"));
    CHECK(json_at(json_at(marks[2], "end"), "measure").is_null());
    CHECK(marks.elements()[3] == json_obj({{"offset", "1/2"}, {"scope", "system"}, {"type", "harmony"}, {"text", "C\x01"}}));
    CHECK(!json_at(plain, "measures")[1].contains("markings"));
    CHECK(json_at(json_at(json_at(plain, "spanners")[0], "end"), "measure").is_null());
    CHECK(json_at(json_at(plain, "spanners")[0], "begin_text") == "a\xe2\x80\xa8"
                                                                  "Bar 98");

    const auto tagged = music::api::music_result(window, true);
    const auto &tagged_marks = json_at(json_at(tagged, "measures")[0], "markings");
    CHECK(
        json_at(tagged_marks[1], "attachment") ==
        json_obj({{"event", to_string(event_id)}, {"grace", json_obj({{"side", "after"}, {"ordinal", 2}, {"id", to_string(grace_id)}})}}));
    CHECK(json_at(tagged_marks[2], "attachment") == json_obj({{"event", to_string(event_id)}}));
    const auto ids = music::json_sv(json_at(tagged, "summary"));
    CHECK(ids.contains(loia::format(R"(staff_text "x\nBar 99 len=4/4"#{})", to_string(mark_id))), "{}", ids);
    CHECK(ids.contains(loia::format("90bpm@0#{}", to_string(tempo_id))), "{}", ids);

    auto &dense = window.measures[0].markings;
    dense.reserve(4000);
    while (dense.size() < 4000) {
        dense.push_back(MarkMusic{
            {}, {0, 1}, MarkScope::STAFF, 0, -1, loia::nullopt, TextMark{TextMark::Kind::EXPRESSION, "\xc3\xa9\xc3\xa9\xc3\xa9"}});
    }
    const auto truncated = music::api::music_result(window, false);
    const auto capped = music::json_sv(json_at(truncated, "summary"));
    CHECK(capped.size() <= 32768u);
    CHECK(capped.ends_with("\n... [truncated]"));
    CHECK(music::valid_utf8(capped));
    CHECK(json_at(json_at(truncated, "measures")[0], "markings").size() == 4000u);
}

TEST("MusicWindow/TracklessRowsInstrumentScopeAndVoicelessRepeatEnd") {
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
    CHECK(json_at(row["signature_changes"][0], "staff").is_null(), "{}", music::dump_json(*row.ptr()));
    CHECK(row["markings"].elements()[0] ==
          json_obj({{"offset", "0"}, {"scope", "instrument"}, {"staff", 1}, {"type", "dynamic"}, {"value", "p"}}));
    CHECK(json_at(json_at(result, "spanners")[0], "start") ==
          json_obj({{"measure", 1}, {"offset", "0"}, {"staff", nullptr}, {"voice", nullptr}}));
    CHECK(json_at(json_at(result, "spanners")[0], "end") ==
          json_obj({{"measure", 1}, {"offset", "1/2"}, {"staff", 2}, {"voice", nullptr}}));

    const auto text = music::json_sv(json_at(result, "summary"));
    CHECK(text == "Staff 2 Piano clef=F time=4/4 key=0\n"
                  "Bar 1 len=1/1 tempo=72bpm@0 :|\n"
                  "  marks: inst(s1) @0 p \xc2\xb7 @1/2 rehearsal_mark \"B\"\n"
                  "Spanners: TextLine 1@0-1@1/2(s2)");
}

TEST("MusicWindow/LastLyricVerseNumbersPastInt32") {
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
    CHECK(json_at(json_at(json_at(result, "measures")[0], "markings")[0], "verse") == Json(loia::i64{2147483648}));
    const auto summary = music::json_sv(json_at(result, "summary"));
    CHECK(summary.contains("s1v1 @0 lyric[2147483648] \"la\""), "{}", summary);
}

TEST("MusicWindow/SummaryRepairsInvalidUtf8BeforeItsCap") {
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
        REQUIRE(wire);
        const auto summary = music::json_sv(json_at(*wire, "summary"));
        CHECK(music::valid_utf8(summary));
        CHECK(summary.size() <= 32768u);
        CHECK(summary == music::json_sv(json_at(result, "summary")));
        if (bad.size() < 10) {
            CHECK(summary.contains("system_text \"x\xef\xbf\xbd\xef\xbf\xbdy\""), "{}", summary);
        } else {
            CHECK(summary.ends_with("\n... [truncated]"));
        }
    }
}
