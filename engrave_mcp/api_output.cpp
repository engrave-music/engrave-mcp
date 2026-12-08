#include "api_output.h"

#include <cassert>

#include <engrave/fs.h>
#include <engrave/testing/write470.h>
#include <loia/algo.h>
#include <loia/atomic.h>
#include <loia/box.h>
#include <loia/charconv.h>
#include <loia/env.h>
#include <loia/expected.h>
#include <loia/fmt.h>
#include <loia/io.h>
#include <loia/io_error.h>
#include <loia/json.h>
#include <loia/json_reflect.h>
#include <loia/optional.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/sync.h>
#include <loia/thread.h>
#include <loia/time.h>
#include <loia/traits.h>
#include <loia/utility.h>
#include <loia/variant.h>
#include <loia/vec.h>

#include "api_json_internal.h"
#include "audio_budget.h"
#include "containers.h"
#include "engine_eh_bridge.h"
#include "export_timing.h"
#include "publication.h"
#include "publication_gate.h"
#include "terminal_diagnostic.h"
#include "test_hooks.h"
#include "tool_result.h"
#include "utf8_text.h"

namespace music::api::output_wire {

struct PageSizeWire {
    double width = 0;
    double height = 0;
};

struct ArtifactWire {
    loia::String mime{};
    loia::String path{};
    u64 size = 0;
};

} // namespace music::api::output_wire

namespace loia {

template <>
struct JsonMeta<music::api::output_wire::PageSizeWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::output_wire::ArtifactWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

} // namespace loia

namespace music::api {

namespace {
using detail::ExportFormatWire;
using detail::ExportOptionsWire;
using detail::host_error;
using detail::invalid_error;
using detail::ScoreExportWire;
using output_wire::ArtifactWire;
using output_wire::PageSizeWire;

// Keep the requested destination and the reason in a bounded, UTF-8-safe
// diagnostic. A very long path is abbreviated in the middle rather than cut
// mid-code-point or truncated before the reason.
loia::String destination_message(loia::StrView requested, loia::StrView reason) {
    constexpr loia::StrView prefix = "destination '";
    constexpr loia::StrView mid = "': ";
    loia::String bounded_reason = reason.size() > 8192 ? utf8_abbrev(reason, 8192) : loia::String(reason);
    const auto fixed = prefix.size() + mid.size() + bounded_reason.size();
    if (fixed >= diagnostic_max_bytes) {
        const auto allowed = diagnostic_max_bytes - prefix.size() - mid.size() - 3;
        return loia::String(prefix) + "..." + mid + utf8_abbrev(bounded_reason, allowed);
    }
    loia::String result;
    result.reserve(diagnostic_max_bytes);
    result.append(prefix);
    result.append(utf8_abbrev(requested, diagnostic_max_bytes - fixed));
    result.append(mid);
    result.append(bounded_reason);
    return result;
}

HostError with_destination(HostError error, loia::StrView requested) {
    if (error.message.starts_with("destination '")) {
        error.message.resize(utf8_prefix(error.message, diagnostic_max_bytes));
    } else {
        error.message = destination_message(requested, error.message);
    }
    return error;
}

// Keep only one position object at a time in the JSON encoder. The engine's
// payload and this byte vector coexist and share the reserved output byte limit.
Result<loia::Vec<u8>> position_json(const engrave::Positions &positions, const engrave::CaptureOptions &capture) {
    const auto limit = capture.max_bytes.value_or(~u64{0});
    const auto payload = engrave::position_payload_bytes(positions);
    if (payload > limit) return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "position payload exceeds output byte limit"));
    const auto available = limit - payload;
    loia::Vec<u8> result;
    auto append = [&](loia::StrView part) -> Result<void> {
        if (capture.cancelled && (*capture.cancelled)()) {
            return loia::Unexpected(host_error(HostErrorCode::CANCELLED, "export capture cancelled"));
        }
        if (part.size() > available - result.size()) {
            return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "position JSON exceeds output byte limit"));
        }
        const auto *data = reinterpret_cast<const u8 *>(part.data());
        result.append_range(loia::Span<const u8>(data, part.size()));
        return {};
    };

    loia::JsonWriter writer;
    if (auto ok = append("{\"elements\":["); !ok) return loia::Unexpected(loia::move(ok.error()));
    bool first = true;
    for (const auto &e : positions.elements) {
        if (!first) {
            if (auto ok = append(","); !ok) return loia::Unexpected(loia::move(ok.error()));
        }
        first = false;
        writer.clear();
        loia::to_json(writer, e);
        if (auto ok = append(writer.view()); !ok) return loia::Unexpected(loia::move(ok.error()));
    }
    if (auto ok = append("],\"events\":["); !ok) return loia::Unexpected(loia::move(ok.error()));
    first = true;
    for (const auto &e : positions.events) {
        if (!first) {
            if (auto ok = append(","); !ok) return loia::Unexpected(loia::move(ok.error()));
        }
        first = false;
        writer.clear();
        loia::to_json(writer, e);
        if (auto ok = append(writer.view()); !ok) return loia::Unexpected(loia::move(ok.error()));
    }
    writer.clear();
    loia::to_json(writer, PageSizeWire{positions.page_width, positions.page_height});
    if (auto ok = append("],\"page_size\":"); !ok) return loia::Unexpected(loia::move(ok.error()));
    if (auto ok = append(writer.view()); !ok) return loia::Unexpected(loia::move(ok.error()));
    if (auto ok = append("}"); !ok) return loia::Unexpected(loia::move(ok.error()));
    return result;
}

loia::Optional<engrave::Format> score_format(ExportFormatWire fmt) noexcept {
    switch (fmt) {
        case ExportFormatWire::MSCZ: return engrave::Format::MSCZ;
        case ExportFormatWire::MSCX: return engrave::Format::MSCX;
        case ExportFormatWire::MUSIC_XML: return engrave::Format::MUSIC_XML;
        case ExportFormatWire::MXL: return engrave::Format::MXL;
        case ExportFormatWire::MIDI: return engrave::Format::MIDI;
        default: return loia::nullopt;
    }
}

