#pragma once

#include <engrave/edit.h>
#include <loia/array.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/traits.h>
#include <loia/tuple.h>
#include <loia/utility.h>
#include <loia/variant.h>

#include "json.h"

namespace music::api {

enum struct OpFieldKind {
    EDIT_REF,
    PART_REF,
    MEASURE_REF,
    STAFF_REF,
    ANCHOR,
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
    PITCH_INT,
    TPC_INT,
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
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::EnterNotes::at>("at", OpFieldKind::AT_POS),
                                                      bind_field<&engrave::EnterNotes::duration>("duration", OpFieldKind::FRACTION),
                                                      bind_field<&engrave::EnterNotes::pitches>("pitches", OpFieldKind::PITCH_LIST));

    static inline Json example() {
        return json_obj({{"at", detail::first_beat_example()}, {"duration", "1/4"}, {"pitches", json_array({json_obj({{"pitch", 60}})})}});
    }
};

template <>
struct OpTraits<engrave::SetPitch> {
    static constexpr loia::StrView name = "set_pitch";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetPitch::note>("note", OpFieldKind::EDIT_REF),
                                                      bind_field<&engrave::SetPitch::pitch>("pitch", OpFieldKind::PITCH_INT),
                                                      bind_field<&engrave::SetPitch::tpc>("tpc", OpFieldKind::TPC_INT, false));

    static inline Json example() { return json_obj({{"note", "A_A"}, {"pitch", 60}}); }
};

template <>
struct OpTraits<engrave::SetDuration> {
    static constexpr loia::StrView name = "set_duration";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::SetDuration::chord_rest>("chord_rest", OpFieldKind::EDIT_REF),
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

    static inline Json example() { return json_obj({{"part", "A_A"}}); }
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
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::AddSpanner::type>("type", OpFieldKind::TEXT),
                                                      bind_field<&engrave::AddSpanner::start>("start", OpFieldKind::ANCHOR),
                                                      bind_field<&engrave::AddSpanner::end>("end", OpFieldKind::ANCHOR),
                                                      bind_field<&engrave::AddSpanner::props>("props", OpFieldKind::NAMED_PROPS, false));

    static inline Json example() {
        return json_obj(
            {{"type", "HairPin"}, {"start", json_obj({{"measure", 1}})}, {"end", json_obj({{"measure", 2}, {"offset", "1/2"}})}});
    }
};

template <>
struct OpTraits<engrave::AddTie> {
    static constexpr loia::StrView name = "add_tie";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::AddTie::note>("note", OpFieldKind::EDIT_REF),
                                                      bind_field<&engrave::AddTie::end_note>("end_note", OpFieldKind::EDIT_REF, false));

    static inline Json example() { return json_obj({{"note", "A_A"}}); }
};

template <>
struct OpTraits<engrave::AddTuplet> {
    static constexpr loia::StrView name = "add_tuplet";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::AddTuplet::first>("first", OpFieldKind::EDIT_REF),
                                                      bind_field<&engrave::AddTuplet::last>("last", OpFieldKind::EDIT_REF),
                                                      bind_field<&engrave::AddTuplet::actual>("actual", OpFieldKind::INT_1_1024, false),
                                                      bind_field<&engrave::AddTuplet::normal>("normal", OpFieldKind::INT_1_1024, false));

    static inline Json example() { return json_obj({{"first", "A_A"}, {"last", "A_A"}}); }
};

template <>
struct OpTraits<engrave::AddText> {
    static constexpr loia::StrView name = "add_text";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::AddText::at>("at", OpFieldKind::AT_POS),
                                                      bind_field<&engrave::AddText::style>("style", OpFieldKind::TEXT),
                                                      bind_field<&engrave::AddText::text>("text", OpFieldKind::XML_LONG_TEXT));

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
    static constexpr loia::StrView name = "add_grace_chord";
    static constexpr auto bindings = loia::make_tuple(
        bind_field<&engrave::AddGraceChord::principal>("principal", OpFieldKind::EDIT_REF),
        bind_field<+[](engrave::AddGraceChord &op) noexcept -> auto & { return op.grace.kind; }>("kind", OpFieldKind::GRACE_KIND),
        bind_field<+[](engrave::AddGraceChord &op) noexcept -> auto & { return op.grace.written_duration; }>("duration",
                                                                                                             OpFieldKind::FRACTION),
        bind_field<+[](engrave::AddGraceChord &op) noexcept -> auto & { return op.grace.pitches; }>("pitches", OpFieldKind::PITCH_LIST),
        bind_field<&engrave::AddGraceChord::event_end>("event_end", OpFieldKind::FRACTION, false));

    static inline Json example() {
        return json_obj(
            {{"principal", "A_A"}, {"kind", "acciac"}, {"duration", "1/4"}, {"pitches", json_array({json_obj({{"pitch", 60}})})}});
    }
};

