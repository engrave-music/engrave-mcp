#include "host_api.h"

#include <exception>
#include <stdexcept>

#include <engrave/fs.h>
#include <loia/algo.h>
#include <loia/array.h>
#include <loia/atomic.h>
#include <loia/fmt.h>
#include <loia/rng.h>
#include <loia/span.h>
#include <loia/thread.h>
#include <loia/utility.h>

#include "api_json_internal.h"
#include "arguments.h"
#include "containers.h"
#include "music_window.h"
#include "op_defs.h"
#include "phrase.h"
#include "publication.h"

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

// The engine calls this on the owner thread while it captures a snapshot, so it may only read the flag.
struct CancelPoll {
    const loia::Atomic<bool> *flag = nullptr;

    bool operator()() const noexcept { return flag->load(loia::MemoryOrder::Acquire); }

    loia::Optional<engrave::FnRef<bool()>> fn() const noexcept {
        return flag ? loia::Optional<engrave::FnRef<bool()>>(*this) : loia::nullopt;
    }
};

loia::String nonce() {
    u8 bytes[16]{};
    if (!loia::os_random_bytes(loia::Span<u8>(bytes))) {
        throw std::runtime_error("OS random source failed");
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
    loia::String source, directory, file;

    ~AssetFile() {
        if (!file.empty()) {
            loia::ignore = engrave::fs::set_read_only(file, false);
            loia::ignore = engrave::fs::remove(file);
        }
        if (!directory.empty()) {
            loia::ignore = engrave::fs::remove(directory); // Only the private file and its directory, never a recursive deletion.
        }
    }
};

Result<loia::Box<AssetFile>> copy_asset(loia::StrView source) {
    if (!engrave::fs::is_regular_file(source)) {
        return loia::Unexpected(host_error(HostErrorCode::NOT_FOUND, "runtime asset is not a file: " + detail::path_text(source)));
    }
    auto result = loia::make_box<AssetFile>();
    result->source.assign(source);
    const auto temp = engrave::fs::temp_directory_path();
    if (!temp) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot locate runtime asset directory: " + temp.error().message));
    for (i32 attempt = 0; attempt < unique_name_attempts; ++attempt) {
        result->directory = unique_child_name(*temp, "engrave-mcp-asset-");
        const auto created = engrave::fs::create_directory(result->directory);
        if (created.is_ok() && *created) break;
        if (created.is_err() && created.error().code != engrave::fs::ErrorCode::AlreadyExists) {
            return loia::Unexpected(host_error(HostErrorCode::IO, "cannot create runtime asset directory: " + created.error().message));
        }
        result->directory.clear();
    }
    if (result->directory.empty()) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot allocate runtime asset directory"));
    result->file = engrave::fs::join(result->directory, engrave::fs::filename(source));
    if (const auto copied = engrave::fs::copy_file(source, result->file, false); !copied) {
        return loia::Unexpected(host_error(HostErrorCode::IO, "cannot copy runtime asset: " + copied.error().message));
    }
    if (const auto protected_ok = engrave::fs::set_read_only(result->file, true); !protected_ok) {
        return loia::Unexpected(host_error(HostErrorCode::IO, "cannot protect runtime asset copy: " + protected_ok.error().message));
    }
    return result;
}

Result<bool> same_asset(loia::StrView a, loia::StrView b) {
    auto a_size = engrave::fs::file_size(a);
    if (!a_size) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot read retained font: " + a_size.error().message));
    auto b_size = engrave::fs::file_size(b);
    if (!b_size) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot read retained font: " + b_size.error().message));
    if (*a_size != *b_size) return false;
    auto left = engrave::fs::File::open(a, engrave::fs::OpenMode::Read);
    auto right = engrave::fs::File::open(b, engrave::fs::OpenMode::Read);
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
    try {
        Result<Json> out = fn();
        return out ? loia::move(*out) : error_envelope(out.error());
    } catch (const std::exception &e) {
        return error_envelope(host_error(HostErrorCode::ENGINE_FAILURE, e.what()));
    } catch (...) {
        return error_envelope(host_error(HostErrorCode::ENGINE_FAILURE, "unknown engine failure"));
    }
}

loia::Optional<u64> opt_revision(const loia::Optional<detail::WireRevision> &rev) noexcept {
    return rev ? loia::Optional<u64>(rev->value) : loia::nullopt;
}

engrave::ScoreSel opt_score(const loia::Optional<engrave::ElementId> &excerpt) noexcept { return engrave::ScoreSel{excerpt}; }

Result<void> check_utf8_path(loia::StrView path) {
    if (!engrave::fs::is_valid_utf8(path)) return loia::Unexpected(invalid_error("path is not valid UTF-8"));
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

template <class T>
Json encoded_array(const loia::Vec<T> &values) {
    loia::JsonArray result;
    result.reserve(values.size());
    for (const auto &value : values) result.push_back(encode(value));
    return Json(loia::move(result));
}

Result<Json> describe(engrave::Engine &engine, args_wire::RuntimeScope scope, loia::StrView type) {
    using args_wire::RuntimeScope;
    if (scope == RuntimeScope::TYPES) return json_obj({{"scope", "types"}, {"types", encoded_array(engine.describe())}});
    if (scope == RuntimeScope::STYLES) return json_obj({{"scope", "styles"}, {"styles", encoded_array(engine.describe_styles())}});
    auto info = engine.describe(type);
    if (!info) return loia::Unexpected(api_error(info.error()));
    return json_obj({{"scope", "type"}, {"type", encode(*info)}});
}

template <class Fn>
Result<Json> run_checkpoint_op(loia::StrView name, engrave::Document &doc, const loia::String &token, Fn &&fn) {
    auto out = fn(doc, name);
    if (!out) return document_error(out.error(), token);
    return json_obj({{"ok", true}, {"revision", revision_json(doc.revision())}});
}

const char *default_op_field_doc(OpFieldKind kind) {
    switch (kind) {
        case OpFieldKind::EDIT_REF: return "EID, segment address or {from_op,item}";
        case OpFieldKind::PART_REF: return "part EID or {from_op,item}";
        case OpFieldKind::MEASURE_REF:
            return "1-based bar number, measure EID or {from_op,item}; a number names the bar when the operation runs";
        case OpFieldKind::STAFF_REF:
            return "1-based staff number, staff EID or {from_op,item}; a number names the staff when the operation runs";
        case OpFieldKind::ANCHOR:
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
        case OpFieldKind::PITCH_INT: return "MIDI integer, 0 through 127";
        case OpFieldKind::TPC_INT: return "tonal pitch class integer, -8 through 40";
        case OpFieldKind::INT_1_1024: return "integer, 1 through 1024";
        case OpFieldKind::INT_2_1024: return "integer, 2 through 1024";
        case OpFieldKind::PITCH_LIST: return "array of {pitch, tpc?}";
        case OpFieldKind::DRUM_KEY_LIST: return "array of MIDI integer, 0 through 127";
        case OpFieldKind::PART_REF_LIST: return "array of part EID or {from_op,item}";
        case OpFieldKind::INT_1_1024_LIST: return "array of integer, 1 through 1024";
        case OpFieldKind::PROP_VALUE:
        case OpFieldKind::STYLE_VALUE: return "native value of the named property or style";
        case OpFieldKind::NAMED_PROPS: return "array of {name, value}";
    }
    loia::unreachable();
}

Json operation_catalogue(loia::StrView requested) {
    loia::JsonArray entries;
    for (const OpSpec &spec : op_specs()) {
        if (!requested.empty() && requested != spec.name) continue;
        loia::JsonObject fields = loia::JsonObject::sorted();
        loia::JsonArray required;
        for (const OpFieldSpec &field : spec.fields) {
            fields.set(field.name, field.doc_override ? field.doc_override : default_op_field_doc(field.kind));
            if (field.required) required.emplace_back(field.name);
        }
        Json example = spec.example();
        json_set(example, "op", spec.name);
        entries.push_back(json_obj({{"op", spec.name},
                                    {"fields", Json(loia::move(fields))},
                                    {"required", Json(loia::move(required))},
                                    {"example", loia::move(example)}}));
    }
    return Json(loia::move(entries));
}

// Each asset has a private, read-only file in a unique OS temporary directory.
// The host owns the private copies for the current engine selection.
struct RuntimeAssets {
    loia::Vec<loia::Box<AssetFile>> fonts, soundfonts;
};

engrave::EngineOptions build_asset_options(const engrave::EngineOptions &options, const RuntimeAssets &assets) {
    auto result = options;
    result.fonts.clear();
    result.soundfonts.clear();
    for (const auto &f : assets.fonts) result.fonts.push_back(f->file);
    for (const auto &f : assets.soundfonts) result.soundfonts.push_back(f->file);
    return result;
}

Result<Json> build_runtime_info(engrave::Engine &engine, const engrave::EngineOptions &opts, ExportLimits limits,
                                const args_wire::RuntimeInfoArgs &args) {
    using args_wire::RuntimeScope;
    Json catalog = make_object();
    if (args.scope == RuntimeScope::TEMPLATES) json_set(catalog, "templates", encoded_array(engine.templates()));
    if (args.scope == RuntimeScope::TYPE || args.scope == RuntimeScope::TYPES || args.scope == RuntimeScope::STYLES) {
        auto description = describe(engine, args.scope, args.type.has_value() ? args.type.value().view() : loia::StrView{});
        if (!description) return loia::Unexpected(loia::move(description.error()));
        catalog = loia::move(*description);
    }
    if (args.scope == RuntimeScope::OPS) {
        auto ops = operation_catalogue(args.op.has_value() ? args.op.value().view() : loia::StrView{});
        if (ops.empty()) return loia::Unexpected(invalid_error("op: unknown operation; expected a registered edit operation"));
        json_set(catalog, "ops", loia::move(ops));
    }
    if (args.scope == RuntimeScope::INSTRUMENTS) {
        loia::JsonArray instruments;
        const auto query = args.query.has_value() ? ascii_lower(args.query.value()) : loia::String{};
        for (const auto &i : engine.instruments()) {
            if (!query.empty() && !ascii_lower(i.id).contains(query) && !ascii_lower(i.name).contains(query) &&
                !ascii_lower(i.group_id).contains(query)) {
                continue;
            }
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
    caps.soundfonts = opts.soundfonts;
    loia::JsonArray fonts;
    fonts.reserve(opts.fonts.size());
    for (const auto &path : opts.fonts) fonts.emplace_back(detail::path_text(path));
    Json result = json_obj({{"ok", true},
                            {"tool_revision", "3"},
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
    Impl(engrave::EngineOptions opts, ExportLimits lim, RuntimeAssets asset_set, loia::Box<engrave::Engine> eng) noexcept
        : options(loia::move(opts)), limits(lim), assets(loia::move(asset_set)), engine(loia::move(eng)) {}

    loia::ThreadId owner = loia::this_thread::id();
    loia::String session = nonce();
    u64 next = 1;
    engrave::EngineOptions options;
    ExportLimits limits;
    loia::Optional<ValueCatalogue> catalogue;
    RuntimeAssets assets;
    loia::Box<engrave::Engine> engine; // destroyed after documents, before assets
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
        auto outline = doc->outline();
        if (!outline) return loia::Unexpected(api_error(outline.error()));
        Json out = json_obj({{"ok", true},
                             {"outline", encode(*outline)},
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

    const ValueCatalogue &value_catalogue() {
        if (!catalogue) {
            ValueCatalogue built;
            for (const auto &t : engine->describe()) {
                for (const auto &p : t.props) built.properties.emplace(p.name, p.kind);
            }
            for (const auto &s : engine->describe_styles()) built.styles.emplace(s.name, s.kind);
            catalogue = loia::move(built);
        }
        return *catalogue;
    }

    engrave::EngineOptions asset_options() const { return build_asset_options(options, assets); }

    // Owner-thread check, then argument decoding, then fn(args) inside the exception boundary.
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
    if (loia::this_thread::id() != impl_->owner) std::terminate();
}

Result<loia::Box<HostApi>> HostApi::create(const engrave::EngineOptions &options, ExportLimits limits) {
    try {
        RuntimeAssets assets;
        for (const auto &f : options.fonts) {
            auto copied = copy_asset(f);
            if (!copied) return loia::Unexpected(loia::move(copied.error()));
            assets.fonts.push_back(loia::move(*copied));
        }
        for (const auto &f : options.soundfonts) {
            auto copied = copy_asset(f);
            if (!copied) return loia::Unexpected(loia::move(copied.error()));
            assets.soundfonts.push_back(loia::move(*copied));
        }
        engrave::EngineOptions resolved_options = options;
        if (!options.resources.empty()) {
            auto abs = engrave::fs::absolute(options.resources);
            if (!abs) return loia::Unexpected(host_error(HostErrorCode::IO, abs.error().message));
            resolved_options.resources = loia::move(*abs);
        }
        if (!options.cache_dir.empty()) {
            auto abs = engrave::fs::absolute(options.cache_dir);
            if (!abs) return loia::Unexpected(host_error(HostErrorCode::IO, abs.error().message));
            resolved_options.cache_dir = loia::move(*abs);
        }
        auto engine = engrave::Engine::create(build_asset_options(resolved_options, assets));
        if (!engine) return loia::Unexpected(api_error(engine.error()));
        auto impl = loia::make_box<Impl>(loia::move(resolved_options), limits, loia::move(assets), loia::move(*engine));
        return loia::make_box<HostApi>(PrivateTag{}, loia::move(impl));
    } catch (const std::exception &e) {
        return loia::Unexpected(host_error(HostErrorCode::ENGINE_FAILURE, e.what()));
    }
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
    throw std::logic_error("score_export must route through the owner queue");
}

Json HostApi::open(const Json &j) {
    return impl_->run(j, detail::decode_score_open, [&](args_wire::ScoreOpenArgs &args) -> Result<Json> {
        if (auto ok = impl_->capacity(); !ok) return loia::Unexpected(loia::move(ok.error()));
        engrave::OpenOptions options;
        if (args.format.has_value()) options.format = args.format.value();
        if (args.filename_hint.has_value()) {
            if (auto ok = check_utf8_path(args.filename_hint.value()); !ok) return loia::Unexpected(loia::move(ok.error()));
            options.filename_hint = loia::move(args.filename_hint).value();
        }
        options.strict_ids = args.strict_ids;
        auto opened = [&]() -> Result<loia::Box<engrave::Document>> {
            if (args.path.has_value()) {
                if (auto ok = check_utf8_path(*args.path); !ok) return loia::Unexpected(loia::move(ok.error()));
                auto doc = impl_->engine->open(*args.path, options);
                if (!doc) return loia::Unexpected(api_error(doc.error()));
                return loia::move(*doc);
            }
            auto bytes = base64(*args.data);
            if (!bytes) return loia::Unexpected(loia::move(bytes.error()));
            auto doc = impl_->engine->open(*bytes, options);
            if (!doc) return loia::Unexpected(api_error(doc.error()));
            return loia::move(*doc);
        }();
        if (!opened) return loia::Unexpected(loia::move(opened.error()));
        return impl_->publish(loia::move(*opened));
    });
}

Json HostApi::create_document(const Json &j) {
    return impl_->run(j, detail::decode_score_create, [&](args_wire::ScoreCreateArgs &args) -> Result<Json> {
        if (auto ok = impl_->capacity(); !ok) return loia::Unexpected(loia::move(ok.error()));
        engrave::CreateOptions o;
        if (args.template_path.has_value()) {
            if (auto ok = check_utf8_path(args.template_path.value()); !ok) return loia::Unexpected(loia::move(ok.error()));
            o.template_path = loia::move(args.template_path).value();
        } else {
            o.template_id = args.template_id.has_value() ? loia::move(args.template_id).value() :
                                                           loia::String(args_wire::ScoreCreateArgs::default_template_id);
        }
        o.title = loia::move(args.title);
        o.subtitle = loia::move(args.subtitle);
        o.composer = loia::move(args.composer);
        o.lyricist = loia::move(args.lyricist);
        auto doc = impl_->engine->create_document(o);
        if (!doc) return loia::Unexpected(api_error(doc.error()));
        return impl_->publish(loia::move(*doc));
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
        auto result = doc.outline(opt_score(args.excerpt));
        if (!result) return document_error(result.error(), args.document);
        return json_obj({{"ok", true}, {"revision", revision_json(doc.revision())}, {"outline", encode(*result)}});
    });
}

Json HostApi::query(const Json &j) {
    return impl_->with_doc(j, detail::decode_score_query, [&](args_wire::ScoreQueryArgs &args, engrave::Document &doc) -> Result<Json> {
        Json result = json_obj({{"ok", true}, {"mode", json_enum_name(args.mode)}, {"revision", revision_json(doc.revision())}});
        switch (args.mode) {
            case args_wire::QueryMode::ELEMENTS: {
                engrave::Query q = args.query.has_value() ? detail::query_from_wire(loia::move(args.query).value()) : engrave::Query{};
                if (args.excerpt.has_value()) q.score.excerpt = args.excerpt.value();
                auto out = doc.query(q);
                if (!out) return document_error(out.error(), args.document);
                json_merge(result, encode(*out));
                break;
            }
            case args_wire::QueryMode::PROPERTIES: {
                const engrave::Ref target = detail::query_target_from_wire(loia::move(args.target).value());
                loia::Vec<loia::String> props;
                if (args.props.has_value()) {
                    props.reserve(args.props.value().size());
                    for (auto &p : args.props.value()) props.push_back(loia::move(p.value));
                }
                auto out = doc.get(target, props);
                if (!out) return document_error(out.error(), args.document);
                json_set(result, "properties", encoded_array(*out));
                break;
            }
            case args_wire::QueryMode::PAGE_COUNT: {
                auto out = doc.page_count(opt_score(args.excerpt));
                if (!out) return document_error(out.error(), args.document);
                json_set(result, "pages", *out);
                break;
            }
            case args_wire::QueryMode::AUDIO_TRACKS: {
                auto out = doc.audio_tracks(opt_score(args.excerpt));
                if (!out) return document_error(out.error(), args.document);
                json_set(result, "audio_tracks", encode(*out));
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
            auto window = doc.read_music(range);
            if (!window) return document_error(window.error(), args.document);
            return music_result(*window, args.include_ids);
        });
}

Json HostApi::write_phrase(const Json &j, const loia::Atomic<bool> *cancelled) {
    return impl_->with_doc(
        j, detail::decode_score_write_phrase, [&](args_wire::ScoreWritePhraseArgs &args, engrave::Document &doc) -> Result<Json> {
            if (cancelled && cancelled->load(loia::MemoryOrder::Acquire)) {
                return document_error(HostErrorCode::CANCELLED, "phrase write cancelled before execution", args.document);
            }
            const auto score = opt_score(args.excerpt);
            auto outline = doc.outline(score);
            if (!outline) return document_error(outline.error(), args.document);
            auto phrase = decode_phrase(args.lanes, *outline, score);
            if (!phrase) return loia::Unexpected(loia::move(phrase.error()));
            const CancelPoll cancel{cancelled};
            auto edited = doc.write_phrase(*phrase, {opt_revision(args.expected_revision), engrave::EditMode::Atomic, cancel.fn()});
            if (!edited || edited->rejection) {
                auto error = api_error(edited ? edited->rejection->error : edited.error());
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
        auto batch = decode_batch(args.ops, impl_->value_catalogue());
        if (!batch) {
            auto err = loia::move(batch.error());
            err.applied = 0;
            return loia::Unexpected(loia::move(err));
        }
        if (args.excerpt.has_value()) batch->scope = engrave::ScoreSel{args.excerpt.value()};
        const auto mode = args.atomic ? engrave::EditMode::Atomic : engrave::EditMode::Prefix;
        engrave::Result<engrave::EditResult> out = engrave::EditResult{};
        try {
            const CancelPoll cancel{cancelled};
            out = doc.edit(*batch, engrave::EditOptions{opt_revision(args.expected_revision), mode, cancel.fn()});
        } catch (const std::exception &e) {
            return document_error(HostErrorCode::ENGINE_FAILURE, e.what(), args.document);
        } catch (...) {
            return document_error(HostErrorCode::ENGINE_FAILURE, "unknown engine failure", args.document);
        }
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
        auto result = encode(*out);
        if (!args.detail) json_erase(result, "ops");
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
        return build_runtime_info(*impl_->engine, impl_->asset_options(), impl_->limits, args);
    });
}

Json HostApi::configure(const Json &j) {
    return impl_->run(j, detail::decode_runtime_configure, [&](args_wire::RuntimeConfigureArgs &args) -> Result<Json> {
        auto &assets = impl_->assets;
        loia::Optional<loia::Box<AssetFile>> new_font;
        if (args.add_font.has_value()) {
            const loia::StrView font_path = args.add_font.value().value.view();
            if (auto ok = check_utf8_path(font_path); !ok) return loia::Unexpected(loia::move(ok.error()));
            auto font = copy_asset(font_path);
            if (!font) return loia::Unexpected(loia::move(font.error()));
            bool exists = false;
            for (const auto &existing : assets.fonts) {
                auto same = same_asset(existing->file, (*font)->file);
                if (!same.is_ok()) return loia::Unexpected(loia::move(same.error()));
                if (*same) {
                    exists = true;
                    break;
                }
            }
            if (!exists) new_font = loia::move(*font);
        }
        // New copies stay local until the engine accepts them, so a refusal discards them and keeps the current set.
        const bool replace_soundfonts = args.soundfonts.has_value();
        loia::Vec<loia::Box<AssetFile>> soundfonts;
        loia::Vec<loia::String> previous_paths;
        if (replace_soundfonts) {
            loia::Vec<loia::String> paths;
            for (const auto &item : args.soundfonts.value()) {
                if (auto ok = check_utf8_path(item.value); !ok) return loia::Unexpected(loia::move(ok.error()));
                auto f = copy_asset(item.value);
                if (!f) return loia::Unexpected(loia::move(f.error()));
                paths.push_back((*f)->file);
                soundfonts.push_back(loia::move(*f));
            }
            for (const auto &previous : assets.soundfonts) previous_paths.push_back(previous->file);
            auto applied = impl_->engine->set_soundfonts(paths);
            if (!applied) return loia::Unexpected(api_error(applied.error()));
        }
        if (new_font) {
            auto applied = impl_->engine->add_font((*new_font)->file);
            if (!applied) {
                if (replace_soundfonts) {
                    auto restored = impl_->engine->set_soundfonts(previous_paths);
                    if (!restored) {
                        return loia::Unexpected(
                            host_error(HostErrorCode::ENGINE_FAILURE, "SoundFont rollback failed: " + restored.error().message));
                    }
                }
                return loia::Unexpected(api_error(applied.error()));
            }
        }
        if (replace_soundfonts) assets.soundfonts = loia::move(soundfonts);
        if (new_font) assets.fonts.push_back(loia::move(*new_font));
        return build_runtime_info(*impl_->engine, impl_->asset_options(), impl_->limits, args_wire::RuntimeInfoArgs{});
    });
}

Result<void> HostApi::with_document(loia::StrView token, loia::Optional<u64> expected, FnRef<Result<void>(engrave::Document &)> fn) {
    const loia::String key(token);
    try {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto doc = impl_->get(key, expected);
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        if (!impl_->borrowed.insert(key).second) {
            return document_error(HostErrorCode::INVALID_ARGUMENT, "document is already in use by with_document", key);
        }

        struct Guard {
            HashSet<loia::String> &set;
            const loia::String &key;

            ~Guard() { set.erase(key); }
        } guard{impl_->borrowed, key};

        return fn(**doc);
    } catch (const std::exception &e) {
        return document_error(HostErrorCode::ENGINE_FAILURE, e.what(), key);
    } catch (...) {
        return document_error(HostErrorCode::ENGINE_FAILURE, "unknown engine failure", key);
    }
}

Result<RuntimeOptions> HostApi::runtime_options() const {
    try {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        RuntimeOptions result{.audio_sample_rate = impl_->options.audio_sample_rate};
        for (const auto &font : impl_->assets.fonts) result.fonts.push_back(font->file);
        for (const auto &font : impl_->assets.soundfonts) result.soundfonts.push_back({font->source, font->file});
        return result;
    } catch (const std::exception &e) {
        return loia::Unexpected(host_error(HostErrorCode::ENGINE_FAILURE, e.what()));
    }
}

} // namespace music::api
