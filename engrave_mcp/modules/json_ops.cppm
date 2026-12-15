export module engrave_mcp.json:ops;

import :core;
import engrave;
import loia.containers.seq;
import loia.core;
import loia.text;

export namespace music::api {

enum struct OpFieldKind {
    EDIT_REF,
    NOTE_REF,
    CHORD_REF,
    PART_REF,
    MEASURE_REF,
    STAFF_REF,
    ANCHOR,
    ANCHOR_OR_MEASURE,
    AT_POS,
    ENTRY_AT_POS,
    SCORE_EXCERPT,
    FRACTION,
    TIME_SIG,
    TEXT,
    XML_LONG_TEXT,
    LAYOUT_KIND,
    MEASURE_KIND,
    GRACE_KIND,
    BOOL,
    KEY_INT,
    PITCH,
    PITCH_MODE,
    TPC_INT,
    VERSE,
    DOTS,
    POSITIVE_REAL,
    INT_1_1024,
    INT_2_1024,
    PITCH_LIST,
    DRUM_KEY_LIST,
    PART_REF_LIST,
    INT_1_1024_LIST,
    PROP_VALUE,
    STYLE_VALUE,
    NAMED_PROPS,
};

struct OpFieldSpec {
    loia::StrView name;
    OpFieldKind kind;
    bool required = true;
    const char *doc_override = nullptr;
};

struct OpSpec {
    loia::StrView name;
    loia::Span<const OpFieldSpec> fields;
    Json (*example)();
    const char *doc = nullptr; // runtime_info note on the operation as a whole
};

template <auto Accessor>
struct OpFieldBind {
    OpFieldSpec spec;
};

template <auto Accessor>
constexpr OpFieldBind<Accessor> bind_field(loia::StrView name, OpFieldKind kind, bool required = true,
                                           const char *doc_override = nullptr) noexcept {
    return {{name, kind, required, doc_override}};
}

template <auto Accessor, class OpT>
constexpr decltype(auto) access_op_member(OpT &op) noexcept {
    if constexpr (loia::is_member_object_pointer_v<decltype(Accessor)>) {
        return op.*Accessor;
    } else {
        return Accessor(op);
    }
}

// Deliberately no primary definition: adding an Op alternative to engrave::Op breaks compilation until described here.
template <class OpT>
struct OpTraits;

namespace detail {

inline Json first_beat_example() { return json_obj({{"measure", 1}, {"staff", 1}, {"voice", 1}, {"offset", "0"}}); }

} // namespace detail

template <>
struct OpTraits<engrave::SetProperty> {
    static constexpr loia::StrView name = "set_property";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetProperty::target>("target", OpFieldKind::EDIT_REF),
                                                      bind_field<&engrave::SetProperty::property>("property", OpFieldKind::TEXT),
                                                      bind_field<&engrave::SetProperty::value>("value", OpFieldKind::PROP_VALUE));

    static inline Json example() { return json_obj({{"target", "A_A"}, {"property", "visible"}, {"value", true}}); }
};

template <>
struct OpTraits<engrave::ResetProperty> {
    static constexpr loia::StrView name = "reset_property";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::ResetProperty::target>("target", OpFieldKind::EDIT_REF),
                                                      bind_field<&engrave::ResetProperty::property>("property", OpFieldKind::TEXT));

    static inline Json example() { return json_obj({{"target", "A_A"}, {"property", "visible"}}); }
};

template <>
struct OpTraits<engrave::SetStyle> {
    static constexpr loia::StrView name = "set_style";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetStyle::score>("excerpt", OpFieldKind::SCORE_EXCERPT, false),
                                                      bind_field<&engrave::SetStyle::style>("style", OpFieldKind::TEXT),
                                                      bind_field<&engrave::SetStyle::value>("value", OpFieldKind::STYLE_VALUE));

    static inline Json example() { return json_obj({{"style", "pageWidth"}, {"value", 8.5}}); }
};

