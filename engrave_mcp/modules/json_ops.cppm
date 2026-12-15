export module engrave_mcp.json:ops;

import :core;
import :wire;
import engrave;
import loia.containers.seq;
import loia.core;
import loia.text;

export namespace music::api {

// What a field accepts. The decoder and the generated schema both switch on it.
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
    DOM_TARGET,
    SCORE_EXCERPT,
    FRACTION,
    TIME_SIG,
    TEXT,
    XML_LONG_TEXT,
    LAYOUT_KIND,
    MEASURE_KIND,
    GRACE_KIND,
    LOCK_MODE,
    BOOL,
    KEY_INT,
    PITCH,
    PITCH_MODE,
    TPC_INT,
    DOTS,
    POSITIVE_REAL,
    UNIT_REAL,
    INT_1_1024,
    INT_2_1024,
    PITCH_LIST,
    DRUM_KEY_LIST,
    PART_REF_LIST,
    INT_1_1024_LIST,
    MEASURE_GROUPS,
    PHRASE_LANES,
    MIX_MASTER,
    MIX_TRACKS,
    PROP_VALUE,
    STYLE_VALUE,
    NAMED_PROPS,
    INLINE_PROPS,
    VERSE,
};

// Engine tokens the engine checks itself but does not publish as a list.
inline constexpr loia::StrView layout_break_kinds[] = {"line", "page", "section", "nobreak"};
inline constexpr loia::StrView measure_kinds[] = {"Measure", "VBox", "HBox", "TBox", "FBox"};

struct OpFieldSpec {
    loia::StrView name;
    OpFieldKind kind;
    bool required = true;
    const char *doc = nullptr; // what the field means for this operation, beyond its kind
};

struct OpSpec {
    loia::StrView name;
    loia::Span<const OpFieldSpec> fields;
    Json (*example)();
    const char *doc = nullptr;
};

template <auto Accessor>
struct OpFieldBind {
    OpFieldSpec spec;
};

template <auto Accessor>
constexpr OpFieldBind<Accessor> bind_field(loia::StrView name, OpFieldKind kind, bool required = true, const char *doc = nullptr) noexcept {
    return {{name, kind, required, doc}};
}

template <auto Accessor, class OpT>
constexpr decltype(auto) access_op_member(OpT &op) noexcept {
    if constexpr (loia::is_member_object_pointer_v<decltype(Accessor)>) {
        return op.*Accessor;
    } else {
        return Accessor(op);
    }
}

// Deliberately no primary definition: adding an Op alternative to engrave::Op breaks compilation until it is
// described here or listed in RetiredOps.
template <class OpT>
struct OpTraits;

namespace detail {

inline Json first_beat_example() { return json_obj({{"measure", 1}, {"staff", 1}, {"voice", 1}, {"offset", "0"}}); }

} // namespace detail

// ---------------------------------------------------------------------------
// score_edit: catalogue properties, styles and generic children
// ---------------------------------------------------------------------------

template <>
struct OpTraits<engrave::SetProperty> {
    static constexpr loia::StrView name = "set_property";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetProperty::target>("target", OpFieldKind::DOM_TARGET),
                                                      bind_field<&engrave::SetProperty::property>("property", OpFieldKind::TEXT),
                                                      bind_field<&engrave::SetProperty::value>("value", OpFieldKind::PROP_VALUE));

    static inline Json example() { return json_obj({{"target", "A_A"}, {"property", "visible"}, {"value", true}}); }
};

template <>
struct OpTraits<engrave::ResetProperty> {
    static constexpr loia::StrView name = "reset_property";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::ResetProperty::target>("target", OpFieldKind::DOM_TARGET),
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
struct OpTraits<engrave::Add> {
    static constexpr loia::StrView name = "add";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::Add::anchor>("anchor", OpFieldKind::ANCHOR),
                                                      bind_field<&engrave::Add::type>("type", OpFieldKind::TEXT),
                                                      bind_field<&engrave::Add::props>("props", OpFieldKind::NAMED_PROPS, false));

    static inline Json example() {
        return json_obj({{"anchor", json_obj({{"measure", 1}})},
                         {"type", "StaffText"},
                         {"props", json_array({json_obj({{"name", "text"}, {"value", "dolce"}})})}});
    }
};

