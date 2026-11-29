#include "host_api.h"

#include <algorithm>
#include <array>
#include <random>
#include <thread>

#include <engrave/fs.h>

#include "api_json_internal.h"
#include "containers.h"
#include "op_defs.h"
#include "phrase.h"

namespace music::api {

namespace {
using detail::invalid_error;

std::string ascii_lower(std::string text) {
    for (auto &c : text) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    return text;
}

std::unexpected<HostError> document_error(const engrave::Error &error, const std::string &token) {
    auto e = api_error(error);
    e.document = token;
    return std::unexpected(std::move(e));
}

// The engine calls this on the owner thread while it captures a snapshot, so it may only read the flag.
struct CancelPoll {
    const std::atomic<bool> *flag = nullptr;

    bool operator()() const noexcept { return flag->load(std::memory_order_acquire); }

    engrave::FnRef<bool()> fn() const noexcept { return flag ? engrave::FnRef<bool()>(*this) : engrave::FnRef<bool()>{}; }
};

std::string nonce() {
    std::random_device rd;
    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (i32 i = 0; i < 4; ++i) {
        const auto n = static_cast<u32>(rd());
        for (i32 j = 0; j < 8; ++j) result.push_back(hex[(n >> (j * 4)) & 15]);
    }
    return result;
}

struct AssetFile {
    std::string source, directory, file;

