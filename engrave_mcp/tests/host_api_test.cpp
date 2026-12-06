#include "host_api.h"

#include <ostream>
#include <stdexcept>

#include <engrave/fs.h>
#include <gtest/gtest.h>
#include <loia/algo.h>
#include <loia/array.h>
#include <loia/atomic.h>
#include <loia/charconv.h>
#include <loia/env.h>
#include <loia/expected.h>
#include <loia/fmt.h>
#include <loia/io.h>
#include <loia/limits.h>
#include <loia/optional.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/thread.h>
#include <loia/time.h>
#include <loia/utility.h>
#include <loia/variant.h>
#include <loia/vec.h>

#include "api_json_internal.h"
#include "arguments.h"
#include "export_timing.h"
#include "music_window.h"
#include "op_defs.h"
#include "phrase.h"
#include "publication.h"
#include "registry.h"

using music::api::HostApi;
using music::api::HostErrorCode;
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

namespace loia {
// GTest failure messages stream loia text.
inline std::ostream &operator<<(std::ostream &out, StrView text) {
    return out.write(text.data(), static_cast<std::streamsize>(text.size()));
}
} // namespace loia

namespace {
loia::Vec<loia::String> g_args;

template <class T>
T require_fs(engrave::fs::Result<T> r, loia::StrView context) {
    if (!r.is_ok()) throw std::runtime_error(loia::format("{}: {}", context, r.error().message).c_str());
    return loia::move(*r);
}

inline void require_fs(engrave::fs::Result<void> r, loia::StrView context) {
    if (!r) throw std::runtime_error(loia::format("{}: {}", context, r.error().message).c_str());
}

loia::String read(loia::StrView p) { return require_fs(engrave::fs::read_file_string(p), loia::format("cannot read {}", p)); }

loia::u64 next_scratch_id() {
    static loia::Atomic<loia::u64> counter{0};
    return counter.fetch_add(1, loia::MemoryOrder::AcqRel) + 1;
}

struct ScratchDir {
    loia::String root;

    explicit ScratchDir(loia::StrView prefix) {
        const auto temp = require_fs(engrave::fs::temp_directory_path(), "temp_directory_path");
        const auto scoped = loia::format("{}-{}-{}-", prefix, loia::env::current_pid(), next_scratch_id());
        for (int attempt = 0; attempt < music::unique_name_attempts; ++attempt) {
            auto candidate = music::unique_child_name(temp, scoped);
            const auto created = engrave::fs::create_directory(candidate);
            if (created.is_ok() && *created) {
                root = loia::move(candidate);
                return;
            }
            if (created.is_err() && created.error().code != engrave::fs::ErrorCode::AlreadyExists) {
                throw std::runtime_error(loia::format("cannot create test directory: {}", created.error().message).c_str());
            }
        }
        throw std::runtime_error(loia::format("cannot allocate unique test directory for {}", prefix).c_str());
    }

    ~ScratchDir() {
        if (!root.empty()) loia::ignore = engrave::fs::remove_all(root);
    }

    ScratchDir(const ScratchDir &) = delete;
    ScratchDir &operator=(const ScratchDir &) = delete;

    loia::String child(loia::StrView name) const { return engrave::fs::join(root, name); }
};

struct ContractPaths {
    loia::String assets;
    loia::String original_sf;
    loia::String replacement_sf;
    loia::String golden_root;
    loia::String linked_input;
    loia::String chordline_input;
};

ContractPaths contract_paths() {
    const auto assets = require_fs(engrave::fs::absolute(g_args[0]), "assets");
    const auto original_sf = require_fs(engrave::fs::absolute(g_args[1]), "original_sf");
    const auto replacement_sf = require_fs(engrave::fs::absolute(g_args[2]), "replacement_sf");
    const auto golden_root = engrave::fs::join(require_fs(engrave::fs::absolute(g_args[3]), "data_root"), "inputs/golden");
    const auto linked_input = engrave::fs::join(golden_root, "linked_parts.mscx");
    const auto chordline_input = engrave::fs::join(golden_root, "chordline_path.mscx");
    return {assets, original_sf, replacement_sf, golden_root, linked_input, chordline_input};
}

Json b64(loia::StrView s) {
    constexpr char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    loia::String out;
    out.reserve(((s.size() + 2) / 3) * 4);
    for (loia::usize i = 0; i < s.size(); i += 3) {
        unsigned a = static_cast<unsigned char>(s[i]), b = i + 1 < s.size() ? static_cast<unsigned char>(s[i + 1]) : 0,
                 c = i + 2 < s.size() ? static_cast<unsigned char>(s[i + 2]) : 0;
        out += chars[a >> 2];
        out += chars[((a & 3) << 4) | (b >> 4)];
        out += i + 1 < s.size() ? chars[((b & 15) << 2) | (c >> 6)] : '=';
        out += i + 2 < s.size() ? chars[c & 63] : '=';
    }
    return Json(loia::move(out));
}

Json idref(loia::StrView id) { return Json(id); }

Json opref(int op, int item) { return json_obj({{"from_op", op}, {"item", item}}); }

Json fraction(const char *num, const char *den) { return Json(loia::format("{}/{}", num, den)); }

Json address(loia::StrView measure, const char *num, const char *den) {
    return json_obj({{"kind", "segment"},
                     {"measure", measure},
                     {"staff", 1},
                     {"voice", 1},
                     {"tick", fraction(num, den)},
                     {"segment_kind", "ChordRest"}});
}

Json path_text(loia::StrView p) { return Json(engrave::fs::to_generic(p)); }

// Every call is echoed as a HOST_CASE line; tests/integration/test_host_api.py checks each against tools.json.
Json call(HostApi &host, loia::StrView tool, const Json &arg) {
    const auto *spec = music::api::find_tool(tool);
    if (!spec) {
        ADD_FAILURE() << "unknown tool " << tool;
        return Json{};
    }
    Json out = host.call(spec->handler, arg);
    const auto line = loia::format("HOST_CASE {}\n", music::dump_json(json_obj({{"tool", tool}, {"arguments", arg}, {"result", out}})));
    loia::ignore = loia::io::write_stdout(line);
    return out;
}

Json ok(HostApi &host, loia::StrView tool, const Json &arg) {
    auto out = call(host, tool, arg);
    EXPECT_TRUE(music::json_value<bool>(out, "ok", false)) << tool << " failed: " << music::dump_json(out);
    return out;
}

Json error(HostApi &host, loia::StrView tool, const Json &arg, loia::StrView code) {
    auto out = call(host, tool, arg);
    EXPECT_TRUE(!music::json_value<bool>(out, "ok", true) && json_at(json_at(out, "error"), "code") == code)
        << tool << " expected " << code << ": " << music::dump_json(out);
    return out;
}

// The production decoders take the ops and lanes arrays that argument decoding already extracted.
music::api::Result<engrave::Batch> decode_ops(const Json &ops, const music::api::ValueCatalogue &catalogue = {}) {
    return music::api::decode_batch(ops.elements(), catalogue);
}

music::api::Result<engrave::Phrase> decode_lanes(const Json &lanes, const engrave::Outline &outline, engrave::ScoreSel score) {
    return music::api::decode_phrase(lanes.elements(), outline, score);
}

// A fresh HostApi per test, created and destroyed on the test thread that owns it.
struct HostApiTest : testing::Test {
    void SetUp() override {
        ASSERT_FALSE(g_args.empty()) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
        auto made = HostApi::create({.resources = g_args.front()});
        ASSERT_TRUE(made) << made.error().message;
        host_ = loia::move(*made);
    }

    HostApi &session() { return **host_; }