template <>
struct OpTraits<engrave::EnterNotes> {
    static constexpr loia::StrView name = "enter_notes";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::EnterNotes::at>("at", OpFieldKind::AT_POS),
                         bind_field<&engrave::EnterNotes::duration>("duration", OpFieldKind::FRACTION),
                         bind_field<&engrave::EnterNotes::pitches>("pitches", OpFieldKind::PITCH_LIST),
                         bind_field<&engrave::EnterNotes::pitch_mode>("pitch_mode", OpFieldKind::PITCH_MODE, false));

    static inline Json example() {
        return json_obj({{"at", detail::first_beat_example()}, {"duration", "1/4"}, {"pitches", json_array({"C4", "Eb4"})}});
    }
};

template <>
struct OpTraits<engrave::SetPitch> {
    // pitch fills either the MIDI number or the spelling, so it decodes into the whole operation.
    static inline engrave::SetPitch &self(engrave::SetPitch &op) noexcept { return op; }

    static constexpr loia::StrView name = "set_pitch";
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&engrave::SetPitch::note>("note", OpFieldKind::NOTE_REF), bind_field<&self>("pitch", OpFieldKind::PITCH),
        bind_field<&engrave::SetPitch::tpc>("tpc", OpFieldKind::TPC_INT, false,
                                            "tonal pitch class integer, -8 through 40; only with a MIDI pitch"),
        bind_field<&engrave::SetPitch::pitch_mode>("pitch_mode", OpFieldKind::PITCH_MODE, false));

    static inline Json example() { return json_obj({{"note", json_obj({{"measure", 1}, {"pitch", "C4"}})}, {"pitch", "Eb4"}}); }
};

template <>
struct OpTraits<engrave::SetDuration> {
    static constexpr loia::StrView name = "set_duration";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetDuration::chord_rest>("chord_rest", OpFieldKind::CHORD_REF),
                                                      bind_field<&engrave::SetDuration::duration>("duration", OpFieldKind::FRACTION));

    static inline Json example() { return json_obj({{"chord_rest", "A_A"}, {"duration", "1/4"}}); }
};

template <>
struct OpTraits<engrave::Remove> {
    static constexpr loia::StrView name = "remove";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::Remove::target>("target", OpFieldKind::EDIT_REF));

    static inline Json example() { return json_obj({{"target", "A_A"}}); }
};

template <>
struct OpTraits<engrave::InsertMeasures> {
    static constexpr loia::StrView name = "insert_measures";
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&engrave::InsertMeasures::before>(
            "before", OpFieldKind::MEASURE_REF, false,
            "1-based bar number, measure EID or {from_op,item}; a number names the bar when the operation runs; omit to append"),
        bind_field<&engrave::InsertMeasures::count>("count", OpFieldKind::INT_1_1024),
        bind_field<&engrave::InsertMeasures::kind>("kind", OpFieldKind::MEASURE_KIND, false));

    static inline Json example() { return json_obj({{"before", 2}, {"count", 2}}); }
};

template <>
struct OpTraits<engrave::RemoveMeasures> {
    static constexpr loia::StrView name = "remove_measures";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::RemoveMeasures::first>("first", OpFieldKind::MEASURE_REF),
                                                      bind_field<&engrave::RemoveMeasures::last>("last", OpFieldKind::MEASURE_REF));

    static inline Json example() { return json_obj({{"first", 2}, {"last", 3}}); }
};

template <>
struct OpTraits<engrave::SetTimeSig> {
    static constexpr loia::StrView name = "set_time_sig";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetTimeSig::measure>("measure", OpFieldKind::MEASURE_REF),
                                                      bind_field<&engrave::SetTimeSig::sig>("sig", OpFieldKind::TIME_SIG));

    static inline Json example() { return json_obj({{"measure", 1}, {"sig", "6/8"}}); }
};

template <>
struct OpTraits<engrave::SetPickup> {
    static constexpr loia::StrView name = "set_pickup";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::SetPickup::duration>("duration", OpFieldKind::FRACTION),
                         bind_field<&engrave::SetPickup::measure>(
                             "measure", OpFieldKind::MEASURE_REF, false,
                             "1-based bar number (default 1), measure EID or {from_op,item}. The pickup is excluded from numbering."));

    static inline Json example() { return json_obj({{"duration", "1/2"}}); }
};

