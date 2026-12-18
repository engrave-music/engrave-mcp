module;

#include <loia/macros/try.h>

module engrave_mcp.host;

import engrave;
import engrave_mcp.json;
import engrave_mcp.publication;
import engrave_mcp.registry;
import engrave_mcp.types;
import loia.containers.hash;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.mem;
import loia.sys;
import loia.text;

namespace music::api {

static_assert(base64_max_chars == ((engrave::max_input_bytes + 2) / 3) * 4);

namespace {
using detail::host_error;
using detail::invalid_error;
namespace args_wire = detail::args_wire;

loia::String ascii_lower(loia::StrView text) {
    loia::String out(text);
    for (auto &c : out) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return out;
}

loia::String normalize_key(loia::StrView text) {
    loia::String out;
    out.reserve(text.size());
    for (const char c : text) {
        if (c == '_' || c == '-' || c == ' ') continue;
        out.push_back(loia::to_ascii_lower(c));
    }
    return out;
}

usize edit_distance(loia::StrView a, loia::StrView b) {
    const usize m = a.size();
    const usize n = b.size();
    if (m == 0) return n;
    if (n == 0) return m;
    if (m > 128 || n > 128) return m > n ? m : n;
    loia::Vec<usize> prev(n + 1);
    loia::Vec<usize> curr(n + 1);
    for (usize j = 0; j <= n; ++j) prev[j] = j;
    for (usize i = 1; i <= m; ++i) {
        curr[0] = i;
        for (usize j = 1; j <= n; ++j) {
            const usize cost = a[i - 1] == b[j - 1] ? 0 : 1;
            const usize del = prev[j] + 1;
            const usize ins = curr[j - 1] + 1;
            const usize sub = prev[j - 1] + cost;
            curr[j] = loia::min(loia::min(del, ins), sub);
        }
        prev.swap(curr);
    }
    return prev[n];
}

loia::String format_suggestions(loia::StrView query, loia::Span<const loia::String> candidates, usize max_items = 5) {
    if (query.empty() || candidates.empty()) return {};
    const auto q_low = ascii_lower(query);
    const auto q_norm = normalize_key(query);
    const usize max_dist = loia::clamp<usize>(q_norm.size() / 2 + 1, 2, 4);

    struct Scored {
        int tier = 3;
        usize dist = 0;
        usize len_diff = 0;
        loia::StrView name;
    };

    loia::Vec<Scored> ranked;
    ranked.reserve(candidates.size());
    for (const auto &cand : candidates) {
        const auto c_low = ascii_lower(cand.view());
        const auto c_norm = normalize_key(cand.view());
        const usize dist = edit_distance(q_norm.view(), c_norm.view());
        int tier = 3;
        if (c_low.starts_with(q_low) || c_norm.starts_with(q_norm)) {
            tier = 0;
        } else if (c_low.contains(q_low) || c_norm.contains(q_norm) || q_norm.contains(c_norm)) {
            tier = 1;
        } else if (dist <= max_dist) {
            tier = 2;
        } else {
            continue;
        }
        const usize len_diff = cand.size() > query.size() ? cand.size() - query.size() : query.size() - cand.size();
        ranked.push_back({tier, dist, len_diff, cand.view()});
    }
    if (ranked.empty()) return {};
    loia::sort(ranked.begin(), ranked.end(), [](const Scored &a, const Scored &b) noexcept {
        if (a.tier != b.tier) return a.tier < b.tier;
        if (a.dist != b.dist) return a.dist < b.dist;
        if (a.len_diff != b.len_diff) return a.len_diff < b.len_diff;
        return a.name < b.name;
    });
    loia::String out("; did you mean: ");
    const usize count = loia::min(max_items, ranked.size());
    for (usize i = 0; i < count; ++i) {
        if (i > 0) out += ", ";
        out += ranked[i].name;
    }
    out.push_back('?');
    return out;
}

loia::Optional<loia::String> normalize_element_type(loia::StrView raw, loia::Span<const loia::String> known_types) {
    for (const auto &k : known_types) {
        if (k.view() == raw) return k;
    }

    struct Alias {
        loia::StrView from;
        loia::StrView to;
    };

    static constexpr Alias aliases[] = {
        {"tempotext", "Tempo"},
        {"tempo", "Tempo"},
        {"hairpin", "HairPin"},
        {"barline", "BarLine"},
        {"keysignature", "KeySig"},
        {"keysig", "KeySig"},
        {"timesignature", "TimeSig"},
        {"timesig", "TimeSig"},
        {"lyric", "Lyrics"},
        {"lyrics", "Lyrics"},
        {"dynamic", "Dynamic"},
        {"harmony", "Harmony"},
        {"slur", "Slur"},
        {"pedal", "Pedal"},
        {"ottava", "Ottava"},
        {"trill", "Trill"},
        {"glissando", "Glissando"},
        {"fermata", "Fermata"},
        {"articulation", "Articulation"},
        {"ornament", "Ornament"},
        {"clef", "Clef"},
        {"volta", "Volta"},
        {"rehearsalmark", "RehearsalMark"},
        {"stafftext", "StaffText"},
        {"systemtext", "SystemText"},
        {"expression", "Expression"},
        {"textline", "TextLine"},
        {"arpeggio", "Arpeggio"},
        {"note", "Note"},
        {"chord", "Chord"},
        {"rest", "Rest"},
        {"measure", "Measure"},
    };
    const auto norm = normalize_key(raw);
    for (const auto &a : aliases) {
        if (norm == a.from) {
            for (const auto &k : known_types) {
                if (k.view() == a.to) return k;
            }
        }
    }
    for (const auto &k : known_types) {
        if (normalize_key(k.view()) == norm) return k;
    }
    return loia::nullopt;
}

loia::Unexpected<HostError> document_error(HostErrorCode code, loia::String message, const loia::String &token) {
    return loia::Unexpected(HostError{.code = code, .message = loia::move(message), .document = token});
}

loia::Unexpected<HostError> document_error(const engrave::Error &error, const loia::String &token) {
    auto e = api_error(error);
    e.document = token;
    return loia::Unexpected(loia::move(e));
}

template <class T>
Result<T> unwrap_engine(engrave::Result<T> result) {
    if (!result) return loia::Unexpected(api_error(result.error()));
    if constexpr (loia::is_void_v<T>) {
        return {};
    } else {
        return loia::move(*result);
    }
}

template <class T>
Result<T> unwrap_doc(engrave::Result<T> result, const loia::String &token) {
    if (!result) return document_error(result.error(), token);
    if constexpr (loia::is_void_v<T>) {
        return {};
    } else {
        return loia::move(*result);
    }
}

// The engine calls this on the owner thread while it captures a snapshot, so it may only read the flag.
struct CancelPoll {
    const loia::Atomic<bool> *flag = nullptr;

    bool operator()() const noexcept { return flag->load(loia::MemoryOrder::Acquire); }