loia::Optional<engrave::RenderFormat> render_format(ExportFormatWire fmt) noexcept {
    switch (fmt) {
        case ExportFormatWire::PDF: return engrave::RenderFormat::PDF;
        case ExportFormatWire::PNG: return engrave::RenderFormat::PNG;
        case ExportFormatWire::SVG: return engrave::RenderFormat::SVG;
        default: return loia::nullopt;
    }
}

loia::Optional<engrave::AudioFormat> audio_format(ExportFormatWire fmt) noexcept {
    switch (fmt) {
        case ExportFormatWire::WAV: return engrave::AudioFormat::WAV;
        case ExportFormatWire::FLAC: return engrave::AudioFormat::FLAC;
        case ExportFormatWire::OPUS: return engrave::AudioFormat::OPUS;
        case ExportFormatWire::MP3: return engrave::AudioFormat::MP3;
        default: return loia::nullopt;
    }
}

Result<void> check_export_options_for_format(const ExportOptionsWire &opts, ExportFormatWire fmt) {
    const bool is_midi = fmt == ExportFormatWire::MIDI;
    const bool is_native = fmt == ExportFormatWire::MSCX || fmt == ExportFormatWire::MSCZ;
    const bool is_png = fmt == ExportFormatWire::PNG;
    const bool is_render = render_format(fmt).has_value();
    const bool is_audio = audio_format(fmt).has_value();
    const auto unsupported = [&](loia::StrView key) -> Result<void> {
        return loia::Unexpected(
            invalid_error(loia::format("options.{}: unsupported for {}; expected a format-specific option", key, json_enum_name(fmt))));
    };
    if (opts.midi_expand_repeats.has_value() && !is_midi) return unsupported("midi_expand_repeats");
    if (opts.midi_rpns.has_value() && !is_midi) return unsupported("midi_rpns");
    if (opts.native_version.has_value() && !is_native) return unsupported("native_version");
    if (opts.dpi.has_value() && !is_png) return unsupported("dpi");
    if (opts.transparent.has_value() && !is_png) return unsupported("transparent");
    if (opts.first_page.has_value() && !is_render) return unsupported("first_page");
    if (opts.last_page.has_value() && !is_render) return unsupported("last_page");
    if (opts.background.has_value() && !is_render) return unsupported("background");
    if (opts.bitrate_kbps.has_value() && !is_audio) return unsupported("bitrate_kbps");
    if (opts.bit_depth.has_value() && !is_audio) return unsupported("bit_depth");
    if (opts.use_repeats.has_value() && !is_audio) return unsupported("use_repeats");
    if (opts.master_volume_db.has_value() && !is_audio) return unsupported("master_volume_db");
    if (opts.master_balance.has_value() && !is_audio) return unsupported("master_balance");
    if (opts.tracks.has_value() && !is_audio) return unsupported("tracks");
    if (opts.reverb.has_value() && !is_audio) return unsupported("reverb");
    if (opts.reverb_send.has_value() && !is_audio) return unsupported("reverb_send");
    if (opts.sample_rate.has_value() && !is_audio) return unsupported("sample_rate");
    return {};
}

Result<engrave::SoundFontSelection> resolve_soundfont(const engrave::SoundFontSelection &selection, const RuntimeOptions &runtime) {
    if (loia::holds_alternative<loia::Monostate>(selection)) return selection;
    if (const auto *index = loia::get_if<i32>(&selection)) {
        if (*index < 0 || static_cast<usize>(*index) >= runtime.soundfonts.size()) {
            return loia::Unexpected(invalid_error("SoundFont index is out of range"));
        }
        return engrave::SoundFontSelection{*index};
    }
    const auto &name = loia::get<loia::String>(selection);
    const auto normalized = engrave::fs::lexically_normal(name);
    const auto abs = engrave::fs::absolute(name);
    for (usize i = 0; i < runtime.soundfonts.size(); ++i) {
        const auto &font = runtime.soundfonts[i];
        const auto source_abs = engrave::fs::absolute(font.source);
        if (engrave::fs::path_equal(name, font.source) || engrave::fs::path_equal(normalized, engrave::fs::lexically_normal(font.source)) ||
            (abs && source_abs &&
             engrave::fs::path_equal(engrave::fs::lexically_normal(*abs), engrave::fs::lexically_normal(*source_abs))) ||
            engrave::fs::path_equal(name, font.copy)) {
            return engrave::SoundFontSelection{static_cast<i32>(i)};
        }
    }
    for (usize i = 0; i < runtime.soundfonts.size(); ++i) {
        const auto &file = runtime.soundfonts[i].copy;
        if (name == engrave::fs::filename(file) || name == engrave::fs::stem(file)) {
            return engrave::SoundFontSelection{static_cast<i32>(i)};
        }
    }
    return loia::Unexpected(host_error(HostErrorCode::NOT_FOUND, loia::format("no SoundFont named '{}'", name)));
}