template <>
struct OpTraits<engrave::EnterDrums> {
    static constexpr loia::StrView name = "enter_drums";
    static constexpr auto bindings = loia::make_tuple(bind_field<&engrave::EnterDrums::at>("at", OpFieldKind::ENTRY_AT_POS),
                                                      bind_field<&engrave::EnterDrums::duration>("duration", OpFieldKind::FRACTION),
                                                      bind_field<&engrave::EnterDrums::keys>("keys", OpFieldKind::DRUM_KEY_LIST));

    static inline Json example() {
        return json_obj({{"at", detail::first_beat_example()}, {"duration", "1/4"}, {"keys", json_array({60})}});
    }
};

// Published tools.json / runtime_info wire order (distinct from engrave::Op variant index order).
using WireOpOrder =
    loia::Tuple<engrave::SetProperty, engrave::ResetProperty, engrave::SetStyle, engrave::EnterNotes, engrave::SetPitch,
                engrave::SetDuration, engrave::Remove, engrave::InsertMeasures, engrave::RemoveMeasures, engrave::SetTimeSig,
                engrave::SetKeySig, engrave::InsertClef, engrave::SetLayoutBreak, engrave::AddPart, engrave::RemovePart, engrave::AddStaff,
                engrave::RemoveStaff, engrave::GenerateExcerpts, engrave::AddSpanner, engrave::AddTie, engrave::AddTuplet, engrave::AddText,
                engrave::Add, engrave::AddSpannerToBarEnd, engrave::SetRepeatBarlines, engrave::AddVolta, engrave::AddGraceChord,
                engrave::EnterDrums>;

namespace detail {

template <class Tuple, loia::usize... I>
consteval auto extract_field_specs(const Tuple &bindings, loia::IndexSeq<I...>) {
    return loia::Array<OpFieldSpec, sizeof...(I)>{loia::get<I>(bindings).spec...};
}

template <class OpT>
inline constexpr auto op_fields_storage =
    extract_field_specs(OpTraits<OpT>::bindings, loia::MakeIndexSeq<loia::tuple_size_v<decltype(OpTraits<OpT>::bindings)>>{});

template <class... Ops>
consteval auto build_wire_op_specs(loia::Tuple<Ops...> *) {
    return loia::Array<OpSpec, sizeof...(Ops)>{OpSpec{OpTraits<Ops>::name, op_fields_storage<Ops>, &OpTraits<Ops>::example}...};
}

template <class T, class Tuple, loia::usize... I>
consteval loia::usize tuple_count(loia::IndexSeq<I...>) {
    return ((loia::is_same_v<T, loia::tuple_element_t<I, Tuple>> ? 1u : 0u) + ...);
}

template <loia::usize... I>
consteval bool verify_op_bijection(loia::IndexSeq<I...>) {
    constexpr auto wire_indices = loia::MakeIndexSeq<loia::tuple_size_v<WireOpOrder>>{};
    if (loia::tuple_size_v<WireOpOrder> != loia::variant_size_v<engrave::Op>) return false;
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

static_assert(verify_op_bijection(loia::MakeIndexSeq<loia::variant_size_v<engrave::Op>>{}));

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
inline constexpr auto operation_names = detail::variant_op_names(loia::MakeIndexSeq<loia::variant_size_v<engrave::Op>>{});

// Inclusive range of an integer field, or of each element of an integer list field.
constexpr loia::Pair<loia::i32, loia::i32> op_int_range(OpFieldKind kind) noexcept {
    switch (kind) {
        case OpFieldKind::KEY_INT: return {-7, 7};
        case OpFieldKind::PITCH_INT:
        case OpFieldKind::DRUM_KEY_LIST: return {0, 127};
        case OpFieldKind::TPC_INT: return {-8, 40};
        case OpFieldKind::INT_1_1024:
        case OpFieldKind::INT_1_1024_LIST: return {1, 1024};
        case OpFieldKind::INT_2_1024: return {2, 1024};
        default: return {0, 0};
    }
}

} // namespace music::api