    ~AssetFile() {
        if (!file.empty()) {
            (void) engrave::fs::set_read_only(file, false);
            (void) engrave::fs::remove(file);
        }
        if (!directory.empty()) {
            (void) engrave::fs::remove(directory); // Only the private file and its directory, never a recursive deletion.
        }
    }
};

Result<std::shared_ptr<const AssetFile>> copy_asset(std::string_view source) {
    if (!engrave::fs::is_regular_file(source)) {
        return std::unexpected(HostError{"NotFound", "runtime asset is not a file: " + detail::path_text(source)});
    }
    auto result = std::make_shared<AssetFile>();
    result->source.assign(source);
    const auto temp = engrave::fs::temp_directory_path();
    if (!temp) return std::unexpected(HostError{"Io", "cannot locate runtime asset directory: " + temp.error().message});
    for (i32 attempt = 0; attempt < 16; ++attempt) {
        result->directory = engrave::fs::join(*temp, "engrave-mcp-asset-" + nonce());
        const auto created = engrave::fs::create_directory(result->directory);
        if (created && *created) break;
        if (!created && created.error().code != std::errc::file_exists) {
            return std::unexpected(HostError{"Io", "cannot create runtime asset directory: " + created.error().message});
        }
        result->directory.clear();
    }
    if (result->directory.empty()) return std::unexpected(HostError{"Io", "cannot allocate runtime asset directory"});
    result->file = engrave::fs::join(result->directory, engrave::fs::filename(source));
    if (const auto copied = engrave::fs::copy_file(source, result->file, false); !copied) {
        return std::unexpected(HostError{"Io", "cannot copy runtime asset: " + copied.error().message});
    }
    if (const auto protected_ok = engrave::fs::set_read_only(result->file, true); !protected_ok) {
        return std::unexpected(HostError{"Io", "cannot protect runtime asset copy: " + protected_ok.error().message});
    }
    return std::shared_ptr<const AssetFile>(std::move(result));
}

Result<bool> same_asset(std::string_view a, std::string_view b) {
    auto a_size = engrave::fs::file_size(a);
    if (!a_size) return std::unexpected(HostError{"Io", "cannot read retained font: " + a_size.error().message});
    auto b_size = engrave::fs::file_size(b);
    if (!b_size) return std::unexpected(HostError{"Io", "cannot read retained font: " + b_size.error().message});
    if (*a_size != *b_size) return false;
    auto left = engrave::fs::File::open(a, engrave::fs::OpenMode::READ);
    auto right = engrave::fs::File::open(b, engrave::fs::OpenMode::READ);
    if (!left || !right) return std::unexpected(HostError{"Io", "cannot open retained font"});
    std::array<std::byte, 65536> x{}, y{};
    for (;;) {
        auto xn = left->read(x);
        auto yn = right->read(y);
        if (!xn || !yn) return std::unexpected(HostError{"Io", "cannot compare retained fonts"});
        if (*xn != *yn || !std::equal(x.begin(), x.begin() + static_cast<std::ptrdiff_t>(*xn), y.begin())) return false;
        if (*xn == 0) break;
    }
    return true;
}

template <class F>
Json boundary(F &&fn) {
    try {
        Result<Json> out = fn();
        return out ? std::move(*out) : error_envelope(out.error());
    } catch (const std::exception &e) {
        return error_envelope({"EngineFailure", e.what()});
    } catch (...) {
        return error_envelope({"EngineFailure", "unknown engine failure"});
    }
}

Result<std::optional<u64>> revision_arg(const Json &j) {
    if (!j.contains("expected_revision")) return std::optional<u64>{std::nullopt};
    auto rev = decode_revision(j.at("expected_revision"));
    if (!rev) return std::unexpected(std::move(rev.error()));
    return std::optional<u64>{*rev};
}

Result<std::vector<std::byte>> base64(const std::string &s) {
    usize padding = 0;
    if (!s.empty() && s.back() == '=') ++padding;
    if (s.size() > 1 && s[s.size() - 2] == '=') ++padding;
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (s.size() % 4 || s.find_first_not_of(alphabet) < s.size() - padding) {
        return std::unexpected(invalid_error("data: invalid encoding; expected padded base64"));
    }
    const auto size = s.size() / 4 * 3 - padding;
    if (size > engrave::max_input_bytes) return std::unexpected(HostError{"ResourceLimit", "decoded score exceeds 8 MiB"});
    std::vector<std::byte> bytes;
    bytes.reserve(size);
    auto digit = [](unsigned char c) -> u32 {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        return c == '+' ? 62 : 63;
    };
    for (usize i = 0; i < s.size(); i += 4) {
        u32 x = (digit(s[i]) << 18) | (digit(s[i + 1]) << 12) | (s[i + 2] == '=' ? 0 : digit(s[i + 2]) << 6) |
                (s[i + 3] == '=' ? 0 : digit(s[i + 3]));
        bytes.push_back(static_cast<std::byte>((x >> 16) & 255));
        if (s[i + 2] != '=') bytes.push_back(static_cast<std::byte>((x >> 8) & 255));
        if (s[i + 3] != '=') bytes.push_back(static_cast<std::byte>(x & 255));
    }
    return bytes;
}

Result<engrave::Format> input_format(const std::string &s) {
    if (s == "mscz") return engrave::Format::MSCZ;
    if (s == "mscx") return engrave::Format::MSCX;
    if (s == "musicxml") return engrave::Format::MUSIC_XML;
    if (s == "mxl") return engrave::Format::MXL;
    if (s == "midi") return engrave::Format::MIDI;
    if (s == "guitarpro") return engrave::Format::GUITAR_PRO;
    if (s == "mnx") return engrave::Format::MNX;
    return std::unexpected(invalid_error("unknown input format"));
}

template <class T>
Json encoded_array(const std::vector<T> &values) {
    Json result = make_array<Json>();
    for (const auto &value : values) json_push(result, encode(value));
    return result;
}

Result<Json> describe(engrave::Engine &engine, const Json &j, std::string_view scope) {
    if (scope == "types") return Json{{"scope", scope}, {"types", encoded_array(engine.describe())}};
    if (scope == "styles") return Json{{"scope", scope}, {"styles", encoded_array(engine.describe_styles())}};
    auto info = engine.describe(j.at("type").get<std::string>());
    if (!info) return std::unexpected(api_error(info.error()));
    return Json{{"scope", scope}, {"type", encode(*info)}};
}

std::vector<std::string> json_strings(const Json &array) {
    std::vector<std::string> result;
    for (const auto &item : array.get_array()) result.push_back(item.get<std::string>());
    return result;
}

template <class Fn>
Result<Json> run_checkpoint_op(const Json &j, engrave::Document &doc, std::string token, Fn &&fn) {
    auto out = fn(doc, j.at("name").get<std::string>());
    if (!out) {
        auto e = api_error(out.error());
        e.document = std::move(token);
        return std::unexpected(std::move(e));
    }
    return Json{{"ok", true}, {"revision", std::to_string(doc.revision())}};
}
} // namespace

// Each asset has a private, read-only file in a unique OS temporary directory.
// The host owns the private copies for the current engine selection.
struct RuntimeAssets {
    std::vector<std::shared_ptr<const AssetFile>> fonts, soundfonts;
};

struct HostApi::Impl {
    std::thread::id owner = std::this_thread::get_id();
    std::string session = nonce();
    u64 next = 1;
    engrave::EngineOptions options;
    ExportLimits limits;
    std::optional<ValueCatalogue> catalogue;
    std::shared_ptr<const RuntimeAssets> assets;
    std::unique_ptr<engrave::Engine> engine; // destroyed after documents, before assets
    HashMap<std::string, std::unique_ptr<engrave::Document>> documents;
    HashSet<std::string> borrowed;

