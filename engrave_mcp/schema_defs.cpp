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

Json revision_schema() {
    return json_obj({{"type", "string"}, {"pattern", "^(0|[1-9][0-9]*)$"}, {"description", "Expected revision string."}});
}

Json time_sig_schema() { return described(text_schema(), "Time signature, e.g. \"4/4\" or \"6/8\"."); }

Json boolean_schema() { return primitive_type("boolean"); }

Json num_schema() { return primitive_type("number"); }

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

Json ref_ref() { return def("ref"); }

Json authored_ref() { return def("authored"); }

Json measure_ref() { return def("measure"); }

Json midi_schema() { return integer(0, 127); }

Json volume_schema() { return number_range(-120, 24); }

Json balance_schema() { return number_range(-1, 1); }

// ---------------------------------------------------------------------------
// $defs
// ---------------------------------------------------------------------------

Json fraction_def() { return json_obj({{"type", "string"}, {"description", "Whole notes, e.g. \"0\", \"1/4\" or \"3/8\"."}}); }

Json op_ref_def() {
    static constexpr FieldSpec fields[] = {
        {"from_op", [] { return integer(0, static_cast<i64>(batch_max_ops) - 1); }},
        {"item", [] { return integer(0, 65535); }},
    };
    return object_from(fields, {"from_op", "item"});
}

Json selector_def() {
    static constexpr FieldSpec fields[] = {
        {"measure", ordinal_schema}, {"offset", fraction_ref},  {"staff", ordinal_schema},
        {"voice", voice_schema},     {"note", ordinal_schema},  {"pitch", [] { return def("pitch"); }},
        {"type", text_schema},       {"index", ordinal_schema}, {"part", ordinal_schema},
    };
    return described(object_from(fields),
                     "Onset, note by pitch or number (lowest first), attachment by type/index, or Measure, Staff or Part.");
}

Json ref_def() { return any_of({text_schema, selector_ref, op_ref_ref}); }

Json ordinal_ref_def() { return any_of({ordinal_schema, text_schema, op_ref_ref}); }

Json authored_def() {
    static constexpr FieldSpec fields[] = {
        {"owner", text_schema},
        {"role", text_schema},
        {"ordinal", ordinal_schema},
        {"subordinal", ordinal_schema},
    };
    return described(object_from(fields, {"owner", "role"}), "E.g. role stem on a chord.");
}

Json value_def() {
    return described(any_of({boolean_schema, num_schema, text_schema, int_array_schema, object_type_schema, null_type_schema}),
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
    {"revision", revision_schema},
    {"fraction", fraction_def},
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
                                                {"color",
                                                 [] {
                                                     static constexpr auto byte = +[] { return integer(0, 255); };
                                                     static constexpr FieldSpec rgba[] = {
                                                         {"r", byte}, {"g", byte}, {"b", byte}, {"a", byte}};
                                                     return object_from(rgba, {"r", "g", "b", "a"});
                                                 }},
                                                {"visible", boolean_schema}};
         return object_from(fields);
     }},
    {"props",
     [] {
         static constexpr FieldSpec fields[] = {{"name", text_schema}, {"value", [] { return def("value"); }}};
         return schema_array(object_from(fields, {"name", "value"}));
     }},
    {"pitches",
     [] {
         static constexpr FieldSpec midi[] = {{"pitch", midi_schema}, {"tpc", [] { return integer(-8, 40); }}};
         return described(schema_array(any_of({text_schema, [] { return object_from(midi, {"pitch"}); }})), "Eb4 or {pitch,tpc?}.");
     }},
    {"op_ref", op_ref_def},
    {"selector", selector_def},
    {"ref", ref_def},
    {"measure", ordinal_ref_def},
    {"staff", ordinal_ref_def},
    {"part", ordinal_ref_def},
    {"anchor", [] { return described(any_of({ordinal_schema, ref_ref}), "An integer means bar end."); }},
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
        {"measure", measure_ref},
        {"offset", fraction_ref},
        {"staff", ordinal_schema},
        {"voice", voice_schema},
        {"pitch_mode", [] { return def("pitch_mode"); }},
        {"content", lane_content_schema},
    };
    Json lanes = schema_array(object_from(fields, {"measure", "content"}));
    json_set(lanes, "minItems", 1);
    return lanes;
}

