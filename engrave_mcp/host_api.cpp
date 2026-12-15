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

struct AssetFile {
    loia::String directory, file;

    ~AssetFile() {
        if (!file.empty()) {
            loia::ignore = loia::fs::set_read_only(file, false);
            loia::ignore = loia::fs::remove(file);
        }
        if (!directory.empty()) {
            loia::ignore = loia::fs::remove(directory); // Only the private file and its directory, never a recursive deletion.
        }
    }
};

Result<void> check_asset_file(loia::StrView source) {
    if (!loia::fs::is_regular_file(source)) {
        return loia::Unexpected(host_error(HostErrorCode::NOT_FOUND, "runtime asset is not a file: " + detail::path_text(source)));
    }
    return {};
}

Result<loia::Box<AssetFile>> copy_asset(loia::StrView source) {
    LOIA_TRY_VOID(check_asset_file(source));
    auto result = loia::make_box<AssetFile>();
    const auto temp = loia::fs::temp_directory_path();
    if (!temp) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot locate runtime asset directory: " + temp.error().message));
    for (i32 attempt = 0; attempt < unique_name_attempts; ++attempt) {
        auto dir = unique_child_name(*temp, "engrave-mcp-asset-");
        if (!dir) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot allocate runtime asset directory: " + dir.error().message));
        result->directory = loia::move(*dir);
        const auto created = loia::fs::create_directory(result->directory);
        if (created.is_ok() && *created) break;
        if (created.is_err() && created.error().code != loia::IoErrorCode::AlreadyExists) {
            return loia::Unexpected(host_error(HostErrorCode::IO, "cannot create runtime asset directory: " + created.error().message));
        }
        result->directory.clear();
    }
    if (result->directory.empty()) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot allocate runtime asset directory"));
    result->file = loia::path::join(result->directory, loia::path::filename(source));
    if (const auto copied = loia::fs::copy_file(source, result->file, false); !copied) {
        return loia::Unexpected(host_error(HostErrorCode::IO, "cannot copy runtime asset: " + copied.error().message));
    }
    if (const auto protected_ok = loia::fs::set_read_only(result->file, true); !protected_ok) {
        return loia::Unexpected(host_error(HostErrorCode::IO, "cannot protect runtime asset copy: " + protected_ok.error().message));
    }
    return result;
}

