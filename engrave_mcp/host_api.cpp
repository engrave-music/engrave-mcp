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

struct ElementIdHash {
    using is_avalanching = void;

    u64 operator()(const engrave::ElementId &id) const noexcept {
        return loia::hash_combine(loia::Hash<u64>{}(id.hi), loia::Hash<u64>{}(id.lo));
    }
};

template <class T, class Pred>
void keep_if(loia::Vec<T> &vec, Pred &&pred) {
    usize dst = 0;
    for (usize i = 0; i < vec.size(); ++i) {
        if (pred(vec[i])) {
            if (dst != i) vec[dst] = loia::move(vec[i]);
            ++dst;
        }
    }
    vec.resize(dst);
}

// A music window's summary stops on the bar boundary before this many bytes; next_measure resumes after it.
constexpr usize read_text_budget = 32768;
constexpr loia::StrView spanner_separator = " \xc2\xb7 ";
constexpr loia::StrView spanner_heading = "Spanners: ";
constexpr loia::StrView volta_heading = "Voltas: ";
// Matches window_print.cpp: line_heading("Spanners:").size() + volta_heading("Voltas:").size() + 1.
constexpr usize tail_heading_overhead = 9 + 7 + 1;

struct PrintedWindowParts {
    loia::StrView body;
    loia::StrView spanners;
    loia::StrView voltas;
};

PrintedWindowParts split_window_text(loia::StrView text) noexcept {
    PrintedWindowParts parts{.body = text};
    auto take_tail = [&](loia::StrView prefix, loia::StrView &slot) {
        const auto nl = parts.body.rfind('\n');
        const auto line = nl ? parts.body.substr(*nl + 1) : parts.body;
        if (!line.starts_with(prefix)) return;
        slot = line.substr(prefix.size());
        parts.body = nl ? parts.body.substr(0, *nl) : loia::StrView{};
    };
    take_tail(volta_heading, parts.voltas);
    take_tail(spanner_heading, parts.spanners);
    return parts;
}

usize owned_tail_bytes(const PrintedWindowParts &parts) noexcept {
    usize bytes = 0;
    if (!parts.spanners.empty()) bytes += spanner_separator.size() + parts.spanners.size();
    if (!parts.voltas.empty()) bytes += spanner_separator.size() + parts.voltas.size();
    return bytes;
}

void append_tail_items(loia::String &acc, loia::StrView items) {
    if (items.empty()) return;
    if (!acc.empty()) acc += spanner_separator;
    acc += items;
}

loia::String finish_window_text(loia::String body, loia::StrView spanners, loia::StrView voltas) {
    if (!spanners.empty()) {
        body += spanner_heading;
        body += spanners;
        body += '\n';
    }
    if (!voltas.empty()) {
        body += volta_heading;
        body += voltas;
    }
    if (body.ends_with('\n')) body.pop_back();
    return body;
}

// Lines crossing a chunk boundary occur in both reads; strip them from subsequent chunks before printing or merging.
void strip_crossing_spans(engrave::MusicWindow &chunk) {
    if (chunk.measures.empty()) return;
    const auto first = chunk.measures.front().measure.index;
    keep_if(chunk.spanners, [&](const engrave::Mark &line) { return line.start.at.measure_index >= first; });
    keep_if(chunk.voltas, [&](const engrave::VoltaMusic &volta) { return volta.start.measure_index >= first; });
}

// Engine reads are capped at 128 bars. A sparse page can span several reads.
void append_music(engrave::MusicWindow &window, engrave::MusicWindow chunk) {
    if (window.measures.empty()) {
        window = loia::move(chunk);
        return;
    }
    window.measures.reserve(window.measures.size() + chunk.measures.size());
    for (auto &bar : chunk.measures) window.measures.push_back(loia::move(bar));
    window.tuplets.reserve(window.tuplets.size() + chunk.tuplets.size());
    for (auto &tuplet : chunk.tuplets) window.tuplets.push_back(loia::move(tuplet));
    window.spanners.reserve(window.spanners.size() + chunk.spanners.size());
    for (auto &line : chunk.spanners) window.spanners.push_back(loia::move(line));
    window.voltas.reserve(window.voltas.size() + chunk.voltas.size());
    for (auto &volta : chunk.voltas) window.voltas.push_back(loia::move(volta));
}