template <>
struct OpTraits<engrave::SetKeySig> {
    static constexpr loia::StrView name = "set_key_sig";
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&engrave::SetKeySig::measure>("measure", OpFieldKind::MEASURE_REF),
        bind_field<&engrave::SetKeySig::key>("key", OpFieldKind::KEY_INT),
        bind_field<&engrave::SetKeySig::staff>(
            "staff", OpFieldKind::STAFF_REF, false,
            "1-based staff number, staff EID or {from_op,item}; a number names the staff when the operation runs; omit for every staff"));

    static inline Json example() { return json_obj({{"measure", 1}, {"key", 0}}); }
};

template <>
struct OpTraits<engrave::InsertClef> {
    static constexpr loia::StrView name = "insert_clef";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::InsertClef::at>("at", OpFieldKind::AT_POS),
                                                      bind_field<&engrave::InsertClef::clef>("clef", OpFieldKind::TEXT));

    static inline Json example() { return json_obj({{"at", detail::first_beat_example()}, {"clef", "G"}}); }
};

template <>
struct OpTraits<engrave::SetLayoutBreak> {
    static constexpr loia::StrView name = "set_layout_break";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetLayoutBreak::measure>("measure", OpFieldKind::MEASURE_REF),
                                                      bind_field<&engrave::SetLayoutBreak::kind>("kind", OpFieldKind::LAYOUT_KIND),
                                                      bind_field<&engrave::SetLayoutBreak::on>("on", OpFieldKind::BOOL));

    static inline Json example() { return json_obj({{"measure", 4}, {"kind", "line"}, {"on", true}}); }
};

template <>
struct OpTraits<engrave::AddPart> {
    static constexpr loia::StrView name = "add_part";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::AddPart::instrument_id>("instrument_id", OpFieldKind::TEXT),
                                                      bind_field<&engrave::AddPart::before>("before", OpFieldKind::PART_REF, false));

    static inline Json example() { return json_obj({{"instrument_id", "piano"}}); }
};

template <>
struct OpTraits<engrave::RemovePart> {
    static constexpr loia::StrView name = "remove_part";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::RemovePart::part>("part", OpFieldKind::PART_REF));

    static inline Json example() { return json_obj({{"part", 1}}); }
};

template <>
struct OpTraits<engrave::AddStaff> {
    static constexpr loia::StrView name = "add_staff";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::AddStaff::part>("part", OpFieldKind::PART_REF));

    static inline Json example() { return json_obj({{"part", "A_A"}}); }
};

template <>
struct OpTraits<engrave::RemoveStaff> {
    static constexpr loia::StrView name = "remove_staff";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::RemoveStaff::staff>("staff", OpFieldKind::STAFF_REF));

    static inline Json example() { return json_obj({{"staff", 2}}); }
};

template <>
struct OpTraits<engrave::GenerateExcerpts> {
    static constexpr loia::StrView name = "generate_excerpts";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::GenerateExcerpts::parts>("parts", OpFieldKind::PART_REF_LIST));

    static inline Json example() { return json_obj({{"parts", json_array({"A_A"})}}); }
};

template <>
struct OpTraits<engrave::AddSpanner> {
    static constexpr loia::StrView name = "add_spanner";
    static constexpr const char *endpoint_doc =
        "{measure, offset?, staff?, voice?} (1-based, resolved when the operation runs), EID, segment address or {from_op,item}; a "
        "Glissando endpoint also takes note?|pitch? in the position to pick a chord note";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::AddSpanner::type>("type", OpFieldKind::TEXT),
                         bind_field<&engrave::AddSpanner::start>("start", OpFieldKind::ANCHOR, true, endpoint_doc),
                         bind_field<&engrave::AddSpanner::end>("end", OpFieldKind::ANCHOR, true, endpoint_doc),
                         bind_field<&engrave::AddSpanner::props>("props", OpFieldKind::NAMED_PROPS, false));

    static inline Json example() {
        return json_obj(
            {{"type", "HairPin"}, {"start", json_obj({{"measure", 1}})}, {"end", json_obj({{"measure", 2}, {"offset", "1/2"}})}});
    }
};

