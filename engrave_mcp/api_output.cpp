#include "api_output.h"

#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <system_error>

#include <base/algo.h>
#include <base/box.h>
#include <base/charconv.h>
#include <base/expected.h>
#include <base/fmt.h>
#include <base/json.h>
#include <base/json_reflect.h>
#include <base/optional.h>
#include <base/span.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/sync.h>
#include <base/thread.h>
#include <base/time.h>
#include <base/traits.h>
#include <base/utility.h>
#include <base/vec.h>
#include <engrave/fs.h>
#include <engrave/testing/write470.h>

#include "api_json_internal.h"
#include "audio_budget.h"
#include "containers.h"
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
    base::String mime{};
    base::String path{};
    u64 size = 0;
};

} // namespace music::api::output_wire

namespace base {

template <>
struct JsonMeta<engrave::PositionElement> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<engrave::PositionEvent> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::output_wire::PageSizeWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

template <>
struct JsonMeta<music::api::output_wire::ArtifactWire> {
    static constexpr auto order = JsonFieldOrder::Sorted;
};

} // namespace base

namespace music::api {

namespace {
using detail::ExportFormatWire;
using detail::ExportOptionsWire;
using detail::invalid_error;
using detail::ScoreExportWire;
using output_wire::ArtifactWire;
using output_wire::PageSizeWire;

constexpr usize k_diagnostic_limit = 16384;

// Keep the requested destination and the reason in a bounded, UTF-8-safe
// diagnostic. A very long path is abbreviated in the middle rather than cut
// mid-code-point or truncated before the reason.
base::String destination_message(base::StrView requested, base::StrView reason) {
    constexpr base::StrView prefix = "destination '";
    constexpr base::StrView mid = "': ";
    base::String bounded_reason = reason.size() > 8192 ? utf8_abbrev(reason, 8192) : base::String(reason);
    const auto fixed = prefix.size() + mid.size() + bounded_reason.size();
    if (fixed >= k_diagnostic_limit) {
        const auto allowed = k_diagnostic_limit - prefix.size() - mid.size() - 3;
        return base::String(prefix) + "..." + mid + utf8_abbrev(bounded_reason, allowed);
    }
    base::String result;
    result.reserve(k_diagnostic_limit);
    result.append(prefix);
    result.append(utf8_abbrev(requested, k_diagnostic_limit - fixed));
    result.append(mid);
    result.append(bounded_reason);
    return result;
}

HostError with_destination(HostError error, base::StrView requested) {
    if (error.message.starts_with("destination '")) {
        error.message.resize(utf8_prefix(error.message, k_diagnostic_limit));
    } else {
        error.message = destination_message(requested, error.message);
    }
    return error;
}

// Keep only one position object at a time in the JSON encoder. The engine's
// payload and this byte vector coexist and share the reserved output byte limit.
Result<base::Vec<u8>> position_json(const engrave::Positions &positions, const engrave::CaptureOptions &capture) {
    const auto limit = capture.max_bytes.value_or(std::numeric_limits<u64>::max());
    const auto payload = engrave::position_payload_bytes(positions);
    if (payload > limit) return base::Unexpected(HostError{"ResourceLimit", "position payload exceeds output byte limit"});
    const auto available = limit - payload;
    base::Vec<u8> result;
    auto append = [&](base::StrView part) -> Result<void> {
        if (capture.cancelled && capture.cancelled()) return base::Unexpected(HostError{"Cancelled", "export capture cancelled"});
        if (part.size() > available - result.size()) {
            return base::Unexpected(HostError{"ResourceLimit", "position JSON exceeds output byte limit"});
        }
        const auto *data = reinterpret_cast<const u8 *>(part.data());
        result.append_range(base::Span<const u8>(data, part.size()));
        return {};
    };

    base::JsonWriter writer;
    if (auto ok = append("{\"elements\":["); !ok) return base::Unexpected(base::move(ok.error()));
    bool first = true;
    for (const auto &e : positions.elements) {
        if (!first) {
            if (auto ok = append(","); !ok) return base::Unexpected(base::move(ok.error()));
        }
        first = false;
        writer.clear();
        base::to_json(writer, e);
        if (auto ok = append(writer.view()); !ok) return base::Unexpected(base::move(ok.error()));
    }
    if (auto ok = append("],\"events\":["); !ok) return base::Unexpected(base::move(ok.error()));
    first = true;
    for (const auto &e : positions.events) {
        if (!first) {
            if (auto ok = append(","); !ok) return base::Unexpected(base::move(ok.error()));
        }
        first = false;
        writer.clear();
        base::to_json(writer, e);
        if (auto ok = append(writer.view()); !ok) return base::Unexpected(base::move(ok.error()));
    }
    writer.clear();
    base::to_json(writer, PageSizeWire{positions.page_width, positions.page_height});
    if (auto ok = append("],\"page_size\":"); !ok) return base::Unexpected(base::move(ok.error()));
    if (auto ok = append(writer.view()); !ok) return base::Unexpected(base::move(ok.error()));
    if (auto ok = append("}"); !ok) return base::Unexpected(base::move(ok.error()));
    return result;
}

base::StrView export_format_name(ExportFormatWire fmt) noexcept {
    for (const auto &[name, val] : base::JsonEnum<ExportFormatWire>::table) {
        if (val == fmt) return name;
    }
    assert(false);
    base::unreachable();
}

base::Optional<engrave::Format> score_format(ExportFormatWire fmt) noexcept {
    switch (fmt) {
        case ExportFormatWire::MSCZ: return engrave::Format::MSCZ;
        case ExportFormatWire::MSCX: return engrave::Format::MSCX;
        case ExportFormatWire::MUSIC_XML: return engrave::Format::MUSIC_XML;
        case ExportFormatWire::MXL: return engrave::Format::MXL;
        case ExportFormatWire::MIDI: return engrave::Format::MIDI;
        default: return base::nullopt;
    }
}

base::Optional<engrave::RenderFormat> render_format(ExportFormatWire fmt) noexcept {
    switch (fmt) {
        case ExportFormatWire::PDF: return engrave::RenderFormat::PDF;
        case ExportFormatWire::PNG: return engrave::RenderFormat::PNG;
        case ExportFormatWire::SVG: return engrave::RenderFormat::SVG;
        default: return base::nullopt;
    }
}

base::Optional<engrave::AudioFormat> audio_format(ExportFormatWire fmt) noexcept {
    switch (fmt) {
        case ExportFormatWire::WAV: return engrave::AudioFormat::WAV;
        case ExportFormatWire::FLAC: return engrave::AudioFormat::FLAC;
        case ExportFormatWire::OPUS: return engrave::AudioFormat::OPUS;
        case ExportFormatWire::MP3: return engrave::AudioFormat::MP3;
        default: return base::nullopt;
    }
}

Result<void> check_export_options_for_format(const ExportOptionsWire &opts, ExportFormatWire fmt) {
    const bool is_midi = fmt == ExportFormatWire::MIDI;
    const bool is_native = fmt == ExportFormatWire::MSCX || fmt == ExportFormatWire::MSCZ;
    const bool is_png = fmt == ExportFormatWire::PNG;
    const bool is_render = render_format(fmt).has_value();
    const bool is_audio = audio_format(fmt).has_value();
    const auto unsupported = [&](base::StrView key) -> Result<void> {
        return base::Unexpected(
            invalid_error(base::format("options.{}: unsupported for {}; expected a format-specific option", key, export_format_name(fmt))));
    };
    if (!opts.midi_expand_repeats.is_absent() && !is_midi) return unsupported("midi_expand_repeats");
    if (!opts.midi_rpns.is_absent() && !is_midi) return unsupported("midi_rpns");
    if (!opts.native_version.is_absent() && !is_native) return unsupported("native_version");
    if (!opts.dpi.is_absent() && !is_png) return unsupported("dpi");
    if (!opts.transparent.is_absent() && !is_png) return unsupported("transparent");
    if (!opts.first_page.is_absent() && !is_render) return unsupported("first_page");
    if (!opts.last_page.is_absent() && !is_render) return unsupported("last_page");
    if (!opts.background.is_absent() && !is_render) return unsupported("background");
    if (!opts.bitrate_kbps.is_absent() && !is_audio) return unsupported("bitrate_kbps");
    if (!opts.bit_depth.is_absent() && !is_audio) return unsupported("bit_depth");
    if (!opts.use_repeats.is_absent() && !is_audio) return unsupported("use_repeats");
    if (!opts.master_volume_db.is_absent() && !is_audio) return unsupported("master_volume_db");
    if (!opts.master_balance.is_absent() && !is_audio) return unsupported("master_balance");
    if (!opts.tracks.is_absent() && !is_audio) return unsupported("tracks");
    if (!opts.reverb.is_absent() && !is_audio) return unsupported("reverb");
    if (!opts.reverb_send.is_absent() && !is_audio) return unsupported("reverb_send");
    if (!opts.sample_rate.is_absent() && !is_audio) return unsupported("sample_rate");
    return {};
}

Result<engrave::SoundFontSelection> resolve_soundfont(const engrave::SoundFontSelection &selection, const RuntimeOptions &runtime) {
    if (std::holds_alternative<std::monostate>(selection)) return selection;
    if (const auto *index = std::get_if<i32>(&selection)) {
        if (*index < 0 || static_cast<usize>(*index) >= runtime.soundfonts.size()) {
            return base::Unexpected(invalid_error("SoundFont index is out of range"));
        }
        return engrave::SoundFontSelection{*index};
    }
    const auto &name = std::get<base::String>(selection);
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
    return base::Unexpected(HostError{"NotFound", base::format("no SoundFont named '{}'", name)});
}

Result<engrave::AudioOptions> effective_mix(engrave::Document &document, const ExportRequest &request, const RuntimeOptions &runtime) {
    auto result = request.audio_options;
    auto defaults_res = document.audio_tracks(result.score);
    if (!defaults_res) return base::Unexpected(api_error(defaults_res.error()));
    const auto &defaults = *defaults_res;
    if (defaults.tracks.size() > 256) return base::Unexpected(HostError{"ResourceLimit", "audio track count exceeds 256"});
    result.master_volume_db = result.master_volume_db.value_or(defaults.master.volume_db);
    result.master_balance = result.master_balance.value_or(defaults.master.balance);
    HashSet<i32> seen;
    for (const auto &track : result.tracks) {
        if (!seen.insert(track.track).second) return base::Unexpected(invalid_error("duplicate audio track"));
        if (base::none_of(defaults.tracks.begin(), defaults.tracks.end(), [&](const auto &t) { return t.track == track.track; })) {
            return base::Unexpected(invalid_error("audio track is out of range"));
        }
    }
    auto overrides = base::move(result.tracks);
    result.tracks.clear();
    result.tracks.reserve(defaults.tracks.size());
    for (const auto &track : defaults.tracks) {
        engrave::AudioTrackOptions effective;
        effective.track = track.track;
        effective.volume_db = track.mix.volume_db;
        effective.balance = track.mix.balance;
        effective.mute = track.mix.mute;
        effective.solo = track.mix.solo;
        auto found = base::find_if(overrides.begin(), overrides.end(), [&](const auto &t) { return t.track == track.track; });
        if (found != overrides.end()) {
            if (found->volume_db) effective.volume_db = found->volume_db;
            if (found->balance) effective.balance = found->balance;
            if (found->mute) effective.mute = found->mute;
            if (found->solo) effective.solo = found->solo;
            auto sf = resolve_soundfont(found->soundfont, runtime);
            if (!sf) return base::Unexpected(base::move(sf.error()));
            effective.soundfont = base::move(*sf);
            effective.preset = found->preset;
        }
        result.tracks.push_back(base::move(effective));
    }
    return result;
}
} // namespace

Result<ExportRequest> decode_export(const Json &j) {
    auto destination_error = [&](HostError error) -> Result<ExportRequest> {
        if (const auto p = j["path"].try_str()) {
            error.message = destination_message(*p, error.message);
        }
        return base::Unexpected(base::move(error));
    };
    auto parsed = base::from_json_dom<ScoreExportWire>(j);
    if (!parsed) return destination_error(detail::decode_error(parsed.error()));
    auto &wire = *parsed;

    ExportRequest result;
    result.document = base::move(wire.document);
    if (wire.expected_revision.has_value()) result.expected_revision = wire.expected_revision.value().value;

    const auto fmt = wire.format;
    result.destination.directory = fmt == ExportFormatWire::PNG || fmt == ExportFormatWire::SVG;
    if (!engrave::fs::is_valid_utf8(wire.path)) return destination_error(invalid_error("path is not valid UTF-8"));
    result.destination.path = wire.path;
    result.destination.requested_path = base::move(wire.path);
    if (result.destination.path.empty()) return destination_error(invalid_error("destination path is empty"));

    const ExportOptionsWire *opts = wire.options.try_value();
    if (opts) {
        if (auto ok = check_export_options_for_format(*opts, fmt); !ok) return destination_error(base::move(ok.error()));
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
                        if (const auto *idx = std::get_if<i32>(&t.soundfont.value())) {
                            track.soundfont = engrave::SoundFontSelection{*idx};
                        } else {
                            track.soundfont = engrave::SoundFontSelection{std::get<base::String>(t.soundfont.value())};
                        }
                    }
                    o.tracks.push_back(base::move(track));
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
    return base::to_json_dom(ArtifactWire{artifact.mime, detail::path_text(artifact.path), artifact.size});
}

namespace {
// The PNG renderer deflates a multi-page call's pages in parallel; the batch
// bounds how many encoded pages are held before write() checks the budget.
constexpr i32 k_png_batch_pages = 16;

struct Staged {
    base::String source;
    Artifact artifact;
};

struct StagingCleanup {
    base::String stage;
    bool hooks = false;