Result<engrave::AudioOptions> effective_mix(engrave::Document &document, const ExportRequest &request, const RuntimeOptions &runtime) {
    auto result = request.audio_options;
    auto defaults_bridged = engine_eh::audio_tracks(document, result.score);
    if (!defaults_bridged) return loia::Unexpected(loia::move(defaults_bridged.error()));
    if (!*defaults_bridged) return loia::Unexpected(api_error(defaults_bridged->error()));
    const auto &defaults = **defaults_bridged;
    if (defaults.tracks.size() > 256) return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "audio track count exceeds 256"));
    result.master_volume_db = result.master_volume_db.value_or(defaults.master.volume_db);
    result.master_balance = result.master_balance.value_or(defaults.master.balance);
    HashSet<i32> seen;
    for (const auto &track : result.tracks) {
        if (!seen.insert(track.track).second) return loia::Unexpected(invalid_error("duplicate audio track"));
        if (loia::none_of(defaults.tracks.begin(), defaults.tracks.end(), [&](const auto &t) { return t.track == track.track; })) {
            return loia::Unexpected(invalid_error("audio track is out of range"));
        }
    }
    auto overrides = loia::move(result.tracks);
    result.tracks.clear();
    result.tracks.reserve(defaults.tracks.size());
    for (const auto &track : defaults.tracks) {
        engrave::AudioTrackOptions effective;
        effective.track = track.track;
        effective.volume_db = track.mix.volume_db;
        effective.balance = track.mix.balance;
        effective.mute = track.mix.mute;
        effective.solo = track.mix.solo;
        auto found = loia::find_if(overrides.begin(), overrides.end(), [&](const auto &t) { return t.track == track.track; });
        if (found != overrides.end()) {
            if (found->volume_db) effective.volume_db = found->volume_db;
            if (found->balance) effective.balance = found->balance;
            if (found->mute.has_value()) effective.mute = found->mute;
            if (found->solo.has_value()) effective.solo = found->solo;
            auto sf = resolve_soundfont(found->soundfont, runtime);
            if (!sf) return loia::Unexpected(loia::move(sf.error()));
            effective.soundfont = loia::move(*sf);
            effective.preset = found->preset;
        }
        result.tracks.push_back(loia::move(effective));
    }
    return result;
}
} // namespace

Result<ExportRequest> decode_export(const Json &j) {
    auto destination_error = [&](HostError error) -> Result<ExportRequest> {
        if (const auto p = j["path"].try_str()) {
            error.message = destination_message(*p, error.message);
        }
        return loia::Unexpected(loia::move(error));
    };
    auto parsed = loia::from_json_dom<ScoreExportWire>(j);
    if (!parsed) return destination_error(detail::decode_error(parsed.error()));
    auto &wire = *parsed;

    ExportRequest result;
    result.document = loia::move(wire.document);
    if (wire.expected_revision.has_value()) result.expected_revision = wire.expected_revision.value().value;

    const auto fmt = wire.format;
    result.destination.directory = fmt == ExportFormatWire::PNG || fmt == ExportFormatWire::SVG;
    if (!engrave::fs::is_valid_utf8(wire.path)) return destination_error(invalid_error("path is not valid UTF-8"));
    result.destination.path = wire.path;
    result.destination.requested_path = loia::move(wire.path);
    if (result.destination.path.empty()) return destination_error(invalid_error("destination path is empty"));

    const ExportOptionsWire *opts = wire.options ? &*wire.options : nullptr;
    if (opts) {
        if (auto ok = check_export_options_for_format(*opts, fmt); !ok) return destination_error(loia::move(ok.error()));
    }

    engrave::ScoreSel selection{};
    if (wire.excerpt.has_value()) selection.excerpt = wire.excerpt.value();

    if (const auto score_fmt = score_format(fmt)) {
        result.kind = ExportKind::SCORE;
        auto &o = result.score_options;
        o.score = selection;
        o.format = *score_fmt;
        if (opts) {
            if (opts->midi_expand_repeats.has_value()) o.midi_expand_repeats = opts->midi_expand_repeats.value();
            if (opts->midi_rpns.has_value()) o.midi_rpns = opts->midi_rpns.value();
            if (opts->native_version.has_value()) o.native_version = opts->native_version.value();
        }
    } else if (const auto render_fmt = render_format(fmt)) {
        result.kind = ExportKind::RENDER;
        auto &o = result.render_options;
        o.score = selection;
        o.format = *render_fmt;
        if (opts) {
            if (opts->first_page.has_value()) o.first_page = opts->first_page.value();
            if (opts->last_page.has_value()) o.last_page = opts->last_page.value();
            if (opts->dpi.has_value()) o.dpi = opts->dpi.value();
        }
        if (o.format == engrave::RenderFormat::PNG) {
            const bool transparent = opts && opts->transparent.has_value() ? opts->transparent.value() : false;
            o.background = !transparent;
            o.transparent = false;
        }
        if (opts) {
            if (opts->background.has_value()) o.background = opts->background.value();
            if (opts->transparent.has_value()) o.transparent = opts->transparent.value();
        }
        if (o.last_page != -1 && o.last_page < o.first_page) return destination_error(invalid_error("last_page precedes first_page"));
    } else if (const auto audio_fmt = audio_format(fmt)) {
        result.kind = ExportKind::AUDIO;
        auto &o = result.audio_options;
        o.score = selection;
        o.format = *audio_fmt;
        if (opts) {
            if (opts->bitrate_kbps.has_value()) o.bitrate_kbps = opts->bitrate_kbps.value();
            if (opts->bit_depth.has_value()) o.bit_depth = opts->bit_depth.value();
            if (opts->use_repeats.has_value()) o.use_repeats = opts->use_repeats.value();
            if (opts->reverb.has_value()) o.reverb = opts->reverb.value();
            if (opts->reverb_send.has_value()) o.reverb_send = opts->reverb_send.value();
            if (opts->sample_rate.has_value()) o.sample_rate = opts->sample_rate.value();
            if (opts->master_volume_db.has_value()) o.master_volume_db = opts->master_volume_db.value();
            if (opts->master_balance.has_value()) o.master_balance = opts->master_balance.value();
            if (opts->tracks.has_value()) {
                for (const auto &t : opts->tracks.value()) {
                    engrave::AudioTrackOptions track;
                    track.track = t.track;
                    if (t.volume_db.has_value()) track.volume_db = t.volume_db.value();
                    if (t.balance.has_value()) track.balance = t.balance.value();
                    if (t.mute.has_value()) track.mute = t.mute.value();
                    if (t.solo.has_value()) track.solo = t.solo.value();
                    if (t.preset.has_value()) track.preset = t.preset.value();
                    if (t.soundfont.has_value()) {
                        if (const auto *idx = loia::get_if<i32>(&t.soundfont.value())) {
                            track.soundfont = engrave::SoundFontSelection{*idx};
                        } else {
                            track.soundfont = engrave::SoundFontSelection{loia::get<loia::String>(t.soundfont.value())};
                        }
                    }
                    o.tracks.push_back(loia::move(track));
                }
            }
        }
    } else {
        result.kind = ExportKind::POSITIONS;
        result.position_score = selection;
        result.position_kind = fmt == ExportFormatWire::MEASURE_POSITIONS ? engrave::PositionKind::MEASURE : engrave::PositionKind::SEGMENT;
    }
    return result;
}