    loia::Optional<loia::Box<HostApi>> host_;
};

Json pos(int measure, const char *offset = "0", int staff = 1, int voice = 1) {
    return json_obj({{"measure", measure}, {"offset", offset}, {"staff", staff}, {"voice", voice}});
}

Json enter_at(const Json &at, int pitch) {
    return json_obj(
        {{"op", "enter_notes"}, {"at", at}, {"duration", "1/4"}, {"pitches", music::json_array({json_obj({{"pitch", pitch}})})}});
}

Json edit_ops(const Json &doc, std::initializer_list<Json> ops) { return json_obj({{"document", doc}, {"ops", music::json_array(ops)}}); }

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

// The numeric pageWidth style a native MSCX export of the master or an excerpt writes, or nullopt when it omits it.
loia::Optional<double> exported_page_width(HostApi &api, const Json &doc, loia::Optional<Json> excerpt = {}) {
    loia::String xml;
    const auto exported = api.with_document(music::json_sv(doc), {}, [&](engrave::Document &d) -> music::api::Result<void> {
        engrave::ExportOptions options{.format = engrave::Format::MSCX};
        if (excerpt) {
            options.score.excerpt = engrave::element_id_from_string(music::json_sv(*excerpt));
            if (!options.score.excerpt) return loia::Unexpected(music::api::detail::invalid_error("excerpt is not an EID"));
        }
        auto bytes = d.export_score(options);
        if (!bytes) return loia::Unexpected(music::api::api_error(bytes.error()));
        xml.assign(reinterpret_cast<const char *>(bytes->data()), bytes->size());
        return {};
    });
    if (!exported) {
        ADD_FAILURE() << exported.error().message;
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
        ADD_FAILURE() << "invalid <pageWidth> number: " << number;
        return loia::nullopt;
    }
    return *parsed;
}

// A default score cut down to its first `bars` bars by an ordinal remove_measures.
Json short_score(HostApi &api, int bars) {
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto total = json_as<int>(json_at(json_at(created, "outline"), "measure_count"));
    EXPECT_GT(total, bars) << "template is shorter than the requested score";
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_measures"}, {"first", bars + 1}, {"last", total}})}));
    EXPECT_EQ(json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures").size(),
              static_cast<loia::usize>(bars))
        << "ordinal remove_measures left the wrong bar count";
    return doc;
}
} // namespace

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

TEST_F(HostApiTest, ScoreEditRollsBackMidBatchByDefaultAndWhenExplicit) {
    auto &api = session();
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto revision = json_at(created, "revision");
    const Json range = json_obj({{"document", doc}, {"count", 1}, {"include_ids", true}});
    const auto before = api.read_music(range);
    ASSERT_EQ(json_at(before, "ok"), true) << music::dump_json(before);
    const auto enter = [](loia::StrView offset, int pitch) {
        return json_obj({{"op", "enter_notes"},
                         {"at", json_obj({{"measure", 1}, {"offset", offset}})},
                         {"duration", "1/4"},
                         {"pitches", music::json_array({json_obj({{"pitch", pitch}})})}});
    };
    Json batch = json_obj({{"document", doc}, {"ops", music::json_array({enter("0", 60), enter("1/8", 62)})}});
    for (bool explicit_atomic : {false, true}) {
        if (explicit_atomic) music::json_set(batch, "atomic", true);
        const auto failed = json_at(error(api, "score_edit", batch, "InvalidArgument"), "error");
        EXPECT_EQ(json_at(failed, "op_index"), 1);
        EXPECT_EQ(json_at(failed, "applied"), 0);
        EXPECT_EQ(json_at(failed, "revision"), revision);
        EXPECT_EQ(api.read_music(range), before);
    }
}