    loia::Optional<engrave::FnRef<bool()>> fn() const noexcept {
        return flag ? loia::Optional<engrave::FnRef<bool()>>(*this) : loia::nullopt;
    }
};

Result<loia::String> nonce() {
    u8 bytes[16]{};
    if (!loia::os_random_bytes(loia::Span<u8>(bytes))) {
        return loia::Unexpected(host_error(HostErrorCode::ENGINE_FAILURE, "OS random source failed"));
    }
    static constexpr char hex[] = "0123456789abcdef";
    loia::String result;
    result.reserve(32);
    for (const u8 b : bytes) {
        result.push_back(hex[b >> 4]);
        result.push_back(hex[b & 15]);
    }
    return result;
}

// A music window's summary stops on the bar boundary before this many bytes; next_measure resumes after it.
constexpr usize read_text_budget = 32768;

template <class F>
Json boundary(F &&fn) {
    Result<Json> out = fn();
    return out ? loia::move(*out) : error_envelope(out.error());
}

loia::Optional<u64> opt_revision(const loia::Optional<detail::WireRevision> &rev) noexcept {
    return rev ? loia::Optional<u64>(rev->value) : loia::nullopt;
}

engrave::ScoreSel opt_score(const loia::Optional<engrave::ElementId> &excerpt) noexcept { return engrave::ScoreSel{excerpt}; }

Result<void> check_utf8_path(loia::StrView path) {
    if (!loia::path::is_valid_utf8(path)) return loia::Unexpected(invalid_error("path is not valid UTF-8"));
    return {};
}

Json revision_json(u64 revision) { return Json(loia::format("{}", revision)); }

Result<loia::Vec<u8>> base64(loia::StrView s) {
    usize padding = 0;
    if (!s.empty() && s.back() == '=') ++padding;
    if (s.size() > 1 && s[s.size() - 2] == '=') ++padding;
    constexpr loia::StrView alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto bad = s.find_first_not_of(alphabet);
    if (s.size() % 4 || (bad && *bad < s.size() - padding)) {
        return loia::Unexpected(invalid_error("data: invalid encoding; expected padded base64"));
    }
    const auto size = s.size() / 4 * 3 - padding;
    if (size > engrave::max_input_bytes) return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "decoded score exceeds 8 MiB"));
    loia::Vec<u8> bytes;
    bytes.reserve(size);
    auto digit = [](unsigned char c) -> u32 {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        return c == '+' ? 62 : 63;
    };
    for (usize i = 0; i < s.size(); i += 4) {
        u32 x = (digit(static_cast<unsigned char>(s[i])) << 18) | (digit(static_cast<unsigned char>(s[i + 1])) << 12) |
                (s[i + 2] == '=' ? 0 : digit(static_cast<unsigned char>(s[i + 2])) << 6) |
                (s[i + 3] == '=' ? 0 : digit(static_cast<unsigned char>(s[i + 3])));
        bytes.push_back(static_cast<u8>((x >> 16) & 255));
        if (s[i + 2] != '=') bytes.push_back(static_cast<u8>((x >> 8) & 255));
        if (s[i + 3] != '=') bytes.push_back(static_cast<u8>(x & 255));
    }
    return bytes;
}

bool matches(loia::StrView value, loia::StrView query) { return query.empty() || ascii_lower(value).contains(query); }

template <class T, class Include>
Json encoded_array(const loia::Vec<T> &values, Include include) {
    loia::JsonArray result;
    result.reserve(values.size());
    for (const auto &value : values) {
        if (include(value)) result.push_back(encode(value));
    }
    return Json(loia::move(result));
}

template <class T>
Json encoded_array(const loia::Vec<T> &values) {
    return encoded_array(values, [](const auto &) { return true; });
}

Json string_array(const loia::Vec<loia::String> &values) {
    loia::JsonArray result;
    result.reserve(values.size());
    for (const auto &value : values) result.emplace_back(value);
    return Json(loia::move(result));
}

Result<Json> describe(engrave::Engine &engine, args_wire::RuntimeScope scope, loia::StrView type, loia::StrView query,
                      loia::Span<const loia::String> known_types) {
    using args_wire::RuntimeScope;
    if (scope == RuntimeScope::TYPES) {
        return json_obj({{"ok", true}, {"scope", "types"}, {"types", encoded_array(engine.describe(), [&](const auto &t) {
                                                                return matches(t.type, query);
                                                            })}});
    }
    if (scope == RuntimeScope::STYLES) {
        return json_obj({{"ok", true}, {"scope", "styles"}, {"styles", encoded_array(engine.describe_styles(), [&](const auto &s) {
                                                                 return matches(s.name, query);
                                                             })}});
    }
    const auto canonical = normalize_element_type(type, known_types);
    if (!canonical) {
        return loia::Unexpected(
            host_error(HostErrorCode::NOT_FOUND, loia::format("unknown element type '{}'{}", type, format_suggestions(type, known_types))));
    }
    LOIA_TRY_LET(auto info, unwrap_engine(engine.describe(*canonical)));
    return json_obj({{"ok", true}, {"scope", "type"}, {"type", encode(info)}});
}

template <class Fn>
Result<Json> run_checkpoint_op(loia::StrView name, engrave::Document &doc, const loia::String &token, Fn &&fn) {
    LOIA_TRY_VOID(unwrap_doc(fn(doc, name), token));
    return json_obj({{"ok", true}, {"revision", revision_json(doc.revision())}});
}

// Compact op index by default; full schema + example when an op is requested or include_schemas is true.
Result<Json> operation_catalogue(loia::StrView requested, loia::StrView query, bool include_schemas) {
    static constexpr loia::StrView add_mark_fields[] = {
        "type", "at",     "start",   "end",  "stack",     "scope",  "rich",       "set",           "value",    "custom_text", "kind",
        "text", "symbol", "subtype", "clef", "direction", "niente", "begin_text", "continue_text", "end_text", "begin_hook",  "end_hook"};
    const loia::Span<const loia::StrView> mark_fields(add_mark_fields);
    const bool full = !requested.empty() || include_schemas;
    loia::JsonArray entries;
    bool known = requested.empty();
    for (const OpSpec &spec : edit_op_specs) {
        if (!requested.empty() && requested != spec.name) continue;
        known = true;
        const bool is_add_mark = spec.name == OpTraits<engrave::AddMark>::name;
        const bool field_match =
            is_add_mark ? loia::any_of(mark_fields.begin(), mark_fields.end(), [&](loia::StrView f) { return matches(f, query); }) :
                          loia::any_of(spec.fields.begin(), spec.fields.end(), [&](const auto &f) { return matches(f.name, query); });
        const bool relevant = matches(spec.name, query) || (spec.doc && matches(spec.doc, query)) || field_match;
        if (!relevant) continue;
        if (!full) {
            loia::JsonArray fields;
            loia::JsonArray required;
            if (is_add_mark) {
                fields.reserve(mark_fields.size());
                for (const auto f : mark_fields) fields.emplace_back(f);
                required.emplace_back("type");
            } else {
                fields.reserve(spec.fields.size());
                for (const auto &f : spec.fields) {
                    fields.emplace_back(f.name);
                    if (f.required) required.emplace_back(f.name);
                }
            }
            loia::JsonObject entry = loia::JsonObject::sorted();
            entry.set("op", spec.name);
            if (spec.doc) entry.set("summary", spec.doc);
            entry.set("fields", Json(loia::move(fields)));
            entry.set("required", Json(loia::move(required)));
            entries.emplace_back(loia::move(entry));
            continue;
        }
        Json example = spec.example();
        json_set(example, "op", spec.name);
        loia::JsonObject entry = loia::JsonObject::sorted();
        entry.set("op", spec.name);
        entry.set("tool", "score_edit");
        entry.set("schema", op_schema(spec));
        if (is_add_mark) entry.set("mark_kinds", mark_kinds_catalogue());
        entry.set("example", loia::move(example));
        entries.emplace_back(loia::move(entry));
    }
    if (!known) {
        loia::Vec<loia::String> op_names;
        op_names.reserve(edit_op_specs.size());
        for (const OpSpec &spec : edit_op_specs) op_names.emplace_back(spec.name);
        return loia::Unexpected(invalid_error(loia::format("op: unknown operation '{}'; expected a score_edit operation{}", requested,
                                                           format_suggestions(requested, op_names))));
    }
    return Json(loia::move(entries));
}

