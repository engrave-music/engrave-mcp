module engrave_mcp.registry;

import engrave;
import engrave_mcp.json;
import engrave_mcp.types;
import loia.containers.hash;
import loia.core;
import loia.json;
import loia.sys;
import loia.text;

namespace music::api {
namespace {

using SchemaBuilder = Json (*)();

struct FieldSpec {
    loia::StrView key;
    SchemaBuilder build;
};

struct ToolDef {
    const char *name;
    const char *description;
    SchemaBuilder schema;
    bool read;
    bool destructive;
};

[[gnu::noinline]] Json str_list(loia::Span<const loia::StrView> values) {
    loia::JsonArray items;
    items.reserve(values.size());
    for (const loia::StrView v : values) items.emplace_back(v);
    return Json(loia::move(items));
}

template <loia::usize N>
Json str_list(const loia::StrView (&values)[N]) {
    return str_list(loia::Span<const loia::StrView>(values, N));
}

[[gnu::noinline]] Json int_list(loia::Span<const int> values) {
    loia::JsonArray items;
    items.reserve(values.size());
    for (const int v : values) items.emplace_back(v);
    return Json(loia::move(items));
}

template <loia::usize N>
Json int_list(const int (&values)[N]) {
    return int_list(loia::Span<const int>(values, N));
}

[[gnu::noinline]] Json schema_array(Json item) {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "array");
    out.set("items", loia::move(item));
    return Json(loia::move(out));
}

[[gnu::noinline]] Json choices(loia::Span<const loia::StrView> values) {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "string");
    out.set("enum", str_list(values));
    return Json(loia::move(out));
}

template <loia::usize N>
Json choices(const loia::StrView (&values)[N]) {
    return choices(loia::Span<const loia::StrView>(values, N));
}

[[gnu::noinline]] Json any_of(loia::Span<const SchemaBuilder> builders) {
    loia::JsonArray items;
    items.reserve(builders.size());
    for (const SchemaBuilder build : builders) items.push_back(build());

    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("anyOf", Json(loia::move(items)));
    return Json(loia::move(out));
}

template <loia::usize N>
Json any_of(const SchemaBuilder (&builders)[N]) {
    return any_of(loia::Span<const SchemaBuilder>(builders, N));
}

[[gnu::noinline]] Json alternatives(loia::Span<const SchemaBuilder> builders, const char *description) {
    Json out = any_of(builders);
    json_set(out, "description", description);
    return out;
}

template <loia::usize N>
Json alternatives(const SchemaBuilder (&builders)[N], const char *description) {
    return alternatives(loia::Span<const SchemaBuilder>(builders, N), description);
}

[[gnu::noinline]] Json integer(int low, int high) {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "integer");
    out.set("minimum", low);
    out.set("maximum", high);
    return Json(loia::move(out));
}

[[gnu::noinline]] Json number_range(int low, int high) {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "number");
    out.set("minimum", low);
    out.set("maximum", high);
    return Json(loia::move(out));
}

[[gnu::noinline]] Json object_from(loia::Span<const FieldSpec> fields, loia::Span<const loia::StrView> required = {}) {
    loia::JsonObject props = loia::JsonObject::sorted();
    props.reserve(fields.size());
    for (const FieldSpec &field : fields) props.set(field.key, field.build());

    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "object");
    out.set("properties", Json(loia::move(props)));
    out.set("required", str_list(required));
    out.set("additionalProperties", false);
    return Json(loia::move(out));
}

template <loia::usize N>
Json object_from(loia::Span<const FieldSpec> fields, const loia::StrView (&required)[N]) {
    return object_from(fields, loia::Span<const loia::StrView>(required, N));
}

[[gnu::noinline]] Json described(Json schema, const char *description) {
    json_set(schema, "description", description);
    return schema;
}

[[gnu::noinline]] Json str_max(int max_length) {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "string");
    out.set("maxLength", max_length);
    return Json(loia::move(out));
}

[[gnu::noinline]] Json primitive_type(const char *type_name) {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", type_name);
    return Json(loia::move(out));
}

Json text_schema() { return str_max(static_cast<int>(text_max_chars)); }

Json long_text_schema() { return str_max(static_cast<int>(long_text_max_chars)); }

Json data_schema() { return str_max(static_cast<int>(base64_max_chars)); }

Json eid_schema() { return str_max(32); }