Json part_selector_schema() { return any_of({ordinal_schema, text_schema}); }

Json mix_tracks_schema() {
    static constexpr FieldSpec fields[] = {
        {"part", [] {return def("part"); }},
        {"instrument_id", text_schema},
        {"chord_symbols", boolean_schema},
        {"volume_db", volume_schema},
        {"balance", balance_schema},
        {"mute", boolean_schema},
        {"solo", boolean_schema},
    };
    return described(schema_array(object_from(fields, {"part"})), "Defaults to the first instrument.");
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
        case OpFieldKind::SCORE_EXCERPT: return text_schema();
        case OpFieldKind::FRACTION: return fraction_ref();
        case OpFieldKind::TIME_SIG: return time_sig_schema();
        case OpFieldKind::TEXT: return text_schema();
        case OpFieldKind::XML_LONG_TEXT: return text_schema();
        case OpFieldKind::LAYOUT_KIND: return choices(layout_break_kinds);
        case OpFieldKind::MEASURE_KIND: return choices(measure_kinds);
        case OpFieldKind::GRACE_KIND: return grace_kind_schema();
        case OpFieldKind::LOCK_MODE: return enum_choices<engrave::LockSystems::Mode>();
        case OpFieldKind::BOOL: return boolean_schema();
        case OpFieldKind::PITCH: return def("pitch");
        case OpFieldKind::PITCH_MODE: return def("pitch_mode");
        case OpFieldKind::KEY_INT:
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
        case OpFieldKind::PITCH_LIST: return def("pitches");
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

// Detailed per-kind schema returned by runtime_info(scope: "ops", op: "add_mark").
Json mark_branch(const engrave::MarkKindSpec &kind, bool line) {
    loia::JsonObject props = loia::JsonObject::sorted();
    loia::JsonArray required;
    required.emplace_back("op");
    required.emplace_back("type");
    props.set("type", const_of(kind.kind));
    props.set("set", def("set"));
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

// Compact two-branch schema published inside score_edit's inputSchema (point marks vs span marks).
Json mark_schema_compact() {
    loia::JsonArray point_types;
    loia::JsonArray span_types;
    for (const auto &kind : engrave::mark_vocabulary()) {
        if (!is_published_mark_kind(kind)) continue;
        if (kind.anchor_mode != engrave::MarkAnchorMode::LINE) point_types.emplace_back(kind.kind);
        if (kind.anchor_mode != engrave::MarkAnchorMode::POINT) span_types.emplace_back(kind.kind);
    }

    auto enum_str = [](loia::JsonArray values, const char *desc) {
        loia::JsonObject out = loia::JsonObject::sorted();
        out.set("type", "string");
        out.set("enum", Json(loia::move(values)));
        out.set("description", desc);
        return Json(loia::move(out));
    };

    auto point_props = loia::JsonObject::sorted();
    point_props.set(
        "type", enum_str(loia::move(point_types), "Point mark kind. Use runtime_info(scope:\"ops\", op:\"add_mark\") for full tokens."));
    point_props.set("at", described(def("anchor"), "Target ref (barline also accepts 1-based measure)."));
    point_props.set("scope", def("scope"));
    point_props.set("rich", described(boolean_schema(), "Text field contains engine XML markup."));
    point_props.set("set", def("set"));
    point_props.set("value", described(text_schema(), "dynamic: standard value (e.g. pp, mf, f, sfz)."));
    point_props.set("custom_text", described(text_schema(), "dynamic: custom text (omit value)."));
    point_props.set("kind",
                    described(choices({"expression", "staff_text", "system_text", "rehearsal_mark"}), "text: kind (default staff_text)."));
    point_props.set("text", described(text_schema(), "text/harmony: display text."));
    point_props.set(
        "symbol", described(text_schema(), "articulation/ornament/fermata: SMuFL name or alias (e.g. staccato, accent, trill, fermata)."));
    point_props.set("subtype",
                    described(text_schema(), "arpeggio/barline/tremolo: kind-specific subtype (snake_case; r-series for single tremolo)."));
    point_props.set("clef", described(text_schema(), "clef: treble, bass, alto, tenor, treble_8vb, G, F, C3, C4, PERC, TAB, ..."));
    loia::JsonArray point_req;
    point_req.emplace_back("op");
    point_req.emplace_back("type");
    point_req.emplace_back("at");
    Json point = op_object("add_mark", loia::move(point_props), loia::move(point_req), "Point marking (use add_lyrics for lyrics).");

    auto span_props = loia::JsonObject::sorted();
    span_props.set("type",
                   enum_str(loia::move(span_types), "Span mark kind. Use runtime_info(scope:\"ops\", op:\"add_mark\") for full tokens."));
    span_props.set("start", ref_ref());
    span_props.set("end", def("anchor"));
    span_props.set("scope", def("scope"));
    span_props.set("rich", described(boolean_schema(), "Text fields contain engine XML markup."));
    span_props.set("set", def("set"));
    span_props.set("subtype", described(text_schema(),
                                        "hairpin/glissando/trill/ottava/tremolo: kind-specific subtype (c-series for two-chord tremolo)."));
    span_props.set("direction", described(choices({"up", "down"}), "slur: curve direction."));
    span_props.set("niente", described(boolean_schema(), "hairpin: niente circle."));
    span_props.set("text", described(text_schema(), "glissando: label text."));
    span_props.set("begin_text", described(text_schema(), "hairpin/ottava/pedal/text_line: opening text."));
    span_props.set("continue_text", described(text_schema(), "hairpin/ottava/pedal/text_line: continuation text."));
    span_props.set("end_text", described(text_schema(), "ottava/pedal/text_line: closing text."));
    span_props.set("begin_hook", def("hook"));
    span_props.set("end_hook", def("hook"));
    loia::JsonArray span_req;
    span_req.emplace_back("op");
    span_req.emplace_back("type");
    span_req.emplace_back("start");
    span_req.emplace_back("end");
    Json span = op_object("add_mark", loia::move(span_props), loia::move(span_req), "Spanning marking.");

    return json_obj({{"anyOf", json_array(loia::move(point), loia::move(span))}});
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
        {"parts", [] { return described(schema_array(text_schema()), "Instrument IDs replacing the template parts."); }},
        {"key", [] { return described(integer(-7, 7), "Key signature in fifths (-7 flats to +7 sharps)."); }},
        {"meter", time_sig_schema},
        {"tempo", [] { return described(field_schema(OpFieldKind::POSITIVE_REAL), "Initial quarter-note tempo in BPM."); }},
        {"measures", [] { return described(integer(1, 1024), "Initial measure count."); }},
    };
    return object_from(fields, {});
}

Json score_close_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
    };
    return object_from(fields, {"document"});
}