Json build_runtime_overview(engrave::Engine &engine, ExportLimits limits,
                            const HashMap<loia::String, loia::Box<engrave::Document>> &documents, loia::StrView scope_name) {
    loia::Vec<loia::StrView> tokens;
    tokens.reserve(documents.size());
    for (const auto &[token, _] : documents) tokens.push_back(token.view());
    loia::sort(tokens.begin(), tokens.end(), [](loia::StrView a, loia::StrView b) noexcept { return a < b; });
    loia::JsonArray open_docs;
    open_docs.reserve(tokens.size());
    for (const loia::StrView token : tokens) {
        const auto &doc = *documents.find(loia::String(token))->second;
        loia::String title;
        if (auto outline = doc.outline()) title = loia::move(outline->title);
        open_docs.push_back(json_obj({{"document", token},
                                      {"title", loia::move(title)},
                                      {"revision", revision_json(doc.revision())},
                                      {"checkpoints", string_array(doc.checkpoints())}}));
    }
    auto caps = engine.capabilities();
    loia::JsonArray assets;
    for (const auto &asset : engine.assets()) {
        assets.push_back(json_obj({{"id", asset.id.value},
                                   {"kind", asset.kind == engrave::AssetKind::FONT ? "font" : "soundfont"},
                                   {"name", asset.name},
                                   {"path", detail::path_text(asset.source_path)},
                                   {"is_default", asset.is_default},
                                   {"selected", asset.selected}}));
    }
    return json_obj({{"ok", true},
                     {"scope", scope_name},
                     {"tool_revision", "5"},
                     {"capabilities", encode(caps)},
                     {"assets", Json(loia::move(assets))},
                     {"documents", Json(loia::move(open_docs))},
                     {"limits", json_obj({{"input_bytes", engrave::max_input_bytes},
                                          {"uncompressed_file_bytes", engrave::max_uncompressed_file_bytes},
                                          {"base64_chars", base64_max_chars},
                                          {"batch_ops", batch_max_ops},
                                          {"batch_insertions", engrave::max_batch_insertions},
                                          {"document_parts", engrave::max_document_parts},
                                          {"document_staves", engrave::max_document_staves},
                                          {"document_measures", engrave::max_document_measures},
                                          {"query_results", engrave::max_query_results},
                                          {"output_bytes", limits.output_bytes},
                                          {"batch_output_bytes", limits.batch_output_bytes},
                                          {"deadline_ms", limits.deadline.as_ms()},
                                          {"cancellation", "cooperative"},
                                          {"transport_request_bytes", transport_request_limit}})}});
}

Result<Json> build_runtime_result(engrave::Engine &engine, ExportLimits limits,
                                  const HashMap<loia::String, loia::Box<engrave::Document>> &documents, const args_wire::RuntimeArgs &args,
                                  loia::Span<const loia::String> known_types) {
    using args_wire::RuntimeScope;
    const bool has_config = args.add_font.has_value() || args.soundfonts.has_value();
    const RuntimeScope scope = args.scope.value_or(has_config ? RuntimeScope::CONFIGURE : RuntimeScope::OVERVIEW);
    if (scope == RuntimeScope::OVERVIEW) {
        return build_runtime_overview(engine, limits, documents, "overview");
    }
    if (scope == RuntimeScope::CONFIGURE) {
        engrave::AssetConfig config;
        if (args.add_font) {
            LOIA_TRY_VOID(check_utf8_path(args.add_font->value));
            config.add_fonts.push_back(args.add_font->value);
        }
        if (args.soundfonts) {
            config.soundfonts.emplace();
            for (const auto &item : *args.soundfonts) {
                if (const auto *name = loia::get_if<loia::String>(&item)) {
                    LOIA_TRY_VOID(check_utf8_path(*name));
                    config.soundfonts->emplace_back(*name);
                } else {
                    config.soundfonts->emplace_back(engrave::AssetId{loia::get<u64>(item)});
                }
            }
        }
        LOIA_TRY_VOID(unwrap_engine(engine.configure_assets(config)));
        return build_runtime_overview(engine, limits, documents, "configure");
    }
    // Non-overview, non-configure scopes return ONLY {ok: true, scope, <requested data>}.
    const auto query = args.query ? ascii_lower(*args.query) : loia::String{};
    if (scope == RuntimeScope::TEMPLATES) {
        return json_obj({{"ok", true}, {"scope", "templates"}, {"templates", encoded_array(engine.templates(), [&](const auto &t) {
                                                                    return matches(t.id, query) || matches(t.title, query) ||
                                                                           matches(t.category, query);
                                                                })}});
    }
    if (scope == RuntimeScope::TYPE || scope == RuntimeScope::TYPES || scope == RuntimeScope::STYLES) {
        return describe(engine, scope, args.type.has_value() ? args.type.value().view() : loia::StrView{}, query, known_types);
    }
    if (scope == RuntimeScope::OPS) {
        LOIA_TRY_LET(auto ops,
                     operation_catalogue(args.op ? args.op->view() : loia::StrView{}, query, args.include_schemas.value_or(false)));
        return json_obj({{"ok", true}, {"scope", "ops"}, {"ops", loia::move(ops)}});
    }
    // RuntimeScope::INSTRUMENTS
    const auto engine_instruments = engine.instruments();

    struct RankedInstrument {
        int tier = 2;
        usize order = 0;
        const engrave::InstrumentInfo *info = nullptr;
    };

    loia::Vec<RankedInstrument> matched;
    matched.reserve(engine_instruments.size());
    for (usize idx = 0; idx < engine_instruments.size(); ++idx) {
        const auto &i = engine_instruments[idx];
        const auto id_low = ascii_lower(i.id);
        const auto name_low = ascii_lower(i.name);
        const auto grp_low = ascii_lower(i.group_id);
        if (!query.empty() && !id_low.contains(query) && !name_low.contains(query) && !grp_low.contains(query)) continue;
        int tier = 2;
        if (!query.empty()) {
            if (id_low == query || name_low == query) {
                tier = 0;
            } else if (id_low.starts_with(query) || name_low.starts_with(query)) {
                tier = 1;
            }
        }
        matched.push_back({tier, idx, &i});
    }
    if (!query.empty()) {
        loia::sort(matched.begin(), matched.end(), [](const RankedInstrument &a, const RankedInstrument &b) noexcept {
            if (a.tier != b.tier) return a.tier < b.tier;
            return a.order < b.order;
        });
    }
    const bool include_drums = args.include_drums.value_or(false) || matched.size() == 1;
    loia::JsonArray instruments;
    instruments.reserve(matched.size());
    for (const auto &entry : matched) {
        const auto &i = *entry.info;
        Json rec = json_obj({{"id", i.id},
                             {"name", i.name},
                             {"group_id", i.group_id},
                             {"staff_count", i.staff_count},
                             {"uses_drumset", i.uses_drumset},
                             {"transpose", json_obj({{"diatonic", i.transpose.diatonic}, {"chromatic", i.transpose.chromatic}})}});
        if (include_drums) {
            loia::JsonArray drums;
            drums.reserve(i.drums.size());
            for (const auto &d : i.drums) {
                drums.push_back(json_obj({{"key", d.key}, {"name", d.name}, {"line", d.line}, {"voice", d.default_voice + 1}}));
            }
            json_set(rec, "drums", Json(loia::move(drums)));
        }
        instruments.push_back(loia::move(rec));
    }
    return json_obj({{"ok", true}, {"scope", "instruments"}, {"instruments", Json(loia::move(instruments))}});
}