Json document_schema() { return str_max(static_cast<int>(document_max_chars)); }

Json segment_kind_schema() { return str_max(static_cast<int>(segment_kind_max_chars)); }

// The published schemas carry no $defs, so every position repeats its shapes inline; they stay undescribed
// and score_edit's description explains them once.
Json fraction_schema() { return str_max(42); }

Json offset_fraction_schema() { return described(fraction_schema(), "Exact whole-note fraction, e.g. 3/8."); }

Json time_sig_schema() { return described(fraction_schema(), "Written time signature, e.g. 6/8; keeps its numerator and denominator."); }

Json revision_schema() {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "string");
    out.set("pattern", "^(0|[1-9][0-9]*)$");
    out.set("maxLength", 20);
    return Json(loia::move(out));
}

Json boolean_schema() { return primitive_type("boolean"); }

Json num_schema() { return primitive_type("number"); }

Json raw_string_schema() { return primitive_type("string"); }

Json int_array_schema() { return schema_array(primitive_type("integer")); }

Json object_type_schema() { return primitive_type("object"); }

Json null_type_schema() { return primitive_type("null"); }

Json idx_schema() { return integer(0, max_i32); }

Json bar_schema() { return integer(1, max_i32); }

Json count_schema() { return integer(1, window_max_measures); }

Json voice_schema() { return integer(1, max_voices); }

Json op_int_schema(OpFieldKind kind) {
    const auto [low, high] = op_int_range(kind);
    return integer(low, high);
}

Json key_schema() { return op_int_schema(OpFieldKind::KEY_INT); }

Json pitch_schema() { return op_int_schema(OpFieldKind::PITCH); }

// Long enough for C###10, Cbbb-2 and d127.
Json pitch_token_schema() { return str_max(6); }

Json pitch_choice_schema() { return any_of({pitch_schema, pitch_token_schema}); }

Json pitch_or_spelled_schema() { return described(pitch_choice_schema(), "MIDI number or spelled pitch, e.g. Eb4."); }

Json tpc_schema() { return op_int_schema(OpFieldKind::TPC_INT); }

Json verse_schema() { return op_int_schema(OpFieldKind::VERSE); }

Json dots_schema() { return op_int_schema(OpFieldKind::DOTS); }

Json n1024_schema() { return op_int_schema(OpFieldKind::INT_1_1024); }

Json n2_1024_schema() { return op_int_schema(OpFieldKind::INT_2_1024); }

Json from_op_schema() { return integer(0, static_cast<int>(batch_max_ops) - 1); }

Json op_item_schema() { return integer(0, 65535); }

Json volume_schema() { return number_range(-120, 24); }

Json balance_schema() { return number_range(-1, 1); }

Json reverb_schema() { return described(boolean_schema(), "Enable reverb (default true)."); }

Json add_font_schema() { return described(text_schema(), "Path to a text font file to register for all documents in this runtime."); }

Json marking_scope_schema() {
    return described(choices({"instrument", "staff", "voice"}), "Dynamic, hairpin or expression. Use staff for independent piano hands.");
}

Json dpi_schema() { return integer(36, 1200); }

Json first_page_schema() { return described(idx_schema(), "First page to export (0-based index, inclusive)."); }

Json last_page_schema() {
    return described(integer(-1, max_i32), "Last page to export (0-based index, inclusive). Use -1 for the last page.");
}

Json limit_schema() { return integer(1, static_cast<int>(query_max_results)); }

Json cursor_schema() { return integer(0, static_cast<int>(query_max_results)); }

Json bitrate_schema() { return integer(0, 512); }

Json sample_rate_schema() { return integer(1, 384000); }

Json text_array_schema() { return schema_array(text_schema()); }

Json bar_array_schema() { return schema_array(bar_schema()); }

Json voice_array_schema() { return schema_array(voice_schema()); }

Json n1024_array_schema() { return schema_array(n1024_schema()); }

Json drum_keys_schema() {
    return described(schema_array(any_of({pitch_schema, pitch_token_schema})), "MIDI numbers or drum keys, e.g. d36.");
}

Json format_schema() { return enum_choices<engrave::Format>(); }

Json output_format_schema() { return enum_choices<detail::ExportFormatWire>(); }

Json scope_schema() { return enum_choices<detail::args_wire::RuntimeScope>(); }

Json mode_schema() { return enum_choices<detail::args_wire::QueryMode>(); }