    explicit StagingCleanup(bool hooks) : hooks(hooks) {}

    StagingCleanup(const StagingCleanup &) = delete;
    StagingCleanup &operator=(const StagingCleanup &) = delete;

    ~StagingCleanup() {
        std::error_code ec;
        base::String err_msg;
        if (hooks && !stage.empty()) {
            if (const auto *barrier = std::getenv("ENGRAVE_MCP_TEST_CLEANUP_BARRIER")) {
                std::fprintf(stderr, "CLEANUP_BLOCKED\n");
                std::fflush(stderr);
                while (!engrave::fs::exists(barrier)) base::this_thread::sleep_for(base::Duration::ms(1));
            }
        }
        if (hooks && !stage.empty() && std::getenv("ENGRAVE_MCP_TEST_FAIL_CLEANUP")) {
            ec = std::make_error_code(std::errc::permission_denied);
            err_msg = base::String(ec.message());
        } else if (!stage.empty()) {
            if (auto removed = engrave::fs::remove_all(stage); !removed) {
                ec = removed.error().code;
                err_msg = removed.error().message;
            }
        }
        if (ec) {
            publication_gate.cleanup_failures.fetch_add(1, std::memory_order_acq_rel);
            try {
                terminal_diagnostic(base::format("staging cleanup failed: {}: {}\n", stage, err_msg));
            } catch (...) {}
        }
    }
};

// One export's destination, staging, cancellation polls and publication. Only
// one thread uses it at a time: the owner, then (for audio) the audio lane.
struct ExportContext {
    ExportContext(const ExportRequest &request, const ExportLimits &limits, base::TimePoint submitted)
        : request(request), limits(limits), submitted(submitted), hooks(test_hooks_enabled()), cleanup(hooks) {}

