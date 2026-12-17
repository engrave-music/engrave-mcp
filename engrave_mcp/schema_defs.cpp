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
    if (high != max_i32) out.set("maximum", high);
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
    if (!required.empty()) out.set("required", loia::move(required));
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

Json text_schema() { return primitive_type("string"); }

Json revision_schema() { return json_obj({{"type", "string"}, {"pattern", "^(0|[1-9][0-9]*)$"}}); }

Json time_sig_schema() { return described(text_schema(), "e.g. 4/4, 6/8."); }

Json boolean_schema() { return primitive_type("boolean"); }

Json num_schema() { return primitive_type("number"); }

Json int_array_schema() { return schema_array(primitive_type("integer")); }

Json object_type_schema() { return primitive_type("object"); }

Json null_type_schema() { return primitive_type("null"); }

Json ordinal_schema() { return integer(1, max_i32); }

Json bar_schema() { return integer(0, max_i32); }

Json count_schema() { return integer(1, window_max_measures); }

Json voice_schema() { return integer(1, max_voices); }

Json asset_id_schema() { return integer(0, max_i32); }

Json fraction_ref() { return def("fraction"); }

Json op_ref_ref() { return def("op_ref"); }

Json selector_ref() { return def("selector"); }

Json ref_ref() { return def("ref"); }

Json authored_ref() { return def("authored"); }

Json measure_ref() { return def("measure"); }

Json midi_schema() { return integer(0, 127); }

Json volume_schema() { return number_range(-120, 24); }

Json balance_schema() { return number_range(-1, 1); }

// ---------------------------------------------------------------------------
// $defs
// ---------------------------------------------------------------------------

Json fraction_def() { return json_obj({{"type", "string"}, {"description", "Whole notes: 0, 1/4, 3/8."}}); }

Json op_ref_def() {
    static constexpr FieldSpec fields[] = {
        {"from_op", [] { return integer(0, static_cast<i64>(batch_max_ops) - 1); }},
        {"item", [] { return integer(0, 65535); }},
    };
    return object_from(fields, {"from_op", "item"});
}

Json selector_def() {
    static constexpr FieldSpec fields[] = {
        {"measure", ordinal_schema},
        {"bar", bar_schema},
        {"offset", fraction_ref},
        {"staff", ordinal_schema},
        {"voice", voice_schema},
        {"note", ordinal_schema},
        {"pitch", [] { return def("pitch"); }},
        {"type", text_schema},
        {"index", ordinal_schema},
        {"part", ordinal_schema},
    };
    return described(object_from(fields), "Onset (measure|bar: 0=pickup), note (note|pitch), mark (type/index), or Measure/Staff/Part.");
}

Json ref_def() { return any_of({text_schema, selector_ref, op_ref_ref}); }

Json ordinal_ref_def() { return any_of({ordinal_schema, text_schema, op_ref_ref}); }

Json bar_ref_obj() {
    static constexpr FieldSpec fields[] = {{"bar", bar_schema}};
    return object_from(fields, {"bar"});
}

Json measure_ref_def() { return any_of({ordinal_schema, text_schema, op_ref_ref, bar_ref_obj}); }

Json key_def() {
    return described(any_of({[] { return integer(-7, 7); }, text_schema}), "Fifths (-7..7) or C, Eb, F#m, Dm.");
}

Json authored_def() {
    static constexpr FieldSpec fields[] = {
        {"owner", text_schema},
        {"role", text_schema},
        {"ordinal", ordinal_schema},
        {"subordinal", ordinal_schema},
    };
    return described(object_from(fields, {"owner", "role"}), "e.g. stem on chord.");
}