    Result<void> check_thread() const {
        if (std::this_thread::get_id() != owner) {
            return std::unexpected(HostError{"EngineFailure", "HostApi called outside its owner thread"});
        }
        return {};
    }

    Result<engrave::Document *> get(const std::string &token, std::optional<u64> expected) {
        auto it = documents.find(token);
        if (it == documents.end()) return std::unexpected(HostError{"NotFound", "unknown or closed document", {}, token});
        auto *doc = it->second.get();
        const auto actual = doc->revision();
        if (expected && *expected != actual) {
            return std::unexpected(HostError{"RevisionConflict", "document revision does not match expected_revision", {}, token, actual});
        }
        return doc;
    }

    Result<Json> publish(std::unique_ptr<engrave::Document> doc) {
        if (next == 0) return std::unexpected(HostError{"ResourceLimit", "document token space exhausted"});
        auto token = "doc-" + session + "-" + std::to_string(next++);
        auto outline = doc->outline();
        if (!outline) return std::unexpected(api_error(outline.error()));
        Json out = {{"ok", true},
                    {"outline", encode(*outline)},
                    {"document", token},
                    {"revision", std::to_string(doc->revision())},
                    {"diagnostics", encoded_array(doc->diagnostics())}};
        documents.emplace(token, std::move(doc));
        return out;
    }

    Result<void> capacity() const {
        if (documents.size() >= 16) return std::unexpected(HostError{"ResourceLimit", "at most 16 documents may be open"});
        return {};
    }

    engrave::EngineOptions asset_options() const {
        auto result = options;
        result.fonts.clear();
        result.soundfonts.clear();
        for (const auto &f : assets->fonts) result.fonts.push_back(f->file);
        for (const auto &f : assets->soundfonts) result.soundfonts.push_back(f->file);
        return result;
    }
};

HostApi::HostApi(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

HostApi::~HostApi() {
    if (impl_ && std::this_thread::get_id() != impl_->owner) std::terminate();
}

Result<std::unique_ptr<HostApi>> HostApi::create(const engrave::EngineOptions &options, ExportLimits limits) {
    try {
        auto impl = std::make_unique<Impl>();
        auto assets = std::make_shared<RuntimeAssets>();
        for (const auto &f : options.fonts) {
            auto copied = copy_asset(f);
            if (!copied) return std::unexpected(std::move(copied.error()));
            assets->fonts.push_back(std::move(*copied));
        }
        for (const auto &f : options.soundfonts) {
            auto copied = copy_asset(f);
            if (!copied) return std::unexpected(std::move(copied.error()));
            assets->soundfonts.push_back(std::move(*copied));
        }
        impl->assets = std::move(assets);
        impl->options = options;
        impl->limits = limits;
        if (!options.resources.empty()) {
            auto abs = engrave::fs::absolute(options.resources);
            if (!abs) return std::unexpected(HostError{"Io", abs.error().message});
            impl->options.resources = std::move(*abs);
        }
        if (!options.cache_dir.empty()) {
            auto abs = engrave::fs::absolute(options.cache_dir);
            if (!abs) return std::unexpected(HostError{"Io", abs.error().message});
            impl->options.cache_dir = std::move(*abs);
        }
        auto engine = engrave::Engine::create(impl->asset_options());
        if (!engine) return std::unexpected(api_error(engine.error()));
        impl->engine = std::move(*engine);
        return std::unique_ptr<HostApi>(new HostApi(std::move(impl)));
    } catch (const std::exception &e) {
        return std::unexpected(HostError{"EngineFailure", e.what()});
    }
}

Json HostApi::open(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("score_open", j); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = impl_->capacity(); !ok) return std::unexpected(std::move(ok.error()));
        engrave::OpenOptions options;
        if (j.contains("format")) {
            auto fmt = input_format(j.at("format").get<std::string>());
            if (!fmt) return std::unexpected(std::move(fmt.error()));
            options.format = *fmt;
        }
        if (j.contains("filename_hint")) {
            auto hint = detail::path(j.at("filename_hint"));
            if (!hint) return std::unexpected(std::move(hint.error()));
            options.filename_hint = std::move(*hint);
        }
        if (j.contains("strict_ids")) options.strict_ids = j.at("strict_ids").get<bool>();
        engrave::Result<std::unique_ptr<engrave::Document>> opened;
        if (j.contains("path")) {
            auto p = detail::path(j.at("path"));
            if (!p) return std::unexpected(std::move(p.error()));
            opened = impl_->engine->open(*p, options);
        } else {
            auto bytes = base64(j.at("data").get<std::string>());
            if (!bytes) return std::unexpected(std::move(bytes.error()));
            opened = impl_->engine->open(*bytes, options);
        }
        if (!opened) return std::unexpected(api_error(opened.error()));
        return impl_->publish(std::move(*opened));
    });
}