TEST_F(HostApiTest, PresetCancellationStopsSnapshotCaptureAndLeavesTheScoreEditable) {
    auto &api = session();
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto revision = json_at(created, "revision");
    const Json range = json_obj({{"document", doc}, {"count", 1}});
    const auto before = api.read_music(range);
    ASSERT_EQ(json_at(before, "ok"), true) << music::dump_json(before);

    loia::Atomic<bool> cancelled{true};
    const auto expect_cancelled = [&](const Json &out, loia::StrView message) {
        ASSERT_EQ(json_at(out, "ok"), false) << music::dump_json(out);
        const auto &e = json_at(out, "error");
        EXPECT_EQ(json_at(e, "code"), "Cancelled") << music::dump_json(out);
        EXPECT_TRUE(music::json_sv(json_at(e, "message")).contains(message)) << music::dump_json(out);
        EXPECT_FALSE(e.contains("poisoned")) << music::dump_json(out);
        EXPECT_EQ(api.read_music(range), before);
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
    ASSERT_EQ(json_at(edited, "ok"), true) << music::dump_json(edited);
    EXPECT_NE(json_at(edited, "revision"), revision);
    const auto checkpointed = api.checkpoint(saved, &cancelled);
    ASSERT_EQ(json_at(checkpointed, "ok"), true) << music::dump_json(checkpointed);
    const auto written = api.write_phrase(phrase, &cancelled);
    ASSERT_EQ(json_at(written, "ok"), true) << music::dump_json(written);
    EXPECT_EQ(chord_pitch(json_at(api.read_music(range), "measures")[0], 1, 1, "0"), 63);
    ok(api, "restore_checkpoint", saved);
    EXPECT_EQ(chord_pitch(json_at(api.read_music(range), "measures")[0], 1, 1, "0"), 60);
}

TEST_F(HostApiTest, OnlyUncompressedScoreFilesMayExceedTheByteInputLimit) {
    auto &api = session();
    const auto limits = json_at(ok(api, "runtime_info", music::make_object()), "limits");
    EXPECT_EQ(json_as<loia::usize>(json_at(limits, "input_bytes")), 8u * 1024 * 1024);
    EXPECT_EQ(json_as<loia::usize>(json_at(limits, "uncompressed_file_bytes")), 64u * 1024 * 1024);

    const auto created = ok(api, "score_create", json_obj({{"title", "Large native score"}}));
    const auto doc = music::json_string(json_at(created, "document"));
    const auto exported = [&](engrave::Format format) {
        loia::String bytes;
        const auto done = api.with_document(doc, {}, [&](engrave::Document &d) -> music::api::Result<void> {
            auto out = d.export_score({.format = format});
            if (!out) return loia::Unexpected(music::api::api_error(out.error()));
            bytes.assign(reinterpret_cast<const char *>(out->data()), out->size());
            return {};
        });
        if (!done) ADD_FAILURE() << done.error().message;
        return bytes;
    };
    auto xml = exported(engrave::Format::MSCX);
    const auto archive = exported(engrave::Format::MSCZ);

    ScratchDir scratch("host-api-input-limit");
    const auto write = [](loia::StrView p, loia::StrView bytes) {
        require_fs(engrave::fs::write_file_string(p, bytes), loia::format("cannot write {}", p));
    };

    // Trailing whitespace after the root element keeps the score readable while passing the byte limit.
    xml.resize((8u * 1024 * 1024) + 1, ' ');
    const auto large = scratch.child("large.MSCX");
    write(large, xml);
    const auto opened = ok(api, "score_open", json_obj({{"path", path_text(large)}}));
    EXPECT_EQ(json_at(json_at(opened, "outline"), "measure_count"), json_at(json_at(created, "outline"), "measure_count"));
    error(api, "score_open", json_obj({{"path", path_text(large)}, {"format", "mscz"}}), "ResourceLimit");
    // Called directly: the shared helper would log the 11 MiB base64 argument.
    const auto inline_data = api.open(json_obj({{"data", b64(xml)}, {"format", "mscx"}}));
    ASSERT_EQ(json_at(inline_data, "ok"), false);
    EXPECT_EQ(json_at(json_at(inline_data, "error"), "code"), "ResourceLimit");

    const auto compressed = scratch.child("large.mscz");
    write(compressed, archive);
    require_fs(engrave::fs::resize_file(compressed, (8u * 1024 * 1024) + 1), "resize compressed");
    error(api, "score_open", json_obj({{"path", path_text(compressed)}}), "ResourceLimit");

    require_fs(engrave::fs::resize_file(large, (64u * 1024 * 1024) + 1), "resize large");
    error(api, "score_open", json_obj({{"path", path_text(large)}}), "ResourceLimit");
}

TEST_F(HostApiTest, ScoreEditResolvesOneBasedPositions) {
    auto &api = session();
    const auto created = ok(api, "score_create", json_obj({{"template_id", "Piano"}}));
    const auto doc = json_at(created, "document");
    const auto &bars = json_at(json_at(created, "outline"), "measures");
    ASSERT_GE(bars.size(), 4u);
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
    ASSERT_EQ(json_at(window, "ok"), true) << music::dump_json(window);
    const auto bar = window["measures"][1];
    ASSERT_EQ(json_at(bar, "id"), bar_two);
    const auto voices = bar["voices"].elements();
    const auto voice =
        loia::find_if(voices.begin(), voices.end(), [](const Json &v) { return json_at(v, "staff") == 2 && json_at(v, "voice") == 2; });
    ASSERT_NE(voice, voices.end());
    const auto events = (*voice)["events"].elements();
    const auto chord = loia::find_if(events.begin(), events.end(), [](const Json &event) { return event.contains("notes"); });
    ASSERT_NE(chord, events.end());
    EXPECT_EQ(json_at(*chord, "offset"), "1/4");
    const auto changes = bar["signature_changes"].elements();
    EXPECT_EQ(
        loia::count_if(changes.begin(), changes.end(),
                       [](const Json &s) { return json_at(s, "type") == "KeySig" && json_at(s, "staff") == 2 && json_at(s, "key") == 2; }),
        1u);
    ASSERT_EQ(json_at(window, "spanners").size(), 1u);
    const auto hairpin = window["spanners"][0];
    EXPECT_EQ(json_at(json_at(hairpin, "start"), "measure_id"), bar_two);
    EXPECT_EQ(json_at(json_at(hairpin, "end"), "measure_id"), json_at(bars[3], "id"));
    EXPECT_EQ(json_at(json_at(hairpin, "end"), "offset"), "0");
    ASSERT_EQ(json_at(window, "voltas").size(), 1u);
    const auto volta = window["voltas"][0];
    EXPECT_EQ(json_at(json_at(volta, "start"), "measure_id"), bar_two);
    EXPECT_EQ(json_at(json_at(volta, "end"), "measure_id"), bar_three);
    EXPECT_EQ(json_at(json_at(volta, "end"), "offset"), json_at(bars[2], "duration"));

    ok(api, "score_edit",
       json_obj({{"document", doc},
                 {"ops", music::json_array({json_obj({{"op", "insert_measures"}, {"before", bar_two}, {"count", 1}}),
                                            json_obj({{"op", "set_repeat_barlines"}, {"measure", 2}, {"start", true}})})}}));
    // Bar 2 is resolved after the insertion, so it names the inserted bar rather than the old bar two.
    const auto shifted = api.read_music(json_obj({{"document", doc}, {"count", 4}, {"include_ids", true}}));
    ASSERT_EQ(json_at(shifted, "ok"), true) << music::dump_json(shifted);
    EXPECT_EQ(json_at(json_at(shifted, "measures")[1], "repeat_start"), true);
    EXPECT_EQ(json_at(json_at(shifted, "measures")[2], "id"), bar_two);
    EXPECT_EQ(json_at(json_at(shifted, "measures")[2], "repeat_start"), false);
}

TEST(EditCodec, OneBasedOrdinalsDecodeToZeroBasedSelectors) {
    music::api::ValueCatalogue catalogue;
    catalogue.styles["pageWidth"] = engrave::ValueKind::REAL;
    // A failed decode yields the first Op alternative, so the caller's loia::get fails the test.
    const auto decode = [&](const Json &op) -> engrave::Op {
        auto batch = decode_ops(music::json_array({op}), catalogue);
        if (!batch) {
            ADD_FAILURE() << music::dump_json(op) << ": " << batch.error().message;
            return {};
        }
        EXPECT_FALSE(batch->scope) << "decode_batch set a batch scope";
        return loia::move(batch->ops[0]);
    };
    const auto entered =
        loia::get<engrave::EnterNotes>(decode(enter_at(json_obj({{"measure", 3}, {"staff", 2}, {"voice", 4}, {"offset", "3/8"}}), 60)));
    const auto &relative = loia::get<engrave::RelativePosition>(entered.at);
    EXPECT_EQ(relative.measure.index, 2);
    EXPECT_EQ(relative.staff, 1);
    EXPECT_EQ(relative.voice, 3);
    EXPECT_EQ(relative.offset.num, 3);
    EXPECT_EQ(relative.offset.den, 8);
    const auto defaults =
        loia::get<engrave::RelativePosition>(loia::get<engrave::EnterNotes>(decode(enter_at(json_obj({{"measure", 1}}), 60))).at);
    EXPECT_EQ(defaults.measure.index, 0);
    EXPECT_EQ(defaults.staff, 0);
    EXPECT_EQ(defaults.voice, 0);
    EXPECT_EQ(defaults.offset.num, 0);

    const auto segment =
        json_obj({{"kind", "segment"}, {"measure", "A_A"}, {"staff", 2}, {"voice", 3}, {"tick", "1/2"}, {"segment_kind", "ChordRest"}});
    const auto explicit_at = loia::get<engrave::EnterNotes>(decode(enter_at(segment, 60))).at;
    const auto &address = loia::get<engrave::SegmentAddress>(loia::get<engrave::Address>(explicit_at));
    EXPECT_EQ(engrave::to_string(address.measure), "A_A");
    EXPECT_EQ(address.staff, 1);
    EXPECT_EQ(address.voice, 2);
    EXPECT_EQ(address.tick.num, 1);
    EXPECT_EQ(address.tick.den, 2);
    EXPECT_EQ(address.kind, "ChordRest");

    const auto key = loia::get<engrave::SetKeySig>(decode(json_obj({{"op", "set_key_sig"}, {"measure", 5}, {"staff", 2}, {"key", 1}})));
    EXPECT_EQ(loia::get<engrave::MeasureIndex>(key.measure).index, 4);
    EXPECT_EQ(loia::get<engrave::StaffIndex>(*key.staff).index, 1);
    EXPECT_EQ(
        loia::get<engrave::StaffIndex>(loia::get<engrave::RemoveStaff>(decode(json_obj({{"op", "remove_staff"}, {"staff", 1}}))).staff)
            .index,
        0);
    const auto inserted = loia::get<engrave::InsertMeasures>(decode(json_obj({{"op", "insert_measures"}, {"before", 2}, {"count", 1}})));
    EXPECT_EQ(loia::get<engrave::MeasureIndex>(*inserted.before).index, 1);
    EXPECT_FALSE(loia::get<engrave::InsertMeasures>(decode(json_obj({{"op", "insert_measures"}, {"count", 1}}))).before);
    const auto removed = loia::get<engrave::RemoveMeasures>(decode(json_obj({{"op", "remove_measures"}, {"first", 2}, {"last", "A_A"}})));
    EXPECT_EQ(loia::get<engrave::MeasureIndex>(removed.first).index, 1);
    EXPECT_TRUE(loia::holds_alternative<engrave::ElementId>(removed.last));
    const auto volta = loia::get<engrave::AddVolta>(
        decode(json_obj({{"op", "add_volta"}, {"first_measure", 1}, {"last_measure", 2}, {"endings", music::json_array({1})}})));
    EXPECT_EQ(loia::get<engrave::MeasureIndex>(volta.first_measure).index, 0);
    EXPECT_EQ(loia::get<engrave::MeasureIndex>(volta.last_measure).index, 1);
    const auto meter = loia::get<engrave::SetTimeSig>(decode(json_obj({{"op", "set_time_sig"}, {"measure", 7}, {"sig", "3/4"}})));
    EXPECT_EQ(loia::get<engrave::MeasureIndex>(meter.measure).index, 6);
    const auto line_break =
        loia::get<engrave::SetLayoutBreak>(decode(json_obj({{"op", "set_layout_break"}, {"measure", 7}, {"kind", "line"}, {"on", true}})));
    EXPECT_EQ(loia::get<engrave::MeasureIndex>(line_break.measure).index, 6);
    const auto repeat = loia::get<engrave::SetRepeatBarlines>(decode(json_obj({{"op", "set_repeat_barlines"}, {"measure", 7}})));
    EXPECT_EQ(loia::get<engrave::MeasureIndex>(repeat.measure).index, 6);

    const auto bar_end = loia::get<engrave::AddSpannerToBarEnd>(
        decode(json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "Pedal"}, {"start", pos(2, "1/4", 1, 2)}, {"end", 3}})));
    const auto &start = loia::get<engrave::RelativePosition>(bar_end.start);
    EXPECT_EQ(start.measure.index, 1);
    EXPECT_EQ(start.voice, 1);
    EXPECT_EQ(start.offset.den, 4);
    EXPECT_EQ(loia::get<engrave::MeasureIndex>(bar_end.end.measure).index, 2);
    const auto appended = decode_ops(
        music::json_array({json_obj({{"op", "insert_measures"}, {"count", 1}}),
                           json_obj({{"op", "add_spanner_to_bar_end"}, {"type", "Pedal"}, {"start", "A_A"}, {"end", opref(0, 0)}})}),
        catalogue);
    ASSERT_TRUE(appended) << appended.error().message.c_str();
    EXPECT_TRUE(loia::holds_alternative<engrave::OpRef>(loia::get<engrave::AddSpannerToBarEnd>(appended->ops[1]).end.measure));
    const auto spanner =
        loia::get<engrave::AddSpanner>(decode(json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", pos(1)}, {"end", pos(2)}})));
    EXPECT_EQ(loia::get<engrave::RelativePosition>(spanner.end).measure.index, 1);
    const auto added =
        loia::get<engrave::Add>(decode(json_obj({{"op", "add"}, {"anchor", json_obj({{"measure", 4}})}, {"type", "Fermata"}})));
    EXPECT_EQ(loia::get<engrave::RelativePosition>(added.anchor).measure.index, 3);

    const auto inherited = loia::get<engrave::SetStyle>(decode(json_obj({{"op", "set_style"}, {"style", "pageWidth"}, {"value", 9.0}})));
    EXPECT_FALSE(inherited.score);
    const auto selected =
        loia::get<engrave::SetStyle>(decode(json_obj({{"op", "set_style"}, {"excerpt", "A_B"}, {"style", "pageWidth"}, {"value", 9.0}})));
    ASSERT_TRUE(selected.score && selected.score->excerpt);
    EXPECT_EQ(engrave::to_string(*selected.score->excerpt), "A_B");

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
        EXPECT_FALSE(decode_ops(music::json_array({invalid}), catalogue)) << music::dump_json(invalid);
    }
}