Json score_outline_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"expected_revision", revision_schema},
        {"excerpt", text_schema},
    };
    return object_from(fields, {"document"});
}

Json query_schema() {
    static constexpr FieldSpec fields[] = {
        {"types", [] { return schema_array(text_schema()); }},
        {"measure", [] { return described(ordinal_schema(), "1-based start measure (mutually exclusive with from_measure/to_measure)."); }},
        {"count", [] { return described(count_schema(), "Measure count from measure."); }},
        {"from_measure", [] { return described(text_schema(), "Start measure EID (mutually exclusive with measure/count)."); }},
        {"to_measure", [] { return described(text_schema(), "End measure EID (mutually exclusive with measure/count)."); }},
        {"staves", [] { return schema_array(ordinal_schema()); }},
        {"voices", [] { return schema_array(voice_schema()); }},
        {"from_tick", fraction_ref},
        {"to_tick", fraction_ref},
        {"from_offset", fraction_ref},
        {"to_offset", fraction_ref},
        {"props", [] { return schema_array(text_schema()); }},
        {"limit", [] { return integer(1, static_cast<i64>(query_max_results)); }},
        {"cursor", [] { return integer(0, static_cast<i64>(query_max_results)); }},
    };
    return described(object_from(fields, {}), "Offsets apply per bar. Use offsets or ticks.");
}