template <>
struct OpTraits<engrave::AddSpanner> {
    static constexpr loia::StrView name = "add_spanner";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::AddSpanner::type>("type", OpFieldKind::TEXT),
                                                      bind_field<&engrave::AddSpanner::start>("start", OpFieldKind::ANCHOR),
                                                      bind_field<&engrave::AddSpanner::end>("end", OpFieldKind::ANCHOR),
                                                      bind_field<&engrave::AddSpanner::props>("props", OpFieldKind::NAMED_PROPS, false));

    static inline Json example() {
        return json_obj(
            {{"type", "LetRing"}, {"start", json_obj({{"measure", 1}})}, {"end", json_obj({{"measure", 2}, {"offset", "1/2"}})}});
    }
};

template <>
struct OpTraits<engrave::AddSpannerToBarEnd> {
    static constexpr loia::StrView name = "add_spanner_to_bar_end";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::AddSpannerToBarEnd::type>("type", OpFieldKind::TEXT),
                         bind_field<&engrave::AddSpannerToBarEnd::start>("start", OpFieldKind::ANCHOR),
                         bind_field<&engrave::AddSpannerToBarEnd::end>("end", OpFieldKind::MEASURE_REF),
                         bind_field<&engrave::AddSpannerToBarEnd::props>("props", OpFieldKind::NAMED_PROPS, false));

    static inline Json example() { return json_obj({{"type", "PalmMute"}, {"start", json_obj({{"measure", 1}})}, {"end", 2}}); }
};

// ---------------------------------------------------------------------------
// score_edit: notes, phrases and graces
// ---------------------------------------------------------------------------

struct WritePhraseWire {
    loia::Vec<PhraseLaneWire> lanes;
};

template <>
struct OpTraits<WritePhraseWire> {
    static constexpr auto bindings = loia::make_tuple(bind_field<&WritePhraseWire::lanes>("lanes", OpFieldKind::PHRASE_LANES));
};

template <>
struct OpTraits<engrave::WritePhrase> {
    static constexpr loia::StrView name = "write_phrase";
    static constexpr auto bindings = OpTraits<WritePhraseWire>::bindings;

    static inline Json example() { return json_obj({{"lanes", json_array({json_obj({{"measure", 1}, {"content", "C4 D4 E4 F4 |"}})})}}); }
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
struct OpTraits<engrave::AddGraceChord> {
    static inline engrave::GraceKind &grace_kind(engrave::AddGraceChord &op) noexcept { return op.grace.kind; }

    static inline engrave::Fraction &grace_written_duration(engrave::AddGraceChord &op) noexcept { return op.grace.written_duration; }

    static inline decltype(engrave::GraceEntry::pitches) &grace_pitches(engrave::AddGraceChord &op) noexcept { return op.grace.pitches; }

    static constexpr loia::StrView name = "add_grace";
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
struct OpTraits<engrave::SetPitch> {
    // pitch fills either the MIDI number or the spelling, so it decodes into the whole operation.
    static inline engrave::SetPitch &self(engrave::SetPitch &op) noexcept { return op; }

    static constexpr loia::StrView name = "set_pitch";
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&engrave::SetPitch::note>("note", OpFieldKind::NOTE_REF), bind_field<&self>("pitch", OpFieldKind::PITCH),
        bind_field<&engrave::SetPitch::tpc>("tpc", OpFieldKind::TPC_INT, false, "Only with a MIDI pitch."),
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

// ---------------------------------------------------------------------------
// score_edit: measures, signatures and breaks
// ---------------------------------------------------------------------------

template <>
struct OpTraits<engrave::InsertMeasures> {
    static constexpr loia::StrView name = "insert_measures";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::InsertMeasures::before>("before", OpFieldKind::MEASURE_REF, false, "Omit to append."),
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
struct OpTraits<engrave::SetPickup> {
    static constexpr loia::StrView name = "set_pickup";
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&engrave::SetPickup::duration>("duration", OpFieldKind::FRACTION),
        bind_field<&engrave::SetPickup::measure>("measure", OpFieldKind::MEASURE_REF, false, "Defaults to 1; excluded from numbering."));

    static inline Json example() { return json_obj({{"duration", "1/2"}}); }
};

template <>
struct OpTraits<engrave::SetTimeSig> {
    static constexpr loia::StrView name = "set_meter";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetTimeSig::measure>("measure", OpFieldKind::MEASURE_REF),
                                                      bind_field<&engrave::SetTimeSig::sig>("sig", OpFieldKind::TIME_SIG));