TEST_F(HostApiTest, ScoreEditOrdinalsFollowStructuralStepsInTheBatch) {
    auto &api = session();
    const auto doc = short_score(api, 3);
    const auto original = json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures");
    ok(api, "score_edit",
       edit_ops(doc, {json_obj({{"op", "insert_measures"}, {"before", 2}, {"count", 1}}), enter_at(pos(2), 62), enter_at(pos(3), 64),
                      json_obj({{"op", "add_spanner"}, {"type", "HairPin"}, {"start", pos(2)}, {"end", pos(3)}})}));
    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 4}, {"include_ids", true}}));
    ASSERT_EQ(json_at(window, "ok"), true) << music::dump_json(window);
    const auto &bars = json_at(window, "measures");
    EXPECT_EQ(json_at(bars[0], "id"), json_at(original[0], "id"));
    for (const auto &old : original.elements()) EXPECT_NE(json_at(bars[1], "id"), json_at(old, "id"));
    EXPECT_EQ(json_at(bars[2], "id"), json_at(original[1], "id"));
    EXPECT_EQ(json_at(bars[3], "id"), json_at(original[2], "id"));
    EXPECT_EQ(chord_pitch(bars[1], 1, 1, "0"), 62);
    EXPECT_EQ(chord_pitch(bars[2], 1, 1, "0"), 64);
    ASSERT_EQ(json_at(window, "spanners").size(), 1u);
    const auto hairpin = window["spanners"][0];
    EXPECT_EQ(json_at(hairpin, "type"), "HairPin");
    EXPECT_EQ(json_at(json_at(hairpin, "start"), "measure_id"), json_at(bars[1], "id"));
    EXPECT_EQ(json_at(json_at(hairpin, "end"), "measure_id"), json_at(original[1], "id"));
    EXPECT_EQ(json_at(json_at(hairpin, "end"), "offset"), "0");

    // Bars 2 and 3 are now the inserted bar and original bar 2, so bar 2 afterwards is original bar 3.
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_measures"}, {"first", 2}, {"last", 3}}), enter_at(pos(2, "1/4"), 67)}));
    const auto shortened = api.read_music(json_obj({{"document", doc}, {"include_ids", true}}));
    ASSERT_EQ(json_at(shortened, "ok"), true) << music::dump_json(shortened);
    ASSERT_EQ(json_at(shortened, "measures").size(), 2u);
    EXPECT_EQ(json_at(json_at(shortened, "measures")[1], "id"), json_at(original[2], "id"));
    EXPECT_EQ(chord_pitch(json_at(shortened, "measures")[1], 1, 1, "1/4"), 67);
    EXPECT_TRUE(json_at(shortened, "spanners").empty());
}

TEST_F(HostApiTest, ScoreEditOffsetsAndOrdinalsResolveAgainstTheLiveScore) {
    auto &api = session();
    const auto first_bar = [&](const Json &doc) {
        return json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures");
    };

    const auto widened = short_score(api, 1);
    ok(api, "score_edit",
       edit_ops(widened, {json_obj({{"op", "set_time_sig"}, {"measure", 1}, {"sig", "5/4"}}), enter_at(pos(1, "1/1"), 70)}));
    EXPECT_EQ(json_at(first_bar(widened)[0], "duration"), "5/4");
    const auto wide = api.read_music(json_obj({{"document", widened}}));
    ASSERT_EQ(json_at(wide, "ok"), true) << music::dump_json(wide);
    EXPECT_EQ(chord_pitch(json_at(wide, "measures")[0], 1, 1, "1/1"), 70);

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
    for (const bool atomic : {true, false}) {
        for (const auto &[first, second, field, bars, before, after] : reject_cases) {
            const auto doc = short_score(api, bars);
            const auto rev_res = music::api::decode_revision(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision"));
            ASSERT_TRUE(rev_res);
            const auto revision = *rev_res;
            auto request = edit_ops(doc, {first, second});
            music::json_set(request, "atomic", atomic);
            const auto rejected = json_at(error(api, "score_edit", request, "EditRejected"), "error");
            EXPECT_EQ(json_at(rejected, "op_index"), 1);
            const auto msg = music::json_sv(json_at(rejected, "message"));
            EXPECT_TRUE(msg.starts_with(field)) << msg;
            EXPECT_FALSE(rejected.contains("poisoned"));
            EXPECT_EQ(json_at(rejected, "applied"), atomic ? 0 : 1);
            EXPECT_EQ(json_at(rejected, "revision"), loia::format("{}", revision + (atomic ? 0 : 1)));
            const auto measures = first_bar(doc);
            const auto shape = bars == 1 ? music::json_string(json_at(measures[0], "duration")) : loia::format("{}", measures.size());
            EXPECT_EQ(shape, atomic ? before : after);
            ok(api, "score_edit", edit_ops(doc, {enter_at(pos(1, "1/4"), 65)}));
            const auto window = api.read_music(json_obj({{"document", doc}, {"count", 1}}));
            EXPECT_EQ(chord_pitch(json_at(window, "measures")[0], 1, 1, "1/4"), 65);
        }
    }
}

TEST_F(HostApiTest, ScoreEditStaffOrdinalsFollowAddedPartsAndStaves) {
    auto &api = session();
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
    EXPECT_EQ(staff_number(outline, staff), 3);
    const auto signatures = outline["signatures"].elements();
    EXPECT_EQ(loia::count_if(signatures.begin(), signatures.end(),
                             [](const Json &s) { return json_at(s, "type") == "KeySig" && json_at(s, "key") == 2; }),
              1u);
    EXPECT_EQ(
        loia::count_if(signatures.begin(), signatures.end(),
                       [](const Json &s) { return json_at(s, "type") == "KeySig" && json_at(s, "key") == 2 && json_at(s, "staff") == 3; }),
        1u);
    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 1}}));
    ASSERT_EQ(json_at(window, "ok"), true) << music::dump_json(window);
    EXPECT_EQ(chord_pitch(json_at(window, "measures")[0], 3, 1, "0"), 68);
    EXPECT_EQ(chord_pitch(json_at(window, "measures")[0], 2, 1, "0"), 72);
    EXPECT_EQ(chord_pitch(json_at(window, "measures")[0], 1, 1, "0"), -1);

    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_staff"}, {"staff", 2}})}));
    EXPECT_EQ(staff_number(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), staff), 2);
}