Result<i32> resolve_printed_bar(const engrave::Document &doc, const engrave::ScoreSel &score, i32 bar, const loia::String &token) {
    LOIA_TRY_LET(auto outline, unwrap_doc(doc.outline(score), token));
    if (bar == 0) {
        for (const auto &m : outline.measures) {
            if (m.pickup) return m.index;
        }
        return document_error(HostErrorCode::INVALID_ARGUMENT, "bar: the score has no pickup measure", token);
    }
    i32 printed_count = 0;
    for (const auto &m : outline.measures) {
        if (!m.pickup) ++printed_count;
        if (m.printed_measure == bar) return m.index;
    }
    return document_error(HostErrorCode::INVALID_ARGUMENT, loia::format("bar: the score has no bar {} ({} available)", bar, printed_count),
                          token);
}

loia::Optional<i32> unique_printed_bar_for_index(const engrave::Outline &outline, i32 idx) noexcept {
    if (idx < 0 || static_cast<usize>(idx) >= outline.measures.size()) return loia::nullopt;
    const auto &target = outline.measures[static_cast<usize>(idx)];
    const i32 pm = target.printed_measure;
    if (pm < 0) return loia::nullopt;
    if (pm == 0) {
        if (!target.pickup) return loia::nullopt;
        for (const auto &m : outline.measures) {
            if (m.pickup) return m.index == idx ? loia::Optional<i32>(0) : loia::nullopt;
        }
        return loia::nullopt;
    }
    for (const auto &m : outline.measures) {
        if (m.printed_measure == pm) return m.index == idx ? loia::Optional<i32>(pm) : loia::nullopt;
    }
    return loia::nullopt;
}

void rewrite_no_to_verse(loia::String &message) {
    if (const auto pos = message.find("'no'")) {
        message = loia::String(message.view().substr(0, *pos)) + "'verse'" + loia::String(message.view().substr(*pos + 4));
    }
}

bool op_uses_verse_property(loia::JsonRef op) noexcept {
    if (op["property"].try_str() == loia::Optional<loia::StrView>("verse")) return true;
    if (const loia::JsonRef props = op["props"]; props.is_array()) {
        for (const auto &item : props.elements()) {
            if (item["name"].try_str() == loia::Optional<loia::StrView>("verse")) return true;
        }
    }
    return false;
}

struct PreparedQuery {
    engrave::Query query;
    bool wants_verse = false;
    bool wants_no = false;
};

void apply_lyric_prop_aliases(loia::Vec<engrave::PropertyRead> &reads, bool explicit_list, bool wants_verse, bool wants_no) {
    auto find_no = [&]() -> engrave::PropertyRead * {
        for (auto &p : reads) {
            if (p.name == "no") return &p;
        }
        return nullptr;
    };
    auto verse_from = [](const engrave::PropertyRead &no_prop) -> engrave::PropertyRead {
        engrave::PropertyRead v = no_prop;
        v.name = "verse";
        if (const auto *n = loia::get_if<i64>(&no_prop.value)) v.value = engrave::Value{*n + 1};
        return v;
    };
    if (!explicit_list) {
        if (const auto *no_prop = find_no()) {
            const bool has_verse =
                loia::any_of(reads.begin(), reads.end(), [](const engrave::PropertyRead &p) { return p.name == "verse"; });
            if (!has_verse) {
                reads.push_back(verse_from(*no_prop));
                loia::sort(reads.begin(), reads.end(),
                           [](const engrave::PropertyRead &a, const engrave::PropertyRead &b) noexcept { return a.name < b.name; });
            }
        }
        return;
    }
    if (!wants_verse) return;
    if (auto *no_prop = find_no()) {
        auto v = verse_from(*no_prop);
        if (!wants_no) {
            *no_prop = loia::move(v);
        } else {
            reads.push_back(loia::move(v));
        }
    }
}

loia::String format_music_events_summary(const engrave::MusicWindow &window) {
    loia::String range_label;
    if (!window.measures.empty()) {
        const auto &first = window.measures.front().measure;
        const auto &last = window.measures.back().measure;
        const i64 first_phys = static_cast<i64>(first.index) + 1;
        const i64 last_phys = static_cast<i64>(last.index) + 1;
        const bool single = window.measures.size() == 1;
        const bool has_printed = first.printed_measure >= 0 && last.printed_measure >= 0;
        const bool shifted = has_printed && (first.printed_measure != first_phys || last.printed_measure != last_phys);
        if (has_printed) {
            if (single) {
                range_label = shifted ? loia::format("bar {} (measure {})", first.printed_measure, first_phys) :
                                        loia::format("bar {}", first.printed_measure);
            } else {
                range_label = shifted ? loia::format("bars {}-{} (measures {}-{})", first.printed_measure, last.printed_measure, first_phys,
                                                     last_phys) :
                                        loia::format("bars {}-{}", first.printed_measure, last.printed_measure);
            }
        } else {
            range_label = single ? loia::format("measure {}", first_phys) : loia::format("measures {}-{}", first_phys, last_phys);
        }
    } else {
        range_label = "bars (empty)";
    }
    return loia::format("{} ({} {}, {} {})", range_label, window.staves.size(), window.staves.size() == 1 ? "staff" : "staves",
                        window.measures.size(), window.measures.size() == 1 ? "measure" : "measures");
}
} // namespace

struct HostApi::Impl {
    Impl(loia::String session_nonce, int sample_rate, ExportLimits lim, loia::Box<engrave::Engine> eng) noexcept
        : session(loia::move(session_nonce)), audio_sample_rate(sample_rate), limits(lim), engine(loia::move(eng)) {}

    loia::ThreadId owner = loia::this_thread::id();
    loia::String session;
    u64 next = 1;
    int audio_sample_rate;
    ExportLimits limits;
    loia::Optional<ValueCatalogue> catalogue;
    loia::Vec<loia::String> type_names;
    loia::Vec<loia::String> prop_names;
    loia::Vec<loia::String> style_names;
    loia::Box<engrave::Engine> engine; // destroyed after documents
    HashMap<loia::String, loia::Box<engrave::Document>> documents;
    HashSet<loia::String> borrowed;

    Result<void> check_thread() const {
        if (loia::this_thread::id() != owner) {
            return loia::Unexpected(host_error(HostErrorCode::ENGINE_FAILURE, "HostApi called outside its owner thread"));
        }
        return {};
    }

    Result<engrave::Document *> get(const loia::String &token, loia::Optional<u64> expected) {
        auto it = documents.find(token);
        if (it == documents.end()) return document_error(HostErrorCode::NOT_FOUND, "unknown or closed document", token);
        auto *doc = it->second.get();
        const auto actual = doc->revision();
        if (expected && *expected != actual) {
            return loia::Unexpected(HostError{.code = HostErrorCode::REVISION_CONFLICT,
                                              .message = "document revision does not match expected_revision",
                                              .document = token,
                                              .current_revision = actual});
        }
        return doc;
    }