// Restricts an already-read window to bars strictly before `next_measure` without re-reading the document.
void trim_window(engrave::MusicWindow &window, i32 next_measure) {
    while (!window.measures.empty() && window.measures.back().measure.index >= next_measure) {
        window.measures.pop_back();
    }
    if (!window.tuplets.empty()) {
        HashSet<engrave::ElementId, ElementIdHash> used;
        for (const auto &bar : window.measures) {
            for (const auto &voice : bar.voices) {
                for (const auto &event : voice.events) {
                    for (const auto id : event.tuplet_path) used.insert(id);
                }
            }
        }
        keep_if(window.tuplets, [&](const engrave::TupletMusic &tuplet) { return used.contains(tuplet.id); });
    }
    keep_if(window.spanners, [&](const engrave::Mark &line) { return line.start.at.measure_index < next_measure; });
    keep_if(window.voltas, [&](const engrave::VoltaMusic &volta) { return volta.start.measure_index < next_measure; });
}

Result<engrave::MusicWindow> read_window(const engrave::Document &doc, const loia::String &token, engrave::MusicRange range, bool ids,
                                         engrave::WindowText &text) {
    engrave::MusicWindow window;
    loia::Optional<usize> end;
    if (!range.clamp_to_score_end) end = static_cast<usize>(range.first_measure) + range.measure_count;
    range.measure_count = loia::min(range.measure_count, window_max_measures);

    loia::String acc_body;
    loia::String acc_spanners;
    loia::String acc_voltas;
    usize acc_tail = 0;
    bool have_parts = false;

    for (;;) {
        auto chunk = doc.read_music(range);
        // A dense passage can hit the engine row limit before the text budget.
        while (!chunk && chunk.error().code == engrave::ErrorCode::RESOURCE_LIMIT && range.measure_count > 1) {
            range.measure_count /= 2;
            chunk = doc.read_music(range);
        }
        if (!chunk) {
            // When clamping to score end, reaching an exact chunk boundary at EOF avoids reading measure_ids.
            if (!end && !window.measures.empty() && chunk.error().code == engrave::ErrorCode::INVALID_ARGUMENT &&
                chunk.error().reason == engrave::Reason::INDEX_OUT_OF_RANGE && chunk.error().range &&
                chunk.error().range->kind == engrave::IndexRange::Kind::MEASURE) {
                break;
            }
            return document_error(chunk.error(), token);
        }

        const bool at_end = chunk->measures.size() < static_cast<usize>(range.measure_count);
        const bool first_chunk = window.measures.empty();

        if (first_chunk) {
            auto piece = engrave::print_window(*chunk, {.ids = ids, .max_bytes = read_text_budget});
            append_music(window, loia::move(*chunk));
            const auto next = static_cast<usize>(window.measures.back().measure.index) + 1;
            if (at_end || piece.next_measure.has_value() || (end && next >= *end)) {
                text = loia::move(piece);
                return window;
            }
            const auto parts = split_window_text(piece.text.view());
            acc_body.reserve(loia::min<usize>(read_text_budget + 1024, parts.body.size() * 2 + 64));
            acc_body.append(parts.body);
            acc_body.push_back('\n');
            append_tail_items(acc_spanners, parts.spanners);
            append_tail_items(acc_voltas, parts.voltas);
            const usize owned = owned_tail_bytes(parts);
            if (owned > 0) acc_tail = tail_heading_overhead + owned;
            have_parts = true;
            range.first_measure = static_cast<i32>(next);
            if (end) range.measure_count = static_cast<i32>(loia::min<usize>(range.measure_count, *end - next));
            continue;
        }

        const i32 chunk_first = chunk->measures.front().measure.index;
        strip_crossing_spans(*chunk);
        chunk->score.excerpt = loia::nullopt;
        chunk->staves.clear();

        if (acc_body.size() + acc_tail >= read_text_budget) {
            text.text = finish_window_text(loia::move(acc_body), acc_spanners.view(), acc_voltas.view());
            text.next_measure = chunk_first;
            return window;
        }
        const usize rem = read_text_budget - acc_body.size() - acc_tail;
        const bool has_new_spans = !chunk->spanners.empty() || !chunk->voltas.empty();
        const bool exact_budget = !has_new_spans || acc_tail == 0;
        const usize piece_limit = exact_budget ? rem : rem + tail_heading_overhead;

        auto piece = engrave::print_window(*chunk, {.ids = ids, .max_bytes = piece_limit});
        const auto parts = split_window_text(piece.text.view());
        const usize piece_owned = owned_tail_bytes(parts);
        const usize delta_tail = piece_owned > 0 ? ((acc_tail == 0 ? tail_heading_overhead : 0) + piece_owned) : 0;

        if (!exact_budget && (piece.next_measure.has_value() || parts.body.size() + 1 + delta_tail > rem)) {
            append_music(window, loia::move(*chunk));
            text = engrave::print_window(window, {.ids = ids, .max_bytes = read_text_budget});
            return window;
        }

        const bool only_first_bar_printed = chunk->measures.size() == 1 || (piece.next_measure && *piece.next_measure == chunk_first + 1);
        if (only_first_bar_printed && parts.body.size() + 1 + delta_tail > rem) {
            text.text = finish_window_text(loia::move(acc_body), acc_spanners.view(), acc_voltas.view());
            text.next_measure = chunk_first;
            return window;
        }

        acc_body.append(parts.body);
        acc_body.push_back('\n');
        append_tail_items(acc_spanners, parts.spanners);
        append_tail_items(acc_voltas, parts.voltas);
        acc_tail += delta_tail;
        append_music(window, loia::move(*chunk));

        if (at_end || piece.next_measure.has_value()) {
            text.text = finish_window_text(loia::move(acc_body), acc_spanners.view(), acc_voltas.view());
            text.next_measure = piece.next_measure;
            return window;
        }
        const auto next = static_cast<usize>(window.measures.back().measure.index) + 1;
        if (end && next >= *end) break;
        range.first_measure = static_cast<i32>(next);
        if (end) range.measure_count = static_cast<i32>(loia::min<usize>(range.measure_count, *end - next));
    }

    if (have_parts) {
        text.text = finish_window_text(loia::move(acc_body), acc_spanners.view(), acc_voltas.view());
    }
    return window;
}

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