TEST_F(HostApiTest, ScoreEditExcerptScopesOrdinalsStylesAndOperands) {
    auto &api = session();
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
    for (const auto &id : {violin, treble}) {
        EXPECT_EQ(loia::count_if(excerpts.begin(), excerpts.end(), [&](const Json &e) { return json_at(e, "id") == id; }), 1u)
            << music::dump_json(id);
    }

    // Excerpt staff 1 is the violin, which is master staff 2.
    const auto scoped = [&](std::initializer_list<Json> ops, loia::Optional<bool> atomic = {}) {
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
    ASSERT_EQ(json_at(part_window, "ok"), true) << music::dump_json(part_window);
    EXPECT_EQ(chord_pitch(json_at(part_window, "measures")[0], 1, 1, "0"), 69);
    const auto master_window = api.read_music(json_obj({{"document", doc}, {"count", 1}}));
    EXPECT_EQ(chord_pitch(json_at(master_window, "measures")[0], 1, 1, "0"), -1);
    EXPECT_EQ(chord_pitch(json_at(master_window, "measures")[0], 2, 1, "0"), 69);

    const auto revision = json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision");
    for (const auto &refused : {
             style(treble, 10.0),
             json_obj({{"op", "set_layout_break"}, {"measure", master_bar}, {"kind", "line"}, {"on", true}}),
             json_obj({{"op", "insert_measures"}, {"count", 1}}),
             json_obj({{"op", "remove_measures"}, {"first", 1}, {"last", 1}}),
             json_obj({{"op", "add_part"}, {"instrument_id", "violin"}}),
             json_obj({{"op", "remove_part"}, {"part", part}}),
             json_obj({{"op", "generate_excerpts"}, {"parts", music::json_array({part})}}),
             json_obj({{"op", "set_time_sig"}, {"measure", 1}, {"sig", "3/4"}}),
             json_obj({{"op", "set_repeat_barlines"}, {"measure", 1}, {"end", true}}),
         }) {
        // Preflight refuses the batch before the valid first operation runs, in either mode.
        for (const bool atomic : {true, false}) {
            const auto failed = json_at(error(api, "score_edit", scoped({style({}, 11.0), refused}, atomic), "InvalidArgument"), "error");
            EXPECT_EQ(json_at(failed, "op_index"), 1) << music::dump_json(refused);
            EXPECT_EQ(json_at(failed, "applied"), 0) << music::dump_json(refused);
            EXPECT_EQ(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision"), revision);
        }
    }
    auto not_an_excerpt = edit_ops(doc, {style({}, 9.0)});
    for (const Json &selector : {master_bar, Json("not-an-eid"), Json(nullptr), Json("")}) {
        music::json_set(not_an_excerpt, "excerpt", selector);
        error(api, "score_edit", not_an_excerpt, "InvalidArgument");
        error(api, "score_edit", edit_ops(doc, {style(selector, 9.0)}), "InvalidArgument");
    }
    EXPECT_EQ(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision"), revision);
    ok(api, "score_edit", edit_ops(doc, {style(treble, 9.0)}));

    // The scoped batch's last set_style wins on the violin part; the treble part
    // got its own width, and the master was never styled.
    EXPECT_EQ(exported_page_width(api, doc, violin), 9.5);
    EXPECT_EQ(exported_page_width(api, doc, treble), 9.0);
    const auto master_width = exported_page_width(api, doc);
    EXPECT_NE(master_width, 9.5);
    EXPECT_NE(master_width, 9.0);
}

TEST_F(HostApiTest, ScoreEditBoundaryOperandsAndOneBasedDiagnostics) {
    auto &api = session();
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
        EXPECT_EQ(json_at(failed, "message"), message) << music::dump_json(op);
        EXPECT_EQ(json_at(failed, "op_index"), 0) << music::dump_json(op);
        EXPECT_EQ(json_at(failed, "applied"), 0) << music::dump_json(op);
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
        EXPECT_TRUE(msg.starts_with(field)) << msg;
    }
    // A negative offset is well-formed on the wire, so the engine refuses it before the batch runs.
    const auto negative = error(api, "score_edit", edit_ops(doc, {at(json_obj({{"measure", 1}, {"offset", "-1/4"}}))}), "InvalidArgument");
    EXPECT_TRUE(music::json_sv(json_at(json_at(negative, "error"), "message")).starts_with("at:")) << music::dump_json(negative);
    EXPECT_EQ(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision"), revision);
}

TEST_F(HostApiTest, ScoreEditPositionalAnchorsReachTheirOnsets) {
    auto &api = session();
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
    ASSERT_EQ(marks.size(), 4u);
    const loia::Pair<const char *, const char *> mark_cases[] = {
        {"Articulation", "0"}, {"Dynamic", "0"}, {"Fermata", "1/4"}, {"Harmony", "0"}};
    for (const auto &[type, tick] : mark_cases) {
        const auto found = loia::find_if(marks.begin(), marks.end(), [&](const Json &e) { return json_at(e, "type") == type; });
        ASSERT_NE(found, marks.end()) << type;
        EXPECT_EQ(json_at(*found, "measure_number"), 1) << type;
        EXPECT_EQ(json_at(*found, "tick"), tick) << type;
        EXPECT_EQ(json_at(*found, "staff"), 1) << type;
        if (loia::StrView(type) == "Articulation") EXPECT_EQ(json_at(*found, "parent"), first_chord);
    }

    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 3}, {"include_ids", true}}));
    ASSERT_EQ(json_at(window, "ok"), true) << music::dump_json(window);
    EXPECT_EQ(json_at(json_at(window, "measures")[2], "id"), appended);
    const auto lines = window["spanners"].elements();
    ASSERT_EQ(lines.size(), 4u) << music::dump_json(json_at(window, "spanners"));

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
        ASSERT_NE(found, lines.end()) << type;
        EXPECT_EQ(json_at(json_at(*found, "start"), "measure"), 1) << type;
        EXPECT_EQ(json_at(json_at(*found, "start"), "offset"), start) << type;
        EXPECT_EQ(json_at(json_at(*found, "end"), "measure"), end_measure) << type;
        EXPECT_EQ(json_at(json_at(*found, "end"), "offset"), end) << type;
    }
}

TEST_F(HostApiTest, ScoreEditSegmentAddressesMixWithCompactEndpoints) {
    auto &api = session();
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
    ASSERT_EQ(marks.size(), 2u);
    const loia::Pair<const char *, const char *> mark_cases[] = {{"Articulation", "0"}, {"Dynamic", "1/4"}};
    for (const auto &[type, tick] : mark_cases) {
        const auto found = loia::find_if(marks.begin(), marks.end(), [&](const Json &e) { return json_at(e, "type") == type; });
        ASSERT_NE(found, marks.end()) << type;
        EXPECT_EQ(json_at(*found, "measure_number"), 1) << type;
        EXPECT_EQ(json_at(*found, "tick"), tick) << type;
        EXPECT_EQ(json_at(*found, "staff"), 1) << type;
        if (loia::StrView(type) == "Articulation") EXPECT_EQ(json_at(*found, "parent"), first_chord);
    }

    const auto window = api.read_music(json_obj({{"document", doc}, {"count", 2}}));
    ASSERT_EQ(json_at(window, "ok"), true) << music::dump_json(window);
    const auto lines = window["spanners"].elements();
    ASSERT_EQ(lines.size(), 3u) << music::dump_json(json_at(window, "spanners"));

    struct SpannerCase {
        const char *type;
        const char *start;
        int end_measure;
        const char *end;
    };

    const SpannerCase spanner_cases[] = {{"Slur", "0", 1, "1/4"}, {"HairPin", "1/4", 1, "1/2"}, {"Pedal", "1/2", 2, "1/1"}};
    for (const auto &[type, start, end_measure, end] : spanner_cases) {
        const auto found = loia::find_if(lines.begin(), lines.end(), [&](const Json &s) { return json_at(s, "type") == type; });
        ASSERT_NE(found, lines.end()) << type;
        EXPECT_EQ(json_at(*found, "start"), json_obj({{"measure", 1}, {"offset", start}, {"staff", 1}, {"voice", 1}})) << type;
        EXPECT_EQ(json_at(json_at(*found, "end"), "measure"), end_measure) << type;
        EXPECT_EQ(json_at(json_at(*found, "end"), "offset"), end) << type;
    }
}