    Result<Json> publish(loia::Box<engrave::Document> doc) {
        if (next == 0) return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "document token space exhausted"));
        auto token = loia::format("doc-{}-{}", session, next++);
        LOIA_TRY_LET(auto pages, unwrap_engine(doc->page_count({})));
        LOIA_TRY_LET(auto outline, unwrap_engine(doc->outline()));
        outline.pages = pages;
        Json out = json_obj({{"ok", true},
                             {"outline", encode(outline, false)},
                             {"document", token},
                             {"revision", revision_json(doc->revision())},
                             {"diagnostics", encoded_array(doc->diagnostics())}});
        documents.emplace(token, loia::move(doc));
        return out;
    }

    Result<void> capacity() const {
        if (documents.size() >= max_open_documents) {
            return loia::Unexpected(
                host_error(HostErrorCode::RESOURCE_LIMIT, loia::format("at most {} documents may be open", max_open_documents)));
        }
        return {};
    }

    Result<const ValueCatalogue *> value_catalogue() {
        if (!catalogue) {
            const auto types = engine->describe();
            const auto styles = engine->describe_styles();
            ValueCatalogue built;
            type_names.clear();
            type_names.reserve(types.size());
            prop_names.clear();
            style_names.clear();
            style_names.reserve(styles.size());
            for (const auto &t : types) {
                type_names.push_back(t.type);
                for (const auto &p : t.props) {
                    if (built.properties.emplace(p.name, p.kind).second) prop_names.push_back(p.name);
                }
            }
            if (built.properties.contains("no") && !built.properties.contains("verse")) {
                prop_names.emplace_back("verse");
            }
            for (const auto &s : styles) {
                if (built.styles.emplace(s.name, s.kind).second) style_names.push_back(s.name);
            }
            catalogue = loia::move(built);
        }
        return &*catalogue;
    }

    // Owner-thread check, then argument decoding, then fn(args) inside the error-envelope boundary.
    template <class Args, class Fn>
    Json run(const Json &j, Result<Args> (*decode)(const Json &), Fn &&fn) {
        return boundary([&]() -> Result<Json> {
            if (auto ok = check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
            auto parsed = decode(j);
            if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
            return fn(*parsed);
        });
    }

    // run() for a handler on an open document: fn(args, document) after the revision guard.
    template <class Args, class Fn>
    Json with_doc(const Json &j, Result<Args> (*decode)(const Json &), Fn &&fn) {
        return run(j, decode, [&](Args &args) -> Result<Json> {
            loia::Optional<u64> expected;
            if constexpr (requires { args.expected_revision; }) {
                expected = opt_revision(args.expected_revision);
            }
            auto doc = get(args.document, expected);
            if (!doc) return loia::Unexpected(loia::move(doc.error()));
            return fn(args, **doc);
        });
    }

    Result<PreparedQuery> prepare_query(loia::Optional<detail::QueryFilterWire> &filter, const loia::Optional<engrave::ElementId> &excerpt,
                                        const engrave::Document &doc, const loia::String &token) {
        LOIA_TRY_LET(const auto *cat, value_catalogue());
        loia::Optional<i32> bar;
        if (filter && filter->bar.has_value()) bar = filter->bar;
        auto q = filter ? detail::query_from_wire(loia::move(*filter)) : engrave::Query{};
        if (excerpt) q.score.excerpt = *excerpt;
        if (bar.has_value()) {
            LOIA_TRY_LET(auto idx, resolve_printed_bar(doc, q.score, *bar, token));
            q.first_measure = idx;
        }
        for (auto &t : q.types) {
            auto canonical = normalize_element_type(t.view(), type_names);
            if (!canonical) {
                return document_error(HostErrorCode::INVALID_ARGUMENT,
                                      loia::format("query.types: unknown element type '{}'{}", t, format_suggestions(t.view(), type_names)),
                                      token);
            }
            t = loia::move(*canonical);
        }
        PreparedQuery prepared;
        loia::Vec<loia::String> engine_props;
        engine_props.reserve(q.props.size());
        bool has_engine_no = false;
        for (const auto &p : q.props) {
            if (p == "verse") {
                prepared.wants_verse = true;
                if (!has_engine_no) {
                    engine_props.emplace_back("no");
                    has_engine_no = true;
                }
                continue;
            }
            if (!cat->properties.contains(p)) {
                return document_error(HostErrorCode::NOT_FOUND,
                                      loia::format("query.props: unknown property '{}'{}", p, format_suggestions(p.view(), prop_names)),
                                      token);
            }
            if (p == "no") {
                prepared.wants_no = true;
                if (has_engine_no) continue;
                has_engine_no = true;
            }
            engine_props.push_back(p);
        }
        q.props = loia::move(engine_props);
        prepared.query = loia::move(q);
        return prepared;
    }
};

HostApi::HostApi(PrivateTag, loia::Box<Impl> impl) : impl_(loia::move(impl)) {}

HostApi::~HostApi() {
    if (loia::this_thread::id() != impl_->owner) loia::panic("HostApi destroyed outside its owner thread");
}

Result<loia::Box<HostApi>> HostApi::create(const engrave::EngineOptions &options, ExportLimits limits) {
    LOIA_TRY_LET(auto session_nonce, nonce());
    engrave::EngineOptions resolved_options = options;
    if (!options.resources.empty()) {
        auto abs = loia::fs::absolute(options.resources);
        if (!abs) return loia::Unexpected(host_error(HostErrorCode::IO, abs.error().message));
        resolved_options.resources = loia::move(*abs);
    }
    if (!options.cache_dir.empty()) {
        auto abs = loia::fs::absolute(options.cache_dir);
        if (!abs) return loia::Unexpected(host_error(HostErrorCode::IO, abs.error().message));
        resolved_options.cache_dir = loia::move(*abs);
    }
    LOIA_TRY_LET(auto engine, unwrap_engine(engrave::Engine::create(resolved_options)));
    auto impl = loia::make_box<Impl>(loia::move(session_nonce), resolved_options.audio_sample_rate, limits, loia::move(engine));
    return loia::make_box<HostApi>(PrivateTag{}, loia::move(impl));
}

Json HostApi::call(HandlerId handler, const Json &arguments, const loia::Atomic<bool> *cancelled) {
    switch (handler) {
        case HandlerId::OPEN: return open(arguments);
        case HandlerId::CREATE: return create_document(arguments);
        case HandlerId::READ: return read(arguments);
        case HandlerId::LAYOUT: return layout(arguments);
        case HandlerId::EDIT: return edit(arguments, cancelled);
        case HandlerId::CHECKPOINT: return checkpoint(arguments, cancelled);
        case HandlerId::CLOSE: return close(arguments);
        case HandlerId::RUNTIME: return runtime(arguments);
        case HandlerId::EXPORT:
        case HandlerId::COUNT: break;
    }
    loia::panic("score_export must route through the owner queue");
}

Json HostApi::open(const Json &j) {
    return impl_->run(j, detail::decode_score_open, [&](args_wire::ScoreOpenArgs &args) -> Result<Json> {
        LOIA_TRY_VOID(impl_->capacity());
        engrave::OpenOptions options;
        if (args.format.has_value()) options.format = args.format.value();
        if (args.filename_hint.has_value()) {
            LOIA_TRY_VOID(check_utf8_path(args.filename_hint.value()));
            options.filename_hint = loia::move(args.filename_hint).value();
        }
        options.strict_ids = args.strict_ids.value_or(false);
        auto opened = [&]() -> Result<loia::Box<engrave::Document>> {
            if (args.path.has_value()) {
                LOIA_TRY_VOID(check_utf8_path(*args.path));
                return unwrap_engine(impl_->engine->open(*args.path, options));
            }
            LOIA_TRY_LET(auto bytes, base64(*args.data));
            return unwrap_engine(impl_->engine->open(bytes, options));
        }();
        LOIA_TRY_LET(auto doc, loia::move(opened));
        return impl_->publish(loia::move(doc));
    });
}