Json pitch_mode_schema() { return enum_choices<detail::args_wire::PitchModeWire>(); }

Json segment_kind_tag_schema() { return choices({"segment"}); }

Json value_schema() {
    return alternatives({boolean_schema, num_schema, raw_string_schema, int_array_schema, object_type_schema, null_type_schema},
                        "Native JSON value for the property or style.");
}

Json query_target_schema() {
    return alternatives({eid_schema, object_type_schema},
                        "EID, onset selector, {measure,type:'Measure'}, {part}, {staff,type:'Staff'} or layout address.");
}

// Edit operands never accept page, system or spanner_segment addresses: the engine refuses to edit layout.
Json ref_schema() { return alternatives({eid_schema, object_type_schema}, "EID, selector, segment address or {from_op,item}."); }

Json op_ref_schema() {
    static constexpr FieldSpec fields[] = {
        {"from_op", from_op_schema},
        {"item", op_item_schema},
    };
    return object_from(fields, {"from_op", "item"});
}

Json compact_pos_schema() {
    static constexpr FieldSpec fields[] = {
        {"measure", bar_schema},
        {"staff", bar_schema},
        {"voice", voice_schema},
        {"offset", fraction_schema},
    };
    return object_from(fields, {"measure"});
}

// A position that may also pick one note of its chord, as a glissando endpoint does.
Json compact_note_schema() {
    static constexpr FieldSpec fields[] = {
        {"measure", bar_schema},     {"staff", bar_schema}, {"voice", voice_schema},
        {"offset", fraction_schema}, {"note", bar_schema},  {"pitch", pitch_choice_schema},
    };
    return object_from(fields, {"measure"});
}

Json segment_addr_schema() {
    static constexpr FieldSpec fields[] = {
        {"kind", segment_kind_tag_schema}, {"measure", eid_schema},   {"staff", bar_schema},
        {"voice", voice_schema},           {"tick", fraction_schema}, {"segment_kind", segment_kind_schema},
    };
    return object_from(fields, {"kind", "measure", "staff", "voice", "tick", "segment_kind"});
}

Json measure_ref_schema() { return alternatives({bar_schema, eid_schema, op_ref_schema}, "Bar number, measure EID or {from_op,item}."); }

Json staff_ref_schema() { return alternatives({bar_schema, eid_schema, op_ref_schema}, "Staff number, staff EID or {from_op,item}."); }

Json part_ref_schema() { return alternatives({bar_schema, eid_schema, op_ref_schema}, "Part number, part EID or {from_op,item}."); }

Json part_ref_array_schema() { return schema_array(part_ref_schema()); }

Json anchor_schema() {
    return alternatives({bar_schema, eid_schema, compact_pos_schema, segment_addr_schema, op_ref_schema},
                        "Position, EID or {from_op,item}. add_marking barline: bar number.");
}

Json pos_schema() { return alternatives({compact_pos_schema, segment_addr_schema}, "Compact position or segment address."); }

Json soundfont_schema() { return alternatives({idx_schema, text_schema, null_type_schema}, "SoundFont index, path, name, or null."); }

Json bit_depth_schema() {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "integer");
    out.set("enum", int_list({0, 16, 24, 32}));
    out.set("description", "WAV defaults to 0 (32-bit IEEE float). Use 16 or 24 for integer PCM. FLAC defaults to 16-bit PCM.");
    return Json(loia::move(out));
}

template <bool ByPart>
Json audio_track_schema() {
    static constexpr FieldSpec selector = ByPart ? FieldSpec{"part", bar_schema} : FieldSpec{"track", idx_schema};
    static constexpr FieldSpec fields[] = {
        selector,
        {"volume_db", volume_schema},
        {"balance", balance_schema},
        {"mute", boolean_schema},
        {"solo", boolean_schema},
        {"soundfont", soundfont_schema},
    };
    return object_from(fields, {selector.key});
}

Json track_array_schema() {
    return schema_array(alternatives({audio_track_schema<false>, audio_track_schema<true>},
                                     "Choose exactly one selector. track is a 0-based audio index. part is a 1-based outline part "
                                     "number selecting its primary instrument, skipping chord symbols."));
}

Json fail_on_loss_schema() {
    return described(boolean_schema(),
                     "MSCX/MSCZ with native_version 4.70 only. Refuse export on degradation warnings. Defaults to false.");
}