    ExportRequest request;
    ExportLimits limits;
    base::TimePoint submitted;
    bool hooks;
    base::String destination;
    StagingCleanup cleanup;
    base::Vec<Staged> staged;
    base::Vec<Artifact> artifacts;
    base::Vec<engrave::ExportWarning> warnings;
    u64 total = 0;
    bool test_deadline = false;
    bool conversion_entered = false;
    bool audio_running = false;
    bool audio_held = false;
    i32 cancellation_polls = 0;

    base::Unexpected<HostError> fail(HostError error, FnRef<bool()> cancelled) {
        if (hooks && !artifacts.empty() && std::getenv("ENGRAVE_MCP_TEST_THROW_ERROR_REPORT")) {
            throw std::runtime_error("Injected error report construction failure");
        }
        if (error.code == "Io") {
            error = with_destination(base::move(error), request.destination.requested_path);
        } else {
            error.message.resize(utf8_prefix(error.message, k_diagnostic_limit));
        }
        if (error.code == "Cancelled" && !cancelled()) error = HostError{"DeadlineExceeded", "export deadline exceeded"};
        return with_artifacts(base::move(error));
    }

    base::Unexpected<HostError> with_artifacts(HostError error) const {
        for (const auto &a : artifacts) error.published_artifacts.push_back(detail::path_text(a.path));
        return base::Unexpected(base::move(error));
    }

