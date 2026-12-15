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

Json revision_schema() { return json_obj({{"type", json_array("integer", "string")}, {"minimum", 0}, {"pattern", "^(0|[1-9][0-9]*)$"}}); }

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

Json position_ref() { return def("position"); }

Json measure_ref() { return def("measure"); }

Json midi_schema() { return integer(0, 127); }

Json volume_schema() { return number_range(-120, 24); }

Json balance_schema() { return number_range(-1, 1); }

// ---------------------------------------------------------------------------
// $defs
// ---------------------------------------------------------------------------

Json fraction_def() { return json_obj({{"type", json_array("integer", "string")}, {"description", "Whole notes, e.g. 0 or 3/8."}}); }

Json op_ref_def() {
    static constexpr FieldSpec fields[] = {
        {"from_op", [] { return integer(0, static_cast<i64>(batch_max_ops) - 1); }},
        {"item", [] { return integer(0, 65535); }},
    };
    return object_from(fields, {"from_op", "item"});
}

Json position_def() {
    static constexpr FieldSpec fields[] = {
        {"measure", ordinal_schema},
        {"staff", ordinal_schema},
        {"voice", voice_schema},
        {"offset", fraction_ref},
    };
    return object_from(fields, {"measure"});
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
    {"position", position_def},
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
        case OpFieldKind::AT_POS:
        case OpFieldKind::ENTRY_AT_POS: return position_ref();
        case OpFieldKind::SCORE_EXCERPT: return text_schema();
        case OpFieldKind::FRACTION:
        case OpFieldKind::TIME_SIG: return fraction_ref();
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
        case OpFieldKind::DRUM_KEY_LIST: return described(schema_array(def("pitch")), "MIDI keys or d0..d127.");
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

Json mark_field_schema(const engrave::MarkFieldSpec &field, loia::Optional<bool> paired) {
    using enum engrave::MarkFieldKind;
    switch (field.kind) {
        case BOOL: return boolean_schema();
        case VERSE: return field_schema(OpFieldKind::VERSE);
        case FRACTION: return fraction_ref();
        case HOOK: return def("hook");
        case TEXT:
        case TOKEN:
        case SYMBOL:
        case CLEF:
        case DYNAMIC: break;
    }
    Json out = text_schema();
    if (!field.tokens.empty()) {
        loia::JsonArray names;
        for (const auto token : field.tokens) {
            if (field.kind == DYNAMIC && dynamic_fragment(token)) continue;
            if (paired.has_value() && field.name == "subtype" && two_chord_tremolo(token) != *paired) continue;
            names.emplace_back(token);
        }
        for (const auto &alias : mark_aliases(field)) names.emplace_back(alias.alias);
        out = make_object();
        if (field.kind == DYNAMIC) json_set(out, "description", "Pair other-dynamics with custom_text.");
        json_set(out, "enum", Json(loia::move(names)));
    } else if (field.kind == SYMBOL && !field.aliases.empty()) {
        loia::String doc("A SMuFL name, or");
        for (const auto &alias : field.aliases) loia::format_to(doc, " {}", alias.alias);
        json_set(out, "description", doc);
    }
    if (!field.fallback.empty()) json_set(out, "default", field.fallback);
    return out;
}

// Separate closed objects make the two tremolo anchor forms mutually exclusive.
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
    for (const auto &field : kind.fields) props.set(mark_field_name(field.name), mark_field_schema(field, paired));
    auto branch = op_object("add_mark", loia::move(props), loia::move(required), nullptr);
    if (kind.kind == "dynamic") {
        json_set(branch, "anyOf",
                 json_array(json_obj({{"required", json_array("value")}}), json_obj({{"required", json_array("custom_text")}})));
    }
    return branch;
}

Json mark_schema() {
    loia::JsonArray kinds;
    for (const auto &kind : engrave::mark_vocabulary()) {
        if (!kind.writable) continue;
        if (kind.anchor_mode != engrave::MarkAnchorMode::LINE) kinds.push_back(mark_branch(kind, false));
        if (kind.anchor_mode != engrave::MarkAnchorMode::POINT) kinds.push_back(mark_branch(kind, true));
    }
    return json_obj({{"anyOf", Json(loia::move(kinds))}});
}

Json spec_schema(const OpSpec &spec) { return spec.name == OpTraits<engrave::AddMark>::name ? mark_schema() : fields_op_schema(spec); }

Json ops_schema() {
    loia::JsonArray branches;
    for (const OpSpec &spec : edit_op_specs) {
        Json schema = spec_schema(spec);
        // add_mark's kinds join the list directly instead of nesting one anyOf in another.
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
        {"path", text_schema},          {"data", text_schema},          {"format", enum_choices<engrave::Format>},
        {"filename_hint", text_schema}, {"strict_ids", boolean_schema},
    };
    return object_from(fields, {});
}