Json value_def() {
    return described(any_of({boolean_schema, num_schema, text_schema, int_array_schema, object_type_schema, null_type_schema}),
                     "Native JSON value.");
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

Json export_options_schema();

constexpr DefSpec defs[] = {
    {"revision", revision_schema},
    {"fraction", fraction_def},
    {"key", key_def},
    {"pitch", [] { return any_of({midi_schema, text_schema}); }},
    {"pitch_mode", enum_choices<engrave::PitchDomain>},
    {"scope", [] { return choices({"instrument", "staff", "voice"}); }},
    {"hook",
     [] {
         for (const auto &kind : engrave::mark_vocabulary()) {
             for (const auto &field : kind.fields) {
                 if (field.kind == engrave::MarkFieldKind::HOOK) return choices(field.tokens);
             }
         }
         loia::unreachable();
     }},
    {"set",
     [] {
         static constexpr FieldSpec fields[] = {{"placement", [] { return choices({"above", "below"}); }},
                                                {"offset",
                                                 [] {
                                                     static constexpr FieldSpec xy[] = {{"x", num_schema}, {"y", num_schema}};
                                                     return object_from(xy, {"x", "y"});
                                                 }},
                                                {"color", [] { return described(text_schema(), "#RRGGBB[AA]"); }},
                                                {"visible", boolean_schema}};
         return object_from(fields);
     }},
    {"props",
     [] {
         static constexpr FieldSpec fields[] = {{"name", text_schema}, {"value", [] { return def("value"); }}};
         return schema_array(object_from(fields, {"name", "value"}));
     }},
    {"op_ref", op_ref_def},
    {"selector", selector_def},
    {"ref", ref_def},
    {"measure", measure_ref_def},
    {"ord_ref", ordinal_ref_def},
    {"anchor", [] { return described(any_of({ordinal_schema, ref_ref}), "Int = bar end."); }},
    {"authored", authored_def},
    {"value", value_def},
    {"mix", mix_def},
    {"export_options", export_options_schema},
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

[[gnu::noinline]] Json with_defs(Json schema, bool source = false) {
    HashSet<loia::String> seen;
    collect_refs(schema, seen);
    if (seen.empty()) return schema;
    loia::JsonObject out = loia::JsonObject::sorted();
    for (const auto &spec : defs) {
        if (!seen.contains(loia::String(spec.name)) || (source && spec.name == "op_ref")) continue;
        out.set(spec.name, source && spec.name == "ref" ? any_of({text_schema, selector_ref}) : spec.build());
    }
    json_set(schema, "$defs", Json(loia::move(out)));
    return schema;
}

// ---------------------------------------------------------------------------
// Operations
// ---------------------------------------------------------------------------

Json lane_content_schema() {
    Json content = text_schema();
    json_set(content, "description", loia::String(phrase_grammar) + " " + phrase_grace_defaults);
    return content;
}

Json lanes_schema() {
    static constexpr FieldSpec fields[] = {
        {"measure", measure_ref},         {"bar", bar_schema},     {"offset", fraction_ref},
        {"staff", ordinal_schema},        {"voice", voice_schema}, {"pitch_mode", [] { return def("pitch_mode"); }},
        {"content", lane_content_schema},
    };
    Json lanes = schema_array(object_from(fields, {"content"}));
    json_set(lanes, "minItems", 1);
    return lanes;
}

Json mix_tracks_schema() {
    static constexpr FieldSpec fields[] = {
        {"part", [] { return def("ord_ref"); }},
        {"instrument_id", text_schema},
        {"chord_symbols", boolean_schema},
        {"volume_db", volume_schema},
        {"balance", balance_schema},
        {"mute", boolean_schema},
        {"solo", boolean_schema},
    };
    return schema_array(object_from(fields, {"part"}));
}

Json field_schema(OpFieldKind kind) {
    switch (kind) {
        case OpFieldKind::EDIT_REF:
        case OpFieldKind::NOTE_REF:
        case OpFieldKind::CHORD_REF:
        case OpFieldKind::ANCHOR: return ref_ref();
        case OpFieldKind::ANCHOR_OR_MEASURE: return def("anchor");
        case OpFieldKind::DOM_TARGET: return any_of({ref_ref, authored_ref});
        case OpFieldKind::PART_REF:
        case OpFieldKind::STAFF_REF: return def("ord_ref");
        case OpFieldKind::MEASURE_REF: return measure_ref();
        case OpFieldKind::SCORE_EXCERPT: return text_schema();
        case OpFieldKind::FRACTION: return fraction_ref();
        case OpFieldKind::TIME_SIG: return time_sig_schema();
        case OpFieldKind::TEXT: return text_schema();
        case OpFieldKind::XML_LONG_TEXT: return text_schema();
        case OpFieldKind::LAYOUT_KIND: return choices(layout_break_kinds);
        case OpFieldKind::MEASURE_KIND: return choices(measure_kinds);
        case OpFieldKind::LOCK_MODE: return enum_choices<engrave::LockSystems::Mode>();
        case OpFieldKind::BOOL: return boolean_schema();
        case OpFieldKind::KEY_SIG: return def("key");
        case OpFieldKind::BAR_INT: return bar_schema();
        case OpFieldKind::PITCH: return def("pitch");
        case OpFieldKind::PITCH_MODE: return def("pitch_mode");
        case OpFieldKind::TPC_INT:
        case OpFieldKind::VERSE:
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
        case OpFieldKind::PART_REF_LIST: return schema_array(def("ord_ref"));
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
        case OpFieldKind::INLINE_PROPS: return def("set");
        case OpFieldKind::NAMED_PROPS: return def("props");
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
        if (spec.name == "set_break" && field.name == "on") json_set(schema, "default", true);
        if (field.doc) json_set(schema, "description", field.doc);
        props.set(field.name, loia::move(schema));
        if (field.required) required.emplace_back(field.name);
    }
    return op_object(spec.name, loia::move(props), loia::move(required), spec.doc);
}

Json mark_field_schema(const engrave::MarkKindSpec &kind, const engrave::MarkFieldSpec &field, loia::Optional<bool> paired) {
    using enum engrave::MarkFieldKind;
    switch (field.kind) {
        case BOOL: return boolean_schema();
        case VERSE: return field_schema(OpFieldKind::VERSE);
        case FRACTION: return fraction_ref();
        case HOOK: return def("hook");
        case TEXT:
            if (kind.kind == "dynamic" && field.name == "custom_text") {
                return described(text_schema(), "Custom dynamic text (e.g. \"p dolce\").");
            }
            return text_schema();
        case TOKEN:
        case SYMBOL:
        case CLEF:
        case DYNAMIC: break;
    }
    Json out = text_schema();
    if (field.kind == CLEF) {
        out = choices(common_clef_tokens);
        json_set(out, "description", "Common clefs listed; other engine clef codes (e.g. G15ma, C2, F3, TAB4) are also accepted.");
    } else if (kind.kind == "barline" && field.name == "subtype") {
        out = choices(canonical_barline_tokens);
    } else if (!field.tokens.empty()) {
        loia::JsonArray names;
        for (const auto token : field.tokens) {
            if (field.kind == DYNAMIC && (token == "other-dynamics" || dynamic_fragment(token))) continue;
            if (paired.has_value() && field.name == "subtype" && two_chord_tremolo(token) != *paired) continue;
            names.emplace_back(token);
        }
        for (const auto &alias : mark_aliases(field)) names.emplace_back(alias.alias);
        out = primitive_type("string");
        if (field.kind == DYNAMIC) json_set(out, "description", "Standard dynamic (e.g. pp, mf, f, sfz). Omit when using custom_text.");
        json_set(out, "enum", Json(loia::move(names)));
    } else if (field.kind == SYMBOL && !field.aliases.empty()) {
        loia::String doc("A SMuFL name, or");
        for (const auto &alias : field.aliases) loia::format_to(doc, " {}", alias.alias);
        json_set(out, "description", doc);
    }
    if (!field.fallback.empty()) json_set(out, "default", field.fallback);
    return out;
}

// Detailed per-kind schema returned by runtime(scope: "ops", op: "add_mark").
Json mark_branch(const engrave::MarkKindSpec &kind, bool line) {
    loia::JsonObject props = loia::JsonObject::sorted();
    loia::JsonArray required;
    required.emplace_back("op");
    required.emplace_back("type");
    props.set("type", const_of(kind.kind));
    props.set("set", def("set"));
    props.set("stack", described(boolean_schema(), "Keep existing singleton mark at onset (default false)."));
    if (line) {
        props.set("start", ref_ref());
        props.set("end", def("anchor"));
        required.emplace_back("start");
        required.emplace_back("end");
    } else {
        props.set("at", kind.kind == "barline" ? def("anchor") : ref_ref());
        required.emplace_back("at");
    }
    if (kind.scoped) props.set("scope", def("scope"));
    if (mark_has_text(kind)) props.set("rich", boolean_schema());
    loia::Optional<bool> paired;
    if (kind.anchor_mode == engrave::MarkAnchorMode::TREMOLO) {
        paired = line;
        required.emplace_back("subtype");
    }
    for (const auto &field : kind.fields) props.set(mark_field_name(field.name), mark_field_schema(kind, field, paired));
    return op_object("add_mark", loia::move(props), loia::move(required), nullptr);
}

Json mark_schema_detailed() {
    loia::JsonArray kinds;
    for (const auto &kind : engrave::mark_vocabulary()) {
        if (!is_published_mark_kind(kind)) continue;
        if (kind.anchor_mode != engrave::MarkAnchorMode::LINE) kinds.push_back(mark_branch(kind, false));
        if (kind.anchor_mode != engrave::MarkAnchorMode::POINT) kinds.push_back(mark_branch(kind, true));
    }
    return json_obj({{"anyOf", Json(loia::move(kinds))}});
}

// Single-branch schema published inside score_edit's inputSchema (point marks use at; spans use start+end).
Json mark_schema_compact() {
    loia::JsonArray all_types;
    for (const auto &kind : engrave::mark_vocabulary()) {
        if (!is_published_mark_kind(kind)) continue;
        all_types.emplace_back(kind.kind);
    }

    loia::JsonObject type_schema = loia::JsonObject::sorted();
    type_schema.set("type", "string");
    type_schema.set("enum", Json(loia::move(all_types)));
    type_schema.set("description", "Point marks use at; spans use start+end; tremolo uses at (r*) or start+end (c*).");

    auto props = loia::JsonObject::sorted();
    props.set("type", Json(loia::move(type_schema)));
    props.set("at", def("anchor"));
    props.set("start", ref_ref());
    props.set("end", def("anchor"));
    props.set("stack", described(boolean_schema(), "Stack instead of replacing."));
    props.set("scope", def("scope"));
    props.set("rich", boolean_schema());
    props.set("set", def("set"));
    props.set("value", described(text_schema(), "pp, mf, f, sfz, ..."));
    props.set("custom_text", text_schema());
    props.set("kind", choices({"expression", "staff_text", "system_text", "rehearsal_mark"}));
    props.set("text", text_schema());
    props.set("symbol", described(text_schema(), "staccato/accent/tenuto/trill/fermata or SMuFL."));
    props.set("subtype", described(text_schema(), "crescendo/diminuendo, 8va/8vb/15ma, double/final/dashed, r8..r256/c8..c256."));
    props.set("clef", described(text_schema(), "treble/bass/alto/tenor/G/F/C3/C4/PERC/TAB."));
    props.set("direction", choices({"up", "down"}));
    props.set("niente", boolean_schema());
    props.set("begin_text", text_schema());
    props.set("continue_text", text_schema());
    props.set("end_text", text_schema());
    props.set("begin_hook", def("hook"));
    props.set("end_hook", def("hook"));
    loia::JsonArray req;
    req.emplace_back("op");
    req.emplace_back("type");
    return op_object("add_mark", loia::move(props), loia::move(req),
                     "Point (at) or span (start+end) marking. See runtime(scope:\"ops\", op:\"add_mark\").");
}

Json spec_schema(const OpSpec &spec, bool detailed) {
    if (spec.name == OpTraits<engrave::AddMark>::name) return detailed ? mark_schema_detailed() : mark_schema_compact();
    return fields_op_schema(spec);
}

Json ops_schema() {
    loia::JsonArray branches;
    for (const OpSpec &spec : edit_op_specs) {
        Json schema = spec_schema(spec, false);
        // add_mark's point/span forms join the list directly instead of nesting one anyOf in another.
        if (const auto *kinds = schema.find("anyOf")) {
            for (const auto &kind : kinds->elements()) branches.push_back(kind);
        } else {
            branches.push_back(loia::move(schema));
        }
    }
    // All alternatives are objects. Standalone runtime_info schemas retain their own type.
    for (auto &branch : branches) json_erase(branch, "type");
    loia::JsonObject items = loia::JsonObject::sorted();
    items.set("type", "object");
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
        {"path", [] { return described(text_schema(), "File path to open (mutually exclusive with data)."); }},
        {"data", [] { return described(text_schema(), "Base64-encoded score bytes (mutually exclusive with path)."); }},
        {"format", [] { return described(enum_choices<engrave::Format>(), "Override format detection."); }},
        {"filename_hint", [] { return described(text_schema(), "Filename hint for format detection when using data."); }},
        {"strict_ids", [] { return described(boolean_schema(), "Reject files with invalid or duplicate element IDs."); }},
    };
    return object_from(fields, {});
}

Json score_create_schema() {
    static constexpr FieldSpec fields[] = {
        {"template_id", [] { return described(text_schema(), "Built-in template ID (default Treble_Clef)."); }},
        {"template_path", [] { return described(text_schema(), "Custom template file path (mutually exclusive with template_id)."); }},
        {"title", text_schema},
        {"subtitle", text_schema},
        {"composer", text_schema},
        {"lyricist", text_schema},
        {"parts",
         [] {
             return described(schema_array(text_schema()),
                              "Instrument IDs replacing template parts (e.g. voice, piano, acoustic-guitar, electric-bass, contrabass, "
                              "violin, cello, flute, bb-clarinet, trumpet, alto-sax, drumset).");
         }},
        {"key", [] { return def("key"); }},
        {"meter", time_sig_schema},
        {"tempo", [] { return described(field_schema(OpFieldKind::POSITIVE_REAL), "Initial quarter-note tempo in BPM."); }},
        {"measures", [] { return described(integer(1, 1024), "Initial full measure count."); }},
        {"pickup", [] { return described(fraction_ref(), "Optional pickup duration (e.g. \"1/4\") prepended before measures."); }},
    };
    return object_from(fields, {});
}

Json score_close_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
    };
    return object_from(fields, {"document"});
}