Json encode(const Artifact &artifact) {
    return loia::to_json_dom(ArtifactWire{artifact.mime, detail::path_text(artifact.path), artifact.size});
}

namespace {
// The PNG renderer deflates a multi-page call's pages in parallel; the batch
// bounds how many encoded pages are held before write() checks the budget.
constexpr i32 png_batch_pages = 16;
// Bytes of one reported artifact path; the report preflight budgets for paths up to this size.
constexpr usize artifact_path_max_bytes = 4096;
constexpr i64 render_max_pages = 4096;

struct Staged {
    loia::String source;
    Artifact artifact;
};

struct StagingCleanup {
    loia::String stage;
    bool hooks = false;

    explicit StagingCleanup(bool hooks) : hooks(hooks) {}

    StagingCleanup(const StagingCleanup &) = delete;
    StagingCleanup &operator=(const StagingCleanup &) = delete;

    ~StagingCleanup() {
        loia::Optional<loia::IoError> err;
        if (hooks && !stage.empty()) {
            if (const auto barrier = loia::env::get("ENGRAVE_MCP_TEST_CLEANUP_BARRIER")) {
                loia::eprintln("CLEANUP_BLOCKED");
                while (!engrave::fs::exists(*barrier)) loia::this_thread::sleep_for(loia::Duration::ms(1));
            }
        }
        if (hooks && !stage.empty() && loia::env::has("ENGRAVE_MCP_TEST_FAIL_CLEANUP")) {
            err = loia::IoError{.code = loia::IoErrorCode::PermissionDenied, .message = "Permission denied"};
        } else if (!stage.empty()) {
            if (auto removed = engrave::fs::remove_all(stage); !removed) {
                err = loia::move(removed.error());
            }
        }
        if (err) {
            publication_gate.cleanup_failures.fetch_add(1, loia::MemoryOrder::AcqRel);
            terminal_diagnostic(loia::format("staging cleanup failed: {}: {}\n", stage, err->message));
        }
    }
};

// One export's destination, staging, cancellation polls and publication. Only
// one thread uses it at a time: the owner, then (for audio) the audio lane.
struct ExportContext {
    ExportContext(const ExportRequest &request, const ExportLimits &limits, loia::TimePoint submitted)
        : request(request), limits(limits), submitted(submitted), hooks(test_hooks_enabled()), cleanup(hooks) {}

    ExportRequest request;
    ExportLimits limits;
    loia::TimePoint submitted;
    bool hooks;
    loia::String destination;
    StagingCleanup cleanup;
    loia::Vec<Staged> staged;
    loia::Vec<Artifact> artifacts;
    loia::Vec<engrave::ExportWarning> warnings;
    u64 total = 0;
    bool test_deadline = false;
    bool conversion_entered = false;
    bool audio_running = false;
    bool audio_held = false;
    bool external_visible_paths = false;
    i32 cancellation_polls = 0;

    loia::Unexpected<HostError> fail(HostError error, FnRef<bool()> cancelled) {
        if (hooks && !artifacts.empty() && loia::env::has("ENGRAVE_MCP_TEST_THROW_ERROR_REPORT")) {
            return with_artifacts(host_error(HostErrorCode::ENGINE_FAILURE, "Injected error report construction failure"));
        }
        if (error.code == HostErrorCode::IO) {
            error = with_destination(loia::move(error), request.destination.requested_path);
        } else {
            error.message.resize(utf8_prefix(error.message, diagnostic_max_bytes));
        }
        if (error.code == HostErrorCode::CANCELLED && !cancelled()) {
            error = host_error(HostErrorCode::DEADLINE_EXCEEDED, "export deadline exceeded");
        }
        return with_artifacts(loia::move(error));
    }

    loia::Unexpected<HostError> with_artifacts(HostError error) const {
        if (!external_visible_paths) {
            for (const auto &a : artifacts) error.published_artifacts.push_back(detail::path_text(a.path));
        }
        return loia::Unexpected(loia::move(error));
    }

    loia::Unexpected<HostError> invalid_destination(loia::StrView reason, FnRef<bool()> cancelled) {
        return fail(invalid_error(destination_message(request.destination.requested_path, reason)), cancelled);
    }

    loia::Unexpected<HostError> path_error(const OutputPathError &error, FnRef<bool()> cancelled) {
        if (error.io) return fail(host_error(HostErrorCode::IO, error.message), cancelled);
        return invalid_destination(error.message, cancelled);
    }

    Result<void> check(FnRef<bool()> cancelled) const {
        if (cancelled()) return loia::Unexpected(host_error(HostErrorCode::CANCELLED, "live export cancelled"));
        if (test_deadline || ExportTiming::Clock::now() - submitted >= limits.deadline) {
            return loia::Unexpected(host_error(HostErrorCode::DEADLINE_EXCEEDED, "export deadline exceeded"));
        }
        return {};
    }

    HostError invalid_resolved_error() const {
        // Preserve the well-formed JSON request, including its separators;
        // never convert the unrepresentable resolved path for diagnostics.
        return invalid_error(
            destination_message(request.destination.requested_path,
                                "resolves to a path that is not valid UTF-8; use a destination with a UTF-8 resolved path"));
    }

    Result<void> validate_report_path(loia::StrView path) const {
        if (!valid_utf8(detail::path_text(path))) return loia::Unexpected(invalid_resolved_error());
        return {};
    }