template <>
struct OpTraits<engrave::AddTie> {
    static constexpr loia::StrView name = "add_tie";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::AddTie::note>("note", OpFieldKind::NOTE_REF),
                                                      bind_field<&engrave::AddTie::end_note>("end_note", OpFieldKind::NOTE_REF, false));

    static inline Json example() { return json_obj({{"note", "A_A"}}); }
};

template <>
struct OpTraits<engrave::AddTuplet> {
    static constexpr loia::StrView name = "add_tuplet";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::AddTuplet::first>("first", OpFieldKind::CHORD_REF),
                                                      bind_field<&engrave::AddTuplet::last>("last", OpFieldKind::CHORD_REF),
                                                      bind_field<&engrave::AddTuplet::actual>("actual", OpFieldKind::INT_1_1024, false),
                                                      bind_field<&engrave::AddTuplet::normal>("normal", OpFieldKind::INT_1_1024, false));

    static inline Json example() { return json_obj({{"first", "A_A"}, {"last", "A_A"}}); }
};

template <>
struct OpTraits<engrave::AddText> {
    // Any lyric field turns the text into a lyric with explicit options.
    static inline engrave::LyricOptions &lyric(engrave::AddText &op) {
        if (!op.lyric) op.lyric.emplace();
        return *op.lyric;
    }

    static inline loia::Optional<loia::i32> &lyric_verse(engrave::AddText &op) { return lyric(op).verse; }

    static inline loia::Optional<loia::String> &lyric_syllabic(engrave::AddText &op) { return lyric(op).syllabic; }

    static inline loia::Optional<engrave::Fraction> &lyric_melisma(engrave::AddText &op) { return lyric(op).melisma; }

    static constexpr loia::StrView name = "add_text";
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&engrave::AddText::at>("at", OpFieldKind::AT_POS),
        bind_field<&engrave::AddText::style>("style", OpFieldKind::TEXT, true, "staff | system | tempo | rehearsal_mark | lyric"),
        bind_field<&engrave::AddText::text>("text", OpFieldKind::XML_LONG_TEXT),
        bind_field<&lyric_verse>("verse", OpFieldKind::VERSE, false,
                                 "lyric style only: verse, 1 through 64; omit to take the lowest free verse"),
        bind_field<&lyric_syllabic>("syllabic", OpFieldKind::TEXT, false, "lyric style only: single | begin | middle | end"),
        bind_field<&lyric_melisma>("melisma", OpFieldKind::FRACTION, false, "lyric style only: melisma length as a whole-note fraction"),
        bind_field<&engrave::AddText::rich>("rich", OpFieldKind::BOOL, false,
                                            "interpret text as engine XML markup (<sym>, <b>, ...); defaults to false"));

    static inline Json example() { return json_obj({{"at", detail::first_beat_example()}, {"style", "staff"}, {"text", "text"}}); }
};

template <>
struct OpTraits<engrave::Add> {
    static constexpr loia::StrView name = "add";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::Add::anchor>("anchor", OpFieldKind::ANCHOR),
                                                      bind_field<&engrave::Add::type>("type", OpFieldKind::TEXT),
                                                      bind_field<&engrave::Add::props>("props", OpFieldKind::NAMED_PROPS, false));

    static inline Json example() {
        return json_obj({{"anchor", json_obj({{"measure", 1}})},
                         {"type", "Articulation"},
                         {"props", json_array({json_obj({{"name", "symbol"}, {"value", "articStaccatoAbove"}})})}});
    }
};

// The add_marking wire object: one field per marking parameter, lowered to a typed engrave::AddMark.
struct AddMarkingWire {
    loia::String type;
    loia::Optional<engrave::Ref> anchor;
    loia::Optional<engrave::Ref> start;
    loia::Optional<engrave::Ref> end;
    loia::Optional<loia::String> value;
    loia::Optional<loia::String> symbol;
    loia::Optional<bool> ornament;
    loia::Optional<loia::String> kind;
    loia::Optional<loia::String> subtype;
    loia::Optional<loia::String> text;
    loia::Optional<loia::String> clef;
    loia::Optional<loia::i32> verse;
    loia::Optional<loia::String> syllabic;
    loia::Optional<engrave::Fraction> melisma;
    loia::Vec<loia::Pair<loia::String, engrave::Value>> props;
    loia::Optional<loia::String> scope;
    bool rich = false;
};