Json export_options_schema() {
    static constexpr FieldSpec fields[] = {
        {"midi_expand_repeats", boolean_schema},
        {"midi_rpns", boolean_schema},
        {"native_version", text_schema},
        {"fail_on_loss", fail_on_loss_schema},
        {"first_page", first_page_schema},
        {"last_page", last_page_schema},
        {"dpi", dpi_schema},
        {"background", boolean_schema},
        {"transparent", boolean_schema},
        {"bitrate_kbps", bitrate_schema},
        {"bit_depth", bit_depth_schema},
        {"use_repeats", boolean_schema},
        {"master_volume_db", volume_schema},
        {"master_balance", balance_schema},
        {"tracks", track_array_schema},
        {"reverb", reverb_schema},
        {"reverb_send", num_schema},
        {"sample_rate", sample_rate_schema},
    };
    return described(object_from(fields, {}), "Track balance and master_balance preserve the score mix when omitted. Linear pan from -1 "
                                              "left to +1 right uses gains 1-balance and 1+balance.");
}

Json bar_window_schema() { return described(fraction_schema(), "Bar-local offset bound, applied in every bar; not with ticks."); }

Json query_schema() {
    static constexpr FieldSpec fields[] = {
        {"excerpt", eid_schema},
        {"types", text_array_schema},
        {"first_measure", bar_schema},
        {"measure_count", count_schema},
        {"from_measure", eid_schema},
        {"to_measure", eid_schema},
        {"staves", bar_array_schema},
        {"voices", voice_array_schema},
        {"from_tick", offset_fraction_schema},
        {"to_tick", offset_fraction_schema},
        {"from_offset", bar_window_schema},
        {"to_offset", bar_window_schema},
        {"props", text_array_schema},
        {"layout_boxes", boolean_schema},
        {"limit", limit_schema},
        {"cursor", cursor_schema},
    };
    return object_from(fields, {});
}

Json lane_content_schema() {
    Json content = long_text_schema();
    json_set(content, "description", loia::String(phrase_grammar) + " " + phrase_grace_defaults + " " + phrase_markings_note);
    return content;
}

Json lanes_schema() {
    static constexpr FieldSpec fields[] = {
        {"measure", bar_schema}, {"offset", offset_fraction_schema}, {"staff", bar_schema},
        {"voice", voice_schema}, {"pitch_mode", pitch_mode_schema},  {"content", lane_content_schema},
    };
    Json lanes = schema_array(object_from(fields, {"measure", "content"}));
    json_set(lanes, "minItems", 1);
    return lanes;
}

Json op_name_schema() {
    loia::JsonArray items;
    items.reserve(op_specs().size());
    for (const OpSpec &spec : op_specs()) items.emplace_back(spec.name);

    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "string");
    out.set("enum", Json(loia::move(items)));
    return Json(loia::move(out));
}

Json midi_note_schema() {
    static constexpr FieldSpec fields[] = {
        {"pitch", pitch_schema},
        {"tpc", tpc_schema},
    };
    return object_from(fields, {"pitch"});
}

Json pitches_array_schema() {
    return described(schema_array(any_of({pitch_token_schema, midi_note_schema})), "Spelled pitches, e.g. Eb4, or {pitch,tpc?}.");
}

Json named_props_array_schema() {
    static constexpr FieldSpec fields[] = {
        {"name", text_schema},
        {"value", value_schema},
    };
    return schema_array(object_from(fields, {"name", "value"}));
}

Json op_before_schema() { return alternatives({bar_schema, eid_schema, op_ref_schema}, "insert_measures: as measure. add_part: as part."); }

Json op_value_schema() {
    return alternatives({boolean_schema, num_schema, raw_string_schema, int_array_schema, object_type_schema, null_type_schema},
                        "Native JSON value for the property or style. add_marking: token.");
}

Json op_count_schema() { return described(n1024_schema(), "set_repeat_barlines: passes, at least 2."); }

Json op_kind_schema() {
    return described(text_schema(), "Measure kind (Measure|VBox|HBox|TBox|FBox), layout break (line|page|section|nobreak), grace kind "
                                    "(acciac|appog|grace4|grace16|grace32|after8|after16|after32), or add_marking text kind.");
}

Json op_first_last_schema() {
    return alternatives({bar_schema, eid_schema, compact_pos_schema, segment_addr_schema, op_ref_schema},
                        "remove_measures: as measure. add_tuplet: chord or rest position, EID or {from_op,item}.");
}