    base::Unexpected<HostError> invalid_destination(base::StrView reason, FnRef<bool()> cancelled) {
        return fail(invalid_error(destination_message(request.destination.requested_path, reason)), cancelled);
    }

    Result<void> check(FnRef<bool()> cancelled) const {
        if (cancelled()) return base::Unexpected(HostError{"Cancelled", "live export cancelled"});
        if (test_deadline || ExportTiming::Clock::now() - submitted >= limits.deadline) {
            return base::Unexpected(HostError{"DeadlineExceeded", "export deadline exceeded"});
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

    Result<base::String> report_path_text(base::StrView path) const { return detail::path_text(path); }

    Result<void> validate_report_path(base::StrView path) const {
        auto text = report_path_text(path);
        if (!text) return base::Unexpected(base::move(text.error()));
        if (!valid_utf8(*text)) return base::Unexpected(invalid_resolved_error());
        return {};
    }

    // Validates the destination and creates the staging directory. Errors are
    // already passed through fail().
    Result<void> stage(FnRef<bool()> cancelled) {
        if (auto ok = check(cancelled); !ok) return fail(base::move(ok.error()), cancelled);
        if (auto ok = validate_output_path_syntax(request.destination.path); !ok) return invalid_destination(ok.error(), cancelled);
        // Resolve existing prefixes and check their encoding before creating directories.
        if (request.destination.directory) {
            const auto status = output_path_status(request.destination.path);
            if (!status) return invalid_destination(status.error(), cancelled);
            if (status->exists() && !status->is_directory()) return invalid_destination("destination must be a directory", cancelled);
            auto abs = engrave::fs::absolute(request.destination.path);
            if (!abs) {
                if (abs.error().code == std::errc::illegal_byte_sequence) return fail(invalid_resolved_error(), cancelled);
                throw std::system_error(abs.error().code, abs.error().message.c_str());
            }
            auto resolved = engrave::fs::weakly_canonical(*abs);
            if (!resolved) {
                if (resolved.error().code == std::errc::illegal_byte_sequence) return fail(invalid_resolved_error(), cancelled);
                throw std::system_error(resolved.error().code, resolved.error().message.c_str());
            }
            destination = base::move(*resolved);
        } else {
            auto path = normalize_output_path(request.destination.path);
            if (!path) return invalid_destination(path.error(), cancelled);
            destination = base::move(*path);
        }
        if (auto ok = validate_report_path(destination); !ok) return fail(base::move(ok.error()), cancelled);
        if (auto ok = validate_output_path_syntax(destination); !ok) return invalid_destination(ok.error(), cancelled);
        if (!request.destination.directory) {
            const auto status = output_path_status(destination);
            if (!status) return invalid_destination(status.error(), cancelled);
            if (status->is_directory()) return invalid_destination("file destination is a directory", cancelled);
        }
        const auto directory = request.destination.directory ? destination : base::String(engrave::fs::parent_path(destination));
        if (auto ok = require_output_directory(directory); !ok) return invalid_destination(ok.error(), cancelled);
        if (hooks && std::getenv("ENGRAVE_MCP_TEST_FAIL_STAGING")) {
            throw std::system_error(EIO, std::generic_category(), "Injected staging directory failure");
        }
        cleanup.stage = create_private_directory(directory);
        return {};
    }

    Result<void> write(base::StrView name, base::StrView mime, base::Span<const u8> bytes, FnRef<bool()> cancelled, ExportTiming &timing) {
        if (auto ok = check(cancelled); !ok) return base::Unexpected(base::move(ok.error()));
        auto start = ExportTiming::Clock::now();
        if (bytes.empty()) return base::Unexpected(HostError{"EngineFailure", "export produced an empty artifact"});
        if (bytes.size() > limits.output_bytes - total) {
            return base::Unexpected(HostError{"ResourceLimit", "export exceeds output byte limit"});
        }
        const auto target = request.destination.directory ? engrave::fs::join(destination, name) : destination;
        auto dest_text = report_path_text(target);
        if (!dest_text) return base::Unexpected(base::move(dest_text.error()));
        if (dest_text->size() > 4096) {
            return base::Unexpected(
                HostError{"ResourceLimit", destination_message(request.destination.requested_path, "artifact path exceeds limit")});
        }
        auto path = engrave::fs::join(cleanup.stage, name);
        const auto written = engrave::fs::write_file_bytes(path, bytes);
        const auto sz = written ? engrave::fs::file_size(path) : engrave::fs::Result<u64>{};
        if (!written || !sz || *sz != bytes.size()) return base::Unexpected(HostError{"Io", "cannot write staged output"});
        total += bytes.size();
        staged.push_back({base::move(path), {base::String(mime), target, bytes.size()}});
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
                    std::fprintf(stderr, "WRITE470_%s units=%llu\n", converting ? "CONVERTING" : "SERIALIZING",
                                 static_cast<unsigned long long>(progress.units));
                    std::fflush(stderr);
                    test_deadline = test_path.contains("deadline");
                    while (!test_deadline && !cancelled()) base::this_thread::sleep_for(base::Duration::ms(1));
                    std::fprintf(stderr, "WRITE470_RETURN units=%llu error=Cancelled\n", static_cast<unsigned long long>(progress.units));
                    std::fflush(stderr);
                }
            }
            if (test_path.contains(".test-live-noncooperative")) {
                std::fprintf(stderr, "LIVE_NONCOOPERATIVE\n");
                std::fflush(stderr);
                if (std::getenv("ENGRAVE_MCP_TEST_OWNER_UNTIL_WRITE_FAILURE")) {
                    base::UniqueLock lock(publication_gate.state_mutex);
                    publication_gate.state_cv.wait(lock, [] { return publication_gate.closing.load(std::memory_order_acquire); });
                    std::fprintf(stderr, "OWNER_OBSERVED_WRITE_FAILURE\n");
                    std::fflush(stderr);
                } else if (const auto *barrier = std::getenv("ENGRAVE_MCP_TEST_NONCOOPERATIVE_BARRIER"); barrier && *barrier) {
                    while (!engrave::fs::exists(barrier)) base::this_thread::sleep_for(base::Duration::ms(1));
                } else if (const auto *delay = std::getenv("ENGRAVE_MCP_TEST_NONCOOPERATIVE_MS")) {
                    if (const auto parsed = base::from_chars<i64>(delay)) {
                        base::this_thread::sleep_for(base::Duration::ms(*parsed));
                    }
                } else {
                    base::this_thread::sleep_for(base::Duration::s(30));
                }
            }
            if (test_path.contains(".test-live-cancel") && ++cancellation_polls == (request.kind == ExportKind::RENDER ? 2 : 8)) {
                std::fprintf(stderr, "LIVE_CANCEL_POLL\n");
                std::fflush(stderr);
                while (!cancelled()) base::this_thread::sleep_for(base::Duration::ms(1));
            }
            // Holds a running audio render (never its owner-thread setup) until
            // "<destination>.release" exists or the export is cancelled.
            if (audio_running && !audio_held && test_path.contains(".test-audio-hold")) {
                audio_held = true;
                std::fprintf(stderr, "AUDIO_LANE_HOLD %s\n", detail::path_text(engrave::fs::filename(destination)).c_str());
                std::fflush(stderr);
                const auto release = destination + ".release";
                while (!engrave::fs::exists(release) && !cancelled()) base::this_thread::sleep_for(base::Duration::ms(1));
            }
        }
        return test_deadline || cancelled() || ExportTiming::Clock::now() - submitted >= limits.deadline;
    }