Json HostApi::create_document(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("score_create", j); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = impl_->capacity(); !ok) return std::unexpected(std::move(ok.error()));
        engrave::CreateOptions o;
        if (!j.contains("template_path")) o.template_id = json_value<std::string>(j, "template_id", "Treble_Clef");
        if (j.contains("template_path")) {
            auto tp = detail::path(j.at("template_path"));
            if (!tp) return std::unexpected(std::move(tp.error()));
            o.template_path = std::move(*tp);
        }
        o.title = json_value<std::string>(j, "title", {});
        o.subtitle = json_value<std::string>(j, "subtitle", {});
        o.composer = json_value<std::string>(j, "composer", {});
        o.lyricist = json_value<std::string>(j, "lyricist", {});
        auto doc = impl_->engine->create_document(o);
        if (!doc) return std::unexpected(api_error(doc.error()));
        return impl_->publish(std::move(*doc));
    });
}

Json HostApi::close(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("score_close", j); !ok) return std::unexpected(std::move(ok.error()));
        const auto token = j.at("document").get<std::string>();
        if (impl_->borrowed.contains(token)) {
            return std::unexpected(HostError{"InvalidArgument", "document is in use by with_document", {}, token});
        }
        if (!impl_->documents.erase(token)) return std::unexpected(HostError{"NotFound", "unknown or closed document", {}, token});
        return Json{{"ok", true}};
    });
}

Json HostApi::outline(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("score_outline", j); !ok) return std::unexpected(std::move(ok.error()));
        auto expected = revision_arg(j);
        if (!expected) return std::unexpected(std::move(expected.error()));
        const auto token = j.at("document").get<std::string>();
        auto doc = impl_->get(token, *expected);
        if (!doc) return std::unexpected(std::move(doc.error()));
        engrave::ScoreSel selection{};
        if (j.contains("excerpt")) {
            auto sel = decode_score(j);
            if (!sel) return std::unexpected(std::move(sel.error()));
            selection = *sel;
        }
        auto result = (*doc)->outline(selection);
        if (!result) return document_error(result.error(), token);
        return Json{{"ok", true}, {"revision", std::to_string((*doc)->revision())}, {"outline", encode(*result)}};
    });
}

