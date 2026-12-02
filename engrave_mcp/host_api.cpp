#include "host_api.h"

#include <cassert>
#include <exception>
#include <memory>
#include <random>

#include <engrave/fs.h>
#include <loia/algo.h>
#include <loia/array.h>
#include <loia/fmt.h>
#include <loia/thread.h>
#include <loia/utility.h>

#include "api_json_internal.h"
#include "arguments.h"
#include "containers.h"
#include "op_defs.h"
#include "phrase.h"

namespace music::api {

namespace {
using detail::invalid_error;

loia::String ascii_lower(loia::StrView text) {
    loia::String out(text);
    for (auto &c : out) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return out;
}

loia::Unexpected<HostError> document_error(const engrave::Error &error, const loia::String &token) {
    auto e = api_error(error);
    e.document = token;
    return loia::Unexpected(loia::move(e));
}

// The engine calls this on the owner thread while it captures a snapshot, so it may only read the flag.
struct CancelPoll {
    const std::atomic<bool> *flag = nullptr;

    bool operator()() const noexcept { return flag->load(std::memory_order_acquire); }

    loia::Optional<engrave::FnRef<bool()>> fn() const noexcept {
        return flag ? loia::Optional<engrave::FnRef<bool()>>(*this) : loia::nullopt;
    }
};

loia::String nonce() {
    std::random_device rd;
    static constexpr char hex[] = "0123456789abcdef";
    loia::String result;
    result.reserve(32);
    for (i32 i = 0; i < 4; ++i) {
        const auto n = static_cast<u32>(rd());
        for (i32 j = 0; j < 8; ++j) result.push_back(hex[(n >> (j * 4)) & 15]);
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

Result<std::shared_ptr<const AssetFile>> copy_asset(loia::StrView source) {
    if (!engrave::fs::is_regular_file(source)) {
        return loia::Unexpected(HostError{"NotFound", "runtime asset is not a file: " + detail::path_text(source)});
    }
    auto result = std::make_shared<AssetFile>();
    result->source.assign(source);
    const auto temp = engrave::fs::temp_directory_path();
    if (!temp) return loia::Unexpected(HostError{"Io", "cannot locate runtime asset directory: " + temp.error().message});
    for (i32 attempt = 0; attempt < 16; ++attempt) {
        result->directory = engrave::fs::join(*temp, "engrave-mcp-asset-" + nonce());
        const auto created = engrave::fs::create_directory(result->directory);
        if (created.is_ok() && *created) break;
        if (created.is_err() && created.error().code != std::errc::file_exists) {
            return loia::Unexpected(HostError{"Io", "cannot create runtime asset directory: " + created.error().message});
        }
        result->directory.clear();
    }
    if (result->directory.empty()) return loia::Unexpected(HostError{"Io", "cannot allocate runtime asset directory"});
    result->file = engrave::fs::join(result->directory, engrave::fs::filename(source));
    if (const auto copied = engrave::fs::copy_file(source, result->file, false); !copied) {
        return loia::Unexpected(HostError{"Io", "cannot copy runtime asset: " + copied.error().message});
    }
    if (const auto protected_ok = engrave::fs::set_read_only(result->file, true); !protected_ok) {
        return loia::Unexpected(HostError{"Io", "cannot protect runtime asset copy: " + protected_ok.error().message});
    }
    return std::shared_ptr<const AssetFile>(loia::move(result));
}

Result<bool> same_asset(loia::StrView a, loia::StrView b) {
    auto a_size = engrave::fs::file_size(a);
    if (!a_size) return loia::Unexpected(HostError{"Io", "cannot read retained font: " + a_size.error().message});
    auto b_size = engrave::fs::file_size(b);
    if (!b_size) return loia::Unexpected(HostError{"Io", "cannot read retained font: " + b_size.error().message});
    if (*a_size != *b_size) return false;
    auto left = engrave::fs::File::open(a, engrave::fs::OpenMode::READ);
    auto right = engrave::fs::File::open(b, engrave::fs::OpenMode::READ);
    if (!left || !right) return loia::Unexpected(HostError{"Io", "cannot open retained font"});
    loia::Array<u8, 65536> x{}, y{};
    for (;;) {
        auto xn = left->read(x);
        auto yn = right->read(y);
        if (!xn || !yn) return loia::Unexpected(HostError{"Io", "cannot compare retained fonts"});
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
        return error_envelope({"EngineFailure", e.what()});
    } catch (...) {
        return error_envelope({"EngineFailure", "unknown engine failure"});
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

loia::StrView query_mode_name(detail::args_wire::QueryMode mode) noexcept {
    for (const auto &[name, val] : loia::JsonEnum<detail::args_wire::QueryMode>::table) {
        if (val == mode) return name;
    }
    assert(false);
    loia::unreachable();
}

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
    if (size > engrave::max_input_bytes) return loia::Unexpected(HostError{"ResourceLimit", "decoded score exceeds 8 MiB"});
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

Result<Json> describe(engrave::Engine &engine, detail::args_wire::RuntimeScope scope, loia::StrView type) {
    using detail::args_wire::RuntimeScope;
    if (scope == RuntimeScope::TYPES) return json_obj({{"scope", "types"}, {"types", encoded_array(engine.describe())}});
    if (scope == RuntimeScope::STYLES) return json_obj({{"scope", "styles"}, {"styles", encoded_array(engine.describe_styles())}});
    auto info = engine.describe(type);
    if (!info) return loia::Unexpected(api_error(info.error()));
    return json_obj({{"scope", "type"}, {"type", encode(*info)}});
}

template <class Fn>
Result<Json> run_checkpoint_op(loia::StrView name, engrave::Document &doc, loia::String token, Fn &&fn) {
    auto out = fn(doc, name);
    if (!out) {
        auto e = api_error(out.error());
        e.document = loia::move(token);
        return loia::Unexpected(loia::move(e));
    }
    return json_obj({{"ok", true}, {"revision", loia::format("{}", doc.revision())}});
}
} // namespace

// Each asset has a private, read-only file in a unique OS temporary directory.
// The host owns the private copies for the current engine selection.
struct RuntimeAssets {
    loia::Vec<std::shared_ptr<const AssetFile>> fonts, soundfonts;
};

namespace {
engrave::EngineOptions build_asset_options(const engrave::EngineOptions &options, const RuntimeAssets &assets) {
    auto result = options;
    result.fonts.clear();
    result.soundfonts.clear();
    for (const auto &f : assets.fonts) result.fonts.push_back(f->file);
    for (const auto &f : assets.soundfonts) result.soundfonts.push_back(f->file);
    return result;
}
} // namespace

struct HostApi::Impl {
    Impl(engrave::EngineOptions opts, ExportLimits lim, std::shared_ptr<const RuntimeAssets> asset_set,
         loia::Box<engrave::Engine> eng) noexcept
        : options(loia::move(opts)), limits(lim), assets(loia::move(asset_set)), engine(loia::move(eng)) {}

    loia::ThreadId owner = loia::this_thread::id();
    loia::String session = nonce();
    u64 next = 1;
    engrave::EngineOptions options;
    ExportLimits limits;
    loia::Optional<ValueCatalogue> catalogue;
    std::shared_ptr<const RuntimeAssets> assets;
    loia::Box<engrave::Engine> engine; // destroyed after documents, before assets
    HashMap<loia::String, loia::Box<engrave::Document>> documents;
    HashSet<loia::String> borrowed;

    Result<void> check_thread() const {
        if (loia::this_thread::id() != owner) {
            return loia::Unexpected(HostError{"EngineFailure", "HostApi called outside its owner thread"});
        }
        return {};
    }

    Result<engrave::Document *> get(const loia::String &token, loia::Optional<u64> expected) {
        auto it = documents.find(token);
        if (it == documents.end()) return loia::Unexpected(HostError{"NotFound", "unknown or closed document", {}, token});
        auto *doc = it->second.get();
        const auto actual = doc->revision();
        if (expected && *expected != actual) {
            return loia::Unexpected(HostError{"RevisionConflict", "document revision does not match expected_revision", {}, token, actual});
        }
        return doc;
    }

    Result<Json> publish(loia::Box<engrave::Document> doc) {
        if (next == 0) return loia::Unexpected(HostError{"ResourceLimit", "document token space exhausted"});
        auto token = loia::format("doc-{}-{}", session, next++);
        auto outline = doc->outline();
        if (!outline) return loia::Unexpected(api_error(outline.error()));
        Json out = json_obj({{"ok", true},
                             {"outline", encode(*outline)},
                             {"document", token},
                             {"revision", loia::format("{}", doc->revision())},
                             {"diagnostics", encoded_array(doc->diagnostics())}});
        documents.emplace(token, loia::move(doc));
        return out;
    }

    Result<void> capacity() const {
        if (documents.size() >= 16) return loia::Unexpected(HostError{"ResourceLimit", "at most 16 documents may be open"});
        return {};
    }

    engrave::EngineOptions asset_options() const { return build_asset_options(options, *assets); }
};

HostApi::HostApi(PrivateTag, loia::Box<Impl> impl) : impl_(loia::move(impl)) {}

HostApi::~HostApi() {
    if (loia::this_thread::id() != impl_->owner) std::terminate();
}

Result<loia::Box<HostApi>> HostApi::create(const engrave::EngineOptions &options, ExportLimits limits) {
    try {
        auto assets = std::make_shared<RuntimeAssets>();
        for (const auto &f : options.fonts) {
            auto copied = copy_asset(f);
            if (!copied) return loia::Unexpected(loia::move(copied.error()));
            assets->fonts.push_back(loia::move(*copied));
        }
        for (const auto &f : options.soundfonts) {
            auto copied = copy_asset(f);
            if (!copied) return loia::Unexpected(loia::move(copied.error()));
            assets->soundfonts.push_back(loia::move(*copied));
        }
        engrave::EngineOptions resolved_options = options;
        if (!options.resources.empty()) {
            auto abs = engrave::fs::absolute(options.resources);
            if (!abs) return loia::Unexpected(HostError{"Io", abs.error().message});
            resolved_options.resources = loia::move(*abs);
        }
        if (!options.cache_dir.empty()) {
            auto abs = engrave::fs::absolute(options.cache_dir);
            if (!abs) return loia::Unexpected(HostError{"Io", abs.error().message});
            resolved_options.cache_dir = loia::move(*abs);
        }
        auto engine = engrave::Engine::create(build_asset_options(resolved_options, *assets));
        if (!engine) return loia::Unexpected(api_error(engine.error()));
        auto impl = loia::make_box<Impl>(loia::move(resolved_options), limits, loia::move(assets), loia::move(*engine));
        return loia::make_box<HostApi>(PrivateTag{}, loia::move(impl));
    } catch (const std::exception &e) {
        return loia::Unexpected(HostError{"EngineFailure", e.what()});
    }
}

Json HostApi::open(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_score_open(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        if (auto ok = impl_->capacity(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto &args = *parsed;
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
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_score_create(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        if (auto ok = impl_->capacity(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto &args = *parsed;
        engrave::CreateOptions o;
        if (args.template_path.has_value()) {
            if (auto ok = check_utf8_path(args.template_path.value()); !ok) return loia::Unexpected(loia::move(ok.error()));
            o.template_path = loia::move(args.template_path).value();
        } else {
            o.template_id = args.template_id.has_value() ? loia::move(args.template_id).value() :
                                                           loia::String(detail::args_wire::ScoreCreateArgs::default_template_id);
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
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_score_close(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        const auto &token = parsed->document;
        if (impl_->borrowed.contains(token)) {
            return loia::Unexpected(HostError{"InvalidArgument", "document is in use by with_document", {}, token});
        }
        if (!impl_->documents.erase(token)) return loia::Unexpected(HostError{"NotFound", "unknown or closed document", {}, token});
        return json_obj({{"ok", true}});
    });
}

Json HostApi::outline(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_score_outline(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        const auto &args = *parsed;
        auto doc = impl_->get(args.document, opt_revision(args.expected_revision));
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        auto result = (*doc)->outline(opt_score(args.excerpt));
        if (!result) return document_error(result.error(), args.document);
        return json_obj({{"ok", true}, {"revision", loia::format("{}", (*doc)->revision())}, {"outline", encode(*result)}});
    });
}

Json HostApi::query(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_score_query(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        auto &args = *parsed;
        auto doc = impl_->get(args.document, opt_revision(args.expected_revision));
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        Json result = json_obj({{"ok", true}, {"mode", query_mode_name(args.mode)}, {"revision", loia::format("{}", (*doc)->revision())}});
        switch (args.mode) {
            case detail::args_wire::QueryMode::ELEMENTS: {
                engrave::Query q = args.query.has_value() ? detail::query_from_wire(loia::move(args.query).value()) : engrave::Query{};
                if (args.excerpt.has_value()) q.score.excerpt = args.excerpt.value();
                auto out = (*doc)->query(q);
                if (!out) return document_error(out.error(), args.document);
                json_merge(result, encode(*out));
                break;
            }
            case detail::args_wire::QueryMode::PROPERTIES: {
                const engrave::Ref target = detail::query_target_from_wire(loia::move(args.target).value());
                loia::Vec<loia::String> props;
                if (args.props.has_value()) {
                    props.reserve(args.props.value().size());
                    for (auto &p : args.props.value()) props.push_back(loia::move(p.value));
                }
                auto out = (*doc)->get(target, props);
                if (!out) return document_error(out.error(), args.document);
                json_set(result, "properties", encoded_array(*out));
                break;
            }
            case detail::args_wire::QueryMode::PAGE_COUNT: {
                auto out = (*doc)->page_count(opt_score(args.excerpt));
                if (!out) return document_error(out.error(), args.document);
                json_set(result, "pages", *out);
                break;
            }
            case detail::args_wire::QueryMode::AUDIO_TRACKS: {
                auto out = (*doc)->audio_tracks(opt_score(args.excerpt));
                if (!out) return document_error(out.error(), args.document);
                json_set(result, "audio_tracks", encode(*out));
                break;
            }
        }
        return result;
    });
}

Json HostApi::read_music(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_score_read_music(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        const auto &args = *parsed;
        auto doc = impl_->get(args.document, opt_revision(args.expected_revision));
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        engrave::MusicRange range;
        range.score = opt_score(args.excerpt);
        range.first_measure = args.measure - 1;
        // The engine checks the window against the score, so a narrow read never builds a whole-score outline.
        // Only the default count may stop short at the last bar; an explicit count past it is refused.
        range.measure_count = args.count.has_value() ? args.count.value() : detail::args_wire::ScoreReadMusicArgs::default_count;
        range.clamp_to_score_end = !args.count.has_value();
        range.staves.reserve(args.staves.size());
        for (const auto &s : args.staves) range.staves.push_back(s.value - 1);
        range.voices.reserve(args.voices.size());
        for (const auto &v : args.voices) range.voices.push_back(v.value - 1);
        auto window = (*doc)->read_music(range);
        if (!window) return document_error(window.error(), args.document);
        return music_result(*window, args.include_ids);
    });
}

Json HostApi::write_phrase(const Json &j, const std::atomic<bool> *cancelled) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_score_write_phrase(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        const auto &args = *parsed;
        const auto expected = opt_revision(args.expected_revision);
        auto doc = impl_->get(args.document, expected);
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        if (cancelled && cancelled->load(std::memory_order_acquire)) {
            return loia::Unexpected(HostError{"Cancelled", "phrase write cancelled before execution", {}, args.document});
        }
        const auto score = opt_score(args.excerpt);
        auto outline = (*doc)->outline(score);
        if (!outline) return document_error(outline.error(), args.document);
        auto phrase = detail::decode_phrase(args.lanes, *outline, score);
        if (!phrase) return loia::Unexpected(loia::move(phrase.error()));
        const CancelPoll cancel{cancelled};
        auto edited = (*doc)->write_phrase(*phrase, {expected, engrave::EditMode::Atomic, cancel.fn()});
        if (!edited || edited->rejection) {
            auto error = api_error(edited ? edited->rejection->error : edited.error());
            error.document = args.document;
            error.op_index.reset();
            return loia::Unexpected(loia::move(error));
        }
        return json_obj(
            {{"ok", true}, {"revision", loia::format("{}", edited->revision)}, {"diagnostics", encoded_array(edited->diagnostics)}});
    });
}

Json HostApi::edit(const Json &j, const std::atomic<bool> *cancelled) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_score_edit(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        const auto &args = *parsed;
        if (!impl_->catalogue) {
            ValueCatalogue catalogue;
            for (const auto &t : impl_->engine->describe()) {
                for (const auto &p : t.props) catalogue.properties.emplace(p.name, p.kind);
            }
            for (const auto &s : impl_->engine->describe_styles()) catalogue.styles.emplace(s.name, s.kind);
            impl_->catalogue = loia::move(catalogue);
        }
        const auto expected = opt_revision(args.expected_revision);
        auto doc = impl_->get(args.document, expected);
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        if (cancelled && cancelled->load(std::memory_order_acquire)) {
            return loia::Unexpected(HostError{"Cancelled", "batch cancelled before edit", {}, args.document});
        }
        auto batch_res = detail::decode_batch(args.ops, *impl_->catalogue);
        if (!batch_res) {
            auto err = loia::move(batch_res.error());
            err.applied = 0;
            return loia::Unexpected(loia::move(err));
        }
        if (args.excerpt.has_value()) batch_res->scope = engrave::ScoreSel{args.excerpt.value()};
        const auto mode = args.atomic ? engrave::EditMode::Atomic : engrave::EditMode::Prefix;
        engrave::Result<engrave::EditResult> out = engrave::EditResult{};
        try {
            const CancelPoll cancel{cancelled};
            out = (*doc)->edit(*batch_res, engrave::EditOptions{expected, mode, cancel.fn()});
        } catch (const std::exception &e) {
            return loia::Unexpected(HostError{"EngineFailure", e.what(), {}, args.document});
        } catch (...) {
            return loia::Unexpected(HostError{"EngineFailure", "unknown engine failure", {}, args.document});
        }
        if (!out) {
            auto e = api_error(out.error());
            e.document = args.document;
            if (e.code == "RevisionConflict") {
                e.current_revision = (*doc)->revision();
            } else if (e.code != "Poisoned") {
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

Json HostApi::checkpoint(const Json &j, const std::atomic<bool> *cancelled) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_checkpoint(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        const auto &args = *parsed;
        auto doc = impl_->get(args.document, opt_revision(args.expected_revision));
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        const CancelPoll cancel{cancelled};
        return run_checkpoint_op(args.name, **doc, args.document,
                                 [&](engrave::Document &d, loia::StrView name) { return d.checkpoint(name, cancel.fn()); });
    });
}

Json HostApi::restore_checkpoint(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_checkpoint(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        const auto &args = *parsed;
        auto doc = impl_->get(args.document, opt_revision(args.expected_revision));
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        return run_checkpoint_op(args.name, **doc, args.document,
                                 [](engrave::Document &d, loia::StrView name) { return d.restore_checkpoint(name); });
    });
}

Json HostApi::drop_checkpoint(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_checkpoint(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        const auto &args = *parsed;
        auto doc = impl_->get(args.document, opt_revision(args.expected_revision));
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        return run_checkpoint_op(args.name, **doc, args.document,
                                 [](engrave::Document &d, loia::StrView name) { return d.drop_checkpoint(name); });
    });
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
    assert(false);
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

namespace {
Result<Json> build_runtime_info(engrave::Engine &engine, const engrave::EngineOptions &opts, ExportLimits limits,
                                const detail::args_wire::RuntimeInfoArgs &args) {
    using detail::args_wire::RuntimeScope;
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
                                                 {"base64_chars", ((engrave::max_input_bytes + 2) / 3) * 4},
                                                 {"batch_ops", 1024},
                                                 {"query_results", engrave::max_query_results},
                                                 {"output_bytes", limits.output_bytes},
                                                 {"deadline_ms", limits.deadline.as_ms()},
                                                 {"cancellation", "cooperative"},
                                                 {"transport_request_bytes", transport_request_limit}})}});
    json_merge(result, catalog);
    return result;
}
} // namespace

Json HostApi::runtime_info(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_runtime_info(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        return build_runtime_info(*impl_->engine, impl_->asset_options(), impl_->limits, *parsed);
    });
}