TEST_F(HostApiTest, ScoreEditRefusesAReversedPositionalSlur) {
    auto &api = session();
    const auto reversed = json_obj({{"op", "add_spanner"}, {"type", "Slur"}, {"start", pos(1, "1/4")}, {"end", pos(1)}});
    for (const bool atomic : {true, false}) {
        SCOPED_TRACE(atomic ? "atomic" : "prefix");
        const auto doc = short_score(api, 2);
        ok(api, "score_edit", edit_ops(doc, {enter_at(pos(1), 60), enter_at(pos(1, "1/4"), 62)}));
        const auto rev_res = music::api::decode_revision(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision"));
        ASSERT_TRUE(rev_res);
        const auto revision = *rev_res;
        auto request = edit_ops(doc, {enter_at(pos(2), 64), reversed});
        music::json_set(request, "atomic", atomic);
        const auto rejected = json_at(error(api, "score_edit", request, "EditRejected"), "error");
        EXPECT_EQ(json_at(rejected, "op_index"), 1);
        const auto msg = music::json_sv(json_at(rejected, "message"));
        EXPECT_TRUE(msg.starts_with("end:")) << msg;
        EXPECT_EQ(json_at(rejected, "applied"), atomic ? 0 : 1);
        EXPECT_EQ(json_at(rejected, "revision"), loia::format("{}", revision + (atomic ? 0 : 1)));
        const auto window = api.read_music(json_obj({{"document", doc}, {"count", 2}}));
        EXPECT_TRUE(json_at(window, "spanners").empty()) << music::dump_json(json_at(window, "spanners"));
        EXPECT_EQ(chord_pitch(json_at(window, "measures")[1], 1, 1, "0"), atomic ? -1 : 64);
    }
}

TEST_F(HostApiTest, EditOperandsRefuseLayoutAddressesThatQueriesAccept) {
    auto &api = session();
    const auto doc = short_score(api, 1);
    const auto bar = json_at(json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures")[0], "id");
    const auto revision = json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision");
    for (const auto &layout : {json_obj({{"kind", "page"}, {"index", 0}}), json_obj({{"kind", "system"}, {"page", 0}, {"index", 0}}),
                               json_obj({{"kind", "spanner_segment"}, {"spanner", bar}, {"index", 0}})}) {
        SCOPED_TRACE(music::dump_json(layout));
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
            EXPECT_TRUE(msg.starts_with(field)) << msg;
        }
        const auto query =
            music::api::detail::decode_score_query(json_obj({{"document", doc}, {"mode", "properties"}, {"target", layout}}));
        EXPECT_TRUE(query.has_value()) << query.error().message.c_str();
        if (query) EXPECT_TRUE(query->target.has_value());
    }
    EXPECT_EQ(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "revision"), revision);
}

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

TEST(EditCodec, EngineErrorCodesKeepTheirWireNames) {
    using engrave::ErrorCode;
    for (const auto code : {ErrorCode::INVALID_ARGUMENT, ErrorCode::INVALID_INPUT, ErrorCode::UNSUPPORTED_FORMAT, ErrorCode::NOT_FOUND,
                            ErrorCode::STALE_HANDLE, ErrorCode::RESOURCE_LIMIT, ErrorCode::UNSUPPORTED, ErrorCode::IO,
                            ErrorCode::REVISION_CONFLICT, ErrorCode::EDIT_REJECTED, ErrorCode::POISONED, ErrorCode::CANCELLED}) {
        EXPECT_EQ(music::json_enum_name(music::api::api_error(engrave::Error{code, "x"}).code), engrave::to_string(code));
    }
}

TEST(EditCodec, PositionErrorsCountVoicesFromOne) {
    engrave::Error engine{engrave::ErrorCode::EDIT_REJECTED, "the score has no voice at index 4"};
    engine.position = engrave::PositionError{engrave::PositionError::Kind::VOICE, "at", 4, 4};
    const auto wire = music::api::api_error(engine);
    EXPECT_EQ(wire.code, HostErrorCode::EDIT_REJECTED);
    EXPECT_EQ(wire.message, "at: the score has no voice 5 (4 available)");
}

TEST(HostApi, SoundFontSelectorBounds) {
    const loia::String selectors[] = {loia::String::repeated('x', 4096), loia::String::repeated('x', 4097), loia::String("kit\0.sf3", 8)};
    for (const auto &selector : selectors) {
        const auto request = music::api::decode_export(
            json_obj({{"document", "doc"},
                      {"format", "wav"},
                      {"path", "test.wav"},
                      {"options", json_obj({{"tracks", music::json_array({json_obj({{"track", 0}, {"soundfont", selector}})})}})}}));
        EXPECT_EQ(request.has_value(), selector.size() == 4096) << selector.size();
    }
}

TEST(HostApi, CustomValidatorAndCodecRepairHints) {
    const auto missing_target = music::api::detail::decode_score_query(json_obj({{"document", "doc"}, {"mode", "properties"}}));
    ASSERT_FALSE(missing_target);
    EXPECT_EQ(missing_target.error().message, "target: missing field; expected an EID or address");

    const auto bad_excerpt = music::api::detail::decode_score_query(json_obj({{"document", "doc"}, {"mode", "elements"}, {"excerpt", 9}}));
    ASSERT_FALSE(bad_excerpt);
    EXPECT_EQ(bad_excerpt.error().message, "excerpt: invalid element ID; expected a canonical EID");

    const auto bad_offset = loia::from_json_dom<engrave::Fraction>(Json(5));
    ASSERT_FALSE(bad_offset);
    EXPECT_EQ(music::api::detail::decode_error(bad_offset.error(), "offset").message,
              "offset: invalid fraction; expected 0 or numerator/positive-denominator");
}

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
    auto engine = engrave::Engine::create(options);
    ASSERT_TRUE(engine) << engine.error().message.c_str();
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
        auto doc = (*engine)->open(bytes, {.format = engrave::Format::MSCX});
        ASSERT_TRUE(doc) << doc.error().message.c_str();
        auto outline = (*doc)->outline();
        ASSERT_TRUE(outline);
        const Json lane = json_obj({{"measure", 1}, {"pitch_mode", "written"}, {"content", content}});
        auto phrase = decode_lanes(music::json_array({lane}), *outline, {});
        ASSERT_TRUE(phrase) << phrase.error().message.c_str();
        auto edit = (*doc)->write_phrase(*phrase, {1, engrave::EditMode::Atomic});
        ASSERT_TRUE(edit) << edit.error().message.c_str();
        ASSERT_FALSE(edit->rejection) << edit->rejection->error.message.c_str();
        auto read = (*doc)->read_music({.measure_count = outline->measure_count});
        ASSERT_TRUE(read) << read.error().message.c_str();
        auto window = music::api::music_result(*read, false);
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
            auto out = d.export_score({.format = format});
            if (!out) return loia::Unexpected(music::api::api_error(out.error()));
            bytes.assign(reinterpret_cast<const char *>(out->data()), out->size());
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
            auto saved = d.export_score({.format = engrave::Format::MSCX});
            if (!saved) return loia::Unexpected(music::api::api_error(saved.error()));
            out = loia::move(*saved);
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

