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

[[gnu::noinline]] Json described(Json schema, const char *description) {
    json_set(schema, "description", description);
    return schema;
}

template <loia::usize N>
Json alternatives(const SchemaBuilder (&builders)[N], const char *description) {
    return described(any_of(builders), description);
}

[[gnu::noinline]] Json integer(i64 low, i64 high) {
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

[[gnu::noinline]] Json object_of(loia::JsonObject props, Json required) {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("type", "object");
    out.set("properties", Json(loia::move(props)));
    out.set("required", loia::move(required));
    out.set("additionalProperties", false);
    return Json(loia::move(out));
}

[[gnu::noinline]] Json object_from(loia::Span<const FieldSpec> fields, loia::Span<const loia::StrView> required = {}) {
    loia::JsonObject props = loia::JsonObject::sorted();
    props.reserve(fields.size());
    for (const FieldSpec &field : fields) props.set(field.key, field.build());
    return object_of(loia::move(props), str_list(required));
}

template <loia::usize N>
Json object_from(loia::Span<const FieldSpec> fields, const loia::StrView (&required)[N]) {
    return object_from(fields, loia::Span<const loia::StrView>(required, N));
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

[[gnu::noinline]] Json const_of(loia::StrView value) {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("const", value);
    return Json(loia::move(out));
}

// A shared shape lives once in the tool's $defs; with_defs() copies in every definition the schema reaches.
[[gnu::noinline]] Json def(loia::StrView name) {
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("$ref", loia::format("#/$defs/{}", name));
    return Json(loia::move(out));
}

Json text_schema() { return str_max(static_cast<int>(text_max_chars)); }

Json long_text_schema() { return str_max(static_cast<int>(long_text_max_chars)); }

Json data_schema() { return str_max(static_cast<int>(base64_max_chars)); }

Json eid_schema() { return str_max(32); }

Json document_schema() { return str_max(static_cast<int>(document_max_chars)); }

Json segment_kind_schema() { return str_max(static_cast<int>(segment_kind_max_chars)); }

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

Json ordinal_schema() { return integer(1, max_i32); }

Json count_schema() { return integer(1, window_max_measures); }

Json voice_schema() { return integer(1, max_voices); }

Json asset_id_schema() { return integer(0, max_i32); }

Json fraction_ref() { return def("fraction"); }

Json op_ref_ref() { return def("op_ref"); }

Json selector_ref() { return def("selector"); }

Json segment_ref() { return def("segment"); }

Json ref_ref() { return def("ref"); }

Json authored_ref() { return def("authored"); }

Json position_ref() { return def("position"); }

Json measure_ref() { return def("measure"); }

Json pitch_token_schema() { return str_max(6); } // C###10, Cbbb-2 and d127

Json midi_schema() { return integer(0, 127); }

Json volume_schema() { return number_range(-120, 24); }

Json balance_schema() { return number_range(-1, 1); }

// ---------------------------------------------------------------------------
// $defs
// ---------------------------------------------------------------------------

Json fraction_def() { return described(str_max(42), "Exact whole-note fraction, e.g. 3/8."); }

Json op_ref_def() {
    static constexpr FieldSpec fields[] = {
        {"from_op", [] { return integer(0, static_cast<i64>(batch_max_ops) - 1); }},
        {"item", [] { return integer(0, 65535); }},
    };
    return described(object_from(fields, {"from_op", "item"}), "The item-th element the from_op-th op of this batch created.");
}

Json position_def() {
    static constexpr FieldSpec fields[] = {
        {"measure", ordinal_schema},
        {"staff", ordinal_schema},
        {"voice", voice_schema},
        {"offset", fraction_ref},
    };
    return described(object_from(fields, {"measure"}), "A bar-local onset; offset is from the bar start.");
}

Json segment_def() {
    static constexpr FieldSpec fields[] = {
        {"kind", [] { return const_of("segment"); }},
        {"measure", eid_schema},
        {"staff", ordinal_schema},
        {"voice", voice_schema},
        {"tick", fraction_ref},
        {"segment_kind", segment_kind_schema},
    };
    return described(object_from(fields, {"kind", "measure", "staff", "voice", "tick", "segment_kind"}), "A score-wide tick.");
}

Json selector_def() {
    static constexpr FieldSpec fields[] = {
        {"measure", ordinal_schema},   {"offset", fraction_ref},  {"staff", ordinal_schema},
        {"voice", voice_schema},       {"note", ordinal_schema},  {"pitch", [] { return any_of({midi_schema, pitch_token_schema}); }},
        {"type", segment_kind_schema}, {"index", ordinal_schema}, {"part", ordinal_schema},
    };
    return described(object_from(fields),
                     "The element at a bar's onset when the op runs: its chord or rest, a note by number (lowest first) or pitch, or "
                     "the index-th attached element of a type. Also {measure,type:'Measure'}, {staff,type:'Staff'} or {part}.");
}

Json ref_def() { return any_of({eid_schema, selector_ref, segment_ref, op_ref_ref}); }

Json ordinal_ref_def(const char *description) { return described(any_of({ordinal_schema, eid_schema, op_ref_ref}), description); }

Json authored_def() {
    static constexpr FieldSpec fields[] = {
        {"owner", eid_schema},
        {"role", segment_kind_schema},
        {"ordinal", ordinal_schema},
        {"subordinal", ordinal_schema},
    };
    return described(object_from(fields, {"owner", "role"}), "An authored sub-element of owner, e.g. role stem of a chord.");
}

Json value_def() {
    return described(any_of({boolean_schema, num_schema, raw_string_schema, int_array_schema, object_type_schema, null_type_schema}),
                     "The property's or style's native JSON value.");
}

Json mix_def() {
    static constexpr FieldSpec fields[] = {
        {"volume_db", volume_schema},
        {"balance", balance_schema},
        {"mute", boolean_schema},
        {"solo", boolean_schema},
    };
    return object_from(fields, {});
}

struct DefSpec {
    loia::StrView name;
    SchemaBuilder build;
};

constexpr DefSpec defs[] = {
    {"fraction", fraction_def},
    {"op_ref", op_ref_def},
    {"position", position_def},
    {"segment", segment_def},
    {"selector", selector_def},
    {"ref", ref_def},
    {"measure", [] { return ordinal_ref_def("A bar number, as the bar is when the op runs, or a measure EID."); }},
    {"staff", [] { return ordinal_ref_def("A staff number, as the staff is when the op runs, or a staff EID."); }},
    {"part", [] { return ordinal_ref_def("A part number, as the part is when the op runs, or a part EID."); }},
    {"anchor",
     [] {
         return described(any_of({ordinal_schema, ref_ref}), "A position, or a bar number: a barline's bar or the bar a line ends with.");
     }},
    {"authored", authored_def},
    {"value", value_def},
    {"mix", mix_def},
};

void collect_refs(const Json &node, HashSet<loia::String> &seen) {
    if (node.is_array()) {
        for (const auto &item : node.elements()) collect_refs(item, seen);
        return;
    }
    if (!node.is_object()) return;
    for (const auto &[key, value] : node.members()) {
        const auto target = value.try_str();
        if (key.view() == "$ref" && target && target->starts_with("#/$defs/")) {
            const auto name = target->substr(8);
            if (seen.contains(loia::String(name))) continue;
            seen.insert(loia::String(name));
            for (const auto &spec : defs) {
                if (spec.name == name) collect_refs(spec.build(), seen);
            }
        } else {
            collect_refs(value, seen);
        }
    }
}

[[gnu::noinline]] Json with_defs(Json schema) {
    HashSet<loia::String> seen;
    collect_refs(schema, seen);
    if (seen.empty()) return schema;
    loia::JsonObject out = loia::JsonObject::sorted();
    for (const auto &spec : defs) {
        if (seen.contains(loia::String(spec.name))) out.set(spec.name, spec.build());
    }
    json_set(schema, "$defs", Json(loia::move(out)));
    return schema;
}

// ---------------------------------------------------------------------------
// Operations
// ---------------------------------------------------------------------------

Json lane_content_schema() {
    Json content = long_text_schema();
    json_set(content, "description", loia::String(phrase_grammar) + " " + phrase_grace_defaults);
    return content;
}

Json lanes_schema() {
    static constexpr FieldSpec fields[] = {
        {"measure", ordinal_schema},
        {"offset", fraction_ref},
        {"staff", ordinal_schema},
        {"voice", voice_schema},
        {"pitch_mode", enum_choices<engrave::PitchDomain>},
        {"content", lane_content_schema},
    };
    Json lanes = schema_array(object_from(fields, {"measure", "content"}));
    json_set(lanes, "minItems", 1);
    return lanes;
}

Json part_selector_schema() { return any_of({ordinal_schema, eid_schema}); }

Json mix_tracks_schema() {
    static constexpr FieldSpec fields[] = {
        {"part", part_selector_schema}, {"instrument_id", text_schema}, {"chord_symbols", boolean_schema}, {"volume_db", volume_schema},
        {"balance", balance_schema},    {"mute", boolean_schema},       {"solo", boolean_schema},
    };
    return described(schema_array(object_from(fields, {"part"})),
                     "A part's first instrument unless instrument_id or chord_symbols picks another.");
}

Json grace_kind_schema() {
    loia::Array<loia::StrView, engrave::grace_kind_tokens.size()> names{};
    usize i = 0;
    for (const auto &[name, kind] : engrave::grace_kind_tokens) names[i++] = name;
    return choices(loia::Span<const loia::StrView>(names));
}

Json field_schema(OpFieldKind kind) {
    switch (kind) {
        case OpFieldKind::EDIT_REF:
        case OpFieldKind::NOTE_REF:
        case OpFieldKind::CHORD_REF:
        case OpFieldKind::ANCHOR: return ref_ref();
        case OpFieldKind::ANCHOR_OR_MEASURE: return def("anchor");
        case OpFieldKind::DOM_TARGET: return any_of({ref_ref, authored_ref});
        case OpFieldKind::PART_REF: return def("part");
        case OpFieldKind::MEASURE_REF: return measure_ref();
        case OpFieldKind::STAFF_REF: return def("staff");
        case OpFieldKind::AT_POS:
        case OpFieldKind::ENTRY_AT_POS: return any_of({position_ref, segment_ref});
        case OpFieldKind::SCORE_EXCERPT: return eid_schema();
        case OpFieldKind::FRACTION:
        case OpFieldKind::TIME_SIG: return fraction_ref();
        case OpFieldKind::TEXT: return text_schema();
        case OpFieldKind::XML_LONG_TEXT: return long_text_schema();
        case OpFieldKind::LAYOUT_KIND: return choices(layout_break_kinds);
        case OpFieldKind::MEASURE_KIND: return choices(measure_kinds);
        case OpFieldKind::GRACE_KIND: return grace_kind_schema();
        case OpFieldKind::LOCK_MODE: return enum_choices<engrave::LockSystems::Mode>();
        case OpFieldKind::BOOL: return boolean_schema();
        case OpFieldKind::PITCH: return any_of({midi_schema, pitch_token_schema});
        case OpFieldKind::PITCH_MODE: return enum_choices<engrave::PitchDomain>();
        case OpFieldKind::KEY_INT:
        case OpFieldKind::TPC_INT:
        case OpFieldKind::DOTS:
        case OpFieldKind::INT_1_1024:
        case OpFieldKind::INT_2_1024: {
            const auto [low, high] = op_int_range(kind);
            return integer(low, high);
        }
        case OpFieldKind::POSITIVE_REAL: {
            Json out = num_schema();
            json_set(out, "exclusiveMinimum", 0);
            return out;
        }
        case OpFieldKind::UNIT_REAL: return number_range(0, 1);
        case OpFieldKind::PITCH_LIST: {
            static constexpr FieldSpec midi[] = {{"pitch", midi_schema}, {"tpc", [] { return field_schema(OpFieldKind::TPC_INT); }}};
            return described(schema_array(any_of({pitch_token_schema, [] { return object_from(midi, {"pitch"}); }})),
                             "Spelled pitches, e.g. Eb4, or {pitch,tpc?}.");
        }
        case OpFieldKind::DRUM_KEY_LIST:
            return described(schema_array(any_of({midi_schema, pitch_token_schema})), "MIDI keys or d0..d127.");
        case OpFieldKind::PART_REF_LIST: return schema_array(def("part"));
        case OpFieldKind::INT_1_1024_LIST: return schema_array(integer(1, 1024));
        case OpFieldKind::MEASURE_GROUPS: {
            static constexpr FieldSpec range[] = {{"first", measure_ref}, {"last", measure_ref}};
            return schema_array(object_from(range, {"first", "last"}));
        }
        case OpFieldKind::PHRASE_LANES: return lanes_schema();
        case OpFieldKind::MIX_MASTER: return def("mix");
        case OpFieldKind::MIX_TRACKS: return mix_tracks_schema();
        case OpFieldKind::PROP_VALUE:
        case OpFieldKind::STYLE_VALUE: return def("value");
        case OpFieldKind::NAMED_PROPS: {
            static constexpr FieldSpec fields[] = {{"name", text_schema}, {"value", [] { return def("value"); }}};
            return schema_array(object_from(fields, {"name", "value"}));
        }
    }
    loia::unreachable();
}

// `required` starts with "op".
[[gnu::noinline]] Json op_object(loia::StrView name, loia::JsonObject props, loia::JsonArray required, const char *doc) {
    props.set("op", const_of(name));
    Json out = object_of(loia::move(props), Json(loia::move(required)));
    if (doc) json_set(out, "description", doc);
    return out;
}

Json fields_op_schema(const OpSpec &spec) {
    loia::JsonObject props = loia::JsonObject::sorted();
    loia::JsonArray required;
    required.emplace_back("op");
    for (const OpFieldSpec &field : spec.fields) {
        Json schema = field_schema(field.kind);
        if (field.doc) json_set(schema, "description", field.doc);
        props.set(field.name, loia::move(schema));
        if (field.required) required.emplace_back(field.name);
    }
    return op_object(spec.name, loia::move(props), loia::move(required), spec.doc);
}

// One add_mark object per writable kind of engrave::mark_vocabulary(), discriminated by its type.
Json mark_field_schema(const engrave::MarkFieldSpec &field) {
    if (field.name == "niente") return boolean_schema();
    if (field.name == "verse") return integer(1, 64);
    if (field.name == "melisma_ticks") return fraction_ref();
    Json out = field.name.ends_with("text") ? long_text_schema() : text_schema();
    if (!field.tokens.empty()) {
        loia::JsonArray names;
        for (const auto token : field.tokens) names.emplace_back(token);
        for (const auto &alias : field.aliases) names.emplace_back(alias.alias);
        out = primitive_type("string");
        json_set(out, "enum", Json(loia::move(names)));
    } else if (!field.aliases.empty()) {
        loia::String doc("A SMuFL name, or");
        for (const auto &alias : field.aliases) loia::format_to(doc, " {}", alias.alias);
        json_set(out, "description", doc);
    }
    if (!field.fallback.empty()) json_set(out, "default", field.fallback);
    return out;
}

Json mark_schema() {
    loia::JsonArray kinds;
    for (const auto &kind : engrave::mark_vocabulary()) {
        if (!kind.writable) continue;
        loia::JsonObject props = loia::JsonObject::sorted();
        loia::JsonArray required;
        required.emplace_back("op");
        required.emplace_back("type");
        props.set("type", const_of(kind.kind));
        if (mark_takes(kind, "at")) props.set("at", def("anchor"));
        if (mark_takes(kind, "start")) {
            props.set("start", ref_ref());
            props.set("end", def("anchor"));
        }
        if (kind.line) {
            required.emplace_back("start");
            required.emplace_back("end");
        } else if (kind.kind != "tremolo") {
            required.emplace_back("at");
        }
        if (mark_takes(kind, "scope")) props.set("scope", choices({"instrument", "staff", "voice"}));
        if (mark_takes(kind, "rich")) props.set("rich", boolean_schema());
        for (const auto &field : kind.fields) props.set(field.name, mark_field_schema(field));
        kinds.push_back(op_object("add_mark", loia::move(props), loia::move(required), nullptr));
    }
    loia::JsonObject out = loia::JsonObject::sorted();
    out.set("anyOf", Json(loia::move(kinds)));
    return Json(loia::move(out));
}

Json spec_schema(const OpSpec &spec) { return spec.name == OpTraits<engrave::AddMark>::name ? mark_schema() : fields_op_schema(spec); }

Json ops_schema(OpTool tool) {
    loia::JsonArray branches;
    for (const OpSpec &spec : op_specs(tool)) {
        Json schema = spec_schema(spec);
        // add_mark's kinds join the list directly instead of nesting one anyOf in another.
        if (const auto *kinds = schema.find("anyOf")) {
            for (const auto &kind : kinds->elements()) branches.push_back(kind);
        } else {
            branches.push_back(loia::move(schema));
        }
    }
    loia::JsonObject items = loia::JsonObject::sorted();
    items.set("anyOf", Json(loia::move(branches)));
    Json ops = schema_array(Json(loia::move(items)));
    json_set(ops, "maxItems", static_cast<int>(batch_max_ops));
    return ops;
}

// ---------------------------------------------------------------------------
// Tools
// ---------------------------------------------------------------------------

Json score_open_schema() {
    static constexpr FieldSpec fields[] = {
        {"path", text_schema},          {"data", data_schema},          {"format", enum_choices<engrave::Format>},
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

Json query_schema() {
    static constexpr FieldSpec fields[] = {
        {"excerpt", eid_schema},
        {"types", [] { return schema_array(text_schema()); }},
        {"first_measure", ordinal_schema},
        {"measure_count", count_schema},
        {"from_measure", eid_schema},
        {"to_measure", eid_schema},
        {"staves", [] { return schema_array(ordinal_schema()); }},
        {"voices", [] { return schema_array(voice_schema()); }},
        {"from_tick", fraction_ref},
        {"to_tick", fraction_ref},
        {"from_offset", fraction_ref},
        {"to_offset", fraction_ref},
        {"props", [] { return schema_array(text_schema()); }},
        {"layout_boxes", boolean_schema},
        {"limit", [] { return integer(1, static_cast<i64>(query_max_results)); }},
        {"cursor", [] { return integer(0, static_cast<i64>(query_max_results)); }},
    };
    return described(object_from(fields, {}), "from_offset and to_offset bound the onset in every bar; not with ticks.");
}

Json score_query_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema},
        {"expected_revision", revision_schema},
        {"mode", enum_choices<detail::args_wire::QueryMode>},
        {"query", query_schema},
        {"target",
         [] {
             return alternatives({eid_schema, object_type_schema},
                                 "EID, selector, {measure,type:'Measure'}, {part}, {staff,type:'Staff'}, "
                                 "{owner,role,ordinal?,subordinal?} or a 1-based page/system/spanner_segment address.");
         }},
        {"props", [] { return schema_array(text_schema()); }},
        {"excerpt", eid_schema},
        {"geometry", [] { return described(boolean_schema(), "lint: also run the rules that read the layout."); }},
        {"rebase", [] { return described(boolean_schema(), "layout_drift: make the current layout the baseline."); }},
    };
    return object_from(fields, {"document", "mode"});
}

Json score_read_music_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema},
        {"expected_revision", revision_schema},
        {"excerpt", eid_schema},
        {"measure", ordinal_schema},
        {"count", count_schema},
        {"staves", [] { return schema_array(ordinal_schema()); }},
        {"voices", [] { return schema_array(voice_schema()); }},
        {"include_ids", boolean_schema},
        {"format",
         [] { return described(enum_choices<detail::args_wire::ReadFormat>(), "text (default): the summary; events: structured bars."); }},
        {"cursor", [] { return described(ordinal_schema(), "The next_cursor of the same read: the bar to continue from."); }},
    };
    return object_from(fields, {"document"});
}