Json HostApi::query(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("score_query", j); !ok) return std::unexpected(std::move(ok.error()));
        auto expected = revision_arg(j);
        if (!expected) return std::unexpected(std::move(expected.error()));
        const auto token = j.at("document").get<std::string>();
        auto doc = impl_->get(token, *expected);
        if (!doc) return std::unexpected(std::move(doc.error()));
        const auto mode = j.at("mode").get<std::string>();
        Json result = {{"ok", true}, {"mode", mode}, {"revision", std::to_string((*doc)->revision())}};
        if (mode == "elements") {
            auto q = decode_query(json_value<Json>(j, "query", make_object<Json>()));
            if (!q) return std::unexpected(std::move(q.error()));
            if (j.contains("excerpt")) {
                auto sel = detail::score(j);
                if (!sel) return std::unexpected(std::move(sel.error()));
                q->score = *sel;
            }
            auto out = (*doc)->query(*q);
            if (!out) return document_error(out.error(), token);
            json_merge(result, encode(*out));
        } else if (mode == "properties") {
            auto target = decode_ref(j.at("target"));
            if (!target) return std::unexpected(std::move(target.error()));
            auto out = (*doc)->get(*target, j.contains("props") ? json_strings(j.at("props")) : std::vector<std::string>{});
            if (!out) return document_error(out.error(), token);
            result["properties"] = encoded_array(*out);
        } else if (mode == "page_count") {
            engrave::ScoreSel selection{};
            if (j.contains("excerpt")) {
                auto sel = decode_score(j);
                if (!sel) return std::unexpected(std::move(sel.error()));
                selection = *sel;
            }
            auto out = (*doc)->page_count(selection);
            if (!out) return document_error(out.error(), token);
            result["pages"] = *out;
        } else {
            engrave::ScoreSel selection{};
            if (j.contains("excerpt")) {
                auto sel = decode_score(j);
                if (!sel) return std::unexpected(std::move(sel.error()));
                selection = *sel;
            }
            auto out = (*doc)->audio_tracks(selection);
            if (!out) return document_error(out.error(), token);
            result["audio_tracks"] = encode(*out);
        }
        return result;
    });
}

Json HostApi::read_music(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("score_read_music", j); !ok) return std::unexpected(std::move(ok.error()));
        auto expected = revision_arg(j);
        if (!expected) return std::unexpected(std::move(expected.error()));
        const auto token = j.at("document").get<std::string>();
        auto doc = impl_->get(token, *expected);
        if (!doc) return std::unexpected(std::move(doc.error()));
        auto score = detail::score(j);
        if (!score) return std::unexpected(std::move(score.error()));
        engrave::MusicRange range;
        range.score = *score;
        range.first_measure = json_value<int>(j, "measure", 1) - 1;
        // The engine checks the window against the score, so a narrow read never builds a whole-score outline.
        // Only the default count may stop short at the last bar; an explicit count past it is refused.
        range.measure_count = json_value<int>(j, "count", 4);
        range.clamp_to_score_end = !j.contains("count");
        for (auto key : {"staves", "voices"}) {
            if (!j.contains(key)) continue;
            auto &indices = std::string_view(key) == "staves" ? range.staves : range.voices;
            for (const auto &n : j.at(key).get_array()) indices.push_back(n.as<int>() - 1);
        }
        auto window = (*doc)->read_music(range);
        if (!window) return document_error(window.error(), token);
        return music_result(*window, json_value<bool>(j, "include_ids", false));
    });
}

Json HostApi::write_phrase(const Json &j, const std::atomic<bool> *cancelled) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("score_write_phrase", j); !ok) return std::unexpected(std::move(ok.error()));
        auto expected = revision_arg(j);
        if (!expected) return std::unexpected(std::move(expected.error()));
        const auto token = j.at("document").get<std::string>();
        auto doc = impl_->get(token, *expected);
        if (!doc) return std::unexpected(std::move(doc.error()));
        if (cancelled && cancelled->load(std::memory_order_acquire)) {
            return std::unexpected(HostError{"Cancelled", "phrase write cancelled before execution", {}, token});
        }
        auto score = detail::score(j);
        if (!score) return std::unexpected(std::move(score.error()));
        auto outline = (*doc)->outline(*score);
        if (!outline) return document_error(outline.error(), token);
        auto phrase = decode_phrase(j.at("lanes"), *outline, *score);
        if (!phrase) return std::unexpected(std::move(phrase.error()));
        const CancelPoll cancel{cancelled};
        auto edited = (*doc)->write_phrase(*phrase, {*expected, engrave::EditMode::Atomic, cancel.fn()});
        if (!edited || edited->rejection) {
            auto error = api_error(edited ? edited->rejection->error : edited.error());
            error.document = token;
            error.op_index.reset();
            return std::unexpected(std::move(error));
        }
        return Json{{"ok", true}, {"revision", std::to_string(edited->revision)}, {"diagnostics", encoded_array(edited->diagnostics)}};
    });
}