Result<bool> same_asset(loia::StrView a, loia::StrView b) {
    auto a_size = loia::fs::file_size(a);
    if (!a_size) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot read retained font: " + a_size.error().message));
    auto b_size = loia::fs::file_size(b);
    if (!b_size) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot read retained font: " + b_size.error().message));
    if (*a_size != *b_size) return false;
    auto left = loia::fs::File::open(a, loia::fs::OpenMode::Read);
    auto right = loia::fs::File::open(b, loia::fs::OpenMode::Read);
    if (!left || !right) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot open retained font"));
    loia::Array<u8, 65536> x{}, y{};
    for (;;) {
        auto xn = left->read_full(x);
        auto yn = right->read_full(y);
        if (!xn || !yn) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot compare retained fonts"));
        if (*xn != *yn || !loia::equal(x.begin(), x.begin() + *xn, y.begin(), y.begin() + *yn)) return false;
        if (*xn == 0) break;
    }
    return true;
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

const char *default_op_field_doc(OpFieldKind kind) {
    switch (kind) {
        case OpFieldKind::EDIT_REF:
            return "EID, selector {measure, offset?, staff?, voice?, note?|pitch?, type?, index?}, segment address or {from_op,item}. A "
                   "selector is 1-based and names what is at that onset when the operation runs: the chord or rest, one of its notes by "
                   "note number (lowest first) or pitch (MIDI or spelled), or the index-th attached element of a type (lyric, "
                   "articulation, dynamic, slur, barline, ... or an engine type name)";
        case OpFieldKind::NOTE_REF:
            return "note EID, {measure, offset?, staff?, voice?, note?|pitch?} (1-based, resolved when the operation runs; note counts "
                   "the chord's notes from the lowest, pitch is MIDI or spelled, and a single-note chord needs neither), segment "
                   "address or {from_op,item}";
        case OpFieldKind::CHORD_REF:
            return "chord or rest EID, {measure, offset?, staff?, voice?} (1-based, resolved when the operation runs), segment address "
                   "or {from_op,item}";
        case OpFieldKind::PART_REF:
            return "1-based part number, part EID or {from_op,item}; a number names the part when the operation runs";
        case OpFieldKind::MEASURE_REF:
            return "1-based bar number, measure EID or {from_op,item}; a number names the bar when the operation runs";
        case OpFieldKind::STAFF_REF:
            return "1-based staff number, staff EID or {from_op,item}; a number names the staff when the operation runs";
        case OpFieldKind::ANCHOR:
        case OpFieldKind::ANCHOR_OR_MEASURE:
            return "{measure, offset?, staff?, voice?} (1-based, resolved when the operation runs), EID, segment address or "
                   "{from_op,item}";
        case OpFieldKind::AT_POS:
        case OpFieldKind::ENTRY_AT_POS:
            return "{measure, offset?, staff?, voice?} (1-based, resolved when the operation runs) or segment address";
        case OpFieldKind::SCORE_EXCERPT:
            return "excerpt EID; omit to use the score_edit excerpt or the master, and it must match a score_edit excerpt";
        case OpFieldKind::FRACTION:
        case OpFieldKind::TIME_SIG: return "exact whole-note fraction string";
        case OpFieldKind::TEXT: return "string";
        case OpFieldKind::XML_LONG_TEXT: return "XML-compatible string";
        case OpFieldKind::LAYOUT_KIND: return "line | page | section | nobreak";
        case OpFieldKind::MEASURE_KIND: return "Measure | VBox | HBox | TBox | FBox";
        case OpFieldKind::GRACE_KIND: return "acciac | appog | grace4 | grace16 | grace32 | after8 | after16 | after32";
        case OpFieldKind::BOOL: return "boolean";
        case OpFieldKind::KEY_INT: return "integer, -7 through 7";
        case OpFieldKind::PITCH: return "MIDI integer, 0 through 127, or spelled pitch such as Eb4 (up to three # or b)";
        case OpFieldKind::PITCH_MODE: return "concert | written; how a spelled pitch is read on a transposing staff. Defaults to concert";
        case OpFieldKind::TPC_INT: return "tonal pitch class integer, -8 through 40";
        case OpFieldKind::INT_1_1024: return "integer, 1 through 1024";
        case OpFieldKind::INT_2_1024: return "integer, 2 through 1024";
        case OpFieldKind::VERSE: return "verse number, 1 through 64";
        case OpFieldKind::DOTS: return "integer, 0 through 2";
        case OpFieldKind::POSITIVE_REAL: return "positive number";
        case OpFieldKind::PITCH_LIST: return "array of spelled pitch such as Eb4, or {pitch, tpc?} with a MIDI pitch";
        case OpFieldKind::DRUM_KEY_LIST: return "array of MIDI integer, 0 through 127, or drum key such as d36";
        case OpFieldKind::PART_REF_LIST: return "array of 1-based part number, part EID or {from_op,item}";
        case OpFieldKind::INT_1_1024_LIST: return "array of integer, 1 through 1024";
        case OpFieldKind::PROP_VALUE:
        case OpFieldKind::STYLE_VALUE: return "native value of the named property or style";
        case OpFieldKind::NAMED_PROPS: return "array of {name, value}";
    }
    loia::unreachable();
}

loia::StrView op_field_doc(const OpFieldSpec &field) { return field.doc_override ? field.doc_override : default_op_field_doc(field.kind); }

Result<Json> operation_catalogue(loia::StrView requested, loia::StrView query) {
    loia::JsonArray entries;
    bool known = requested.empty();
    for (const OpSpec &spec : op_specs()) {
        if (!requested.empty() && requested != spec.name) continue;
        known = true;
        const auto matches_field = [&](const OpFieldSpec &field) {
            return matches(field.name, query) || matches(op_field_doc(field), query);
        };
        const bool relevant = matches(spec.name, query) || (spec.doc && matches(spec.doc, query)) ||
                              loia::any_of(spec.fields.begin(), spec.fields.end(), matches_field);
        if (!relevant) continue;
        loia::JsonObject fields = loia::JsonObject::sorted();
        loia::JsonArray required;
        for (const OpFieldSpec &field : spec.fields) {
            fields.set(field.name, op_field_doc(field));
            if (field.required) required.emplace_back(field.name);
        }
        Json example = spec.example();
        json_set(example, "op", spec.name);
        Json entry = json_obj({{"op", spec.name},
                               {"fields", Json(loia::move(fields))},
                               {"required", Json(loia::move(required))},
                               {"example", loia::move(example)}});
        if (spec.doc) json_set(entry, "doc", spec.doc);
        entries.push_back(loia::move(entry));
    }
    if (!known) return loia::Unexpected(invalid_error("op: unknown operation; expected a registered edit operation"));
    return Json(loia::move(entries));
}

// The host retains private copies of text fonts only.
using AssetFiles = loia::Vec<loia::Box<AssetFile>>;

loia::Vec<loia::String> asset_paths(const AssetFiles &assets) {
    loia::Vec<loia::String> paths;
    paths.reserve(assets.size());
    for (const auto &asset : assets) paths.push_back(asset->file);
    return paths;
}

Result<Json> build_runtime_info(engrave::Engine &engine, const AssetFiles &text_fonts, ExportLimits limits,
                                const args_wire::RuntimeInfoArgs &args) {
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
                     describe(engine, args.scope, args.type.has_value() ? args.type.value().view() : loia::StrView{}, query));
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
    caps.soundfonts.clear();
    for (auto &font : engine.soundfont_selection()) caps.soundfonts.push_back(loia::move(font.retained_path));
    loia::JsonArray fonts;
    fonts.reserve(text_fonts.size());
    for (const auto &font : text_fonts) fonts.emplace_back(detail::path_text(font->file));
    Json result = json_obj({{"ok", true},
                            {"tool_revision", "4"},
                            {"capabilities", encode(caps)},
                            {"fonts", Json(loia::move(fonts))},
                            {"limits", json_obj({{"input_bytes", engrave::max_input_bytes},
                                                 {"uncompressed_file_bytes", engrave::max_uncompressed_file_bytes},
                                                 {"base64_chars", base64_max_chars},
                                                 {"batch_ops", batch_max_ops},
                                                 {"query_results", engrave::max_query_results},
                                                 {"output_bytes", limits.output_bytes},
                                                 {"deadline_ms", limits.deadline.as_ms()},
                                                 {"cancellation", "cooperative"},
                                                 {"transport_request_bytes", transport_request_limit}})}});
    json_merge(result, catalog);
    return result;
}
} // namespace