template <>
struct OpTraits<AddMarkingWire> {
    using M = AddMarkingWire;
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&M::type>(
            "type", OpFieldKind::TEXT, true,
            "point: dynamic | articulation | ornament | fermata | text | harmony | lyric | arpeggio | tremolo | barline | clef; line: "
            "slur | hairpin | glissando | trill | ottava | pedal | text_line. Shorthand: a dynamic (pp, mf, sfz), a hairpin subtype, a "
            "text kind, or an articulation alias (staccato, staccatissimo, accent, tenuto, marcato, portato, upbow, downbow, harmonic, "
            "snap_pizzicato, trill, mordent, prall, turn, inverted_turn, schleifer)"),
        bind_field<&M::scope>("scope", OpFieldKind::TEXT, false,
                              "instrument | staff | voice for dynamic, hairpin and text kind expression. Use staff on both piano "
                              "hands and their paired expressions for independent playback and alignment."),
        bind_field<&M::anchor>("anchor", OpFieldKind::ANCHOR_OR_MEASURE, false,
                               "point markings: {measure, offset?, staff?, voice?}, EID, segment address or {from_op,item}. barline: a "
                               "1-based bar number for its end barline, or {measure, offset?, staff?}; without staff it spans every "
                               "staff. clef: a clef at a bar boundary goes at the start of the bar it applies to ({measure}); "
                               "read_music lists it at the end of the bar before"),
        bind_field<&M::start>("start", OpFieldKind::ANCHOR, false,
                              "lines and two-chord tremolos: first chord or rest, as anchor; a glissando also takes {measure, ..., "
                              "note?|pitch?} to pick a chord note"),
        bind_field<&M::end>("end", OpFieldKind::ANCHOR_OR_MEASURE, false,
                            "as start; a 1-based bar number extends a hairpin, trill, ottava, pedal or text_line to the end of that bar"),
        bind_field<&M::value>("value", OpFieldKind::TEXT, false, "dynamic: pp, mf, sfz, ... or custom text"),
        bind_field<&M::symbol>("symbol", OpFieldKind::TEXT, false,
                               "articulation, ornament or fermata: an alias or SMuFL name (articStaccatoAbove); fermata aliases: fermata "
                               "| short | long | very_short | very_long"),
        bind_field<&M::ornament>("ornament", OpFieldKind::BOOL, false, "articulation: create the symbol as an ornament"),
        bind_field<&M::kind>("kind", OpFieldKind::TEXT, false,
                             "text: expression | staff_text | system_text | rehearsal_mark; defaults to staff_text"),
        bind_field<&M::subtype>(
            "subtype", OpFieldKind::TEXT, false,
            "hairpin: crescendo | diminuendo | crescendo_line | diminuendo_line. glissando: straight | wavy. trill line: trill | upprall "
            "| downprall | prallprall. ottava: 8va | 8vb | 15ma | 15mb | 22ma | 22mb. arpeggio: normal | up | down | bracket | "
            "up_straight | down_straight. tremolo (required): r8 | r16 | r32 | r64 | r128 | r256 | buzzroll on the anchor chord, c8 | "
            "c16 | c32 | c64 | c128 | c256 between start and end. barline: normal | double | dashed | dotted | end | reverse-end | "
            "heavy | double-heavy, with final as an alias of end (repeats use set_repeat_barlines)"),
        bind_field<&M::text>(
            "text", OpFieldKind::XML_LONG_TEXT, false,
            "text, harmony and lyric: the text (required); dynamic: custom text; glissando and text_line: the line's text"),
        bind_field<&M::clef>("clef", OpFieldKind::TEXT, false, "clef (required): clef type such as G, F or C3"),
        bind_field<&M::verse>("verse", OpFieldKind::VERSE, false, "lyric: verse, 1 through 64; omit to take the lowest free verse"),
        bind_field<&M::syllabic>("syllabic", OpFieldKind::TEXT, false, "lyric: single | begin | middle | end"),
        bind_field<&M::melisma>("melisma", OpFieldKind::FRACTION, false, "lyric: melisma length as a whole-note fraction"),
        bind_field<&M::props>("props", OpFieldKind::NAMED_PROPS, false),
        bind_field<&M::rich>("rich", OpFieldKind::BOOL, false,
                             "text, lyric or tempo: interpret text as engine XML markup; defaults to false"));
};