Json op_start_schema() {
    return alternatives({boolean_schema, eid_schema, compact_note_schema, segment_addr_schema, op_ref_schema},
                        "set_repeat_barlines: flag. Lines: as anchor; note or pitch picks a glissando note.");
}

Json op_end_schema() {
    return alternatives({boolean_schema, bar_schema, eid_schema, compact_note_schema, segment_addr_schema, op_ref_schema},
                        "set_repeat_barlines: flag. Lines: as start, or a bar number to reach that bar's end.");
}

constexpr SchemaBuilder schema_for_kind(OpFieldKind kind) {
    switch (kind) {
        case OpFieldKind::EDIT_REF:
        case OpFieldKind::NOTE_REF:
        case OpFieldKind::CHORD_REF: return ref_schema;
        case OpFieldKind::PART_REF: return part_ref_schema;
        case OpFieldKind::MEASURE_REF: return measure_ref_schema;
        case OpFieldKind::STAFF_REF: return staff_ref_schema;
        case OpFieldKind::ANCHOR:
        case OpFieldKind::ANCHOR_OR_MEASURE: return anchor_schema;
        case OpFieldKind::AT_POS:
        case OpFieldKind::ENTRY_AT_POS: return pos_schema;
        case OpFieldKind::SCORE_EXCERPT: return eid_schema;
        case OpFieldKind::FRACTION: return fraction_schema;
        case OpFieldKind::TIME_SIG: return time_sig_schema;
        case OpFieldKind::TEXT:
        case OpFieldKind::LAYOUT_KIND:
        case OpFieldKind::MEASURE_KIND:
        case OpFieldKind::GRACE_KIND: return text_schema;
        case OpFieldKind::XML_LONG_TEXT: return long_text_schema;
        case OpFieldKind::BOOL: return boolean_schema;
        case OpFieldKind::KEY_INT: return key_schema;
        case OpFieldKind::PITCH: return pitch_or_spelled_schema;
        case OpFieldKind::PITCH_MODE: return pitch_mode_schema;
        case OpFieldKind::TPC_INT: return tpc_schema;
        case OpFieldKind::VERSE: return verse_schema;
        case OpFieldKind::DOTS: return dots_schema;
        case OpFieldKind::POSITIVE_REAL: return num_schema;
        case OpFieldKind::INT_1_1024: return n1024_schema;
        case OpFieldKind::INT_2_1024: return n2_1024_schema;
        case OpFieldKind::PITCH_LIST: return pitches_array_schema;
        case OpFieldKind::DRUM_KEY_LIST: return drum_keys_schema;
        case OpFieldKind::PART_REF_LIST: return part_ref_array_schema;
        case OpFieldKind::INT_1_1024_LIST: return n1024_array_schema;
        case OpFieldKind::PROP_VALUE:
        case OpFieldKind::STYLE_VALUE: return value_schema;
        case OpFieldKind::NAMED_PROPS: return named_props_array_schema;
    }
    loia::unreachable();
}

constexpr SchemaBuilder polymorphic_op_field_schema(loia::StrView name) {
    static constexpr FieldSpec overrides[] = {
        {"scope", marking_scope_schema}, {"before", op_before_schema},    {"count", op_count_schema},
        {"kind", op_kind_schema},        {"first", op_first_last_schema}, {"last", op_first_last_schema},
        {"start", op_start_schema},      {"end", op_end_schema},          {"value", op_value_schema},
    };
    for (const FieldSpec &entry : overrides) {
        if (entry.key == name) return entry.build;
    }
    return nullptr;
}

consteval bool verify_op_field_schemas() {
    for (usize i = 0; i < wire_op_specs.size(); ++i) {
        for (const OpFieldSpec &f : wire_op_specs[i].fields) {
            if (f.name == "op") return false;
            if (polymorphic_op_field_schema(f.name) != nullptr) continue;
            const SchemaBuilder expected = schema_for_kind(f.kind);
            for (usize j = i; j < wire_op_specs.size(); ++j) {
                for (const OpFieldSpec &g : wire_op_specs[j].fields) {
                    if (g.name == f.name && schema_for_kind(g.kind) != expected) return false;
                }
            }
        }
    }
    return true;
}

static_assert(verify_op_field_schemas());