    Result<Json> publish(u64 source_revision, FnRef<bool()> cancelled, ExportTiming &timing, BeginPublication begin_publication,
                         base::Vec<base::String> *visible_paths) {
        // Preflight both complete and worst-case partial reports before any rename.
        Json all = make_array<Json>(), paths = make_array<Json>();
        for (const auto &file : staged) {
            if (auto ok = validate_report_path(file.artifact.path); !ok) return fail(base::move(ok.error()), cancelled);
            json_push(all, encode(file.artifact));
            json_push(paths, detail::path_text(file.artifact.path));
        }
        const auto revision = base::format("{}", source_revision);
        Json success =
            json_obj({{"ok", true}, {"source_revision", revision}, {"artifacts", base::move(all)}, {"export_warnings", encode(warnings)}});
        // Export exceptions below are bounded to our 16 KiB diagnostic cap,
        // not the schema's larger message ceiling. Control bytes maximize JSON
        // escaping, including the duplicated text form.
        Json partial = json_obj({{"ok", false},
                                 {"error", json_obj({{"code", "EngineFailure"},
                                                     {"message", base::String(k_diagnostic_limit, '\1')},
                                                     {"published_artifacts", base::move(paths)}})}});
        const auto report_start = ExportTiming::Clock::now();
        const auto report_bytes = base::max(export_report_bound(success), export_report_bound(partial));
        timing.add("report_preflight", report_start);
        usize report_limit = 16u * 1024u * 1024u;
        if (hooks) {
            if (const auto *limit = std::getenv("ENGRAVE_MCP_TEST_REPORT_LIMIT")) {
                if (const auto parsed = base::from_chars<usize>(limit)) report_limit = *parsed;
            }
            std::fprintf(stderr, "PUBLICATION_REPORT_BOUND %zu\n", report_bytes);
            std::fflush(stderr);
        }
        if (report_bytes > report_limit) {
            return fail(HostError{"ResourceLimit", "export artifact report exceeds transport budget"}, cancelled);
        }
        // All rendering and staging succeeds before any file becomes visible.
        if (auto ok = check(cancelled); !ok) return fail(base::move(ok.error()), cancelled);
        // Atomically exclude watchdog termination before the first visible file.
        // Once committed, even slow publication must finish and report its subset.
        if (hooks) {
            if (const auto *barrier = std::getenv("ENGRAVE_MCP_TEST_ADMISSION_BARRIER")) {
                std::fprintf(stderr, "PUBLICATION_READY\n");
                std::fflush(stderr);
                while (!engrave::fs::exists(barrier)) base::this_thread::sleep_for(base::Duration::ms(1));
            }
        }
        if (begin_publication) {
            const auto admitted =
                begin_publication([&] { return test_deadline || ExportTiming::Clock::now() - submitted >= limits.deadline; });
            if (admitted == PublicationAdmission::CANCELLED) {
                // Gate rejection is cancellation/closing/watchdog, never deadline expiry;
                // bypass fail()'s !cancelled() -> DeadlineExceeded rewrite in case
                // cancel_before_publication arrived ahead of cancel->emit().
                return with_artifacts(HostError{"Cancelled", "export cancelled before publication"});
            }
            if (admitted == PublicationAdmission::DEADLINE_EXCEEDED) {
                return with_artifacts(HostError{"DeadlineExceeded", "export deadline exceeded"});
            }
        }
        artifacts.reserve(staged.size()); // all storage allocated before visibility
        base::Vec<base::String> prepared_paths;
        if (visible_paths) {
            visible_paths->reserve(staged.size());
            for (const auto &file : staged) prepared_paths.push_back(detail::path_text(file.artifact.path));
        }
        for (auto &file : staged) {
            auto start = ExportTiming::Clock::now();
            try {
                publish_output(file.source, file.artifact.path, [&] {
                    // Runs immediately after rename, before even directory fsync.
                    static_assert(base::is_nothrow_move_constructible_v<Artifact>);
                    artifacts.push_back(base::move(file.artifact));
                    if (visible_paths) visible_paths->push_back(base::move(prepared_paths[artifacts.size() - 1]));
                    if (hooks) {
                        if (const auto *after = std::getenv("ENGRAVE_MCP_TEST_THROW_AFTER_RENAME")) {
                            if (const auto parsed = base::from_chars<usize>(after); parsed && artifacts.size() == *parsed) {
                                throw std::runtime_error("Injected post-rename failure");
                            }
                        }
                    }
                });
            } catch (const std::exception &e) {
                return fail(HostError{"Io", e.what()}, cancelled);
            }
            timing.add("publish", start);
        }
        Json encoded = make_array<Json>();
        for (const auto &a : artifacts) json_push(encoded, encode(a));
        return json_obj(
            {{"ok", true}, {"source_revision", revision}, {"artifacts", base::move(encoded)}, {"export_warnings", encode(warnings)}});
    }
};

// Standard exceptions become errors that still list every visible artifact.
template <class T, class Fn>
Result<T> guarded(ExportContext &context, Fn &&fn) {
    try {
        return base::forward<Fn>(fn)();
    } catch (const std::system_error &e) {
        return context.with_artifacts(HostError{"Io", destination_message(context.request.destination.requested_path, e.what())});
    } catch (const std::exception &e) {
        base::String message = e.what();
        message.resize(utf8_prefix(message, k_diagnostic_limit));
        return context.with_artifacts(HostError{"EngineFailure", base::move(message)});
    }
}

const char *audio_mime(engrave::AudioFormat format) {
    switch (format) {
        case engrave::AudioFormat::WAV: return "audio/wav";
        case engrave::AudioFormat::FLAC: return "audio/flac";
        case engrave::AudioFormat::OPUS: return "audio/ogg";
        case engrave::AudioFormat::MP3: return "audio/mpeg";
    }
    assert(false);
    base::unreachable();
}
} // namespace