Result<Json> describe(engrave::Engine &engine, args_wire::RuntimeScope scope, loia::StrView type, loia::StrView query) {
    using args_wire::RuntimeScope;
    if (scope == RuntimeScope::TYPES) {
        return json_obj(
            {{"scope", "types"}, {"types", encoded_array(engine.describe(), [&](const auto &t) { return matches(t.type, query); })}});
    }
    if (scope == RuntimeScope::STYLES) {
        return json_obj({{"scope", "styles"},
                         {"styles", encoded_array(engine.describe_styles(), [&](const auto &s) { return matches(s.name, query); })}});
    }
    LOIA_TRY_LET(auto info, unwrap_engine(engine.describe(type)));
    return json_obj({{"scope", "type"}, {"type", encode(info)}});
}

template <class Fn>
Result<Json> run_checkpoint_op(loia::StrView name, engrave::Document &doc, const loia::String &token, Fn &&fn) {
    LOIA_TRY_VOID(unwrap_doc(fn(doc, name), token));
    return json_obj({{"ok", true}, {"revision", revision_json(doc.revision())}});
}

// Each operation as its tool publishes it: the object schema, with the $defs it refers to, and an example.
Result<Json> operation_catalogue(loia::StrView requested, loia::StrView query) {
    loia::JsonArray entries;
    bool known = requested.empty();
    for (const OpSpec &spec : edit_op_specs) {
        if (!requested.empty() && requested != spec.name) continue;
        known = true;
        const bool relevant = matches(spec.name, query) || (spec.doc && matches(spec.doc, query)) ||
                              loia::any_of(spec.fields.begin(), spec.fields.end(), [&](const auto &f) { return matches(f.name, query); });
        if (!relevant) continue;
        Json example = spec.example();
        json_set(example, "op", spec.name);
        entries.push_back(
            json_obj({{"op", spec.name}, {"tool", "score_edit"}, {"schema", op_schema(spec)}, {"example", loia::move(example)}}));
    }
    if (!known) return loia::Unexpected(invalid_error("op: unknown operation; expected a score_edit operation"));
    return Json(loia::move(entries));
}