Json ops_schema() {
    HashMap<loia::StrView, SchemaBuilder> builders;
    builders.emplace("op", op_name_schema);
    for (const OpSpec &spec : op_specs()) {
        for (const OpFieldSpec &field : spec.fields) {
            const loia::StrView key = field.name;
            if (SchemaBuilder poly = polymorphic_op_field_schema(field.name)) {
                builders.try_emplace(key, poly);
                continue;
            }
            SchemaBuilder build = schema_for_kind(field.kind);
            const auto [it, inserted] = builders.try_emplace(key, build);
            if (!inserted && it->second != build) loia::panic("conflicting op field schema");
        }
    }
    loia::JsonObject props = loia::JsonObject::sorted();
    props.reserve(builders.size());
    for (const auto &[key, build] : builders) props.set(key, build());

    loia::JsonObject item = loia::JsonObject::sorted();
    item.set("type", "object");
    item.set("properties", Json(loia::move(props)));
    item.set("required", str_list({"op"}));
    item.set("additionalProperties", false);

    Json ops = schema_array(Json(loia::move(item)));
    json_set(ops, "maxItems", static_cast<int>(batch_max_ops));
    return ops;
}

Json score_open_schema() {
    static constexpr FieldSpec fields[] = {
        {"path", text_schema},          {"data", data_schema},          {"format", format_schema},
        {"filename_hint", text_schema}, {"strict_ids", boolean_schema},
    };
    return object_from(fields, {});
}

Json score_create_schema() {
    static constexpr FieldSpec fields[] = {
        {"template_id", text_schema}, {"template_path", text_schema}, {"title", text_schema},
        {"subtitle", text_schema},    {"composer", text_schema},      {"lyricist", text_schema},
    };
    return object_from(fields, {});
}

Json score_close_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema},
    };
    return object_from(fields, {"document"});
}

Json score_outline_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema},
        {"expected_revision", revision_schema},
        {"excerpt", eid_schema},
    };
    return object_from(fields, {"document"});
}

Json score_query_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema},   {"expected_revision", revision_schema}, {"mode", mode_schema},   {"query", query_schema},
        {"target", query_target_schema}, {"props", text_array_schema},           {"excerpt", eid_schema},
    };
    return object_from(fields, {"document", "mode"});
}

Json score_read_music_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema},  {"expected_revision", revision_schema},
        {"excerpt", eid_schema},        {"measure", bar_schema},
        {"count", count_schema},        {"staves", bar_array_schema},
        {"voices", voice_array_schema}, {"include_ids", boolean_schema},
    };
    return object_from(fields, {"document"});
}

Json score_edit_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema}, {"expected_revision", revision_schema},
        {"excerpt", eid_schema},       {"atomic", boolean_schema},
        {"detail", boolean_schema},    {"ops", ops_schema},
    };
    return object_from(fields, {"document", "ops"});
}

Json score_export_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema}, {"expected_revision", revision_schema}, {"format", output_format_schema}, {"path", text_schema},
        {"excerpt", eid_schema},       {"options", export_options_schema},
    };
    return object_from(fields, {"document", "format", "path"});
}

Json runtime_query_schema() {
    return described(text_schema(), "Case-insensitive substring of instrument ID/name/group, style name, type name, "
                                    "template ID/title/category or operation names, field names and documentation (scopes instruments, "
                                    "styles, types, templates, ops).");
}

Json runtime_info_schema() {
    static constexpr FieldSpec fields[] = {
        {"scope", scope_schema},
        {"query", runtime_query_schema},
        {"type", text_schema},
        {"op", text_schema},
    };
    return object_from(fields, {});
}

Json checkpoint_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema},
        {"expected_revision", revision_schema},
        {"name", text_schema},
    };
    return object_from(fields, {"document", "name"});
}

Json marking_anchor_schema() { return any_of({bar_schema, eid_schema, object_type_schema}); }

Json marking_start_schema() { return any_of({eid_schema, object_type_schema}); }