Json HostApi::edit(const Json &j, const std::atomic<bool> *cancelled) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("score_edit", j); !ok) return std::unexpected(std::move(ok.error()));
        if (!impl_->catalogue) {
            ValueCatalogue catalogue;
            for (const auto &t : impl_->engine->describe()) {
                for (const auto &p : t.props) catalogue.properties.emplace(p.name, p.kind);
            }
            for (const auto &s : impl_->engine->describe_styles()) catalogue.styles.emplace(s.name, s.kind);
            impl_->catalogue = std::move(catalogue);
        }
        auto expected = revision_arg(j);
        if (!expected) return std::unexpected(std::move(expected.error()));
        const auto token = j.at("document").get<std::string>();
        auto doc = impl_->get(token, *expected);
        if (!doc) return std::unexpected(std::move(doc.error()));
        if (cancelled && cancelled->load(std::memory_order_acquire)) {
            return std::unexpected(HostError{"Cancelled", "batch cancelled before edit", {}, token});
        }
        auto batch_res = decode_batch(j.at("ops"), *impl_->catalogue);
        if (!batch_res) {
            auto err = std::move(batch_res.error());
            err.applied = 0;
            return std::unexpected(std::move(err));
        }
        if (j.contains("excerpt")) {
            auto scope = decode_score(j);
            if (!scope) return std::unexpected(std::move(scope.error()));
            batch_res->scope = *scope;
        }
        const auto mode = json_value<bool>(j, "atomic", true) ? engrave::EditMode::Atomic : engrave::EditMode::Prefix;
        engrave::Result<engrave::EditResult> out = engrave::EditResult{};
        try {
            const CancelPoll cancel{cancelled};
            out = (*doc)->edit(*batch_res, engrave::EditOptions{*expected, mode, cancel.fn()});
        } catch (const std::exception &e) {
            return std::unexpected(HostError{"EngineFailure", e.what(), {}, token});
        } catch (...) {
            return std::unexpected(HostError{"EngineFailure", "unknown engine failure", {}, token});
        }
        if (!out) {
            auto e = api_error(out.error());
            e.document = token;
            if (e.code == "RevisionConflict") {
                e.current_revision = (*doc)->revision();
            } else if (e.code != "Poisoned") {
                e.applied = out.error().applied_ops.size();
            }
            return std::unexpected(std::move(e));
        }
        if (out->rejection) {
            auto e = api_error(out->rejection->error);
            e.document = token;
            e.op_index = out->rejection->op_index;
            e.applied = out->applied;
            e.revision = out->revision;
            e.created = std::move(out->created);
            e.removed = std::move(out->removed);
            e.replaced = std::move(out->replaced);
            e.diagnostics = std::move(out->diagnostics);
            return std::unexpected(std::move(e));
        }
        auto result = encode(*out);
        if (!json_value<bool>(j, "detail", false)) json_erase(result, "ops");
        result["ok"] = true;
        return result;
    });
}

Json HostApi::checkpoint(const Json &j, const std::atomic<bool> *cancelled) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("checkpoint", j); !ok) return std::unexpected(std::move(ok.error()));
        auto expected = revision_arg(j);
        if (!expected) return std::unexpected(std::move(expected.error()));
        const auto token = j.at("document").get<std::string>();
        auto doc = impl_->get(token, *expected);
        if (!doc) return std::unexpected(std::move(doc.error()));
        const CancelPoll cancel{cancelled};
        return run_checkpoint_op(j, **doc, token,
                                 [&](engrave::Document &d, std::string_view name) { return d.checkpoint(name, cancel.fn()); });
    });
}

Json HostApi::restore_checkpoint(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("restore_checkpoint", j); !ok) return std::unexpected(std::move(ok.error()));
        auto expected = revision_arg(j);
        if (!expected) return std::unexpected(std::move(expected.error()));
        const auto token = j.at("document").get<std::string>();
        auto doc = impl_->get(token, *expected);
        if (!doc) return std::unexpected(std::move(doc.error()));
        return run_checkpoint_op(j, **doc, token, [](engrave::Document &d, std::string_view name) { return d.restore_checkpoint(name); });
    });
}