Result<Json> build_runtime_info(engrave::Engine &engine, ExportLimits limits, const args_wire::RuntimeInfoArgs &args) {
    using args_wire::RuntimeScope;
    Json catalog = make_object();
    const auto query = args.query ? ascii_lower(*args.query) : loia::String{};
    if (args.scope == RuntimeScope::TEMPLATES) {
        json_set(catalog, "templates", encoded_array(engine.templates(), [&](const auto &t) {
                     return matches(t.id, query) || matches(t.title, query) || matches(t.category, query);
                 }));
    }
    if (args.scope == RuntimeScope::TYPE || args.scope == RuntimeScope::TYPES || args.scope == RuntimeScope::STYLES) {
        LOIA_TRY_LET(auto description,
                     describe(engine, *args.scope, args.type.has_value() ? args.type.value().view() : loia::StrView{}, query));
        catalog = loia::move(description);
    }
    if (args.scope == RuntimeScope::OPS) {
        LOIA_TRY_LET(auto ops, operation_catalogue(args.op ? args.op->view() : loia::StrView{}, query));
        json_set(catalog, "ops", loia::move(ops));
    }
    if (args.scope == RuntimeScope::INSTRUMENTS) {
        const auto engine_instruments = engine.instruments();
        loia::JsonArray instruments;
        for (const auto &i : engine_instruments) {
            if (!matches(i.id, query) && !matches(i.name, query) && !matches(i.group_id, query)) continue;
            loia::JsonArray drums;
            drums.reserve(i.drums.size());
            for (const auto &d : i.drums) {
                drums.push_back(json_obj({{"key", d.key}, {"name", d.name}, {"line", d.line}, {"voice", d.default_voice + 1}}));
            }
            instruments.push_back(
                json_obj({{"id", i.id},
                          {"name", i.name},
                          {"group_id", i.group_id},
                          {"staff_count", i.staff_count},
                          {"uses_drumset", i.uses_drumset},
                          {"transpose", json_obj({{"diatonic", i.transpose.diatonic}, {"chromatic", i.transpose.chromatic}})},
                          {"drums", Json(loia::move(drums))}}));
        }
        json_set(catalog, "instruments", Json(loia::move(instruments)));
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
    Json result = json_obj({{"ok", true},
                            {"tool_revision", "5"},
                            {"capabilities", encode(caps)},
                            {"assets", Json(loia::move(assets))},
                            {"limits", json_obj({{"input_bytes", engrave::max_input_bytes},
                                                 {"uncompressed_file_bytes", engrave::max_uncompressed_file_bytes},
                                                 {"base64_chars", base64_max_chars},
                                                 {"batch_ops", batch_max_ops},
                                                 {"query_results", engrave::max_query_results},
                                                 {"output_bytes", limits.output_bytes},
                                                 {"deadline_ms", limits.deadline.as_ms()},
                                                 {"cancellation", "cooperative"},
                                                 {"transport_request_bytes", transport_request_limit}})}});
    json_merge(result, loia::move(catalog));
    return result;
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
                             {"outline", encode(outline)},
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
            for (const auto &t : types) {
                for (const auto &p : t.props) built.properties.emplace(p.name, p.kind);
            }
            for (const auto &s : styles) built.styles.emplace(s.name, s.kind);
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
            auto doc = get(args.document, opt_revision(args.expected_revision));
            if (!doc) return loia::Unexpected(loia::move(doc.error()));
            return fn(args, **doc);
        });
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
        case HandlerId::CLOSE: return close(arguments);
        case HandlerId::OUTLINE: return outline(arguments);
        case HandlerId::QUERY: return query(arguments);
        case HandlerId::READ_MUSIC: return read_music(arguments);
        case HandlerId::EDIT: return edit(arguments, cancelled);
        case HandlerId::RUNTIME_INFO: return runtime_info(arguments);
        case HandlerId::CHECKPOINT: return checkpoint(arguments, cancelled);
        case HandlerId::RESTORE_CHECKPOINT: return restore_checkpoint(arguments);
        case HandlerId::DROP_CHECKPOINT: return drop_checkpoint(arguments);
        case HandlerId::LAYOUT: return layout(arguments);
        case HandlerId::CONFIGURE: return configure(arguments);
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
            for (auto &part : *args.parts) o.parts.push_back(loia::move(part.value));
        }
        o.key = args.key;
        o.meter = args.meter;
        o.tempo = args.tempo;
        o.measures = args.measures;
        LOIA_TRY_LET(auto doc, unwrap_engine(impl_->engine->create_document(o)));
        return impl_->publish(loia::move(doc));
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