    Result<void> check_artifact_path(loia::StrView path) const {
        if (detail::path_text(path).size() > artifact_path_max_bytes) {
            return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT,
                                               destination_message(request.destination.requested_path, "artifact path exceeds limit")));
        }
        return {};
    }

    // Validates the destination and creates the staging directory. Errors are
    // already passed through fail().
    Result<void> stage(FnRef<bool()> cancelled) {
        if (auto ok = check(cancelled); !ok) return fail(loia::move(ok.error()), cancelled);
        if (auto ok = validate_output_path_syntax(request.destination.path); !ok) return invalid_destination(ok.error(), cancelled);
        // Resolve existing prefixes and check their encoding before creating directories.
        if (request.destination.directory) {
            const auto status = output_path_status(request.destination.path);
            if (!status) return path_error(status.error(), cancelled);
            if (status->exists() && !status->is_directory()) return invalid_destination("destination must be a directory", cancelled);
            auto abs = engrave::fs::absolute(request.destination.path);
            if (!abs) {
                if (abs.error().code == engrave::fs::ErrorCode::InvalidUtf8) return fail(invalid_resolved_error(), cancelled);
                return fail(host_error(HostErrorCode::IO, abs.error().message), cancelled);
            }
            auto resolved = engrave::fs::weakly_canonical(*abs);
            if (!resolved) {
                if (resolved.error().code == engrave::fs::ErrorCode::InvalidUtf8) return fail(invalid_resolved_error(), cancelled);
                return fail(host_error(HostErrorCode::IO, resolved.error().message), cancelled);
            }
            destination = loia::move(*resolved);
        } else {
            auto path = normalize_output_path(request.destination.path);
            if (!path) return path_error(path.error(), cancelled);
            destination = loia::move(*path);
        }
        if (auto ok = validate_report_path(destination); !ok) return fail(loia::move(ok.error()), cancelled);
        if (auto ok = validate_output_path_syntax(destination); !ok) return invalid_destination(ok.error(), cancelled);
        if (!request.destination.directory) {
            const auto status = output_path_status(destination);
            if (!status) return path_error(status.error(), cancelled);
            if (status->is_directory()) return invalid_destination("file destination is a directory", cancelled);
        }
        const auto directory = request.destination.directory ? destination : loia::String(engrave::fs::parent_path(destination));
        if (auto ok = require_output_directory(directory); !ok) return path_error(ok.error(), cancelled);
        if (hooks && loia::env::has("ENGRAVE_MCP_TEST_FAIL_STAGING")) {
            return fail(host_error(HostErrorCode::IO, "Injected staging directory failure"), cancelled);
        }
        auto stage_dir = create_private_directory(directory);
        if (!stage_dir) return fail(host_error(HostErrorCode::IO, stage_dir.error().message), cancelled);
        cleanup.stage = loia::move(*stage_dir);
        return {};
    }

    Result<void> write(loia::StrView name, loia::StrView mime, loia::Span<const u8> bytes, FnRef<bool()> cancelled, ExportTiming &timing) {
        if (auto ok = check(cancelled); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto start = ExportTiming::Clock::now();
        if (bytes.empty()) return loia::Unexpected(host_error(HostErrorCode::ENGINE_FAILURE, "export produced an empty artifact"));
        if (bytes.size() > limits.output_bytes - total) {
            return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "export exceeds output byte limit"));
        }
        const auto target = request.destination.directory ? engrave::fs::join(destination, name) : destination;
        if (auto ok = check_artifact_path(target); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto path = engrave::fs::join(cleanup.stage, name);
        const auto written = engrave::fs::write_file_bytes(path, bytes);
        if (!written) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot write staged output"));
        const auto sz = engrave::fs::file_size(path);
        if (!sz || *sz != bytes.size()) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot write staged output"));
        total += bytes.size();
        staged.push_back({loia::move(path), {loia::String(mime), target, bytes.size()}});
        timing.add("encode_write", start);
        return {};
    }

    // The engine's cancellation callback, including the path-keyed test holds.
    bool poll(FnRef<bool()> cancelled) {
        if (hooks) {
            const auto &test_path = request.destination.path;
            if (test_path.contains(".test-470-") && !conversion_entered) {
                const bool converting = test_path.contains("converting");
                const auto progress = engrave::testing::write470_progress();
                if (progress.stage == (converting ? engrave::testing::Write470Progress::Stage::CONVERTING :
                                                    engrave::testing::Write470Progress::Stage::SERIALIZING) &&
                    progress.units >= 2) {
                    conversion_entered = true;
                    loia::eprintln("WRITE470_{} units={}", converting ? "CONVERTING" : "SERIALIZING", progress.units);
                    test_deadline = test_path.contains("deadline");
                    while (!test_deadline && !cancelled()) loia::this_thread::sleep_for(loia::Duration::ms(1));
                    loia::eprintln("WRITE470_RETURN units={} error=Cancelled", progress.units);
                }
            }
            if (test_path.contains(".test-live-noncooperative")) {
                loia::eprintln("LIVE_NONCOOPERATIVE");
                if (loia::env::has("ENGRAVE_MCP_TEST_OWNER_UNTIL_WRITE_FAILURE")) {
                    auto gate = publication_gate.state.lock();
                    publication_gate.state_cv.wait(gate, [] { return publication_gate.closing.load(loia::MemoryOrder::Acquire); });
                    loia::eprintln("OWNER_OBSERVED_WRITE_FAILURE");
                } else if (const auto barrier = loia::env::get("ENGRAVE_MCP_TEST_NONCOOPERATIVE_BARRIER"); barrier && !barrier->empty()) {
                    while (!engrave::fs::exists(*barrier)) loia::this_thread::sleep_for(loia::Duration::ms(1));
                } else if (const auto delay = loia::env::get("ENGRAVE_MCP_TEST_NONCOOPERATIVE_MS")) {
                    if (const auto parsed = loia::from_chars<i64>(*delay)) {
                        loia::this_thread::sleep_for(loia::Duration::ms(*parsed));
                    }
                } else {
                    loia::this_thread::sleep_for(loia::Duration::s(30));
                }
            }
            if (test_path.contains(".test-live-cancel") && ++cancellation_polls == (request.kind == ExportKind::RENDER ? 2 : 8)) {
                loia::eprintln("LIVE_CANCEL_POLL");
                while (!cancelled()) loia::this_thread::sleep_for(loia::Duration::ms(1));
            }
            // Holds a running audio render (never its owner-thread setup) until
            // "<destination>.release" exists or the export is cancelled.
            if (audio_running && !audio_held && test_path.contains(".test-audio-hold")) {
                audio_held = true;
                loia::eprintln("AUDIO_LANE_HOLD {}", detail::path_text(engrave::fs::filename(destination)));
                const auto release = destination + ".release";
                while (!engrave::fs::exists(release) && !cancelled()) loia::this_thread::sleep_for(loia::Duration::ms(1));
            }
        }
        return test_deadline || cancelled() || ExportTiming::Clock::now() - submitted >= limits.deadline;
    }

    Result<Json> publish(u64 source_revision, FnRef<bool()> cancelled, ExportTiming &timing,
                         loia::Optional<BeginPublication> begin_publication, loia::Vec<loia::String> *visible_paths) {
        // Preflight both complete and worst-case partial reports before any rename.
        Json all = make_array(), paths = make_array();
        for (const auto &file : staged) {
            if (auto ok = validate_report_path(file.artifact.path); !ok) return fail(loia::move(ok.error()), cancelled);
            json_push(all, encode(file.artifact));
            json_push(paths, detail::path_text(file.artifact.path));
        }
        const auto revision = loia::format("{}", source_revision);
        Json success =
            json_obj({{"ok", true}, {"source_revision", revision}, {"artifacts", loia::move(all)}, {"export_warnings", encode(warnings)}});
        // Export exceptions below are bounded to our 16 KiB diagnostic cap,
        // not the schema's larger message ceiling. Control bytes maximize JSON
        // escaping, including the duplicated text form.
        Json partial = json_obj({{"ok", false},
                                 {"error", json_obj({{"code", json_enum_name(HostErrorCode::ENGINE_FAILURE)},
                                                     {"message", loia::String::repeated('\1', diagnostic_max_bytes)},
                                                     {"published_artifacts", loia::move(paths)}})}});
        const auto report_start = ExportTiming::Clock::now();
        const auto report_bytes = loia::max(export_report_bound(success), export_report_bound(partial));
        timing.add("report_preflight", report_start);
        usize report_limit = transport_response_limit;
        if (hooks) {
            if (const auto limit = loia::env::get("ENGRAVE_MCP_TEST_REPORT_LIMIT")) {
                if (const auto parsed = loia::from_chars<usize>(*limit)) report_limit = *parsed;
            }
            loia::eprintln("PUBLICATION_REPORT_BOUND {}", report_bytes);
        }
        if (report_bytes > report_limit) {
            return fail(host_error(HostErrorCode::RESOURCE_LIMIT, "export artifact report exceeds transport budget"), cancelled);
        }
        // All rendering and staging succeeds before any file becomes visible.
        if (auto ok = check(cancelled); !ok) return fail(loia::move(ok.error()), cancelled);
        // Pre-allocate all post-visibility storage before committing publication.
        external_visible_paths = visible_paths != nullptr;
        if (!artifacts.try_reserve(staged.size())) {
            return fail(host_error(HostErrorCode::RESOURCE_LIMIT, "insufficient memory to reserve artifact table"), cancelled);
        }
        loia::Vec<loia::String> prepared_paths;
        if (visible_paths) {
            if (!visible_paths->try_reserve(staged.size()) || !prepared_paths.try_reserve(staged.size())) {
                return fail(host_error(HostErrorCode::RESOURCE_LIMIT, "insufficient memory to reserve artifact path table"), cancelled);
            }
            for (const auto &file : staged) {
                loia::ignore = prepared_paths.try_push_back(detail::path_text(file.artifact.path));
            }
        }
        // Atomically exclude watchdog termination before the first visible file.
        // Once committed, even slow publication must finish and report its subset.
        if (hooks) {
            if (const auto barrier = loia::env::get("ENGRAVE_MCP_TEST_ADMISSION_BARRIER")) {
                loia::eprintln("PUBLICATION_READY");
                while (!engrave::fs::exists(*barrier)) loia::this_thread::sleep_for(loia::Duration::ms(1));
            }
        }
        if (begin_publication) {
            const auto admitted = (*begin_publication)(
                [&] { return test_deadline || ExportTiming::Clock::now() - submitted >= limits.deadline; }, success, report_bytes);
            if (admitted == PublicationAdmission::CANCELLED) {
                // Gate rejection is cancellation/closing/watchdog, never deadline expiry;
                // bypass fail()'s !cancelled() -> DeadlineExceeded rewrite in case
                // cancel_before_publication arrived ahead of cancel->emit().
                return with_artifacts(host_error(HostErrorCode::CANCELLED, "export cancelled before publication"));
            }
            if (admitted == PublicationAdmission::DEADLINE_EXCEEDED) {
                return with_artifacts(host_error(HostErrorCode::DEADLINE_EXCEEDED, "export deadline exceeded"));
            }
            if (admitted == PublicationAdmission::PREPARE_FAILED) {
                return with_artifacts(host_error(HostErrorCode::RESOURCE_LIMIT, "insufficient memory to prepare export report"));
            }
        }
        for (auto &file : staged) {
            auto start = ExportTiming::Clock::now();
            auto published = publish_output(file.source, file.artifact.path, [&]() -> loia::IoResult<void> {
                // Runs immediately after rename, before even directory fsync.
                static_assert(loia::is_nothrow_move_constructible_v<Artifact>);
                artifacts.push_back(loia::move(file.artifact));
                if (visible_paths) visible_paths->push_back(loia::move(prepared_paths[artifacts.size() - 1]));
                if (hooks) {
                    if (const auto after = loia::env::get("ENGRAVE_MCP_TEST_THROW_AFTER_RENAME")) {
                        if (const auto parsed = loia::from_chars<usize>(*after); parsed && artifacts.size() == *parsed) {
                            return loia::Unexpected(
                                loia::IoError{.code = loia::IoErrorCode::Io, .message = "Injected post-rename failure"});
                        }
                    }
                }
                return {};
            });
            if (!published) return fail(host_error(HostErrorCode::IO, published.error().io.message), cancelled);
            timing.add("publish", start);
        }
        return success;
    }
};