Json markings_schema() {
    loia::JsonObject props = loia::JsonObject::sorted();
    const auto &fields = detail::op_fields_storage<engrave::AddMarking>;
    props.reserve(fields.size());
    for (const OpFieldSpec &field : fields) {
        SchemaBuilder build = schema_for_kind(field.kind);
        if (field.name == "anchor" || field.name == "end") {
            build = marking_anchor_schema;
        } else if (field.name == "start") {
            build = marking_start_schema;
        } else if (field.name == "scope") {
            build = marking_scope_schema;
        }
        props.set(field.name, build());
    }
    loia::JsonObject item = loia::JsonObject::sorted();
    item.set("type", "object");
    item.set("properties", Json(loia::move(props)));
    item.set("required", str_list({"type"}));
    item.set("additionalProperties", false);

    Json markings = schema_array(Json(loia::move(item)));
    json_set(markings, "maxItems", static_cast<int>(batch_max_ops));
    json_set(markings, "description",
             "Optional add_marking objects (without op) applied atomically after lanes. Use {measure,staff?,voice?,offset?}, EID, or "
             "bar number (for barline or line end). See runtime_info scope ops for vocabulary.");
    return markings;
}

Json score_write_phrase_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema}, {"expected_revision", revision_schema}, {"excerpt", eid_schema},
        {"lanes", lanes_schema},       {"markings", markings_schema},
    };
    return object_from(fields, {"document", "lanes"});
}

Json soundfonts_schema() {
    return described(text_array_schema(), "Ordered SoundFont paths for all documents. Use 'default' to include the startup SoundFonts at "
                                          "that position. An empty list disables audio.");
}

Json runtime_configure_schema() {
    static constexpr FieldSpec fields[] = {
        {"add_font", add_font_schema},
        {"soundfonts", soundfonts_schema},
    };
    return object_from(fields, {});
}

[[gnu::noinline]] Json build_tool(const ToolDef &def) {
    loia::JsonObject annotations = loia::JsonObject::sorted();
    annotations.set("readOnlyHint", def.read);
    annotations.set("destructiveHint", def.destructive);
    annotations.set("idempotentHint", def.read);
    annotations.set("openWorldHint", false);

    loia::JsonObject entry = loia::JsonObject::sorted();
    entry.set("name", def.name);
    entry.set("description", def.description);
    entry.set("inputSchema", def.schema());
    entry.set("annotations", Json(loia::move(annotations)));
    return Json(loia::move(entry));
}

} // namespace

Json declared_tools() {
    static constexpr ToolDef defs[] = {
        {"score_open", "Open one path or base64 data and return its document handle and outline.", score_open_schema, false, false},
        {"score_create", "Create a score from a template. The default is Treble_Clef.", score_create_schema, false, false},
        {"score_close", "Release this document and its checkpoints.", score_close_schema, false, true},
        {"score_outline", "Read score metadata, staves, measures and signatures.", score_outline_schema, true, false},
        {"score_query", "Inspect elements, properties, page count, layout (pages and systems with 1-based measure ranges) or audio tracks.",
         score_query_schema, true, false},
        {"score_read_music", "Read notation by bar, staff and voice. Returns a musical summary and structured events.",
         score_read_music_schema, true, false},
        {"score_edit",
         "Atomic by default. See runtime_info scope ops for operation shapes. excerpt scopes the batch. Resolve 1-based bar, staff, "
         "voice, part and note numbers at each op. Use {measure,staff?,voice?,offset?} for a bar-local onset or a segment address "
         "for a score-wide tick. Select a chord or rest at its onset, a note by note or pitch (including d0..d127), or a marking "
         "by type and index. Properties also accept {measure,type:'Measure'}, {part} or {staff,type:'Staff'}. "
         "{from_op,item} refers to an earlier creation.",
         score_edit_schema, false, true},
        {"score_export", "Write a score, image, audio file or position map. PNG and SVG paths name directories of page files.",
         score_export_schema, false, true},
        {"runtime_info", "Inspect capabilities, limits and selected engine catalogues.", runtime_info_schema, true, false},
        {"checkpoint", "Save a named in-memory snapshot.", checkpoint_schema, false, true},
        {"restore_checkpoint", "Restore a named snapshot and advance the revision.", checkpoint_schema, false, true},
        {"drop_checkpoint", "Release a named snapshot.", checkpoint_schema, false, true},
        {"score_write_phrase", "Enter one or more musical lanes and optional markings together in an atomic edit.",
         score_write_phrase_schema, false, true},
        {"runtime_configure", "Add a font or replace the ordered SoundFont list.", runtime_configure_schema, false, true},
    };
    loia::JsonArray items;
    items.reserve(sizeof(defs) / sizeof(defs[0]));
    for (const ToolDef &def : defs) items.push_back(build_tool(def));
    return Json(loia::move(items));
}

} // namespace music::api