Json HostApi::drop_checkpoint(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("drop_checkpoint", j); !ok) return std::unexpected(std::move(ok.error()));
        auto expected = revision_arg(j);
        if (!expected) return std::unexpected(std::move(expected.error()));
        const auto token = j.at("document").get<std::string>();
        auto doc = impl_->get(token, *expected);
        if (!doc) return std::unexpected(std::move(doc.error()));
        return run_checkpoint_op(j, **doc, token, [](engrave::Document &d, std::string_view name) { return d.drop_checkpoint(name); });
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
    std::unreachable();
}

Json operation_catalogue(std::string_view requested) {
    Json entries = make_array<Json>();
    for (const OpSpec &spec : op_specs()) {
        if (!requested.empty() && requested != spec.name) continue;
        Json fields = make_object<Json>();
        Json required = make_array<Json>();
        for (const OpFieldSpec &field : spec.fields) {
            const std::string_view field_name(field.name.data(), field.name.size());
            fields[field_name] = field.doc_override ? field.doc_override : default_op_field_doc(field.kind);
            if (field.required) json_push(required, field_name);
        }
        const std::string_view op_name(spec.name.data(), spec.name.size());
        Json example = spec.example();
        example["op"] = op_name;
        json_push(entries,
                  Json{{"op", op_name}, {"fields", std::move(fields)}, {"required", std::move(required)}, {"example", std::move(example)}});
    }
    return entries;
}

Json HostApi::runtime_info(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("runtime_info", j); !ok) return std::unexpected(std::move(ok.error()));
        const auto scope = json_value<std::string>(j, "scope", "overview");
        Json catalog = make_object<Json>();
        if (scope == "templates") catalog["templates"] = encoded_array(impl_->engine->templates());
        if (scope == "type" || scope == "types" || scope == "styles") {
            auto description = describe(*impl_->engine, j, scope);
            if (!description) return std::unexpected(std::move(description.error()));
            catalog = std::move(*description);
        }
        if (scope == "ops") {
            auto ops = operation_catalogue(json_value<std::string>(j, "op", {}));
            if (ops.empty()) return std::unexpected(invalid_error("op: unknown operation; expected a registered edit operation"));
            catalog["ops"] = std::move(ops);
        }
        if (scope == "instruments") {
            Json instruments = make_array<Json>();
            const auto query = ascii_lower(json_value<std::string>(j, "query", {}));
            for (const auto &i : impl_->engine->instruments()) {
                if (!query.empty() && !ascii_lower(i.id).contains(query) && !ascii_lower(i.name).contains(query) &&
                    !ascii_lower(i.group_id).contains(query)) {
                    continue;
                }
                Json drums = make_array<Json>();
                for (const auto &d : i.drums) {
                    json_push(drums, Json{{"key", d.key}, {"name", d.name}, {"line", d.line}, {"voice", d.default_voice + 1}});
                }
                json_push(instruments, Json{{"id", i.id},
                                            {"name", i.name},
                                            {"group_id", i.group_id},
                                            {"staff_count", i.staff_count},
                                            {"uses_drumset", i.uses_drumset},
                                            {"transpose", {{"diatonic", i.transpose.diatonic}, {"chromatic", i.transpose.chromatic}}},
                                            {"drums", std::move(drums)}});
            }
            catalog["instruments"] = std::move(instruments);
        }
        auto caps = impl_->engine->capabilities();
        auto opts = impl_->asset_options();
        caps.soundfonts = opts.soundfonts;
        Json fonts = make_array<Json>();
        for (const auto &path : opts.fonts) json_push(fonts, detail::path_text(path));
        Json result{{"ok", true},
                    {"tool_revision", "3"},
                    {"capabilities", encode(caps)},
                    {"fonts", fonts},
                    {"limits",
                     {{"input_bytes", engrave::max_input_bytes},
                      {"uncompressed_file_bytes", engrave::max_uncompressed_file_bytes},
                      {"base64_chars", ((engrave::max_input_bytes + 2) / 3) * 4},
                      {"batch_ops", 1024},
                      {"query_results", engrave::max_query_results},
                      {"output_bytes", impl_->limits.output_bytes},
                      {"deadline_ms", impl_->limits.deadline.count()},
                      {"cancellation", "cooperative"},
                      {"transport_request_bytes", transport_request_limit}}}};
        json_merge(result, catalog);
        return result;
    });
}