template <OpTool Tool>
Json edit_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema},
        {"expected_revision", revision_schema},
        {"excerpt", eid_schema},
        {"atomic", boolean_schema},
        {"include_ids", [] { return described(boolean_schema(), "Return the IDs the batch created, removed and replaced."); }},
        {"ops", [] { return ops_schema(Tool); }},
    };
    return object_from(fields, {"document", "ops"});
}

Json export_track_schema() {
    static constexpr FieldSpec fields[] = {
        {"part", part_selector_schema},
        {"instrument_id", text_schema},
        {"chord_symbols", boolean_schema},
        {"volume_db", volume_schema},
        {"balance", balance_schema},
        {"mute", boolean_schema},
        {"solo", boolean_schema},
        {"soundfont", [] { return alternatives({asset_id_schema, text_schema}, "Asset ID, or SoundFont name, path or default."); }},
    };
    return described(schema_array(object_from(fields, {"part"})),
                     "A part's first instrument unless instrument_id or chord_symbols picks another.");
}

Json export_options_schema() {
    static constexpr FieldSpec fields[] = {
        {"midi_expand_repeats", boolean_schema},
        {"midi_rpns", boolean_schema},
        {"native_version", text_schema},
        {"fail_on_loss",
         [] { return described(boolean_schema(), "native_version 4.70 only: refuse the export on a degradation warning."); }},
        {"first_page", ordinal_schema},
        {"last_page", [] { return described(ordinal_schema(), "Defaults to the last page."); }},
        {"dpi", [] { return integer(36, 1200); }},
        {"background", boolean_schema},
        {"transparent", boolean_schema},
        {"bitrate_kbps", [] { return integer(0, 512); }},
        {"bit_depth",
         [] {
             Json out = primitive_type("integer");
             json_set(out, "enum", json_array(0, 16, 24, 32));
             return described(loia::move(out), "WAV defaults to 0 (32-bit float); FLAC to 16.");
         }},
        {"use_repeats", boolean_schema},
        {"master_volume_db", volume_schema},
        {"master_balance", balance_schema},
        {"tracks", export_track_schema},
        {"reverb", boolean_schema},
        {"reverb_send", [] { return number_range(0, 1); }},
        {"sample_rate", [] { return integer(1, 384000); }},
    };
    return described(object_from(fields, {}), "Omitted mix values keep the document's mix (set_mix).");
}