Json HostApi::configure(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto parsed = detail::decode_runtime_configure(j);
        if (!parsed) return loia::Unexpected(loia::move(parsed.error()));
        const auto &args = *parsed;

        auto next = std::make_shared<RuntimeAssets>(*impl_->assets);
        std::shared_ptr<const AssetFile> new_font;
        if (args.add_font.has_value()) {
            const loia::StrView font_path = args.add_font.value().value.view();
            if (auto ok = check_utf8_path(font_path); !ok) return loia::Unexpected(loia::move(ok.error()));
            auto font = copy_asset(font_path);
            if (!font) return loia::Unexpected(loia::move(font.error()));
            bool exists = false;
            for (const auto &existing : impl_->assets->fonts) {
                auto same = same_asset(existing->file, (*font)->file);
                if (!same.is_ok()) return loia::Unexpected(loia::move(same.error()));
                if (*same) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                new_font = loia::move(*font);
                next->fonts.push_back(new_font);
            }
        }
        const bool replace_soundfonts = args.soundfonts.has_value();
        loia::Vec<loia::String> previous_paths;
        if (replace_soundfonts) {
            next->soundfonts.clear();
            loia::Vec<loia::String> paths;
            for (const auto &item : args.soundfonts.value()) {
                if (auto ok = check_utf8_path(item.value); !ok) return loia::Unexpected(loia::move(ok.error()));
                auto f = copy_asset(item.value);
                if (!f) return loia::Unexpected(loia::move(f.error()));
                paths.push_back((*f)->file);
                next->soundfonts.push_back(loia::move(*f));
            }
            for (const auto &previous : impl_->assets->soundfonts) previous_paths.push_back(previous->file);
            auto applied = impl_->engine->set_soundfonts(paths);
            if (!applied) return loia::Unexpected(api_error(applied.error()));
        }
        if (new_font) {
            auto applied = impl_->engine->add_font(new_font->file);
            if (!applied) {
                if (replace_soundfonts) {
                    auto restored = impl_->engine->set_soundfonts(previous_paths);
                    if (!restored) {
                        return loia::Unexpected(HostError{"EngineFailure", "SoundFont rollback failed: " + restored.error().message});
                    }
                }
                return loia::Unexpected(api_error(applied.error()));
            }
        }
        impl_->assets = loia::move(next);
        return build_runtime_info(*impl_->engine, impl_->asset_options(), impl_->limits, detail::args_wire::RuntimeInfoArgs{});
    });
}