const char *audio_mime(engrave::AudioFormat format) {
    switch (format) {
        case engrave::AudioFormat::WAV: return "audio/wav";
        case engrave::AudioFormat::FLAC: return "audio/flac";
        case engrave::AudioFormat::OPUS: return "audio/ogg";
        case engrave::AudioFormat::MP3: return "audio/mpeg";
    }
    assert(false);
    loia::unreachable();
}
} // namespace

struct PreparedAudioExport::State {
    State(const ExportRequest &request, const ExportLimits &limits, loia::TimePoint submitted) : context(request, limits, submitted) {}

    ExportContext context;
    u64 limit = 0;
    u64 source_revision = 0;
    const char *mime = "";
    // Last member: the engine render is gone before staging cleanup runs.
    loia::Optional<engrave::PreparedAudio> audio;
};

PreparedAudioExport::PreparedAudioExport(loia::Box<State> state) noexcept : state(loia::move(state)) {}

PreparedAudioExport::PreparedAudioExport(PreparedAudioExport &&) noexcept = default;
PreparedAudioExport &PreparedAudioExport::operator=(PreparedAudioExport &&) noexcept = default;
PreparedAudioExport::~PreparedAudioExport() = default;

Result<PreparedAudioExport> prepare_audio_export(engrave::Document &document, const ExportRequest &request, const ExportLimits &limits,
                                                 FnRef<bool()> cancelled, loia::TimePoint submitted, ExportTiming &timing,
                                                 const RuntimeOptions &runtime) {
    if (request.kind != ExportKind::AUDIO) return loia::Unexpected(host_error(HostErrorCode::ENGINE_FAILURE, "not an audio export"));
    auto state = loia::make_box<PreparedAudioExport::State>(request, limits, submitted);
    auto &context = state->context;
    if (auto ok = context.stage(cancelled); !ok) return loia::Unexpected(loia::move(ok.error()));
    const auto start = ExportTiming::Clock::now();
    auto options_res = effective_mix(document, context.request, runtime);
    if (!options_res) return context.fail(loia::move(options_res.error()), cancelled);
    auto options = loia::move(*options_res);
    if (options.sample_rate && options.sample_rate != runtime.audio_sample_rate) {
        return context.fail(host_error(HostErrorCode::UNSUPPORTED, "audio sample rate differs from the engine rate"), cancelled);
    }
    // The engine derives playback duration and checks its global projection
    // after the cancellable model build. Do not ask outline() for it:
    // outline also scans lyrics/metadata without cancellation. Per-request
    // byte quotas below are enforced by the encoder as it writes.
    if (auto ok = context.check(cancelled); !ok) return context.fail(loia::move(ok.error()), cancelled);
    state->limit = audio_file_budget(limits.output_bytes);
    options.max_bytes = state->limit;
    options.max_write_bytes = audio_write_budget(state->limit);
    // prepare_audio polls this during setup only and keeps no copy.
    const auto poll = [&] { return context.poll(cancelled); };
    options.cancelled = engrave::FnRef<bool()>(poll);
    auto prepared_bridged = engine_eh::prepare_audio(document, options);
    if (!prepared_bridged) return context.fail(loia::move(prepared_bridged.error()), cancelled);
    if (!*prepared_bridged) return context.fail(api_error(prepared_bridged->error()), cancelled);
    auto &prepared = *prepared_bridged;
    state->source_revision = prepared->source_revision();
    state->mime = audio_mime(options.format);
    state->audio.emplace(loia::move(*prepared));
    timing.add("engine_call", start);
    return PreparedAudioExport(loia::move(state));
}