template <>
struct OpTraits<engrave::AddMark> {
    static constexpr loia::StrView name = "add_marking";
    static constexpr const char *doc =
        "Musical shorthand for add, add_spanner and add_text. Point markings take anchor; lines and two-chord tremolos take start and "
        "end. The read_music marks vocabulary is accepted as type, and each type takes only the fields listed for it. props sets "
        "further catalogue properties of the created element, never its voice.";
    static constexpr auto bindings = OpTraits<AddMarkingWire>::bindings;

    static inline Json example() { return json_obj({{"type", "staccato"}, {"anchor", json_obj({{"measure", 1}})}}); }
};

template <>
struct OpTraits<engrave::AddSpannerToBarEnd> {
    static constexpr loia::StrView name = "add_spanner_to_bar_end";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::AddSpannerToBarEnd::type>("type", OpFieldKind::TEXT),
                         bind_field<&engrave::AddSpannerToBarEnd::start>("start", OpFieldKind::ANCHOR),
                         bind_field<&engrave::AddSpannerToBarEnd::end>("end", OpFieldKind::MEASURE_REF),
                         bind_field<&engrave::AddSpannerToBarEnd::props>("props", OpFieldKind::NAMED_PROPS, false));

    static inline Json example() { return json_obj({{"type", "Pedal"}, {"start", json_obj({{"measure", 1}})}, {"end", 2}}); }
};

template <>
struct OpTraits<engrave::SetRepeatBarlines> {
    static constexpr loia::StrView name = "set_repeat_barlines";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::SetRepeatBarlines::measure>("measure", OpFieldKind::MEASURE_REF),
                         bind_field<&engrave::SetRepeatBarlines::start>("start", OpFieldKind::BOOL, false),
                         bind_field<&engrave::SetRepeatBarlines::end>("end", OpFieldKind::BOOL, false),
                         bind_field<&engrave::SetRepeatBarlines::count>("count", OpFieldKind::INT_2_1024, false));

    static inline Json example() { return json_obj({{"measure", 1}, {"start", true}}); }
};

template <>
struct OpTraits<engrave::AddVolta> {
    static constexpr loia::StrView name = "add_volta";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::AddVolta::first_measure>("first_measure", OpFieldKind::MEASURE_REF),
                         bind_field<&engrave::AddVolta::last_measure>("last_measure", OpFieldKind::MEASURE_REF),
                         bind_field<&engrave::AddVolta::endings>("endings", OpFieldKind::INT_1_1024_LIST),
                         bind_field<&engrave::AddVolta::closed>("closed", OpFieldKind::BOOL, false));

    static inline Json example() { return json_obj({{"first_measure", 3}, {"last_measure", 4}, {"endings", json_array({1})}}); }
};

template <>
struct OpTraits<engrave::AddGraceChord> {
    static inline engrave::GraceKind &grace_kind(engrave::AddGraceChord &op) noexcept { return op.grace.kind; }

    static inline engrave::Fraction &grace_written_duration(engrave::AddGraceChord &op) noexcept { return op.grace.written_duration; }

    static inline decltype(engrave::GraceEntry::pitches) &grace_pitches(engrave::AddGraceChord &op) noexcept { return op.grace.pitches; }