Result<void> HostApi::with_document(loia::StrView token, loia::Optional<u64> expected, FnRef<Result<void>(engrave::Document &)> fn) {
    const loia::String key(token);
    try {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto doc = impl_->get(key, expected);
        if (!doc) return loia::Unexpected(loia::move(doc.error()));
        if (!impl_->borrowed.insert(key).second) {
            return loia::Unexpected(HostError{"InvalidArgument", "document is already in use by with_document", {}, key});
        }

        struct Guard {
            HashSet<loia::String> &set;
            const loia::String &key;

            ~Guard() { set.erase(key); }
        } guard{impl_->borrowed, key};

        return fn(**doc);
    } catch (const std::exception &e) {
        return loia::Unexpected(HostError{"EngineFailure", e.what(), {}, key});
    } catch (...) {
        return loia::Unexpected(HostError{"EngineFailure", "unknown engine failure", {}, key});
    }
}

Result<RuntimeOptions> HostApi::runtime_options() const {
    try {
        if (auto ok = impl_->check_thread(); !ok) return loia::Unexpected(loia::move(ok.error()));
        RuntimeOptions result{.audio_sample_rate = impl_->options.audio_sample_rate};
        for (const auto &font : impl_->assets->fonts) result.fonts.push_back(font->file);
        for (const auto &font : impl_->assets->soundfonts) result.soundfonts.push_back({font->source, font->file});
        return result;
    } catch (const std::exception &e) {
        return loia::Unexpected(HostError{"EngineFailure", e.what()});
    }
}

} // namespace music::api