Result<Json> finish_audio_export(PreparedAudioExport prepared, FnRef<bool()> cancelled, ExportTiming &timing,
                                 loia::Optional<BeginPublication> begin_publication, loia::Vec<loia::String> *visible_paths) {
    auto state_opt = loia::move(prepared.state);
    if (!state_opt || !(*state_opt)->audio) {
        return loia::Unexpected(host_error(HostErrorCode::ENGINE_FAILURE, "audio export is not prepared"));
    }
    auto &state = *state_opt;
    auto &context = state->context;
    if (auto ok = context.check(cancelled); !ok) return context.fail(loia::move(ok.error()), cancelled);
    const auto start = ExportTiming::Clock::now();
    const auto path = engrave::fs::join(context.cleanup.stage, "output");
    context.audio_running = true;
    const auto poll = [&] { return context.poll(cancelled); };
    auto audio_bridged = engine_eh::run_audio(*state->audio, path, engrave::FnRef<bool()>(poll));
    context.audio_running = false;
    // Frees the Engine's audio render before any publication or report.
    state->audio.reset();
    if (!audio_bridged) return context.fail(loia::move(audio_bridged.error()), cancelled);
    if (!*audio_bridged) return context.fail(api_error(audio_bridged->error()), cancelled);
    auto &audio = *audio_bridged;
    const auto size = engrave::fs::file_size(path);
    if (!size || !audio->bytes || audio->bytes > state->limit || *size != audio->bytes) {
        return context.fail(host_error(HostErrorCode::ENGINE_FAILURE, "invalid audio byte count"), cancelled);
    }
    timing.add("engine_call", start);
    if (auto ok = context.check_artifact_path(context.destination); !ok) return context.fail(loia::move(ok.error()), cancelled);
    context.staged.push_back({path, {state->mime, context.destination, audio->bytes}});
    return context.publish(state->source_revision, cancelled, timing, begin_publication, visible_paths);
}