    static constexpr loia::StrView name = "add_grace_chord";
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&engrave::AddGraceChord::principal>("principal", OpFieldKind::CHORD_REF),
        bind_field<&grace_kind>("kind", OpFieldKind::GRACE_KIND), bind_field<&grace_written_duration>("duration", OpFieldKind::FRACTION),
        bind_field<&grace_pitches>("pitches", OpFieldKind::PITCH_LIST),
        bind_field<&engrave::AddGraceChord::event_end>("event_end", OpFieldKind::FRACTION, false),
        bind_field<&engrave::AddGraceChord::pitch_mode>("pitch_mode", OpFieldKind::PITCH_MODE, false));

    static inline Json example() {
        return json_obj(
            {{"principal", json_obj({{"measure", 1}})}, {"kind", "acciac"}, {"duration", "1/8"}, {"pitches", json_array({"D4"})}});
    }
};

template <>
struct OpTraits<engrave::EnterDrums> {
    static constexpr loia::StrView name = "enter_drums";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::EnterDrums::at>("at", OpFieldKind::ENTRY_AT_POS),
                                                      bind_field<&engrave::EnterDrums::duration>("duration", OpFieldKind::FRACTION),
                                                      bind_field<&engrave::EnterDrums::keys>("keys", OpFieldKind::DRUM_KEY_LIST));

    static inline Json example() {
        return json_obj({{"at", detail::first_beat_example()}, {"duration", "1/4"}, {"keys", json_array({"d36", 42})}});
    }
};

template <>
struct OpTraits<engrave::SetTempo> {
    static constexpr loia::StrView name = "set_tempo";
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&engrave::SetTempo::at>("at", OpFieldKind::AT_POS),
        bind_field<&engrave::SetTempo::beat_unit>(
            "beat_unit", OpFieldKind::FRACTION, false,
            "base beat unit as a whole-note fraction (default 1/4, or dotted fraction when dots is 0)"),
        bind_field<&engrave::SetTempo::dots>("dots", OpFieldKind::DOTS, false, "augmentation dots on beat_unit, 0 through 2 (default 0)"),
        bind_field<&engrave::SetTempo::bpm>("bpm", OpFieldKind::POSITIVE_REAL, false, "beats per minute in beat_unit with dots"),
        bind_field<&engrave::SetTempo::text>("text", OpFieldKind::XML_LONG_TEXT, false,
                                             "optional display text (plain Unicode unless rich is true)"),
        bind_field<&engrave::SetTempo::rich>("rich", OpFieldKind::BOOL, false,
                                             "interpret text as engine XML markup (<sym>, <b>, ...); defaults to false"),
        bind_field<&engrave::SetTempo::follow_text>("follow_text", OpFieldKind::BOOL, false,
                                                    "derive playback tempo from text; defaults to false"));

    static inline Json example() { return json_obj({{"at", detail::first_beat_example()}, {"beat_unit", "1/4"}, {"bpm", 120.0}}); }
};

// v4 excludes WritePhrase, SetAudioMix, and LockSystems from score_edit.
inline constexpr loia::usize wire_op_count = loia::variant_size_v<engrave::Op> - 3;
static_assert(loia::is_same_v<loia::variant_alternative_t<wire_op_count, engrave::Op>, engrave::WritePhrase>);
static_assert(loia::is_same_v<loia::variant_alternative_t<wire_op_count + 1, engrave::Op>, engrave::SetAudioMix>);
static_assert(loia::is_same_v<loia::variant_alternative_t<wire_op_count + 2, engrave::Op>, engrave::LockSystems>);

// Published tools.json / runtime_info wire order (distinct from engrave::Op variant index order).
using WireOpOrder =
    loia::Tuple<engrave::SetProperty, engrave::ResetProperty, engrave::SetStyle, engrave::EnterNotes, engrave::SetPitch,
                engrave::SetDuration, engrave::Remove, engrave::InsertMeasures, engrave::RemoveMeasures, engrave::SetTimeSig,
                engrave::SetPickup, engrave::SetKeySig, engrave::InsertClef, engrave::SetLayoutBreak, engrave::AddPart, engrave::RemovePart,
                engrave::AddStaff, engrave::RemoveStaff, engrave::GenerateExcerpts, engrave::AddSpanner, engrave::AddTie,
                engrave::AddTuplet, engrave::AddText, engrave::Add, engrave::AddMark, engrave::AddSpannerToBarEnd,
                engrave::SetRepeatBarlines, engrave::AddVolta, engrave::AddGraceChord, engrave::EnterDrums, engrave::SetTempo>;