TEST(HostApi, ToolContractOpenDataAndRecovery) {
    ASSERT_EQ(g_args.size(), 4u) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    const auto paths = contract_paths();
    ScratchDir scratch("host-api-open");
    auto made = HostApi::create({.resources = paths.assets});
    ASSERT_TRUE(made) << made.error().message;
    auto &host = **made;

    const auto info = ok(host, "runtime_info", json_obj({{"scope", "templates"}}));
    const auto doc = json_at(ok(host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}})), "document");
    const auto linked_doc = json_at(ok(host, "score_open", json_obj({{"path", path_text(paths.linked_input)}})), "document");

    auto bytes = read(paths.linked_input);
    auto opened_bytes = ok(host, "score_open", json_obj({{"data", b64(bytes)}, {"format", "mscx"}}));
    ok(host, "score_close", json_obj({{"document", json_at(opened_bytes, "document")}}));
    const auto version_pos = bytes.find("version=\"4.70\"");
    ASSERT_TRUE(version_pos.has_value()) << "fixture version missing";
    const auto old = bytes.substr(0, *version_pos) + "version=\"4.50\"" + bytes.substr(*version_pos + 14);
    error(host, "score_open", json_obj({{"data", b64(old)}, {"format", "mscx"}}), "Unsupported");
    const auto old_path = scratch.child("old.mscx");
    require_fs(engrave::fs::write_file_string(old_path, old), "write old_path");
    error(host, "score_open", json_obj({{"path", path_text(old_path)}}), "Unsupported");
    ok(host, "score_close", json_obj({{"document", linked_doc}}));
    error(host, "score_outline", json_obj({{"document", linked_doc}}), "NotFound");
    auto by_template_path = ok(host, "score_create", json_obj({{"template_path", json_at(json_at(info, "templates")[0], "path")}}));
    ASSERT_TRUE(json_at(by_template_path, "document") != linked_doc) << "closed token was reused";
    ok(host, "score_close", json_obj({{"document", json_at(by_template_path, "document")}}));

    // Reject a genuinely corrupt score without damaging another open document.
    const auto corrupt_path = scratch.child("corrupt.mscx");
    require_fs(engrave::fs::write_file_string(corrupt_path, "not a MuseScore score"), "write corrupt_path");
    error(host, "score_open", json_obj({{"path", path_text(corrupt_path)}}), "InvalidInput");
    ok(host, "score_outline", json_obj({{"document", doc}}));

    // A public callback failure exercises the host's recovery probe and
    // lifetime guard without access to the engine's private edit hooks.
    auto recovery = ok(host, "score_open", json_obj({{"path", path_text(paths.linked_input)}}));
    const auto recovery_doc = json_at(recovery, "document");
    auto failed = host.with_document(music::json_sv(recovery_doc), {},
                                     [](engrave::Document &) -> music::api::Result<void> { throw std::runtime_error("callback failure"); });
    ASSERT_TRUE(!failed && failed.error().code == HostErrorCode::ENGINE_FAILURE) << "callback failure was not reported";
    ok(host, "score_query", json_obj({{"document", recovery_doc}, {"mode", "audio_tracks"}}));
    bool reached = false;
    ASSERT_TRUE(bool(host.with_document(music::json_sv(recovery_doc), {},
                                        [&](engrave::Document &) -> music::api::Result<void> {
                                            reached = true;
                                            return {};
                                        })) &&
                reached)
        << "healthy document was not recovered after callback failure";
    const Json style = json_obj({{"op", "set_style"}, {"style", "staffDistance"}, {"value", 9.0}});
    ok(host, "score_edit", json_obj({{"document", recovery_doc}, {"ops", music::json_array({style})}}));
    ok(host, "score_close", json_obj({{"document", recovery_doc}}));
    require_fs(engrave::fs::remove(corrupt_path), "remove corrupt_path");
}

TEST(HostApi, ToolContractRuntimeAssetsAndSoundFonts) {
    ASSERT_EQ(g_args.size(), 4u) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    const auto paths = contract_paths();
    ScratchDir scratch("host-api-assets");
    const auto font_input = scratch.child("font.otf"), add_font_input = scratch.child("another.ttf"),
               sf_input = scratch.child("initial.sf3"), invalid_sf = scratch.child("invalid.sf2");
    require_fs(engrave::fs::copy_file(engrave::fs::join(paths.assets, "fonts/petaluma/PetalumaScript.otf"), font_input), "copy font");
    require_fs(engrave::fs::copy_file(engrave::fs::join(paths.assets, "fonts/FreeSerif.ttf"), add_font_input), "copy add_font");
    require_fs(engrave::fs::copy_file(paths.original_sf, sf_input), "copy sf");
    require_fs(engrave::fs::write_file_string(invalid_sf, "not a soundfont"), "write invalid_sf");
    engrave::EngineOptions options;
    options.resources = paths.assets;
    options.fonts = loia::Vec<loia::String>::of(font_input);
    options.soundfonts = loia::Vec<loia::String>::of(sf_input);
    auto made = HostApi::create(options);
    ASSERT_TRUE(made) << made.error().message;
    loia::Optional<loia::Box<HostApi>> host_slot = loia::move(*made);
    auto *host = (*host_slot).get();
    auto initial = host->runtime_options();
    ASSERT_TRUE(bool(initial)) << "initial capture failed";
    ASSERT_TRUE(initial->fonts.size() == 1 && initial->soundfonts.size() == 1) << "startup assets absent";
    const auto initial_font = initial->fonts[0], initial_sf = initial->soundfonts[0].copy;
    EXPECT_EQ(initial->soundfonts[0].source, sf_input);
    ASSERT_TRUE(initial_font != font_input && initial_sf != sf_input) << "startup assets were not copied";
    const auto font_bytes = read(initial_font), sf_bytes = read(initial_sf);
    require_fs(engrave::fs::write_file_string(font_input, "changed"), "overwrite font_input");
    require_fs(engrave::fs::write_file_string(sf_input, "changed"), "overwrite sf_input");
    ASSERT_TRUE(read(initial_font) == font_bytes && read(initial_sf) == sf_bytes) << "startup asset changed with caller input";

    const auto doc = json_at(ok(*host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}})), "document");
    const auto revision_before_assets = json_at(ok(*host, "score_outline", json_obj({{"document", doc}})), "revision");
    error(*host, "runtime_configure",
          json_obj({{"add_font", path_text(add_font_input)}, {"soundfonts", music::json_array({path_text(invalid_sf)})}}), "InvalidInput");
    ASSERT_EQ(host->runtime_options()->fonts.size(), 1u);
    ok(*host, "runtime_configure", json_obj({{"add_font", path_text(add_font_input)}}));
    auto font_info = ok(*host, "runtime_info", music::make_object());
    ASSERT_TRUE(json_at(font_info, "fonts").size() == 2) << "runtime font missing";
    ok(*host, "runtime_configure", json_obj({{"add_font", path_text(add_font_input)}}));
    auto duplicate_font = ok(*host, "runtime_info", music::make_object());
    ASSERT_TRUE(json_at(duplicate_font, "fonts") == json_at(font_info, "fonts")) << "duplicate font was not idempotent";
    auto font_capture = host->runtime_options();
    ASSERT_TRUE(bool(font_capture)) << "font capture failed";
    const auto new_font = font_capture->fonts[1];
    const auto new_font_bytes = read(new_font);
    require_fs(engrave::fs::write_file_string(add_font_input, "changed"), "overwrite add_font_input");
    ASSERT_TRUE(read(new_font) == new_font_bytes && initial->fonts.size() == 1) << "font snapshot changed";
    error(*host, "runtime_configure", json_obj({{"add_font", path_text(add_font_input)}}), "InvalidInput");
    ASSERT_TRUE(host->runtime_options()->fonts.size() == 2) << "failed font change altered the selection";
    ok(*host, "runtime_configure", json_obj({{"soundfonts", music::json_array({path_text(paths.replacement_sf)})}}));
    auto replacement = host->runtime_options();
    ASSERT_TRUE(bool(replacement)) << "soundfont capture failed";
    const auto selected_path = replacement->soundfonts[0].copy;
    ASSERT_TRUE(read(selected_path) == read(paths.replacement_sf)) << "selected SoundFont bytes differ";
    error(*host, "runtime_configure", json_obj({{"soundfonts", music::json_array({path_text(invalid_sf)})}}), "InvalidInput");
    auto retained = host->runtime_options();
    ASSERT_TRUE(retained && retained->soundfonts[0].copy == selected_path) << "failed SoundFont change replaced selection";
    error(*host, "runtime_configure", json_obj({{"add_font", path_text(add_font_input)}, {"soundfonts", music::make_array()}}),
          "InvalidInput");
    ASSERT_EQ(host->runtime_options()->soundfonts[0].copy, selected_path);
    ASSERT_EQ(host->runtime_options()->fonts.size(), 2u);

    ok(*host, "runtime_configure", json_obj({{"soundfonts", music::make_array()}}));
    ASSERT_TRUE(!engrave::fs::exists(initial_sf) && !engrave::fs::exists(selected_path)) << "replaced assets survived selection removal";
    auto still_open = ok(*host, "score_outline", json_obj({{"document", doc}}));
    ASSERT_TRUE(json_at(still_open, "revision") == revision_before_assets) << "runtime assets changed document revision";
    // Keep a document open: HostApi's destructor must close it before Engine.
    host = nullptr;
    host_slot.reset();
    ASSERT_TRUE(!engrave::fs::exists(initial_font) && !engrave::fs::exists(initial_sf) && !engrave::fs::exists(new_font) &&
                !engrave::fs::exists(selected_path))
        << "host did not release assets";
}