Json HostApi::outline(const Json &j) {
    return impl_->with_doc(j, detail::decode_score_outline, [&](args_wire::ScoreOutlineArgs &args, engrave::Document &doc) -> Result<Json> {
        const auto score = opt_score(args.excerpt);
        LOIA_TRY_LET(auto pages, unwrap_doc(doc.page_count(score), args.document));
        LOIA_TRY_LET(auto result, unwrap_doc(doc.outline(score), args.document));
        result.pages = pages;
        return json_obj({{"ok", true}, {"revision", revision_json(doc.revision())}, {"outline", encode(result)}});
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

engrave::Query make_query(loia::Optional<detail::QueryFilterWire> &filter, const loia::Optional<engrave::ElementId> &excerpt) {
    auto q = filter ? detail::query_from_wire(loia::move(*filter)) : engrave::Query{};
    if (excerpt) q.score.excerpt = *excerpt;
    return q;
}
} // namespace

Json HostApi::query(const Json &j) {
    return impl_->with_doc(
        j, detail::decode_score_query, [&](args_wire::ScoreQueryArgs &args, const engrave::Document &doc) -> Result<Json> {
            Json result = json_obj({{"ok", true}, {"mode", json_enum_name(args.mode)}, {"revision", revision_json(doc.revision())}});
            switch (args.mode) {
                case args_wire::QueryMode::ELEMENTS: {
                    const auto q = make_query(args.query, args.excerpt);
                    LOIA_TRY_LET(auto out, unwrap_doc(doc.query(q), args.document));
                    json_merge(result, encode(out));
                    break;
                }
                case args_wire::QueryMode::PROPERTIES: {
                    const engrave::Ref target = loia::move(args.target).value().ref;
                    loia::Vec<loia::String> props;
                    if (args.props.has_value()) {
                        props.reserve(args.props.value().size());
                        for (auto &p : args.props.value()) props.push_back(loia::move(p.value));
                    }
                    LOIA_TRY_LET(auto out, unwrap_doc(doc.get(target, props), args.document));
                    json_set(result, "properties", encoded_array(out));
                    break;
                }
                case args_wire::QueryMode::DESCRIBE: {
                    LOIA_TRY_LET(auto info, unwrap_engine(impl_->engine->describe(*args.type)));
                    json_set(result, "type", encode(info));
                    break;
                }
                case args_wire::QueryMode::AUDIO_MIX: {
                    const auto score = opt_score(args.excerpt);
                    LOIA_TRY_LET(auto tracks, unwrap_doc(doc.audio_tracks(score), args.document));
                    LOIA_TRY_LET(auto mix, unwrap_doc(doc.audio_mix(score), args.document));
                    json_set(result, "audio_mix", encode(mix, tracks));
                    json_set(result, "audio_tracks", encode(loia::move(tracks)));
                    break;
                }
                case args_wire::QueryMode::LINT: {
                    LOIA_TRY_LET(auto report, unwrap_doc(doc.lint({.geometry = false, .score = opt_score(args.excerpt)}), args.document));
                    add_lint(result, report);
                    break;
                }
            }
            return result;
        });
}

Json HostApi::layout(const Json &j) {
    return impl_->with_doc(j, detail::decode_score_layout, [&](args_wire::ScoreLayoutArgs &args, engrave::Document &doc) -> Result<Json> {
        Json result = json_obj({{"ok", true}, {"mode", json_enum_name(args.mode)}, {"revision", revision_json(doc.revision())}});
        switch (args.mode) {
            case args_wire::LayoutMode::PAGES: {
                LOIA_TRY_LET(auto layout, unwrap_doc(doc.layout(opt_score(args.excerpt)), args.document));
                Json pages = make_array();
                int page_number = 0, system_number = 0;
                for (const auto &page : layout) {
                    Json systems = make_array();
                    for (const auto &range : page.systems) {
                        json_push(systems, json_obj({{"system", ++system_number},
                                                     {"first_measure", range.first_measure + 1},
                                                     {"last_measure", range.last_measure + 1},
                                                     {"measure_count", range.last_measure - range.first_measure + 1}}));
                    }
                    json_push(pages, json_obj({{"page", ++page_number}, {"systems", loia::move(systems)}}));
                }
                json_set(result, "pages", loia::move(pages));
                json_set(result, "page_count", page_number);
                json_set(result, "system_count", system_number);
                break;
            }
            case args_wire::LayoutMode::BOXES: {
                auto q = make_query(args.query, args.excerpt);
                q.layout_boxes = true;
                LOIA_TRY_LET(auto out, unwrap_doc(doc.query(q), args.document));
                json_merge(result, encode(out));
                break;
            }
            case args_wire::LayoutMode::LINT: {
                LOIA_TRY_LET(auto report, unwrap_doc(doc.lint({.geometry = true, .score = opt_score(args.excerpt)}), args.document));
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

Json HostApi::read_music(const Json &j) {
    return impl_->with_doc(
        j, detail::decode_score_read_music, [&](args_wire::ScoreReadMusicArgs &args, engrave::Document &doc) -> Result<Json> {
            using args_wire::ReadFormat;
            engrave::MusicRange range;
            range.score = opt_score(args.excerpt);
            const auto format = args.format.value_or(ReadFormat::TEXT);
            const bool ids = args.include_ids.value_or(false);
            range.first_measure = args.measure.value_or(1) - 1;
            range.measure_count = args.count.value_or(window_max_measures);
            range.clamp_to_score_end = !args.count;
            if (args.staves) {
                for (const auto &s : *args.staves) range.staves.push_back(s.value - 1);
            }
            if (args.voices) {
                for (const auto &v : *args.voices) range.voices.push_back(v.value - 1);
            }
            engrave::WindowText text;
            LOIA_TRY_LET(auto window, read_window(doc, args.document, range, ids, text));
            if (text.next_measure && format != ReadFormat::TEXT) {
                trim_window(window, *text.next_measure);
            }
            Json out = json_obj({{"ok", true},
                                 {"revision", revision_json(window.revision)},
                                 {"score", window.score.excerpt ? "excerpt" : "master"},
                                 {"excerpt", window.score.excerpt ? Json(engrave::to_string(*window.score.excerpt)) : Json(nullptr)}});
            if (format != ReadFormat::EVENTS) {
                json_set(out, "summary", valid_utf8(text.text) ? loia::move(text.text) : replace_invalid_utf8(text.text));
            }
            if (format != ReadFormat::TEXT) json_merge(out, music_events(window, ids));
            if (format == ReadFormat::EVENTS) {
                json_set(out, "summary",
                         loia::format("bars {}-{} ({} {}, {} {})", range.first_measure + 1, window.measures.back().measure.index + 1,
                                      window.staves.size(), window.staves.size() == 1 ? "staff" : "staves", window.measures.size(),
                                      window.measures.size() == 1 ? "measure" : "measures"));
            }
            if (text.next_measure) json_set(out, "next_measure", static_cast<i64>(*text.next_measure) + 1);
            return out;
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
        return result;
    });
}

Json HostApi::checkpoint(const Json &j, const loia::Atomic<bool> *cancelled) {
    return impl_->with_doc(j, detail::decode_checkpoint, [&](args_wire::CheckpointArgs &args, engrave::Document &doc) -> Result<Json> {
        const CancelPoll cancel{cancelled};
        return run_checkpoint_op(args.name, doc, args.document,
                                 [&](engrave::Document &d, loia::StrView name) { return d.checkpoint(name, cancel.fn()); });
    });
}

Json HostApi::restore_checkpoint(const Json &j) {
    return impl_->with_doc(j, detail::decode_checkpoint, [&](args_wire::CheckpointArgs &args, engrave::Document &doc) -> Result<Json> {
        return run_checkpoint_op(args.name, doc, args.document,
                                 [](engrave::Document &d, loia::StrView name) { return d.restore_checkpoint(name); });
    });
}

Json HostApi::drop_checkpoint(const Json &j) {
    return impl_->with_doc(j, detail::decode_checkpoint, [&](args_wire::CheckpointArgs &args, engrave::Document &doc) -> Result<Json> {
        return run_checkpoint_op(args.name, doc, args.document,
                                 [](engrave::Document &d, loia::StrView name) { return d.drop_checkpoint(name); });
    });
}

Json HostApi::runtime_info(const Json &j) {
    return impl_->run(j, detail::decode_runtime_info, [&](args_wire::RuntimeInfoArgs &args) -> Result<Json> {
        return build_runtime_info(*impl_->engine, impl_->limits, args);
    });
}

Json HostApi::configure(const Json &j) {
    return impl_->run(j, detail::decode_runtime_configure, [&](args_wire::RuntimeConfigureArgs &args) -> Result<Json> {
        auto &engine = *impl_->engine;
        engrave::AssetConfig config;
        if (args.add_font) {
            LOIA_TRY_VOID(check_utf8_path(args.add_font->value));
            config.add_fonts.push_back(loia::move(args.add_font->value));
        }
        if (args.soundfonts) {
            config.soundfonts.emplace();
            for (auto &item : *args.soundfonts) {
                if (auto *name = loia::get_if<loia::String>(&item)) {
                    LOIA_TRY_VOID(check_utf8_path(*name));
                    config.soundfonts->emplace_back(loia::move(*name));
                } else {
                    config.soundfonts->emplace_back(engrave::AssetId{loia::get<u64>(item)});
                }
            }
        }
        LOIA_TRY_VOID(unwrap_engine(engine.configure_assets(config)));
        return build_runtime_info(engine, impl_->limits, args_wire::RuntimeInfoArgs{});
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