Json score_query_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"expected_revision", revision_schema},
        {"mode",
         [] {
             return described(enum_choices<detail::args_wire::QueryMode>(),
                              "elements: filter DOM; properties: inspect one target; audio_mix: tracks & mix; lint: source lint.");
         }},
        {"excerpt", [] { return described(text_schema(), "Excerpt ID (omit for master; not used in properties mode)."); }},
        {"query", [] { return described(query_schema(), "elements mode only: element filter."); }},
        {"target", [] { return described(any_of({ref_ref, authored_ref}), "properties mode only: target element or authored child."); }},
        {"props", [] { return described(schema_array(text_schema()), "properties mode only: property names (omit for all)."); }},
    };
    return object_from(fields, {"document", "mode"});
}

Json score_layout_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"expected_revision", revision_schema},
        {"mode",
         [] {
             return described(enum_choices<detail::args_wire::LayoutMode>(),
                              "pages: page/system breaks; boxes: geometry query; lint: geometry lint; drift: compare to checkpoint.");
         }},
        {"excerpt", [] { return described(text_schema(), "Excerpt ID (omit for master)."); }},
        {"query", [] { return described(query_schema(), "boxes mode only: element filter."); }},
        {"checkpoint", [] { return described(text_schema(), "drift mode only: checkpoint name to compare against."); }},
    };
    return object_from(fields, {"document", "mode"});
}

Json score_read_music_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"expected_revision", revision_schema},
        {"excerpt", text_schema},
        {"measure", ordinal_schema},
        {"count", count_schema},
        {"staves", [] { return schema_array(ordinal_schema()); }},
        {"voices", [] { return schema_array(voice_schema()); }},
        {"include_ids", boolean_schema},
        {"format",
         [] { return described(enum_choices<detail::args_wire::ReadFormat>(), "text (default): the summary; events: structured bars."); }},
    };
    return object_from(fields, {"document"});
}

Json edit_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"expected_revision", revision_schema},
        {"excerpt", text_schema},
        {"atomic", [] { return described(boolean_schema(), "Roll back the whole batch on any error (default true)."); }},
        {"include_ids", [] { return described(boolean_schema(), "Return changed IDs."); }},
        {"ops", ops_schema},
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
    return described(schema_array(object_from(fields, {"part"})), "Defaults to the first instrument.");
}

Json export_options_schema() {
    static constexpr FieldSpec fields[] = {
        {"native_version", [] { return described(text_schema(), "mscz/mscx: target format version (e.g. \"4.70\")."); }},
        {"fail_on_loss",
         [] { return described(boolean_schema(), "mscz/mscx (native_version 4.70 only): refuse export on degradation warnings."); }},
        {"midi_expand_repeats", [] { return described(boolean_schema(), "midi: expand repeats."); }},
        {"midi_rpns", [] { return described(boolean_schema(), "midi: emit RPN controllers."); }},
        {"first_page", [] { return described(ordinal_schema(), "pdf/svg/png: 1-based first page."); }},
        {"last_page", [] { return described(ordinal_schema(), "pdf/svg/png: 1-based last page (defaults to last)."); }},
        {"background", [] { return described(boolean_schema(), "pdf/svg/png: draw page background."); }},
        {"dpi", [] { return described(integer(36, 1200), "png: pixels per inch (36..1200)."); }},
        {"transparent", [] { return described(boolean_schema(), "png: transparent background."); }},
        {"bitrate_kbps", [] { return described(integer(0, 512), "opus/mp3: target bitrate in kbps."); }},
        {"bit_depth",
         [] {
             return described(choices({"float32", "16", "24", "32"}),
                              "wav/flac: sample format (WAV defaults to float32; FLAC to 16; float32 is WAV-only).");
         }},
        {"use_repeats", [] { return described(boolean_schema(), "audio: expand repeats."); }},
        {"master_volume_db", [] { return described(volume_schema(), "audio: master gain override in dB."); }},
        {"master_balance", [] { return described(balance_schema(), "audio: master pan override (-1..1)."); }},
        {"tracks", [] { return described(export_track_schema(), "audio: per-track mix and soundfont overrides."); }},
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
    return described(object_of(loia::move(props), make_array()),
                     "Format-specific export options. Audio options override set_mix defaults when present.");
}

Json score_export_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
        {"expected_revision", revision_schema},
        {"format", enum_choices<detail::ExportFormatWire>},
        {"path", [] { return described(text_schema(), "Output file path (or output directory for png/svg)."); }},
        {"excerpt", [] { return described(text_schema(), "Excerpt ID (omit for master)."); }},
        {"options", export_options_schema},
    };
    return object_from(fields, {"document", "format", "path"});
}