Json score_create_schema() {
    static constexpr FieldSpec fields[] = {
        {"template_id", text_schema},
        {"template_path", text_schema},
        {"title", text_schema},
        {"subtitle", text_schema},
        {"composer", text_schema},
        {"lyricist", text_schema},
        {"parts", [] { return described(schema_array(text_schema()), "Instrument IDs replacing the template parts."); }},
        {"key", [] { return integer(-7, 7); }},
        {"meter", fraction_ref},
        {"tempo", [] { return field_schema(OpFieldKind::POSITIVE_REAL); }},
        {"measures", [] { return integer(1, 1024); }},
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
        {"excerpt", text_schema},
        {"types", [] { return schema_array(text_schema()); }},
        {"first_measure", ordinal_schema},
        {"measure_count", count_schema},
        {"from_measure", text_schema},
        {"to_measure", text_schema},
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

Json mode_schema(loia::StrView mode, loia::Span<const FieldSpec> fields = {}, loia::StrView required_field = {}) {
    auto props = loia::JsonObject::sorted();
    props.set("document", text_schema());
    props.set("expected_revision", def("revision"));
    props.set("mode", const_of(mode));
    if (mode != "properties" && mode != "describe") props.set("excerpt", text_schema());
    for (const auto &field : fields) props.set(field.key, field.build());
    auto branch = json_obj({{"properties", Json(loia::move(props))}, {"additionalProperties", false}});
    if (!required_field.empty()) json_set(branch, "required", json_array(required_field));
    return branch;
}

Json read_modes(Json branches) {
    return json_obj({{"type", "object"}, {"required", json_array("document", "mode")}, {"anyOf", loia::move(branches)}});
}

Json score_query_schema() {
    static constexpr FieldSpec query[] = {{"query", query_schema}};
    static constexpr FieldSpec properties[] = {
        {"target", [] { return any_of({ref_ref, authored_ref}); }},
        {"props", [] { return schema_array(text_schema()); }},
    };
    static constexpr FieldSpec describe[] = {{"type", text_schema}};
    return read_modes(json_array(mode_schema("elements", query), mode_schema("properties", properties, "target"),
                                 mode_schema("describe", describe, "type"), mode_schema("audio_mix"), mode_schema("lint")));
}

Json score_layout_schema() {
    static constexpr FieldSpec query[] = {{"query", query_schema}};
    static constexpr FieldSpec drift[] = {{"checkpoint", text_schema}};
    return read_modes(
        json_array(mode_schema("pages"), mode_schema("boxes", query), mode_schema("lint"), mode_schema("drift", drift, "checkpoint")));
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
        {"atomic", boolean_schema},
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

Json export_options_schema(const detail::ExportCapabilities &group) {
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
    auto props = loia::JsonObject::sorted();
    for (const auto &field : fields) {
        if (group.allows(field.key)) props.set(field.key, field.build());
    }
    if (props.size() != group.options.size()) loia::panic("missing export option schema");
    if (group.allows("fail_on_loss")) {
        static constexpr FieldSpec version[] = {{"native_version", text_schema}};
        props.set("native_version", const_of("4.70"));
        return json_obj({{"anyOf", json_array(object_from(version), object_of(loia::move(props), json_array("native_version")))}});
    }
    auto options = object_of(loia::move(props), make_array());
    if (group.allows("tracks")) json_set(options, "description", "Omitted mix values keep the document's mix (set_mix).");
    return options;
}

Json score_export_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema}, {"expected_revision", revision_schema}, {"format", text_schema}, {"path", text_schema},
        {"excerpt", text_schema},  {"options", object_type_schema},
    };
    auto schema = object_from(fields, {"document", "format", "path"});
    // The outer object closes the common keys. Each branch narrows only format and options.
    loia::JsonArray branches;
    for (const auto &group : detail::export_formats::groups) {
        loia::JsonArray formats;
        for (const auto format : group.formats) formats.emplace_back(json_enum_name(format));
        auto props = json_obj({{"format", json_obj({{"enum", Json(loia::move(formats))}})}, {"options", export_options_schema(group)}});
        branches.push_back(json_obj({{"properties", loia::move(props)}}));
    }
    json_set(schema, "anyOf", Json(loia::move(branches)));
    return schema;
}

Json runtime_info_schema() {
    static constexpr FieldSpec fields[] = {
        {"scope", enum_choices<detail::args_wire::RuntimeScope>},
        {"query", [] { return described(text_schema(), "Case-insensitive name filter."); }},
        {"type", text_schema},
        {"op", text_schema},
    };
    return object_from(fields, {});
}

Json checkpoint_schema() {
    static constexpr FieldSpec fields[] = {
        {"document", text_schema},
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

Json op_schema(const OpSpec &spec) { return with_defs(spec_schema(spec)); }

Json declared_tools() {
    static constexpr ToolDef tools[] = {
        {"score_open", "Open one path or base64 data and return its document handle and outline.", score_open_schema, false, false},
        {"score_create", "Create a score from a template. The default is Treble_Clef.", score_create_schema, false, false},
        {"score_close", "Release this document and its checkpoints.", score_close_schema, false, true},
        {"score_outline", "Read score metadata, staves, measures and signatures.", score_outline_schema, true, false},
        {"score_query", "Read source elements, properties, type metadata, mix and tracks, or source lint without layout.",
         score_query_schema, true, false},
        {"score_layout", "Read pages and systems, element boxes, geometry lint or drift from a checkpoint.", score_layout_schema, true,
         false},
        {"score_read_music", "Read bars up to 32 KiB. Resume with measure=next_measure.", score_read_music_schema, true, false},
        {"score_edit",
         "Atomic music and DOM edits. Numbers are 1-based and resolve live. Use zero-based {from_op,item} for earlier creations.",
         edit_schema, false, true},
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