struct PreparedAudioExport::State {
    State(const ExportRequest &request, const ExportLimits &limits, base::TimePoint submitted) : context(request, limits, submitted) {}

    ExportContext context;
    u64 limit = 0;
    u64 source_revision = 0;
    const char *mime = "";
    // Last member: the engine render is gone before staging cleanup runs.
    base::Optional<engrave::PreparedAudio> audio;
};

PreparedAudioExport::PreparedAudioExport(base::Box<State> state) noexcept : state(base::move(state)) {}

PreparedAudioExport::PreparedAudioExport(PreparedAudioExport &&) noexcept = default;
PreparedAudioExport &PreparedAudioExport::operator=(PreparedAudioExport &&) noexcept = default;
PreparedAudioExport::~PreparedAudioExport() = default;

Result<PreparedAudioExport> prepare_audio_export(engrave::Document &document, const ExportRequest &request, const ExportLimits &limits,
                                                 FnRef<bool()> cancelled, base::TimePoint submitted, ExportTiming &timing,
                                                 const RuntimeOptions &runtime) {
    if (request.kind != ExportKind::AUDIO) return base::Unexpected(HostError{"EngineFailure", "not an audio export"});
    auto state = base::make_box<PreparedAudioExport::State>(request, limits, submitted);
    auto &context = state->context;
    return guarded<PreparedAudioExport>(context, [&]() -> Result<PreparedAudioExport> {
        if (auto ok = context.stage(cancelled); !ok) return base::Unexpected(base::move(ok.error()));
        const auto start = ExportTiming::Clock::now();
        auto options_res = effective_mix(document, context.request, runtime);
        if (!options_res) return context.fail(base::move(options_res.error()), cancelled);
        auto options = base::move(*options_res);
        if (options.sample_rate && options.sample_rate != runtime.audio_sample_rate) {
            return context.fail(HostError{"Unsupported", "audio sample rate differs from the engine rate"}, cancelled);
        }
        // The engine derives playback duration and checks its global projection
        // after the cancellable model build. Do not ask outline() for it:
        // outline also scans lyrics/metadata without cancellation. Per-request
        // byte quotas below are enforced by the encoder as it writes.
        if (auto ok = context.check(cancelled); !ok) return context.fail(base::move(ok.error()), cancelled);
        state->limit = audio_file_budget(limits.output_bytes);
        options.max_bytes = state->limit;
        options.max_write_bytes = audio_write_budget(state->limit);
        // prepare_audio polls this during setup only and keeps no copy.
        const auto poll = [&] { return context.poll(cancelled); };
        options.cancelled = engrave::FnRef<bool()>(poll);
        auto prepared = document.prepare_audio(options);
        if (!prepared) return context.fail(api_error(prepared.error()), cancelled);
        state->source_revision = prepared->source_revision();
        state->mime = audio_mime(options.format);
        state->audio.emplace(base::move(*prepared));
        timing.add("engine_call", start);
        return PreparedAudioExport(base::move(state));
    });
}