Json query_schema() {
    static constexpr FieldSpec fields[] = {
        {"types", [] { return schema_array(text_schema()); }},
        {"measure", [] { return described(ordinal_schema(), "1-based physical start measure."); }},
        {"bar", [] { return described(bar_schema(), "Printed start bar (0=pickup, 1..N)."); }},
        {"count", count_schema},
        {"staves", [] { return schema_array(ordinal_schema()); }},
        {"voices", [] { return schema_array(voice_schema()); }},
        {"from_offset", fraction_ref},
        {"to_offset", fraction_ref},
        {"props", [] { return schema_array(text_schema()); }},
        {"limit", [] { return integer(1, static_cast<i64>(query_max_results)); }},
        {"cursor", [] { return integer(0, static_cast<i64>(query_max_results)); }},
    };
    return described(object_from(fields, {}), "Offsets apply per bar.");
}

Json score_read_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"mode",
         [] {
             Json m = enum_choices<detail::args_wire::ReadMode>();
             json_set(m, "default", "music");
             json_set(m, "description", "music (default), outline, elements, properties, audio_mix, or styles.");
             return m;
         }},
        {"excerpt", [] { return described(text_schema(), "Excerpt ID (omit for master; not used in properties mode)."); }},
        {"measure", [] { return described(ordinal_schema(), "music: 1-based physical start measure."); }},
        {"bar", [] { return described(bar_schema(), "music: printed start bar (0=pickup, 1..N)."); }},
        {"count", [] { return described(count_schema(), "music: measure count."); }},
        {"staves", [] { return schema_array(ordinal_schema()); }},
        {"voices", [] { return schema_array(voice_schema()); }},
        {"format", [] { return described(enum_choices<detail::args_wire::ReadFormat>(), "music: text (default), events, or both."); }},
        {"pitch_mode", [] { return described(enum_choices<engrave::ReadPitchMode>(), "music: concert (default), written, or both."); }},
        {"include_ids", [] { return described(boolean_schema(), "music/outline: include element IDs."); }},
        {"query", [] { return described(query_schema(), "elements: filter."); }},
        {"target", [] { return described(any_of({ref_ref, authored_ref}), "properties: target EID, selector or authored child."); }},
        {"props", [] { return described(schema_array(text_schema()), "properties: property names (omit for all)."); }},
        {"names", [] { return described(schema_array(text_schema()), "styles: style names (omit for non-default styles)."); }},
    };
    return object_from(fields, {"document"});
}