Json HostApi::create_document(const Json &j) {
    return impl_->run(j, detail::decode_score_create, [&](args_wire::ScoreCreateArgs &args) -> Result<Json> {
        LOIA_TRY_VOID(impl_->capacity());
        engrave::CreateOptions o;
        if (args.template_path.has_value()) {
            LOIA_TRY_VOID(check_utf8_path(args.template_path.value()));
            o.template_path = loia::move(args.template_path).value();
        } else {
            o.template_id = args.template_id.has_value() ? loia::move(args.template_id).value() :
                                                           loia::String(args_wire::ScoreCreateArgs::default_template_id);
        }
        if (args.title) o.title = loia::move(*args.title);
        if (args.subtitle) o.subtitle = loia::move(*args.subtitle);
        if (args.composer) o.composer = loia::move(*args.composer);
        if (args.lyricist) o.lyricist = loia::move(*args.lyricist);
        if (args.parts) {
            if (args.parts->size() > engrave::max_document_parts) {
                return loia::Unexpected(
                    invalid_error(loia::format("parts may contain at most {} instruments", engrave::max_document_parts)));
            }
            for (auto &part : *args.parts) o.parts.push_back(loia::move(part.value));
        }
        if (args.key) o.key = args.key->fifths;
        o.meter = args.meter;
        o.tempo = args.tempo;
        o.measures = args.measures;
        o.pickup = args.pickup;
        auto created = impl_->engine->create_document(o);
        if (!created) {
            auto err = api_error(created.error());
            if (!o.template_id.empty()) {
                const auto templates = impl_->engine->templates();
                const bool found = loia::any_of(templates.begin(), templates.end(), [&](const auto &t) { return t.id == o.template_id; });
                if (!found) {
                    loia::Vec<loia::String> ids;
                    ids.reserve(templates.size());
                    for (const auto &t : templates) ids.push_back(t.id);
                    err.message += format_suggestions(o.template_id.view(), ids);
                    return loia::Unexpected(loia::move(err));
                }
            }
            if (!o.parts.empty()) {
                const auto instruments = impl_->engine->instruments();
                loia::Vec<loia::String> ids;
                ids.reserve(instruments.size());
                for (const auto &inst : instruments) ids.push_back(inst.id);
                for (const auto &part : o.parts) {
                    const bool found = loia::any_of(ids.begin(), ids.end(), [&](const auto &id) { return id == part; });
                    if (!found) {
                        err.message += format_suggestions(part.view(), ids);
                        break;
                    }
                }
            }
            return loia::Unexpected(loia::move(err));
        }
        return impl_->publish(loia::move(*created));
    });
}

Json HostApi::close(const Json &j) {
    return impl_->run(j, detail::decode_score_close, [&](args_wire::ScoreCloseArgs &args) -> Result<Json> {
        const auto &token = args.document;
        if (impl_->borrowed.contains(token)) {
            return document_error(HostErrorCode::INVALID_ARGUMENT, "document is in use by with_document", token);
        }
        if (!impl_->documents.erase(token)) return document_error(HostErrorCode::NOT_FOUND, "unknown or closed document", token);
        return json_obj({{"ok", true}});
    });
}

namespace {
void add_lint(Json &result, const engrave::LintReport &report) {
    Json findings = make_array();
    for (const auto &f : report.findings) json_push(findings, encode(f));
    Json skipped = make_array();
    for (const auto rule : report.skipped_rules) json_push(skipped, json_enum_name(rule));
    json_set(result, "findings", loia::move(findings));
    json_set(result, "skipped_rules", loia::move(skipped));
}
} // namespace

Json HostApi::read(const Json &j) {
    return impl_->with_doc(j, detail::decode_score_read, [&](args_wire::ScoreReadArgs &args, engrave::Document &doc) -> Result<Json> {
        using args_wire::ReadFormat;
        using args_wire::ReadMode;
        const ReadMode mode = args.mode.value_or(ReadMode::MUSIC);
        const auto score = opt_score(args.excerpt);
        switch (mode) {
            case ReadMode::MUSIC: {
                engrave::MusicRange range;
                range.score = score;
                const auto format = args.format.value_or(ReadFormat::TEXT);
                const bool ids = args.include_ids.value_or(false);
                if (args.bar.has_value()) {
                    LOIA_TRY_LET(auto idx, resolve_printed_bar(doc, score, *args.bar, args.document));
                    range.first_measure = idx;
                } else {
                    range.first_measure = args.measure.value_or(1) - 1;
                }
                range.measure_count = args.count.value_or(loia::max_value<loia::i32>());
                range.clamp_to_score_end = !args.count.has_value();
                if (args.staves) {
                    for (const auto &s : *args.staves) range.staves.push_back(s.value - 1);
                }
                if (args.voices) {
                    for (const auto &v : *args.voices) range.voices.push_back(v.value - 1);
                }
                const engrave::WindowPrintOptions print_opts{
                    .ids = ids,
                    .max_bytes = read_text_budget,
                    .pitch_mode = args.pitch_mode.value_or(engrave::ReadPitchMode::CONCERT),
                };
                LOIA_TRY_LET(auto page, unwrap_doc(doc.read_music(range, print_opts), args.document));
                auto &window = page.window;
                auto &text = page.text;
                Json out = json_obj({{"ok", true},
                                     {"mode", "music"},
                                     {"revision", revision_json(window.revision)},
                                     {"score", window.score.excerpt ? "excerpt" : "master"},
                                     {"excerpt", window.score.excerpt ? Json(engrave::to_string(*window.score.excerpt)) : Json(nullptr)}});
                loia::String summary;
                if (format != ReadFormat::EVENTS) {
                    summary = valid_utf8(text.text) ? loia::move(text.text) : replace_invalid_utf8(text.text);
                } else {
                    summary = format_music_events_summary(window);
                }
                if (format != ReadFormat::TEXT) json_merge(out, music_events(window, ids, print_opts.pitch_mode));
                if (text.next_measure) {
                    const i32 next_idx = *text.next_measure;
                    const i64 next_phys = static_cast<i64>(next_idx) + 1;
                    json_set(out, "truncated", true);
                    json_set(out, "next_measure", next_phys);
                    loia::Optional<i32> next_bar;
                    if (auto outline = doc.outline(score)) {
                        next_bar = unique_printed_bar_for_index(*outline, next_idx);
                    }
                    if (next_bar) json_set(out, "next_bar", *next_bar);
                    const auto note = next_bar ? loia::format("truncated; next bar: {} (measure: {})", *next_bar, next_phys) :
                                                 loia::format("truncated; next measure: {}", next_phys);
                    if (format == ReadFormat::EVENTS) {
                        summary += "; ";
                        summary += note;
                    } else {
                        if (!summary.empty() && summary.back() != '\n') summary.push_back('\n');
                        summary += note;
                    }
                }
                json_set(out, "summary", loia::move(summary));
                return out;
            }
            case ReadMode::OUTLINE: {
                const bool ids = args.include_ids.value_or(false);
                LOIA_TRY_LET(auto pages, unwrap_doc(doc.page_count(score), args.document));
                LOIA_TRY_LET(auto result, unwrap_doc(doc.outline(score), args.document));
                result.pages = pages;
                return json_obj({{"ok", true},
                                 {"mode", "outline"},
                                 {"revision", revision_json(doc.revision())},
                                 {"checkpoints", string_array(doc.checkpoints())},
                                 {"outline", encode(result, ids)}});
            }
            case ReadMode::ELEMENTS: {
                const engrave::Document &const_doc = doc;
                LOIA_TRY_LET(auto prepared, impl_->prepare_query(args.query, args.excerpt, const_doc, args.document));
                LOIA_TRY_LET(auto out, unwrap_doc(const_doc.query(prepared.query), args.document));
                if (prepared.wants_verse) {
                    for (auto &el : out.elements) apply_lyric_prop_aliases(el.props, true, prepared.wants_verse, prepared.wants_no);
                }
                Json result = json_obj({{"ok", true}, {"mode", "elements"}, {"revision", revision_json(const_doc.revision())}});
                json_merge(result, encode(out));
                return result;
            }
            case ReadMode::PROPERTIES: {
                const engrave::Document &const_doc = doc;
                LOIA_TRY_LET(const auto *cat, impl_->value_catalogue());
                const engrave::Ref target = loia::move(args.target).value().ref;
                loia::Vec<loia::String> props;
                bool wants_verse = false;
                bool wants_no = false;
                bool has_engine_no = false;
                const bool explicit_list = args.props.has_value();
                if (args.props.has_value()) {
                    props.reserve(args.props.value().size());
                    for (auto &p : args.props.value()) {
                        if (p.value == "verse") {
                            wants_verse = true;
                            if (!has_engine_no) {
                                props.emplace_back("no");
                                has_engine_no = true;
                            }
                            continue;
                        }
                        if (!cat->properties.contains(p.value)) {
                            return document_error(HostErrorCode::NOT_FOUND,
                                                  loia::format("props: unknown property '{}'{}", p.value,
                                                               format_suggestions(p.value.view(), impl_->prop_names)),
                                                  args.document);
                        }
                        if (p.value == "no") {
                            wants_no = true;
                            if (has_engine_no) continue;
                            has_engine_no = true;
                        }
                        props.push_back(loia::move(p.value));
                    }
                }
                auto raw = const_doc.get(target, props);
                if (!raw) {
                    auto err = api_error(raw.error());
                    err.document = args.document;
                    if (wants_verse && !wants_no && raw.error().reason == engrave::Reason::PROPERTY_NOT_ON_TYPE) {
                        rewrite_no_to_verse(err.message);
                    }
                    return loia::Unexpected(loia::move(err));
                }
                apply_lyric_prop_aliases(*raw, explicit_list, wants_verse, wants_no);
                return json_obj({{"ok", true},
                                 {"mode", "properties"},
                                 {"revision", revision_json(const_doc.revision())},
                                 {"properties", encoded_array(*raw)}});
            }
            case ReadMode::AUDIO_MIX: {
                LOIA_TRY_LET(auto tracks, unwrap_doc(doc.audio_tracks(score), args.document));
                LOIA_TRY_LET(auto mix, unwrap_doc(doc.audio_mix(score), args.document));
                return json_obj({{"ok", true},
                                 {"mode", "audio_mix"},
                                 {"revision", revision_json(doc.revision())},
                                 {"audio_mix", encode(mix, tracks)},
                                 {"audio_tracks", encode(loia::move(tracks))}});
            }
            case ReadMode::STYLES: {
                LOIA_TRY_LET(const auto *cat, impl_->value_catalogue());
                loia::Vec<loia::String> names;
                if (args.names.has_value()) {
                    names.reserve(args.names.value().size());
                    for (auto &n : args.names.value()) {
                        if (!cat->styles.contains(n.value)) {
                            return document_error(HostErrorCode::NOT_FOUND,
                                                  loia::format("names: unknown style '{}'{}", n.value,
                                                               format_suggestions(n.value.view(), impl_->style_names)),
                                                  args.document);
                        }
                        names.push_back(loia::move(n.value));
                    }
                }
                LOIA_TRY_LET(auto out, unwrap_doc(doc.styles(score, names), args.document));
                return json_obj(
                    {{"ok", true}, {"mode", "styles"}, {"revision", revision_json(doc.revision())}, {"styles", encoded_array(out)}});
            }
        }
        loia::unreachable();
    });
}