Json HostApi::configure(const Json &j) {
    return boundary([&]() -> Result<Json> {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        if (auto ok = detail::validate_tool("runtime_configure", j); !ok) return std::unexpected(std::move(ok.error()));

        auto next = std::make_shared<RuntimeAssets>(*impl_->assets);
        std::shared_ptr<const AssetFile> new_font;
        if (j.contains("add_font")) {
            auto p = detail::path(j.at("add_font"));
            if (!p) return std::unexpected(std::move(p.error()));
            auto font = copy_asset(*p);
            if (!font) return std::unexpected(std::move(font.error()));
            bool exists = false;
            for (const auto &existing : impl_->assets->fonts) {
                auto same = same_asset(existing->file, (*font)->file);
                if (!same) return std::unexpected(std::move(same.error()));
                if (*same) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                new_font = std::move(*font);
                next->fonts.push_back(new_font);
            }
        }
        const bool replace_soundfonts = j.contains("soundfonts");
        std::vector<std::string> previous_paths;
        if (replace_soundfonts) {
            next->soundfonts.clear();
            std::vector<std::string> paths;
            for (const auto &item : j.at("soundfonts").get_array()) {
                auto p = detail::path(item);
                if (!p) return std::unexpected(std::move(p.error()));
                auto f = copy_asset(*p);
                if (!f) return std::unexpected(std::move(f.error()));
                paths.push_back((*f)->file);
                next->soundfonts.push_back(std::move(*f));
            }
            for (const auto &previous : impl_->assets->soundfonts) previous_paths.push_back(previous->file);
            auto applied = impl_->engine->set_soundfonts(paths);
            if (!applied) return std::unexpected(api_error(applied.error()));
        }
        if (new_font) {
            auto applied = impl_->engine->add_font(new_font->file);
            if (!applied) {
                if (replace_soundfonts) {
                    auto restored = impl_->engine->set_soundfonts(previous_paths);
                    if (!restored) {
                        return std::unexpected(HostError{"EngineFailure", "SoundFont rollback failed: " + restored.error().message});
                    }
                }
                return std::unexpected(api_error(applied.error()));
            }
        }
        impl_->assets = std::move(next);
        return runtime_info(make_object<Json>());
    });
}

Result<void> HostApi::with_document(base::StrView token, std::optional<u64> expected, FnRef<Result<void>(engrave::Document &)> fn) {
    const std::string key(token.data(), token.size());
    try {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        auto doc = impl_->get(key, expected);
        if (!doc) return std::unexpected(std::move(doc.error()));
        if (!impl_->borrowed.insert(key).second) {
            return std::unexpected(HostError{"InvalidArgument", "document is already in use by with_document", {}, key});
        }

        struct Guard {
            HashSet<std::string> &set;
            const std::string &key;

            ~Guard() { set.erase(key); }
        } guard{impl_->borrowed, key};

        return fn(**doc);
    } catch (const std::exception &e) {
        return std::unexpected(HostError{"EngineFailure", e.what(), {}, key});
    } catch (...) {
        return std::unexpected(HostError{"EngineFailure", "unknown engine failure", {}, key});
    }
}

Result<RuntimeOptions> HostApi::runtime_options() const {
    try {
        if (auto ok = impl_->check_thread(); !ok) return std::unexpected(std::move(ok.error()));
        RuntimeOptions result{.audio_sample_rate = impl_->options.audio_sample_rate};
        for (const auto &font : impl_->assets->fonts) result.fonts.push_back(font->file);
        for (const auto &font : impl_->assets->soundfonts) result.soundfonts.push_back({font->source, font->file});
        return result;
    } catch (const std::exception &e) {
        return std::unexpected(HostError{"EngineFailure", e.what()});
    }
}

} // namespace music::api