Json runtime_info_schema() {
    static constexpr FieldSpec fields[] = {
        {"scope", [] { return described(enum_choices<detail::args_wire::RuntimeScope>(), "Catalogue section (default overview)."); }},
        {"query", [] { return described(text_schema(), "Case-insensitive name filter."); }},
        {"type", [] { return described(text_schema(), "Element type name (required with scope type)."); }},
        {"op", [] { return described(text_schema(), "Operation name filter (optional with scope ops)."); }},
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

Json runtime_configure_schema() {
    static constexpr FieldSpec fields[] = {
        {"add_font", [] { return described(text_schema(), "A text font file for every document."); }},
        {"soundfonts",
         [] {
             return described(schema_array(any_of({asset_id_schema, text_schema})), "Ordered SoundFonts or default. Empty disables audio.");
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
    entry.set("inputSchema", with_defs(tool.schema(), loia::StrView(tool.name) == "score_query"));
    entry.set("annotations", Json(loia::move(annotations)));
    return Json(loia::move(entry));
}

} // namespace

Json op_schema(const OpSpec &spec) { return with_defs(spec_schema(spec, true)); }

Json declared_tools() {
    static constexpr ToolDef tools[] = {
        {"score_open", "Open one path or base64 data and return its document handle and outline.", score_open_schema, false, false},
        {"score_create", "Create a score from a template. The default is Treble_Clef.", score_create_schema, false, false},
        {"score_close", "Release this document and its checkpoints.", score_close_schema, false, true},
        {"score_outline", "Read score metadata, staves, measures, signatures and saved checkpoints.", score_outline_schema, true, false},
        {"score_query", "Read source elements, properties, mix and tracks, or source lint without layout.", score_query_schema, true,
         false},
        {"score_layout", "Read pages and systems, element boxes, geometry lint or drift from a checkpoint.", score_layout_schema, true,
         false},
        {"score_read_music", "Read bars up to 32 KiB. Resume with measure=next_measure.", score_read_music_schema, true, false},
        {"score_edit",
         "Atomic music and DOM edits. Numbers are 1-based and resolve live. Use zero-based {from_op,item} for earlier creations.",
         edit_schema, false, true},
        {"score_export", "Write a score, image, audio file or position map. PNG and SVG paths name directories of page files.",
         score_export_schema, false, true},
        {"runtime_info", "Inspect capabilities, limits, open documents, assets and engine catalogues.", runtime_info_schema, true, false},
        {"score_checkpoint", "Save, restore, drop or list named in-memory snapshots.", checkpoint_schema, false, true},
        {"runtime_configure", "Add a font or replace the ordered SoundFont list.", runtime_configure_schema, false, true},
    };
    loia::JsonArray items;
    items.reserve(sizeof(tools) / sizeof(tools[0]));
    for (const ToolDef &tool : tools) items.push_back(build_tool(tool));
    return Json(loia::move(items));
}

} // namespace music::api