Json score_layout_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"mode",
         [] {
             return described(enum_choices<detail::args_wire::LayoutMode>(),
                              "pages: page/system breaks; boxes: geometry query; lint: unified lint; drift: compare to checkpoint.");
         }},
        {"excerpt", [] { return described(text_schema(), "Excerpt ID (omit for master)."); }},
        {"query", [] { return described(query_schema(), "boxes: element filter."); }},
        {"checkpoint", [] { return described(text_schema(), "drift: checkpoint name."); }},
        {"layout", [] { return described(boolean_schema(), "lint: include geometry lint (default true; false for fast source-only)."); }},
    };
    return object_from(fields, {"document", "mode"});
}

Json edit_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},       {"expected_revision", revision_schema},
        {"excerpt", text_schema},        {"atomic", [] { return described(boolean_schema(), "Roll back on error (default true)."); }},
        {"include_ids", boolean_schema}, {"ops", ops_schema},
    };
    return object_from(fields, {"document", "ops"});
}

Json export_options_schema() {
    static constexpr FieldSpec fields[] = {
        {"native_version", [] { return described(text_schema(), "mscz/mscx: target format version (e.g. \"4.70\")."); }},
        {"fail_on_loss", [] { return described(boolean_schema(), "mscz/mscx (4.70): refuse export on degradation warnings."); }},
        {"expand_repeats", [] { return described(boolean_schema(), "midi/audio: expand repeats."); }},
        {"midi_rpns", [] { return described(boolean_schema(), "midi: emit RPN controllers."); }},
        {"first_page", [] { return described(ordinal_schema(), "pdf/svg/png: 1-based first page."); }},
        {"last_page", [] { return described(ordinal_schema(), "pdf/svg/png: 1-based last page."); }},
        {"background", [] { return described(boolean_schema(), "pdf/svg/png: draw page background."); }},
        {"dpi", [] { return described(integer(36, 1200), "png: pixels per inch (36..1200)."); }},
        {"transparent", [] { return described(boolean_schema(), "png: transparent background."); }},
        {"bitrate_kbps", [] { return described(integer(0, 512), "opus/mp3: target bitrate in kbps."); }},
        {"bit_depth",
         [] {
             return described(choices({"float32", "16", "24", "32"}), "wav/flac: sample format (WAV default float32; FLAC default 16).");
         }},
        {"reverb", [] { return described(boolean_schema(), "audio: enable reverb."); }},
        {"reverb_send", [] { return described(number_range(0, 1), "audio: reverb send level (0..1)."); }},
        {"sample_rate", [] { return described(integer(1, 384000), "audio: sample rate in Hz."); }},
    };
    auto props = loia::JsonObject::sorted();
    for (const auto &field : fields) props.set(field.key, field.build());
    for (const auto &group : detail::export_formats::groups) {
        for (const auto key : group.options) {
            if (!props.contains(key)) loia::panic("missing export option schema");
        }
    }
    return described(object_of(loia::move(props), make_array()), "Format-specific options. Configure audio mix via score_edit(set_mix).");
}