Json HostApi::layout(const Json &j) {
    return impl_->with_doc(j, detail::decode_score_layout, [&](args_wire::ScoreLayoutArgs &args, engrave::Document &doc) -> Result<Json> {
        Json result = json_obj({{"ok", true}, {"mode", json_enum_name(args.mode)}, {"revision", revision_json(doc.revision())}});
        switch (args.mode) {
            case args_wire::LayoutMode::PAGES: {
                const auto score = opt_score(args.excerpt);
                LOIA_TRY_LET(auto layout, unwrap_doc(doc.layout(score), args.document));
                LOIA_TRY_LET(auto outline, unwrap_doc(doc.outline(score), args.document));
                const auto printed_bar = [&](i32 idx) -> loia::Optional<i32> {
                    if (idx >= 0 && static_cast<usize>(idx) < outline.measures.size()) {
                        const i32 pm = outline.measures[static_cast<usize>(idx)].printed_measure;
                        if (pm >= 0) return pm;
                    }
                    return loia::nullopt;
                };
                Json pages = make_array();
                int page_number = 0, system_number = 0;
                for (const auto &page : layout) {
                    Json systems = make_array();
                    for (const auto &range : page.systems) {
                        Json sys = json_obj({{"system", ++system_number},
                                             {"first_measure", range.first_measure + 1},
                                             {"last_measure", range.last_measure + 1},
                                             {"measure_count", range.last_measure - range.first_measure + 1}});
                        if (const auto fb = printed_bar(range.first_measure)) json_set(sys, "first_bar", *fb);
                        if (const auto lb = printed_bar(range.last_measure)) json_set(sys, "last_bar", *lb);
                        json_push(systems, loia::move(sys));
                    }
                    json_push(pages, json_obj({{"page", ++page_number}, {"systems", loia::move(systems)}}));
                }
                json_set(result, "pages", loia::move(pages));
                json_set(result, "page_count", page_number);
                json_set(result, "system_count", system_number);
                break;
            }
            case args_wire::LayoutMode::BOXES: {
                LOIA_TRY_LET(auto prepared, impl_->prepare_query(args.query, args.excerpt, doc, args.document));
                prepared.query.layout_boxes = true;
                LOIA_TRY_LET(auto out, unwrap_doc(doc.query(prepared.query), args.document));
                if (prepared.wants_verse) {
                    for (auto &el : out.elements) apply_lyric_prop_aliases(el.props, true, prepared.wants_verse, prepared.wants_no);
                }
                json_set(result, "units_per_inch", 1200);
                json_merge(result, encode(out));
                break;
            }
            case args_wire::LayoutMode::LINT: {
                LOIA_TRY_LET(auto report, unwrap_doc(doc.lint({.geometry = args.layout.value_or(true), .score = opt_score(args.excerpt)}),
                                                     args.document));
                add_lint(result, report);
                break;
            }
            case args_wire::LayoutMode::DRIFT: {
                LOIA_TRY_LET(auto drift, unwrap_doc(doc.layout_drift(*args.checkpoint, opt_score(args.excerpt)), args.document));
                json_set(result, "layout_drift", encode(drift));
                break;
            }
        }
        return result;
    });
}