Result<Json> live_export(engrave::Document &document, const ExportRequest &request, const ExportLimits &limits, FnRef<bool()> cancelled,
                         loia::TimePoint submitted, ExportTiming &timing, const RuntimeOptions &runtime,
                         loia::Optional<BeginPublication> begin_publication, loia::Vec<loia::String> *visible_paths) {
    if (request.kind == ExportKind::AUDIO) {
        auto prepared = prepare_audio_export(document, request, limits, cancelled, submitted, timing, runtime);
        if (!prepared) return loia::Unexpected(loia::move(prepared.error()));
        return finish_audio_export(loia::move(*prepared), cancelled, timing, begin_publication, visible_paths);
    }
    ExportContext context(request, limits, submitted);
    if (auto ok = context.stage(cancelled); !ok) return loia::Unexpected(loia::move(ok.error()));
    auto fail = [&](HostError error) { return context.fail(loia::move(error), cancelled); };
    auto write = [&](loia::StrView name, loia::StrView mime, loia::Span<const u8> bytes) {
        return context.write(name, mime, bytes, cancelled, timing);
    };
    const auto poll = [&] { return context.poll(cancelled); };
    engrave::CaptureOptions capture;
    capture.max_bytes = limits.output_bytes;
    capture.cancelled = engrave::FnRef<bool()>(poll);
    if (request.kind == ExportKind::SCORE) {
        auto start = ExportTiming::Clock::now();
        auto options = request.score_options;
        options.capture = capture;
        auto output_bridged = engine_eh::export_score_with_warnings(document, options);
        if (!output_bridged) return fail(loia::move(output_bridged.error()));
        if (!*output_bridged) return fail(api_error(output_bridged->error()));
        auto &output = *output_bridged;
        timing.add("engine_call", start);
        context.warnings = loia::move(output->warnings);
        const char *mime = "audio/midi";
        switch (options.format) {
            case engrave::Format::MSCX: mime = "application/vnd.musescore.mscx+xml"; break;
            case engrave::Format::MSCZ: mime = "application/vnd.musescore"; break;
            case engrave::Format::MUSIC_XML: mime = "application/vnd.recordare.musicxml+xml"; break;
            case engrave::Format::MXL: mime = "application/vnd.recordare.musicxml"; break;
            default: break;
        }
        if (auto ok = write("output", mime, output->bytes); !ok) return fail(loia::move(ok.error()));
    } else if (request.kind == ExportKind::POSITIONS) {
        auto start = ExportTiming::Clock::now();
        auto positions_bridged = engine_eh::positions(document, request.position_kind, request.position_score, capture);
        if (!positions_bridged) return fail(loia::move(positions_bridged.error()));
        if (!*positions_bridged) return fail(api_error(positions_bridged->error()));
        auto &positions = *positions_bridged;
        timing.add("engine_call", start);
        start = ExportTiming::Clock::now();
        auto bytes = position_json(*positions, capture);
        if (!bytes) return fail(loia::move(bytes.error()));
        timing.add("encode_write", start);
        if (auto ok = write("output", "application/json", *bytes); !ok) return fail(loia::move(ok.error()));
    } else {
        auto start = ExportTiming::Clock::now();
        auto count_bridged = engine_eh::page_count(document, request.render_options.score);
        if (!count_bridged) return fail(loia::move(count_bridged.error()));
        if (!*count_bridged) return fail(api_error(count_bridged->error()));
        const auto count = **count_bridged;
        auto options = request.render_options;
        options.cancelled = capture.cancelled;
        const auto last = options.last_page < 0 ? count - 1 : options.last_page;
        if (options.first_page >= count || last >= count) return fail(invalid_error("render page range is outside the score"));
        if (static_cast<i64>(last) - options.first_page + 1 > render_max_pages) {
            return fail(host_error(HostErrorCode::RESOURCE_LIMIT, "too many output pages"));
        }
        timing.add("engine_call", start);
        if (options.format == engrave::RenderFormat::PDF) {
            if (auto ok = context.check(cancelled); !ok) return fail(loia::move(ok.error()));
            start = ExportTiming::Clock::now();
            options.max_bytes = limits.output_bytes - context.total;
            auto output_bridged = engine_eh::render(document, options);
            if (!output_bridged) return fail(loia::move(output_bridged.error()));
            if (!*output_bridged) return fail(api_error(output_bridged->error()));
            auto &output = *output_bridged;
            timing.add("engine_call", start);
            if (auto ok = write("output", "application/pdf", output->document); !ok) return fail(loia::move(ok.error()));
        } else {
            const bool png = options.format == engrave::RenderFormat::PNG;
            const i32 batch = png ? png_batch_pages : 1;
            for (auto page = options.first_page; page <= last; page += batch) {
                if (auto ok = context.check(cancelled); !ok) return fail(loia::move(ok.error()));
                start = ExportTiming::Clock::now();
                options.first_page = page;
                options.last_page = loia::min(last, page + batch - 1);
                options.max_bytes = limits.output_bytes - context.total;
                auto output_bridged = engine_eh::render(document, options);
                if (!output_bridged) return fail(loia::move(output_bridged.error()));
                if (!*output_bridged) return fail(api_error(output_bridged->error()));
                auto &output = *output_bridged;
                timing.add("engine_call", start);
                if (output->pages.size() != static_cast<usize>(options.last_page - page + 1)) {
                    return fail(host_error(HostErrorCode::ENGINE_FAILURE, "renderer returned invalid page count"));
                }
                for (usize i = 0; i < output->pages.size(); ++i) {
                    const auto page_number = page + static_cast<i32>(i) + 1;
                    const auto name = loia::format("page-{:04d}{}", page_number, png ? ".png" : ".svg");
                    if (auto ok = write(name, png ? "image/png" : "image/svg+xml", output->pages[i]); !ok) {
                        return fail(loia::move(ok.error()));
                    }
                    loia::Vec<u8>().swap(output->pages[i]);
                }
            }
        }
    }
    return context.publish(document.revision(), cancelled, timing, begin_publication, visible_paths);
}

} // namespace music::api