Json score_export_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", document_schema},
        {"expected_revision", revision_schema},
        {"format", enum_choices<detail::ExportFormatWire>},
        {"path", text_schema},
        {"excerpt", eid_schema},
        {"options", export_options_schema},
    };
    return object_from(fields, {"document", "format", "path"});
}

Json runtime_info_schema() {
    static constexpr FieldSpec fields[] = {
        {"scope", enum_choices<detail::args_wire::RuntimeScope>},
        {"query",
         [] { return described(text_schema(), "Case-insensitive substring of instrument, style, type, template or operation names."); }},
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

Json runtime_configure_schema() {
    static constexpr FieldSpec fields[] = {
        {"add_font", [] { return described(text_schema(), "A text font file for every document."); }},
        {"soundfonts",
         [] {
             return described(schema_array(any_of({asset_id_schema, text_schema})),
                              "The ordered SoundFonts: asset IDs, names, paths, or default for the startup list. Empty disables audio.");
         }},
    };
    return object_from(fields, {});
}

[[gnu::noinline]] Json build_tool(const ToolDef &tool) {
    loia::JsonObject annotations = loia::JsonObject::sorted();
    annotations.set("readOnlyHint", tool.read);
    annotations.set("destructiveHint", tool.destructive);
    annotations.set("idempotentHint", tool.read);
    annotations.set("openWorldHint", false);

    loia::JsonObject entry = loia::JsonObject::sorted();
    entry.set("name", tool.name);
    entry.set("description", tool.description);
    entry.set("inputSchema", with_defs(tool.schema()));
    entry.set("annotations", Json(loia::move(annotations)));
    return Json(loia::move(entry));
}

} // namespace

Json op_schema(const OpSpec &spec) { return with_defs(spec_schema(spec)); }

Json declared_tools() {
    static constexpr ToolDef tools[] = {
        {"score_open", "Open one path or base64 data and return its document handle and outline.", score_open_schema, false, false},
        {"score_create", "Create a score from a template. The default is Treble_Clef.", score_create_schema, false, false},
        {"score_close", "Release this document and its checkpoints.", score_close_schema, false, true},
        {"score_outline", "Read score metadata, staves, measures and signatures.", score_outline_schema, true, false},
        {"score_query",
         "Inspect elements, properties, page count, layout, audio tracks, the saved mix, lint findings or layout drift since the "
         "baseline.",
         score_query_schema, true, false},
        {"score_read_music",
         "Read notation by bar, staff and voice as text, events or both. A long window stops on a bar boundary and returns "
         "next_cursor.",
         score_read_music_schema, true, false},
        {"score_edit",
         "Edit the music: an atomic batch of ops (runtime_info scope ops). Bar, staff, voice, part and note numbers start at 1 and "
         "resolve as each op runs; {from_op,item} names what an earlier op created. Returns counts unless include_ids.",
         edit_schema<OpTool::EDIT>, false, true},
        {"score_tweak_dom",
         "Set or reset element properties and styles, or add catalogue elements and spanners, as an atomic batch. A target is an "
         "EID, selector or authored sub-element.",
         edit_schema<OpTool::TWEAK>, false, true},
        {"score_export", "Write a score, image, audio file or position map. PNG and SVG paths name directories of page files.",
         score_export_schema, false, true},
        {"runtime_info", "Inspect capabilities, limits, assets and engine catalogues.", runtime_info_schema, true, false},
        {"checkpoint", "Save a named in-memory snapshot.", checkpoint_schema, false, true},
        {"restore_checkpoint", "Restore a named snapshot and advance the revision.", checkpoint_schema, false, true},
        {"drop_checkpoint", "Release a named snapshot.", checkpoint_schema, false, true},
        {"runtime_configure", "Add a font or replace the ordered SoundFont list.", runtime_configure_schema, false, true},
    };
    loia::JsonArray items;
    items.reserve(sizeof(tools) / sizeof(tools[0]));
    for (const ToolDef &tool : tools) items.push_back(build_tool(tool));
    return Json(loia::move(items));
}

} // namespace music::api