Json HostApi::edit(const Json &j, const loia::Atomic<bool> *cancelled) {
    return impl_->with_doc(j, detail::decode_score_edit, [&](args_wire::ScoreEditArgs &args, engrave::Document &doc) -> Result<Json> {
        if (cancelled && cancelled->load(loia::MemoryOrder::Acquire)) {
            return document_error(HostErrorCode::CANCELLED, "batch cancelled before edit", args.document);
        }
        LOIA_TRY_LET(const auto *catalogue, impl_->value_catalogue());
        loia::Optional<engrave::ScoreSel> scope;
        if (args.excerpt.has_value()) scope = engrave::ScoreSel{args.excerpt.value()};
        auto batch = decode_batch(args.ops.elements, {.catalogue = *catalogue, .scope = scope});
        if (!batch) {
            auto err = loia::move(batch.error());
            err.applied = 0;
            err.document = args.document;
            return loia::Unexpected(loia::move(err));
        }
        const auto mode = args.atomic.value_or(true) ? engrave::EditMode::Atomic : engrave::EditMode::Prefix;
        const CancelPoll cancel{cancelled};
        auto out = doc.edit(*batch, engrave::EditOptions{opt_revision(args.expected_revision), mode, cancel.fn()});
        if (!out) {
            auto e = api_error(out.error());
            if (e.reason == engrave::Reason::PROPERTY_NOT_ON_TYPE && e.op_index && *e.op_index < args.ops.elements.size() &&
                op_uses_verse_property(loia::JsonRef(args.ops.elements[*e.op_index]))) {
                rewrite_no_to_verse(e.message);
            }
            e.document = args.document;
            if (e.code == HostErrorCode::REVISION_CONFLICT) {
                e.current_revision = doc.revision();
            } else if (e.code != HostErrorCode::POISONED) {
                e.applied = out.error().applied_ops.size();
            }
            return loia::Unexpected(loia::move(e));
        }
        if (out->rejection) {
            auto e = api_error(out->rejection->error);
            if (e.reason == engrave::Reason::PROPERTY_NOT_ON_TYPE && out->rejection->op_index < args.ops.elements.size() &&
                op_uses_verse_property(loia::JsonRef(args.ops.elements[out->rejection->op_index]))) {
                rewrite_no_to_verse(e.message);
            }
            e.document = args.document;
            e.op_index = out->rejection->op_index;
            e.applied = out->applied;
            e.revision = out->revision;
            e.counts = EditCounts{out->created.size(), out->removed.size(), out->replaced.size()};
            if (args.include_ids.value_or(false)) {
                e.created = loia::move(out->created);
                e.removed = loia::move(out->removed);
                e.replaced = loia::move(out->replaced);
            }
            e.diagnostics = loia::move(out->diagnostics);
            return loia::Unexpected(loia::move(e));
        }
        auto result = encode(*out, args.include_ids.value_or(false));
        json_set(result, "ok", true);
        const bool has_gen_excerpts = loia::any_of(batch->ops.begin(), batch->ops.end(), [](const engrave::Op &op) {
            return loia::holds_alternative<engrave::GenerateExcerpts>(op);
        });
        if (has_gen_excerpts) {
            if (auto after = doc.outline()) {
                loia::JsonArray created_excerpts;
                for (usize i = 0; i < batch->ops.size() && i < out->ops.size(); ++i) {
                    const auto *gen = loia::get_if<engrave::GenerateExcerpts>(&batch->ops[i]);
                    if (!gen) continue;
                    const auto &created_ids = out->ops[i].created;
                    for (usize k = 0; k < created_ids.size(); ++k) {
                        if (!created_ids[k]) continue;
                        const auto eid = *created_ids[k];
                        loia::String name;
                        for (const auto &ex : after->excerpts) {
                            if (ex.id == eid) {
                                name = ex.name;
                                break;
                            }
                        }
                        loia::Optional<i64> part_num;
                        if (k < gen->parts.size()) {
                            if (const auto *pi = loia::get_if<engrave::PartIndex>(&gen->parts[k])) {
                                part_num = static_cast<i64>(pi->index) + 1;
                            } else {
                                loia::Optional<engrave::ElementId> part_eid;
                                if (const auto *pe = loia::get_if<engrave::ElementId>(&gen->parts[k])) {
                                    part_eid = *pe;
                                } else if (const auto *oref = loia::get_if<engrave::OpRef>(&gen->parts[k])) {
                                    if (oref->op < out->ops.size() && oref->item < out->ops[oref->op].created.size()) {
                                        part_eid = out->ops[oref->op].created[oref->item];
                                    }
                                }
                                if (part_eid) {
                                    for (usize p = 0; p < after->parts.size(); ++p) {
                                        if (after->parts[p].id == *part_eid) {
                                            part_num = static_cast<i64>(p) + 1;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                        created_excerpts.push_back(json_obj({{"id", engrave::to_string(eid)},
                                                             {"name", loia::move(name)},
                                                             {"part", part_num ? Json(*part_num) : Json(nullptr)}}));
                    }
                }
                if (!created_excerpts.empty()) json_set(result, "excerpts_created", Json(loia::move(created_excerpts)));
            }
        }
        return result;
    });
}

Json HostApi::checkpoint(const Json &j, const loia::Atomic<bool> *cancelled) {
    return impl_->with_doc(j, detail::decode_checkpoint, [&](args_wire::CheckpointArgs &args, engrave::Document &doc) -> Result<Json> {
        using args_wire::CheckpointAction;
        switch (args.action) {
            case CheckpointAction::SAVE: {
                const CancelPoll cancel{cancelled};
                return run_checkpoint_op(*args.name, doc, args.document,
                                         [&](engrave::Document &d, loia::StrView name) { return d.checkpoint(name, cancel.fn()); });
            }
            case CheckpointAction::RESTORE:
                return run_checkpoint_op(*args.name, doc, args.document,
                                         [](engrave::Document &d, loia::StrView name) { return d.restore_checkpoint(name); });
            case CheckpointAction::DROP:
                return run_checkpoint_op(*args.name, doc, args.document,
                                         [](engrave::Document &d, loia::StrView name) { return d.drop_checkpoint(name); });
            case CheckpointAction::LIST:
                return json_obj(
                    {{"ok", true}, {"revision", revision_json(doc.revision())}, {"checkpoints", string_array(doc.checkpoints())}});
        }
        loia::unreachable();
    });
}

Json HostApi::runtime(const Json &j) {
    return impl_->run(j, detail::decode_runtime, [&](args_wire::RuntimeArgs &args) -> Result<Json> {
        LOIA_TRY_LET(const auto *cat, impl_->value_catalogue());
        loia::ignore = cat;
        return build_runtime_result(*impl_->engine, impl_->limits, impl_->documents, args, impl_->type_names);
    });
}

Result<void> HostApi::with_document(loia::StrView token, loia::Optional<u64> expected, FnRef<Result<void>(engrave::Document &)> fn) {
    const loia::String key(token);
    LOIA_TRY_VOID(impl_->check_thread());
    LOIA_TRY_LET(auto *doc, impl_->get(key, expected));
    if (!impl_->borrowed.insert(key).second) {
        return document_error(HostErrorCode::INVALID_ARGUMENT, "document is already in use by with_document", key);
    }

    struct Guard {
        HashSet<loia::String> &set;
        const loia::String &key;

        ~Guard() { set.erase(key); }
    } guard{impl_->borrowed, key};

    return fn(*doc);
}

Result<RuntimeOptions> HostApi::runtime_options() const {
    LOIA_TRY_VOID(impl_->check_thread());
    RuntimeOptions result{.audio_sample_rate = impl_->audio_sample_rate};
    for (auto &font : impl_->engine->assets(engrave::AssetKind::FONT)) result.fonts.push_back(loia::move(font.retained_path));
    result.soundfonts = impl_->engine->soundfont_selection();
    return result;
}

void HostApi::drain_soundfonts() { impl_->engine->drain_soundfonts(); }

} // namespace music::api