Result<Json> finish_audio_export(PreparedAudioExport prepared, FnRef<bool()> cancelled, ExportTiming &timing,
                                 BeginPublication begin_publication, base::Vec<base::String> *visible_paths) {
    auto state = base::move(prepared.state);
    if (!state || !state->audio) return base::Unexpected(HostError{"EngineFailure", "audio export is not prepared"});
    auto &context = state->context;
    return guarded<Json>(context, [&]() -> Result<Json> {
        if (auto ok = context.check(cancelled); !ok) return context.fail(base::move(ok.error()), cancelled);
        const auto start = ExportTiming::Clock::now();
        const auto path = engrave::fs::join(context.cleanup.stage, "output");
        context.audio_running = true;
        auto audio = state->audio->run(path, [&] { return context.poll(cancelled); });
        context.audio_running = false;
        // Frees the Engine's audio render before any publication or report.
        state->audio.reset();
        if (!audio) return context.fail(api_error(audio.error()), cancelled);
        const auto size = engrave::fs::file_size(path);
        if (!size || !audio->bytes || audio->bytes > state->limit || *size != audio->bytes) {
            return context.fail(HostError{"EngineFailure", "invalid audio byte count"}, cancelled);
        }
        timing.add("engine_call", start);
        auto dest_text = context.report_path_text(context.destination);
        if (!dest_text) return context.fail(base::move(dest_text.error()), cancelled);
        if (dest_text->size() > 4096) {
            return context.fail(
                HostError{"ResourceLimit", destination_message(context.request.destination.requested_path, "artifact path exceeds limit")},
                cancelled);
        }
        context.staged.push_back({path, {state->mime, context.destination, audio->bytes}});
        return context.publish(state->source_revision, cancelled, timing, begin_publication, visible_paths);
    });
}