namespace detail {

template <class Tuple, loia::usize... I>
consteval auto extract_field_specs(const Tuple &bindings, loia::IndexSeq<I...>) {
    return loia::Array<OpFieldSpec, sizeof...(I)>{loia::get<I>(bindings).spec...};
}

template <class OpT>
inline constexpr auto op_fields_storage =
    extract_field_specs(OpTraits<OpT>::bindings, loia::MakeIndexSeq<loia::tuple_size_v<decltype(OpTraits<OpT>::bindings)>>{});

template <class OpT>
consteval const char *op_doc() {
    if constexpr (requires { OpTraits<OpT>::doc; }) {
        return OpTraits<OpT>::doc;
    } else {
        return nullptr;
    }
}

template <class... Ops>
consteval auto build_wire_op_specs(loia::Tuple<Ops...> *) {
    return loia::Array<OpSpec, sizeof...(Ops)>{
        OpSpec{OpTraits<Ops>::name, op_fields_storage<Ops>, &OpTraits<Ops>::example, op_doc<Ops>()}...};
}

template <class T, class Tuple, loia::usize... I>
consteval loia::usize tuple_count(loia::IndexSeq<I...>) {
    return ((loia::is_same_v<T, loia::tuple_element_t<I, Tuple>> ? 1u : 0u) + ...);
}

template <loia::usize... I>
consteval bool verify_op_bijection(loia::IndexSeq<I...>) {
    constexpr auto wire_indices = loia::MakeIndexSeq<loia::tuple_size_v<WireOpOrder>>{};
    if (loia::tuple_size_v<WireOpOrder> != wire_op_count) return false;
    const bool all_present_once = ((tuple_count<loia::variant_alternative_t<I, engrave::Op>, WireOpOrder>(wire_indices) == 1) && ...);
    if (!all_present_once) return false;
    constexpr auto specs = build_wire_op_specs(static_cast<WireOpOrder *>(nullptr));
    for (loia::usize i = 0; i < specs.size(); ++i) {
        if (specs[i].name.empty()) return false;
        for (loia::usize j = i + 1; j < specs.size(); ++j) {
            if (specs[i].name == specs[j].name) return false;
        }
    }
    return true;
}

static_assert(verify_op_bijection(loia::MakeIndexSeq<wire_op_count>{}));

} // namespace detail

inline constexpr auto wire_op_specs = detail::build_wire_op_specs(static_cast<WireOpOrder *>(nullptr));

constexpr loia::Span<const OpSpec> op_specs() noexcept { return wire_op_specs; }

namespace detail {

template <loia::usize... I>
consteval auto variant_op_names(loia::IndexSeq<I...>) {
    return loia::Array{OpTraits<loia::variant_alternative_t<I, engrave::Op>>::name...};
}

} // namespace detail

// Operation names indexed like the engrave::Op variant (not the published wire order).
inline constexpr auto operation_names = detail::variant_op_names(loia::MakeIndexSeq<wire_op_count>{});

// Inclusive range of an integer field, or of each element of an integer list field.
constexpr loia::Pair<loia::i32, loia::i32> op_int_range(OpFieldKind kind) noexcept {
    switch (kind) {
        case OpFieldKind::KEY_INT: return {-7, 7};
        case OpFieldKind::PITCH:
        case OpFieldKind::DRUM_KEY_LIST: return {0, 127};
        case OpFieldKind::TPC_INT: return {-8, 40};
        case OpFieldKind::INT_1_1024:
        case OpFieldKind::INT_1_1024_LIST: return {1, 1024};
        case OpFieldKind::INT_2_1024: return {2, 1024};
        case OpFieldKind::VERSE: return {1, 64}; // the engine keeps verses 0 through 63
        case OpFieldKind::DOTS: return {0, 2};
        default: return {0, 0};
    }
}

} // namespace music::api