    static inline Json example() { return json_obj({{"measure", 1}, {"sig", "6/8"}}); }
};

template <>
struct OpTraits<engrave::SetKeySig> {
    static constexpr loia::StrView name = "set_key";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::SetKeySig::measure>("measure", OpFieldKind::MEASURE_REF),
                         bind_field<&engrave::SetKeySig::key>("key", OpFieldKind::KEY_INT),
                         bind_field<&engrave::SetKeySig::staff>("staff", OpFieldKind::STAFF_REF, false, "Omit for every staff."));

    static inline Json example() { return json_obj({{"measure", 1}, {"key", 0}}); }
};

template <>
struct OpTraits<engrave::SetTempo> {
    static constexpr loia::StrView name = "set_tempo";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::SetTempo::at>("at", OpFieldKind::AT_POS),
                         bind_field<&engrave::SetTempo::beat_unit>("beat_unit", OpFieldKind::FRACTION, false, "Undotted; defaults to 1/4."),
                         bind_field<&engrave::SetTempo::dots>("dots", OpFieldKind::DOTS, false),
                         bind_field<&engrave::SetTempo::bpm>("bpm", OpFieldKind::POSITIVE_REAL, false),
                         bind_field<&engrave::SetTempo::text>("text", OpFieldKind::XML_LONG_TEXT, false),
                         bind_field<&engrave::SetTempo::rich>("rich", OpFieldKind::BOOL, false, "text is engine XML markup."),
                         bind_field<&engrave::SetTempo::follow_text>("follow_text", OpFieldKind::BOOL, false),
                         bind_field<&engrave::SetTempo::props>("set", OpFieldKind::INLINE_PROPS, false));

    static inline Json example() { return json_obj({{"at", detail::first_beat_example()}, {"beat_unit", "1/4"}, {"bpm", 120.0}}); }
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

// add_mark is typed by engrave::mark_vocabulary(): its fields depend on its type, so it has no bindings.
template <>
struct OpTraits<engrave::AddMark> {
    static constexpr loia::StrView name = "add_mark";
    static constexpr auto bindings = loia::make_tuple();

    static inline Json example() { return json_obj({{"type", "dynamic"}, {"value", "mf"}, {"at", json_obj({{"measure", 1}})}}); }
};

template <>
struct OpTraits<engrave::AddLyrics> {
    static constexpr loia::StrView name = "add_lyrics";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::AddLyrics::at>("at", OpFieldKind::EDIT_REF),
                         bind_field<&engrave::AddLyrics::verse>("verse", OpFieldKind::VERSE, false),
                         bind_field<&engrave::AddLyrics::text>("text", OpFieldKind::XML_LONG_TEXT, true,
                                                               "Separate words with spaces, syllables with - and extend with _."));

    static inline Json example() { return json_obj({{"at", detail::first_beat_example()}, {"text", "Hel-lo"}}); }
};

template <>
struct OpTraits<engrave::SetScoreInfo> {
    static constexpr loia::StrView name = "set_score_info";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::SetScoreInfo::title>("title", OpFieldKind::XML_LONG_TEXT, false),
                         bind_field<&engrave::SetScoreInfo::subtitle>("subtitle", OpFieldKind::XML_LONG_TEXT, false),
                         bind_field<&engrave::SetScoreInfo::composer>("composer", OpFieldKind::XML_LONG_TEXT, false),
                         bind_field<&engrave::SetScoreInfo::lyricist>("lyricist", OpFieldKind::XML_LONG_TEXT, false),
                         bind_field<&engrave::SetScoreInfo::copyright>("copyright", OpFieldKind::XML_LONG_TEXT, false));

    static inline Json example() { return json_obj({{"title", "Nocturne"}}); }
};

template <>
struct OpTraits<engrave::SetLayoutBreak> {
    static constexpr loia::StrView name = "set_break";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetLayoutBreak::measure>("measure", OpFieldKind::MEASURE_REF),
                                                      bind_field<&engrave::SetLayoutBreak::kind>("kind", OpFieldKind::LAYOUT_KIND),
                                                      bind_field<&engrave::SetLayoutBreak::on>("on", OpFieldKind::BOOL, false));

    static inline Json example() { return json_obj({{"measure", 4}, {"kind", "line"}, {"on", true}}); }
};