struct HostApi::Impl {
    Impl(loia::String session_nonce, int sample_rate, ExportLimits lim, AssetFiles text_fonts, loia::Box<engrave::Engine> eng) noexcept
        : session(loia::move(session_nonce)), audio_sample_rate(sample_rate), limits(lim), fonts(loia::move(text_fonts)),
          engine(loia::move(eng)) {}

    loia::ThreadId owner = loia::this_thread::id();
    loia::String session;
    u64 next = 1;
    int audio_sample_rate;
    ExportLimits limits;
    loia::Optional<ValueCatalogue> catalogue;
    AssetFiles fonts;
    loia::Vec<loia::String> default_soundfonts;
    loia::Box<engrave::Engine> engine; // destroyed after documents, before fonts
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
    AssetFiles fonts;
    for (const auto &f : options.fonts) {
        LOIA_TRY_LET(auto copied, copy_asset(f));
        fonts.push_back(loia::move(copied));
    }
    for (const auto &f : options.soundfonts) LOIA_TRY_VOID(check_asset_file(f));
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
    resolved_options.fonts = asset_paths(fonts);
    resolved_options.manage_soundfonts = true;
    resolved_options.retain_startup_soundfonts = true;
    LOIA_TRY_LET(auto engine, unwrap_engine(engrave::Engine::create(resolved_options)));
    auto impl =
        loia::make_box<Impl>(loia::move(session_nonce), resolved_options.audio_sample_rate, limits, loia::move(fonts), loia::move(engine));
    for (auto &font : impl->engine->soundfont_selection()) impl->default_soundfonts.push_back(loia::move(font.retained_path));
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
        case HandlerId::WRITE_PHRASE: return write_phrase(arguments, cancelled);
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
        options.strict_ids = args.strict_ids;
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
        o.title = loia::move(args.title);
        o.subtitle = loia::move(args.subtitle);
        o.composer = loia::move(args.composer);
        o.lyricist = loia::move(args.lyricist);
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

Json HostApi::query(const Json &j) {
    return impl_->with_doc(j, detail::decode_score_query, [&](args_wire::ScoreQueryArgs &args, engrave::Document &doc) -> Result<Json> {
        Json result = json_obj({{"ok", true}, {"mode", json_enum_name(args.mode)}, {"revision", revision_json(doc.revision())}});
        switch (args.mode) {
            case args_wire::QueryMode::ELEMENTS: {
                engrave::Query q = args.query.has_value() ? detail::query_from_wire(loia::move(args.query).value()) : engrave::Query{};
                if (args.excerpt.has_value()) q.score.excerpt = args.excerpt.value();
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
            case args_wire::QueryMode::PAGE_COUNT: {
                LOIA_TRY_LET(auto out, unwrap_doc(doc.page_count(opt_score(args.excerpt)), args.document));
                json_set(result, "pages", out);
                break;
            }
            case args_wire::QueryMode::LAYOUT: {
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
            case args_wire::QueryMode::AUDIO_TRACKS: {
                LOIA_TRY_LET(auto out, unwrap_doc(doc.audio_tracks(opt_score(args.excerpt)), args.document));
                json_set(result, "audio_tracks", encode(loia::move(out)));
                break;
            }
        }
        return result;
    });
}

Json HostApi::read_music(const Json &j) {
    return impl_->with_doc(
        j, detail::decode_score_read_music, [&](args_wire::ScoreReadMusicArgs &args, engrave::Document &doc) -> Result<Json> {
            engrave::MusicRange range;
            range.score = opt_score(args.excerpt);
            range.first_measure = args.measure - 1;
            // The engine checks the window against the score, so a narrow read never builds a whole-score
            // outline. Only the default count may stop short at the last bar; an explicit count past it is
            // refused.
            range.measure_count = args.count.has_value() ? args.count.value() : args_wire::ScoreReadMusicArgs::default_count;
            range.clamp_to_score_end = !args.count.has_value();
            range.staves.reserve(args.staves.size());
            for (const auto &s : args.staves) range.staves.push_back(s.value - 1);
            range.voices.reserve(args.voices.size());
            for (const auto &v : args.voices) range.voices.push_back(v.value - 1);
            LOIA_TRY_LET(auto window, unwrap_doc(doc.read_music(range), args.document));
            return music_result(window, args.include_ids);
        });
}

Json HostApi::write_phrase(const Json &j, const loia::Atomic<bool> *cancelled) {
    return impl_->with_doc(
        j, detail::decode_score_write_phrase, [&](args_wire::ScoreWritePhraseArgs &args, engrave::Document &doc) -> Result<Json> {
            if (cancelled && cancelled->load(loia::MemoryOrder::Acquire)) {
                return document_error(HostErrorCode::CANCELLED, "phrase write cancelled before execution", args.document);
            }
            const auto score = opt_score(args.excerpt);
            const auto markings = args.markings ? args.markings->elements : loia::Span<const Json>{};
            const ValueCatalogue empty_catalogue;
            const ValueCatalogue *catalogue = &empty_catalogue;
            if (!markings.empty()) {
                LOIA_TRY_LET(catalogue, impl_->value_catalogue());
            }
            LOIA_TRY_LET(auto phrase, decode_phrase(args.lanes.elements, score));
            LOIA_TRY_LET(auto marks, decode_phrase_markings(markings, *catalogue));
            LOIA_TRY_LET(auto ids, unwrap_doc(doc.measure_ids(score), args.document));
            LOIA_TRY(resolve_phrase_measures(phrase, ids));
            // One batch: the phrase, then each marking as the operation it lowers to.
            engrave::Batch batch{.scope = score};
            batch.ops.reserve(marks.size() + 1);
            batch.ops.emplace_back(engrave::WritePhrase{loia::move(phrase)});
            for (auto &mark : marks) batch.ops.push_back(loia::move(mark));
            const CancelPoll cancel{cancelled};
            auto edited = doc.edit(batch, {opt_revision(args.expected_revision), engrave::EditMode::Atomic, cancel.fn()});
            if (!edited || edited->rejection) {
                const auto &refused = edited ? edited->rejection->error : edited.error();
                auto error = api_error(refused);
                if (refused.op_index && *refused.op_index > 0) {
                    error.message = loia::format("markings[{}]: {}", *refused.op_index - 1, error.message);
                }
                error.document = args.document;
                error.op_index.reset();
                return loia::Unexpected(loia::move(error));
            }
            return json_obj(
                {{"ok", true}, {"revision", revision_json(edited->revision)}, {"diagnostics", encoded_array(edited->diagnostics)}});
        });
}

Json HostApi::edit(const Json &j, const loia::Atomic<bool> *cancelled) {
    return impl_->with_doc(j, detail::decode_score_edit, [&](args_wire::ScoreEditArgs &args, engrave::Document &doc) -> Result<Json> {
        if (cancelled && cancelled->load(loia::MemoryOrder::Acquire)) {
            return document_error(HostErrorCode::CANCELLED, "batch cancelled before edit", args.document);
        }
        LOIA_TRY_LET(const auto *catalogue, impl_->value_catalogue());
        auto batch = decode_batch(args.ops.elements, *catalogue);
        if (!batch) {
            auto err = loia::move(batch.error());
            err.applied = 0;
            return loia::Unexpected(loia::move(err));
        }
        if (args.excerpt.has_value()) batch->scope = engrave::ScoreSel{args.excerpt.value()};
        const auto mode = args.atomic ? engrave::EditMode::Atomic : engrave::EditMode::Prefix;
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
            e.created = loia::move(out->created);
            e.removed = loia::move(out->removed);
            e.replaced = loia::move(out->replaced);
            e.diagnostics = loia::move(out->diagnostics);
            return loia::Unexpected(loia::move(e));
        }
        auto result = encode(*out, args.detail);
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
        return build_runtime_info(*impl_->engine, impl_->fonts, impl_->limits, args);
    });
}

Json HostApi::configure(const Json &j) {
    return impl_->run(j, detail::decode_runtime_configure, [&](args_wire::RuntimeConfigureArgs &args) -> Result<Json> {
        auto &engine = *impl_->engine;
        loia::Optional<loia::Box<AssetFile>> new_font;
        if (args.add_font.has_value()) {
            const loia::StrView font_path = args.add_font.value().value.view();
            LOIA_TRY_VOID(check_utf8_path(font_path));
            LOIA_TRY_LET(auto font, copy_asset(font_path));
            bool exists = false;
            for (const auto &existing : impl_->fonts) {
                LOIA_TRY_LET(const auto same, same_asset(existing->file, font->file));
                if (same) {
                    exists = true;
                    break;
                }
            }
            if (!exists) new_font = loia::move(font);
        }
        if (args.soundfonts) {
            loia::Vec<loia::String> files;
            files.reserve(args.soundfonts->size());
            for (auto &item : *args.soundfonts) {
                if (item.value == "default") {
                    if (impl_->default_soundfonts.empty()) {
                        return loia::Unexpected(
                            host_error(HostErrorCode::INVALID_ARGUMENT, "no default SoundFont was configured at startup"));
                    }
                    for (const auto &retained : impl_->default_soundfonts) files.push_back(retained);
                    continue;
                }
                LOIA_TRY_VOID(check_utf8_path(item.value));
                LOIA_TRY_VOID(check_asset_file(item.value));
                files.push_back(loia::move(item.value));
            }
            LOIA_TRY_VOID(
                unwrap_engine(new_font ? engine.set_soundfonts_and_add_font(files, (*new_font)->file) : engine.set_soundfonts(files)));
        } else if (new_font) {
            LOIA_TRY_VOID(unwrap_engine(engine.add_font((*new_font)->file)));
        }
        if (new_font) impl_->fonts.push_back(loia::move(*new_font));
        return build_runtime_info(engine, impl_->fonts, impl_->limits, args_wire::RuntimeInfoArgs{});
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
    result.fonts = asset_paths(impl_->fonts);
    result.soundfonts = impl_->engine->soundfont_selection();
    return result;
}

void HostApi::drain_soundfonts() { impl_->engine->drain_soundfonts(); }

} // namespace music::api