TEST(HostApi, ToolContractLiveExportAndCancellation) {
    ASSERT_EQ(g_args.size(), 4u) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    const auto paths = contract_paths();
    ScratchDir scratch("host-api-export");
    auto made = HostApi::create({.resources = paths.assets});
    ASSERT_TRUE(made) << made.error().message;
    auto &host = **made;

    ok(host, "runtime_configure", json_obj({{"soundfonts", music::json_array({path_text(paths.replacement_sf)})}}));
    const auto retained = host.runtime_options();
    ASSERT_TRUE(retained && !retained->soundfonts.empty()) << "soundfont capture failed";
    const auto selected_path = retained->soundfonts[0].copy;
    const Json phrase_lane = json_obj({{"measure", 1}, {"content", "Eb4"}});

    const auto short_template = engrave::fs::join(paths.data_root, "inputs/golden/ghost_note.mscx");
    const auto export_doc = json_at(ok(host, "score_create", json_obj({{"template_path", path_text(short_template)}})), "document");
    ASSERT_TRUE(
        json_as<bool>(json_at(host.write_phrase(json_obj({{"document", export_doc}, {"lanes", music::json_array({phrase_lane})}})), "ok")));
    loia::Vec<loia::String> selectors = loia::Vec<loia::String>::of(
        paths.replacement_sf,
        engrave::fs::join(engrave::fs::parent_path(paths.replacement_sf), ".", engrave::fs::filename(paths.replacement_sf)), selected_path,
        loia::String(engrave::fs::filename(paths.replacement_sf)), loia::String(engrave::fs::stem(paths.replacement_sf)));
    if (const auto cwd = engrave::fs::current_path()) {
        if (const auto rel = engrave::fs::relative(paths.replacement_sf, *cwd); rel && !rel->empty()) {
            selectors.push_back(*rel);
        }
    }
    for (const auto &selector : selectors) {
        auto target = scratch.child("soundfont-selection.wav");
        auto request = music::api::decode_export(json_obj(
            {{"document", export_doc},
             {"format", "wav"},
             {"path", path_text(target)},
             {"options", json_obj({{"tracks", music::json_array({json_obj({{"track", 0}, {"soundfont", path_text(selector)}})})}})}}));
        ASSERT_TRUE(request) << request.error().message.c_str();
        const auto rendered =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", target);
                auto result = music::api::live_export(
                    document, *request, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *retained);
                if (!result) return loia::Unexpected(result.error());
                return {};
            });
        ASSERT_TRUE(rendered) << engrave::fs::to_generic(selector).c_str() << ": " << rendered.error().message.c_str();
        EXPECT_TRUE(read(target).starts_with("RIFF"));
        require_fs(engrave::fs::remove(target), "remove target");
    }

    // Publication gate rejection must preserve exact Cancelled vs DeadlineExceeded
    // status even when request_cancel has not yet flipped to true.
    {
        const auto cancel_target = scratch.child("gate-cancel.pdf");
        auto cancel_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "pdf"}, {"path", path_text(cancel_target)}}));
        ASSERT_TRUE(cancel_req) << cancel_req.error().message.c_str();
        const auto res = host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("test", cancel_target);
            auto output = music::api::live_export(
                document, *cancel_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *retained,
                [](music::FnRef<bool()>) { return music::api::PublicationAdmission::CANCELLED; });
            if (output) {
                return loia::Unexpected(music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected Cancelled"});
            }
            if (output.error().code != HostErrorCode::CANCELLED) return loia::Unexpected(output.error());
            return {};
        });
        ASSERT_TRUE(res) << music::json_enum_name(res.error().code) << ": " << res.error().message.c_str();
        EXPECT_FALSE(engrave::fs::exists(cancel_target));

        const auto deadline_target = scratch.child("gate-deadline.pdf");
        auto deadline_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "pdf"}, {"path", path_text(deadline_target)}}));
        ASSERT_TRUE(deadline_req) << deadline_req.error().message.c_str();
        const auto dl_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", deadline_target);
                auto output = music::api::live_export(
                    document, *deadline_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *retained,
                    [](music::FnRef<bool()>) { return music::api::PublicationAdmission::DEADLINE_EXCEEDED; });
                if (output) {
                    return loia::Unexpected(
                        music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected DeadlineExceeded"});
                }
                if (output.error().code != HostErrorCode::DEADLINE_EXCEEDED) return loia::Unexpected(output.error());
                return {};
            });
        ASSERT_TRUE(dl_res) << music::json_enum_name(dl_res.error().code) << ": " << dl_res.error().message.c_str();
        EXPECT_FALSE(engrave::fs::exists(deadline_target));
    }
    {
        const auto midi_target = scratch.child("bounded-export.mid");
        auto midi_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "midi"}, {"path", path_text(midi_target)}}));
        ASSERT_TRUE(midi_req) << midi_req.error().message.c_str();
        const auto midi_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", midi_target);
                auto output =
                    music::api::live_export(document, *midi_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing);
                if (!output) return loia::Unexpected(output.error());
                return {};
            });
        ASSERT_TRUE(midi_res) << music::json_enum_name(midi_res.error().code) << ": " << midi_res.error().message.c_str();
        EXPECT_TRUE(read(midi_target).starts_with("MThd"));
        require_fs(engrave::fs::remove(midi_target), "remove midi_target");

        const auto midi_cancel_target = scratch.child("cancelled-export.mid");
        auto midi_cancel_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "midi"}, {"path", path_text(midi_cancel_target)}}));
        ASSERT_TRUE(midi_cancel_req) << midi_cancel_req.error().message.c_str();
        const auto cancel_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", midi_cancel_target);
                auto output = music::api::live_export(
                    document, *midi_cancel_req, {}, [] { return true; }, music::api::ExportTiming::Clock::now(), timing);
                if (output) {
                    return loia::Unexpected(music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected Cancelled"});
                }
                if (output.error().code != HostErrorCode::CANCELLED) return loia::Unexpected(output.error());
                return {};
            });
        ASSERT_TRUE(cancel_res) << music::json_enum_name(cancel_res.error().code) << ": " << cancel_res.error().message.c_str();
        EXPECT_FALSE(engrave::fs::exists(midi_cancel_target));

        const auto midi_limit_target = scratch.child("over-limit-export.mid");
        auto midi_limit_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "midi"}, {"path", path_text(midi_limit_target)}}));
        ASSERT_TRUE(midi_limit_req) << midi_limit_req.error().message.c_str();
        music::api::ExportLimits tiny;
        tiny.output_bytes = 1;
        const auto limit_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", midi_limit_target);
                auto output = music::api::live_export(
                    document, *midi_limit_req, tiny, [] { return false; }, music::api::ExportTiming::Clock::now(), timing);
                if (output) {
                    return loia::Unexpected(
                        music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected ResourceLimit"});
                }
                if (output.error().code != HostErrorCode::RESOURCE_LIMIT) return loia::Unexpected(output.error());
                return {};
            });
        ASSERT_TRUE(limit_res) << music::json_enum_name(limit_res.error().code) << ": " << limit_res.error().message.c_str();
        EXPECT_FALSE(engrave::fs::exists(midi_limit_target));
    }
    ok(host, "score_close", json_obj({{"document", export_doc}}));
}

int main(int argc, char **argv) {
    testing::InitGoogleTest(&argc, argv);
    for (int i = 1; i < argc; ++i) g_args.emplace_back(argv[i]);
    const int result = RUN_ALL_TESTS();
    if (result == 0) loia::println("host_api_test passed");
    return result;
}