template <>
struct OpTraits<engrave::LockSystems> {
    static constexpr loia::StrView name = "lock_systems";
    static constexpr const char *doc = "Lock first..last in current_layout or explicit groups. Conflicts require accept_conflicts.";
    static constexpr auto bindings =
        loia::make_tuple(bind_field<&engrave::LockSystems::score>("excerpt", OpFieldKind::SCORE_EXCERPT, false),
                         bind_field<&engrave::LockSystems::first>("first", OpFieldKind::MEASURE_REF, false),
                         bind_field<&engrave::LockSystems::last>("last", OpFieldKind::MEASURE_REF, false),
                         bind_field<&engrave::LockSystems::mode>("mode", OpFieldKind::LOCK_MODE, false),
                         bind_field<&engrave::LockSystems::groups>("groups", OpFieldKind::MEASURE_GROUPS, false),
                         bind_field<&engrave::LockSystems::unlock>("unlock", OpFieldKind::BOOL, false),
                         bind_field<&engrave::LockSystems::accept_conflicts>("accept_conflicts", OpFieldKind::BOOL, false));

    static inline Json example() { return json_obj({{"first", 1}, {"last", 8}}); }
};

// ---------------------------------------------------------------------------
// score_edit: parts, staves, excerpts and the mix
// ---------------------------------------------------------------------------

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

    static inline Json example() { return json_obj({{"part", 1}}); }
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

    static inline Json example() { return json_obj({{"parts", json_array({1})}}); }
};

struct SetMixWire {
    loia::Optional<engrave::ScoreSel> excerpt;
    loia::Optional<MixWire> master;
    loia::Vec<MixTrackWire> tracks;
    loia::Optional<bool> reverb;
    loia::Optional<f64> reverb_send;
};

template <>
struct OpTraits<SetMixWire> {
    static constexpr auto bindings = loia::make_tuple(bind_field<&SetMixWire::excerpt>("excerpt", OpFieldKind::SCORE_EXCERPT, false),
                                                      bind_field<&SetMixWire::master>("master", OpFieldKind::MIX_MASTER, false),
                                                      bind_field<&SetMixWire::tracks>("tracks", OpFieldKind::MIX_TRACKS, false),
                                                      bind_field<&SetMixWire::reverb>("reverb", OpFieldKind::BOOL, false),
                                                      bind_field<&SetMixWire::reverb_send>("reverb_send", OpFieldKind::UNIT_REAL, false));
};

template <>
struct OpTraits<engrave::SetAudioMix> {
    static constexpr loia::StrView name = "set_mix";
    static constexpr const char *doc = "Save mix defaults for audio export.";
    static constexpr auto bindings = OpTraits<SetMixWire>::bindings;

    static inline Json example() { return json_obj({{"tracks", json_array({json_obj({{"part", 1}, {"volume_db", -6.0}})})}}); }
};

// ---------------------------------------------------------------------------
// The edit tool and the bijection with engrave::Op
// ---------------------------------------------------------------------------

// Published tools.json / runtime_info order (distinct from engrave::Op variant index order).
using EditOps = loia::Tuple<engrave::WritePhrase, engrave::EnterNotes, engrave::EnterDrums, engrave::AddGraceChord, engrave::SetPitch,
                            engrave::SetDuration, engrave::Remove, engrave::InsertMeasures, engrave::RemoveMeasures, engrave::SetPickup,
                            engrave::SetTimeSig, engrave::SetKeySig, engrave::SetTempo, engrave::SetRepeatBarlines, engrave::AddVolta,
                            engrave::AddTie, engrave::AddTuplet, engrave::AddMark, engrave::AddLyrics, engrave::SetScoreInfo,
                            engrave::SetLayoutBreak, engrave::LockSystems, engrave::AddPart, engrave::RemovePart, engrave::AddStaff,
                            engrave::RemoveStaff, engrave::GenerateExcerpts, engrave::SetAudioMix, engrave::SetProperty,
                            engrave::ResetProperty, engrave::SetStyle, engrave::Add, engrave::AddSpanner, engrave::AddSpannerToBarEnd>;
// add_mark handles clefs and text.
using RetiredOps = loia::Tuple<engrave::InsertClef, engrave::AddText>;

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
consteval auto build_op_specs(loia::Tuple<Ops...> *) {
    return loia::Array<OpSpec, sizeof...(Ops)>{
        OpSpec{OpTraits<Ops>::name, op_fields_storage<Ops>, &OpTraits<Ops>::example, op_doc<Ops>()}...};
}