Result<Json> live_export(engrave::Document &document, const ExportRequest &request, const ExportLimits &limits, FnRef<bool()> cancelled,
                         base::TimePoint submitted, ExportTiming &timing, const RuntimeOptions &runtime, BeginPublication begin_publication,
                         base::Vec<base::String> *visible_paths) {
    if (request.kind == ExportKind::AUDIO) {
        auto prepared = prepare_audio_export(document, request, limits, cancelled, submitted, timing, runtime);
        if (!prepared) return base::Unexpected(base::move(prepared.error()));
        return finish_audio_export(base::move(*prepared), cancelled, timing, begin_publication, visible_paths);
    }
    ExportContext context(request, limits, submitted);
    return guarded<Json>(context, [&]() -> Result<Json> {
        if (auto ok = context.stage(cancelled); !ok) return base::Unexpected(base::move(ok.error()));
        auto fail = [&](HostError error) { return context.fail(base::move(error), cancelled); };
        auto write = [&](base::StrView name, base::StrView mime, base::Span<const u8> bytes) {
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
            auto output = document.export_score_with_warnings(options);
            if (!output) return fail(api_error(output.error()));
            timing.add("engine_call", start);
            context.warnings = base::move(output->warnings);
            const char *mime = "audio/midi";
            switch (options.format) {
                case engrave::Format::MSCX: mime = "application/vnd.musescore.mscx+xml"; break;
                case engrave::Format::MSCZ: mime = "application/vnd.musescore"; break;
                case engrave::Format::MUSIC_XML: mime = "application/vnd.recordare.musicxml+xml"; break;
                case engrave::Format::MXL: mime = "application/vnd.recordare.musicxml"; break;
                default: break;
            }
            if (auto ok = write("output", mime, output->bytes); !ok) return fail(base::move(ok.error()));
        } else if (request.kind == ExportKind::POSITIONS) {
            auto start = ExportTiming::Clock::now();
            auto positions = document.positions(request.position_kind, request.position_score, capture);
            if (!positions) return fail(api_error(positions.error()));
            timing.add("engine_call", start);
            start = ExportTiming::Clock::now();
            auto bytes = position_json(*positions, capture);
            if (!bytes) return fail(base::move(bytes.error()));
            timing.add("encode_write", start);
            if (auto ok = write("output", "application/json", *bytes); !ok) return fail(base::move(ok.error()));
        } else {
            auto start = ExportTiming::Clock::now();
            auto count_res = document.page_count(request.render_options.score);
            if (!count_res) return fail(api_error(count_res.error()));
            const auto count = *count_res;
            auto options = request.render_options;
            options.cancelled = capture.cancelled;
            const auto last = options.last_page < 0 ? count - 1 : options.last_page;
            if (options.first_page >= count || last >= count) return fail(invalid_error("render page range is outside the score"));
            if (static_cast<i64>(last) - options.first_page + 1 > 4096) return fail(HostError{"ResourceLimit", "too many output pages"});
            timing.add("engine_call", start);
            if (options.format == engrave::RenderFormat::PDF) {
                if (auto ok = context.check(cancelled); !ok) return fail(base::move(ok.error()));
                start = ExportTiming::Clock::now();
                options.max_bytes = limits.output_bytes - context.total;
                auto output = document.render(options);
                if (!output) return fail(api_error(output.error()));
                timing.add("engine_call", start);
                if (auto ok = write("output", "application/pdf", output->document); !ok) return fail(base::move(ok.error()));
            } else {
                const bool png = options.format == engrave::RenderFormat::PNG;
                const i32 batch = png ? k_png_batch_pages : 1;
                for (auto page = options.first_page; page <= last; page += batch) {
                    if (auto ok = context.check(cancelled); !ok) return fail(base::move(ok.error()));
                    start = ExportTiming::Clock::now();
                    options.first_page = page;
                    options.last_page = base::min(last, page + batch - 1);
                    options.max_bytes = limits.output_bytes - context.total;
                    auto output = document.render(options);
                    if (!output) return fail(api_error(output.error()));
                    timing.add("engine_call", start);
                    if (output->pages.size() != static_cast<usize>(options.last_page - page + 1)) {
                        return fail(HostError{"EngineFailure", "renderer returned invalid page count"});
                    }
                    for (usize i = 0; i < output->pages.size(); ++i) {
                        const auto page_number = page + static_cast<i32>(i) + 1;
                        const auto name = base::format("page-{:04d}{}", page_number, png ? ".png" : ".svg");
                        if (auto ok = write(name, png ? "image/png" : "image/svg+xml", output->pages[i]); !ok) {
                            return fail(base::move(ok.error()));
                        }
                        base::Vec<u8>().swap(output->pages[i]);
                    }
                }
            }
        }
        return context.publish(document.revision(), cancelled, timing, begin_publication, visible_paths);
    });
}

} // namespace music::api