Json export_output_item_schema() {
    static constexpr FieldSpec fields[] = {
        {"format", enum_choices<detail::ExportFormatWire>},
        {"path", text_schema},
        {"excerpt", text_schema},
        {"options", [] { return def("export_options"); }},
    };
    return object_from(fields, {"format", "path"});
}

Json score_export_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"expected_revision", revision_schema},
        {"format", enum_choices<detail::ExportFormatWire>},
        {"path", [] { return described(text_schema(), "Output file path (or directory / single-page .png/.svg path)."); }},
        {"excerpt", [] { return described(text_schema(), "Excerpt ID (omit for master)."); }},
        {"options", [] { return def("export_options"); }},
        {"outputs",
         [] {
             Json out = schema_array(export_output_item_schema());
             json_set(out, "minItems", 1);
             json_set(out, "maxItems", 16);
             json_set(out, "description", "Batch outputs (mutually exclusive with top-level format/path/options).");
             return out;
         }},
    };
    return object_from(fields, {"document"});
}

Json runtime_schema() {
    static constexpr FieldSpec fields[] = {
        {"scope",
         [] {
             Json s = enum_choices<detail::args_wire::RuntimeScope>();
             json_set(s, "default", "overview");
             json_set(
                 s, "description",
                 "overview (default), templates, instruments, types, type, styles, ops, or configure (implied by add_font/soundfonts).");
             return s;
         }},
        {"query", [] { return described(text_schema(), "Case-insensitive filter."); }},
        {"type", [] { return described(text_schema(), "Element type name (required with scope type)."); }},
        {"op", [] { return described(text_schema(), "Operation name filter (optional with scope ops)."); }},
        {"include_drums", [] { return described(boolean_schema(), "instruments: include drum kit maps for multi-match results."); }},
        {"add_font", [] { return described(text_schema(), "configure: add text font file for every document."); }},
        {"soundfonts",
         [] {
             return described(schema_array(any_of({asset_id_schema, text_schema})),
                              "configure: ordered SoundFonts or default. Empty disables audio.");
         }},
    };
    return object_from(fields, {});
}