template <class T, class... Ts>
consteval loia::usize count_of(loia::Tuple<Ts...> *) {
    return ((loia::is_same_v<T, Ts> ? 1u : 0u) + ... + 0u);
}

template <class T>
consteval loia::usize op_listings() {
    return count_of<T>(static_cast<EditOps *>(nullptr)) + count_of<T>(static_cast<RetiredOps *>(nullptr));
}

template <loia::usize... I>
consteval bool verify_op_bijection(loia::IndexSeq<I...>) {
    constexpr usize listed = loia::tuple_size_v<EditOps> + loia::tuple_size_v<RetiredOps>;
    if (listed != sizeof...(I)) return false;
    if (!((op_listings<loia::variant_alternative_t<I, engrave::Op>>() == 1) && ...)) return false;
    constexpr auto edit = build_op_specs(static_cast<EditOps *>(nullptr));
    loia::Array<loia::StrView, edit.size()> names{};
    for (usize i = 0; i < edit.size(); ++i) names[i] = edit[i].name;
    for (usize i = 0; i < names.size(); ++i) {
        if (names[i].empty()) return false;
        for (usize j = i + 1; j < names.size(); ++j) {
            if (names[i] == names[j]) return false;
        }
    }
    return true;
}

static_assert(verify_op_bijection(loia::MakeIndexSeq<loia::variant_size_v<engrave::Op>>{}));

} // namespace detail

inline constexpr auto edit_op_specs = detail::build_op_specs(static_cast<EditOps *>(nullptr));

// The wire name of an engine operation; empty for one no tool publishes.
constexpr loia::StrView op_name(const engrave::Op &op) noexcept {
    return loia::visit(
        []<typename T>(const T &) -> loia::StrView {
            if constexpr (detail::count_of<T>(static_cast<RetiredOps *>(nullptr)) != 0) {
                return {};
            } else {
                return OpTraits<T>::name;
            }
        },
        op);
}

// Which keys an add_mark of a kind takes besides op and type: `at` for a point mark, `start` and `end` for a line (a
// tremolo takes `at` for one chord, or `start` and `end` between two), `scope` when the kind is scoped, `rich` when
// it has a text field, and the fields its vocabulary lists.
constexpr loia::StrView mark_field_name(loia::StrView key) noexcept { return key == "melisma_ticks" ? loia::StrView("melisma") : key; }

inline constexpr engrave::MarkAlias clef_aliases[] = {
    {"treble", "G"}, {"bass", "F"}, {"alto", "C3"}, {"tenor", "C4"}, {"treble_8vb", "G8vb"}};

constexpr loia::Span<const engrave::MarkAlias> mark_aliases(const engrave::MarkFieldSpec &field) noexcept {
    if (field.kind == engrave::MarkFieldKind::CLEF) return clef_aliases;
    return field.aliases;
}

constexpr bool dynamic_fragment(loia::StrView token) noexcept {
    return token == "m" || token == "r" || token == "s" || token == "z" || token == "n";
}

constexpr const engrave::MarkFieldSpec *mark_field(const engrave::MarkKindSpec &kind, loia::StrView key) noexcept {
    for (const auto &field : kind.fields) {
        if (mark_field_name(field.name) == key) return &field;
    }
    return nullptr;
}

constexpr bool mark_has_text(const engrave::MarkKindSpec &kind) noexcept {
    for (const auto &field : kind.fields) {
        if (field.kind == engrave::MarkFieldKind::TEXT) return true;
    }
    return false;
}

// The c-series joins two chords. All other tremolo tokens name a single chord.
constexpr bool two_chord_tremolo(loia::StrView token) noexcept { return token.starts_with('c'); }

constexpr bool mark_takes_common(const engrave::MarkKindSpec &kind, loia::StrView key) noexcept {
    if (key == "set") return true;
    if (key == "at") return kind.anchor_mode != engrave::MarkAnchorMode::LINE;
    if (key == "start" || key == "end") return kind.anchor_mode != engrave::MarkAnchorMode::POINT;
    if (key == "scope") return kind.scoped;
    if (key == "rich") return mark_has_text(kind);
    return false;
}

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
        case OpFieldKind::VERSE: return {1, 64};
        case OpFieldKind::DOTS: return {0, 2};
        default: return {0, 0};
    }
}

} // namespace music::api