Json checkpoint_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"action",
         [] {
             return described(enum_choices<detail::args_wire::CheckpointAction>(),
                              "save: create/overwrite; restore: roll back and advance revision; drop: delete; list: list names.");
         }},
        {"name", [] { return described(text_schema(), "Snapshot name (required for save, restore and drop; omit for list)."); }},
        {"expected_revision", revision_schema},
    };
    return object_from(fields, {"document", "action"});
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
    entry.set("inputSchema", with_defs(tool.schema(), loia::StrView(tool.name) == "score_read"));
    entry.set("annotations", Json(loia::move(annotations)));
    return Json(loia::move(entry));
}

} // namespace

Json op_schema(const OpSpec &spec) { return with_defs(spec_schema(spec, true)); }

Json declared_tools() {
    static constexpr ToolDef tools[] = {
        {"score_open", "Open one path or base64 data and return its document handle and outline.", score_open_schema, false, false},
        {"score_create", "Create a score from a template (default Treble_Clef) with optional parts, key, meter, tempo, measures, pickup.",
         score_create_schema, false, false},
        {"score_read", "Read music (default), outline, elements, properties, audio_mix, or styles.", score_read_schema, true, false},
        {"score_layout", "Read pages/systems, element boxes, unified lint (layout:false for source-only), or checkpoint drift.",
         score_layout_schema, true, false},
        {"score_edit",
         "Atomic music and DOM edits. Physical measures/staves/voices/parts/notes are 1-based; printed bar is 0 (pickup) or 1..N. "
         "Use {from_op,item} (0-based) for earlier creations.",
         edit_schema, false, true},
        {"score_checkpoint", "Save, restore, drop or list named in-memory snapshots.", checkpoint_schema, false, true},
        {"score_export", "Write one or batch outputs (score, PDF/PNG/SVG, audio, positions). PNG/SVG take a directory or single-page file.",
         score_export_schema, false, true},
        {"score_close", "Release this document and its checkpoints.", score_close_schema, false, true},
        {"runtime", "Inspect runtime overview, templates, instruments, types, styles, edit ops, or configure fonts/soundfonts.",
         runtime_schema, false, false},
    };
    loia::JsonArray items;
    items.reserve(sizeof(tools) / sizeof(tools[0]));
    for (const ToolDef &tool : tools) items.push_back(build_tool(tool));
    return Json(loia::move(items));
}

} // namespace music::api
