module;

#include <loia/macros/assert.h>

module engrave_mcp.host;

import engrave;
import engrave_mcp.decode_internal;
import engrave_mcp.json;
import engrave_mcp.publication;
import engrave_mcp.types;
import loia.containers.hash;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.mem;
import loia.reflect;
import loia.sys;
import loia.text;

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
using detail::ExportOutputItemWire;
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

Result<void> check_export_options_for_format(loia::JsonRef options, const ExportOptionsWire &opts, ExportFormatWire fmt,
                                             loia::StrView prefix = "options") {
    const auto &capabilities = detail::export_capabilities(fmt);
    for (const auto &[name, value] : options.members()) {
        // The wire codec treats null optional fields as omitted.
        if (!value.is_null() && !capabilities.allows(name.view())) {
            return loia::Unexpected(invalid_error(
                loia::format("{}.{}: unsupported for {}; expected a format-specific option", prefix, name.view(), json_enum_name(fmt))));
        }
    }
    if (fmt == ExportFormatWire::PDF && !opts.background.value_or(true)) {
        return loia::Unexpected(
            invalid_error(loia::format("{}.background: PDF always draws a background, use SVG or PNG for false", prefix)));
    }
    const bool lossy = fmt == ExportFormatWire::MP3 || fmt == ExportFormatWire::OPUS;
    if (opts.bit_depth && lossy) return loia::Unexpected(invalid_error(loia::format("{}.bit_depth applies only to WAV or FLAC", prefix)));
    if (opts.bit_depth && fmt == ExportFormatWire::FLAC && opts.bit_depth->value == 32) {
        return loia::Unexpected(invalid_error(loia::format("{}.bit_depth: FLAC requires 16 or 24 bit integer PCM", prefix)));
    }
    if (opts.bitrate_kbps && (!lossy || (*opts.bitrate_kbps != 0 && *opts.bitrate_kbps < 32))) {
        return loia::Unexpected(invalid_error(loia::format("{}.bitrate_kbps: MP3/Opus only, use 0 or 32..512", prefix)));
    }
    if (opts.fail_on_loss.has_value() && (!opts.native_version || *opts.native_version != "4.70")) {
        return loia::Unexpected(invalid_error(loia::format("{}.fail_on_loss: expected {}.native_version to be 4.70", prefix, prefix)));
    }
    return {};
}

bool has_extension_ci(loia::StrView path, loia::StrView ext) noexcept {
    if (path.size() <= ext.size()) return false;
    if (path.back() == '/' || path.back() == '\\') return false;
    const auto tail = path.substr(path.size() - ext.size());
    for (usize i = 0; i < ext.size(); ++i) {
        if (loia::to_ascii_lower(tail[i]) != ext[i]) return false;
    }
    return true;
}

Result<ExportRequest> build_export_item(loia::StrView document, loia::Optional<u64> expected_revision, ExportFormatWire fmt,
                                        loia::String path, loia::Optional<engrave::ElementId> excerpt,
                                        const loia::Optional<ExportOptionsWire> &opts_opt, loia::JsonRef opts_json,
                                        loia::StrView opts_prefix) {
    auto destination_error = [&](HostError error) -> Result<ExportRequest> {
        error.message = destination_message(path, error.message);
        return loia::Unexpected(loia::move(error));
    };
    ExportRequest result;
    result.document.assign(document);
    result.expected_revision = expected_revision;
    result.format_name.assign(json_enum_name(fmt));

    if (!loia::path::is_valid_utf8(path)) return destination_error(invalid_error("path is not valid UTF-8"));
    if (path.empty()) return destination_error(invalid_error("destination path is empty"));
    const bool is_png = fmt == ExportFormatWire::PNG;
    const bool is_svg = fmt == ExportFormatWire::SVG;
    if (is_png || is_svg) {
        const bool single_file = has_extension_ci(path, is_png ? ".png" : ".svg");
        result.destination.single_page_file = single_file;
        result.destination.directory = !single_file;
    }
    result.destination.path = path;
    result.destination.requested_path = loia::move(path);

    const ExportOptionsWire *opts = opts_opt ? &*opts_opt : nullptr;
    if (opts) {
        if (auto ok = check_export_options_for_format(opts_json, *opts, fmt, opts_prefix); !ok) {
            return destination_error(loia::move(ok.error()));
        }
    }

    engrave::ScoreSel selection{};
    if (excerpt.has_value()) selection.excerpt = *excerpt;

    if (const auto score_fmt = score_format(fmt)) {
        result.kind = ExportKind::SCORE;
        auto &o = result.score_options;
        o.score = selection;
        o.format = *score_fmt;
        if (opts) {
            if (opts->expand_repeats.has_value()) o.midi_expand_repeats = opts->expand_repeats.value();
            if (opts->midi_rpns.has_value()) o.midi_rpns = opts->midi_rpns.value();
            if (opts->native_version.has_value()) o.native_version = opts->native_version.value();
            if (opts->fail_on_loss.has_value()) o.fail_on_loss = opts->fail_on_loss.value();
        }
    } else if (const auto render_fmt = render_format(fmt)) {
        result.kind = ExportKind::RENDER;
        auto &o = result.render_options;
        o.score = selection;
        o.format = *render_fmt;
        if (opts) {
            result.destination.explicit_page_range = opts->first_page.has_value() || opts->last_page.has_value();
            if (opts->first_page.has_value()) o.first_page = opts->first_page.value() - 1;
            if (opts->last_page.has_value()) o.last_page = opts->last_page.value() - 1;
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
            if (opts->bit_depth.has_value()) o.bit_depth = opts->bit_depth->value;
            if (opts->expand_repeats.has_value()) o.use_repeats = opts->expand_repeats.value();
            if (opts->reverb.has_value()) o.reverb = opts->reverb.value();
            if (opts->reverb_send.has_value()) o.reverb_send = opts->reverb_send.value();
            if (opts->sample_rate.has_value()) o.sample_rate = opts->sample_rate.value();
        }
    } else {
        result.kind = ExportKind::POSITIONS;
        result.position_score = selection;
        result.position_kind = fmt == ExportFormatWire::MEASURE_POSITIONS ? engrave::PositionKind::MEASURE : engrave::PositionKind::SEGMENT;
    }
    return result;
}
} // namespace

Result<ExportBatchRequest> decode_export_batch(const Json &j) {
    auto destination_error = [&](HostError error) -> Result<ExportBatchRequest> {
        if (const auto p = j["path"].try_str()) {
            error.message = destination_message(*p, error.message);
        }
        return loia::Unexpected(loia::move(error));
    };
    auto parsed = loia::from_json_dom<ScoreExportWire>(j);
    if (!parsed) return destination_error(detail::decode_error(parsed.error()));
    auto &wire = *parsed;

    ExportBatchRequest batch;
    batch.document = loia::move(wire.document);
    if (wire.expected_revision.has_value()) batch.expected_revision = wire.expected_revision.value().value;

    if (wire.outputs.has_value()) {
        batch.batch = true;
        const auto raw_outputs = j["outputs"].elements();
        batch.items.reserve(wire.outputs->size());
        for (usize i = 0; i < wire.outputs->size(); ++i) {
            auto &item = (*wire.outputs)[i];
            const auto excerpt = item.excerpt.has_value() ? item.excerpt : wire.excerpt;
            const loia::JsonRef opts_json = i < raw_outputs.size() ? raw_outputs[i]["options"] : loia::JsonRef{};
            auto built = build_export_item(batch.document, batch.expected_revision, item.format, loia::move(item.path), excerpt,
                                           item.options, opts_json, loia::format("outputs[{}].options", i));
            if (!built) return loia::Unexpected(loia::move(built.error()));
            batch.items.push_back(loia::move(*built));
        }
        return batch;
    }

    auto single = build_export_item(batch.document, batch.expected_revision, *wire.format, loia::move(*wire.path), wire.excerpt,
                                    wire.options, j["options"], "options");
    if (!single) return loia::Unexpected(loia::move(single.error()));
    batch.items.push_back(loia::move(*single));
    return batch;
}

Result<ExportRequest> decode_export(const Json &j) {
    auto batch = decode_export_batch(j);
    if (!batch) return loia::Unexpected(loia::move(batch.error()));
    if (batch->batch || batch->items.empty()) {
        return loia::Unexpected(invalid_error("outputs: batch export requires decode_export_batch"));
    }
    return loia::move(batch->items[0]);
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
                while (!loia::fs::exists(*barrier)) loia::this_thread::sleep_for(loia::Duration::ms(1));
            }
        }
        if (hooks && !stage.empty() && loia::env::has("ENGRAVE_MCP_TEST_FAIL_CLEANUP")) {
            err = loia::IoError{.code = loia::IoErrorCode::PermissionDenied, .message = "Permission denied"};
        } else if (!stage.empty()) {
            if (auto removed = loia::fs::remove_all(stage); !removed) {
                err = loia::move(removed.error());
            }
        }
        if (err) {
            publication_gate.cleanup_failures.fetch_add(1, loia::MemoryOrder::AcqRel);
            terminal_diagnostic(loia::format("staging cleanup failed: {}: {}\n", stage, err->message));
        }
    }
};

bool numeric_page_name(loia::StrView name, loia::StrView extension, bool compare_paths = false) {
    constexpr loia::StrView prefix = "page-";
    if (name.size() <= prefix.size() + extension.size()) return false;
    const auto start = name.substr(0, prefix.size());
    const auto end = name.substr(name.size() - extension.size());
    if (compare_paths) {
        if (!same_output_path(start, prefix) || !same_output_path(end, extension)) return false;
    } else if (start != prefix || end != extension) {
        return false;
    }
    const auto digits = name.substr(prefix.size(), name.size() - prefix.size() - extension.size());
    return loia::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; });
}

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
    loia::Vec<engrave::ArchiveMemberReport> archive; // what an .mscz export did with each member of the source archive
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

    // Resolve the entire batch before making any directories or starting a render.
    Result<void> preflight(FnRef<bool()> cancelled, const RuntimeOptions &runtime) {
        if (request.kind == ExportKind::AUDIO && request.audio_options.sample_rate &&
            request.audio_options.sample_rate != runtime.audio_sample_rate) {
            return invalid_destination(loia::format("sample_rate must match the configured {} Hz or be omitted", runtime.audio_sample_rate),
                                       cancelled);
        }
        if (auto ok = check(cancelled); !ok) return fail(loia::move(ok.error()), cancelled);
        if (auto ok = validate_output_path_syntax(request.destination.path); !ok) return invalid_destination(ok.error(), cancelled);
        // Resolve existing prefixes and check their encoding before creating directories.
        if (request.destination.directory) {
            const auto status = output_path_status(request.destination.path);
            if (!status) return path_error(status.error(), cancelled);
            if (status->exists() && !status->is_directory()) return invalid_destination("destination must be a directory", cancelled);
            auto abs = loia::fs::absolute(request.destination.path);
            if (!abs) {
                if (abs.error().code == loia::IoErrorCode::InvalidUtf8) return fail(invalid_resolved_error(), cancelled);
                return fail(host_error(HostErrorCode::IO, abs.error().message), cancelled);
            }
            auto resolved = loia::fs::weakly_canonical(*abs);
            if (!resolved) {
                if (resolved.error().code == loia::IoErrorCode::InvalidUtf8) return fail(invalid_resolved_error(), cancelled);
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
        return {};
    }

    // A directory render reserves all numeric page names for its format, even for a range.
    bool conflicts_with(const ExportContext &other) const {
        if (same_output_path(destination, other.destination)) {
            return !request.destination.directory || !other.request.destination.directory ||
                   request.format_name == other.request.format_name;
        }
        loia::StrView child = other.destination;
        for (auto parent = loia::path::parent(child); !parent.empty() && parent != child; parent = loia::path::parent(child)) {
            if (same_output_path(destination, parent)) {
                if (!request.destination.directory) return true;
                const auto ext = request.render_options.format == engrave::RenderFormat::PNG ? ".png" : ".svg";
                return numeric_page_name(loia::path::filename(child), ext, true);
            }
            child = parent;
        }
        return false;
    }

    Result<void> stage(FnRef<bool()> cancelled) {
        if (auto ok = check(cancelled); !ok) return fail(loia::move(ok.error()), cancelled);
        const auto directory = request.destination.directory ? destination : loia::String(loia::path::parent(destination));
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
        const auto target = request.destination.directory ? loia::path::join(destination, name) : destination;
        if (auto ok = check_artifact_path(target); !ok) return loia::Unexpected(loia::move(ok.error()));
        auto path = loia::path::join(cleanup.stage, name);
        const auto written = loia::fs::write_file_bytes(path, bytes);
        if (!written) return loia::Unexpected(host_error(HostErrorCode::IO, "cannot write staged output"));
        const auto sz = loia::fs::file_size(path);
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
                const auto progress = engrave::export_progress();
                if (progress.stage ==
                        (converting ? engrave::ExportProgress::Stage::CONVERTING : engrave::ExportProgress::Stage::SERIALIZING) &&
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
                    while (!loia::fs::exists(*barrier)) loia::this_thread::sleep_for(loia::Duration::ms(1));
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
                loia::eprintln("AUDIO_LANE_HOLD {}", detail::path_text(loia::path::filename(destination)));
                const auto release = destination + ".release";
                while (!loia::fs::exists(release) && !cancelled()) loia::this_thread::sleep_for(loia::Duration::ms(1));
            }
        }
        return test_deadline || cancelled() || ExportTiming::Clock::now() - submitted >= limits.deadline;
    }

    // Only full renders own the entire numeric page sequence for their format.
    void purge_stale_pages() const {
        if (!request.destination.directory || request.destination.explicit_page_range || request.kind != ExportKind::RENDER) return;
        const bool png = request.render_options.format == engrave::RenderFormat::PNG;
        const bool svg = request.render_options.format == engrave::RenderFormat::SVG;
        if (!png && !svg) return;
        const loia::StrView ext = png ? ".png" : ".svg";
        HashSet<loia::String> written_names;
        for (const auto &a : artifacts) {
            written_names.insert(loia::String(loia::path::filename(a.path)));
        }
        auto entries = loia::fs::list_directory(destination);
        if (!entries) return;
        for (const auto &entry : *entries) {
            if (entry.symlink_type != loia::fs::FileType::Regular) continue;
            const auto name = loia::path::filename(entry.path);
            if (!numeric_page_name(name, ext)) continue;
            if (written_names.contains(loia::String(name))) continue;
            loia::ignore = loia::fs::remove(entry.path);
        }
    }

    Result<Json> publish(u64 source_revision, FnRef<bool()> cancelled, ExportTiming &timing,
                         loia::Optional<BeginPublication> begin_publication, loia::Vec<loia::String> *visible_paths) {
        // Preflight both complete and worst-case partial reports before any rename.
        Json all = make_array();
        for (const auto &file : staged) {
            if (auto ok = validate_report_path(file.artifact.path); !ok) return fail(loia::move(ok.error()), cancelled);
            json_push(all, encode(file.artifact));
        }
        const auto revision = loia::format("{}", source_revision);
        Json success =
            json_obj({{"ok", true}, {"source_revision", revision}, {"artifacts", loia::move(all)}, {"export_warnings", encode(warnings)}});
        if (!archive.empty()) json_set(success, "archive", loia::to_json_dom(archive));
        const auto report_start = ExportTiming::Clock::now();
        const auto bounds = export_report_bounds(success, request.publication_frame);
        const auto report_bytes = bounds.wire_limit();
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
                while (!loia::fs::exists(*barrier)) loia::this_thread::sleep_for(loia::Duration::ms(1));
            }
        }
        if (begin_publication) {
            const auto admitted = (*begin_publication)(
                [&] { return test_deadline || ExportTiming::Clock::now() - submitted >= limits.deadline; }, success, bounds);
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
        purge_stale_pages();
        return success;
    }
};

Result<void> stage_non_audio(ExportContext &context, engrave::Document &document, FnRef<bool()> cancelled, ExportTiming &timing) {
    if (auto ok = context.stage(cancelled); !ok) return loia::Unexpected(loia::move(ok.error()));
    auto fail = [&](HostError error) { return context.fail(loia::move(error), cancelled); };
    auto write = [&](loia::StrView name, loia::StrView mime, loia::Span<const u8> bytes) {
        return context.write(name, mime, bytes, cancelled, timing);
    };
    const auto poll = [&] { return context.poll(cancelled); };
    engrave::CaptureOptions capture;
    capture.max_bytes = context.limits.output_bytes;
    capture.cancelled = engrave::FnRef<bool()>(poll);
    if (context.request.kind == ExportKind::SCORE) {
        auto start = ExportTiming::Clock::now();
        auto options = context.request.score_options;
        options.capture = capture;
        auto output = document.export_score_with_warnings(options);
        if (!output) {
            auto error = api_error(output.error());
            if (output.error().reason == engrave::Reason::EXPORT_LOSSY_REFUSED) {
                error.message = "4.70 export refused because fail_on_loss is set";
            }
            return fail(loia::move(error));
        }
        timing.add("engine_call", start);
        context.warnings = loia::move(output->warnings);
        if (options.format == engrave::Format::MIDI) {
            if (auto mix = document.audio_mix(options.score)) {
                const bool has_solo_or_mute = mix->master.mute || mix->master.solo ||
                                              loia::any_of(mix->tracks.begin(), mix->tracks.end(), [](const engrave::TrackMix &t) {
                                                  return !t.track.chord_symbols && (t.mute || t.solo);
                                              });
                if (has_solo_or_mute) {
                    engrave::ExportWarning w;
                    w.code = "MIDI_MIX_IGNORED";
                    w.message = "MIDI export includes all parts and ignores set_mix solo/mute settings.";
                    context.warnings.push_back(loia::move(w));
                }
            }
        }
        context.archive = loia::move(output->archive);
        const char *mime = "audio/midi";
        switch (options.format) {
            case engrave::Format::MSCX: mime = "application/vnd.musescore.mscx+xml"; break;
            case engrave::Format::MSCZ: mime = "application/vnd.musescore"; break;
            case engrave::Format::MUSIC_XML: mime = "application/vnd.recordare.musicxml+xml"; break;
            case engrave::Format::MXL: mime = "application/vnd.recordare.musicxml"; break;
            default: break;
        }
        if (auto ok = write("output", mime, output->bytes); !ok) return fail(loia::move(ok.error()));
    } else if (context.request.kind == ExportKind::POSITIONS) {
        auto start = ExportTiming::Clock::now();
        auto positions = document.positions(context.request.position_kind, context.request.position_score, capture);
        if (!positions) return fail(api_error(positions.error()));
        timing.add("engine_call", start);
        start = ExportTiming::Clock::now();
        auto bytes = position_json(*positions, capture);
        if (!bytes) return fail(loia::move(bytes.error()));
        timing.add("encode_write", start);
        if (auto ok = write("output", "application/json", *bytes); !ok) return fail(loia::move(ok.error()));
    } else {
        auto start = ExportTiming::Clock::now();
        auto count_res = document.page_count(context.request.render_options.score);
        if (!count_res) return fail(api_error(count_res.error()));
        const auto count = *count_res;
        auto options = context.request.render_options;
        options.cancelled = capture.cancelled;
        const auto last = options.last_page < 0 ? count - 1 : options.last_page;
        if (options.first_page >= count || last >= count) {
            return fail(invalid_error(loia::format("render page range is outside the score ({} pages)", count)));
        }
        const i64 page_total = static_cast<i64>(last) - options.first_page + 1;
        if (page_total > render_max_pages) {
            return fail(host_error(HostErrorCode::RESOURCE_LIMIT, "too many output pages"));
        }
        timing.add("engine_call", start);
        if (options.format == engrave::RenderFormat::PDF) {
            if (auto ok = context.check(cancelled); !ok) return fail(loia::move(ok.error()));
            start = ExportTiming::Clock::now();
            options.max_bytes = context.limits.output_bytes - context.total;
            auto output = document.render(options);
            if (!output) return fail(api_error(output.error()));
            timing.add("engine_call", start);
            if (auto ok = write("output", "application/pdf", output->document); !ok) return fail(loia::move(ok.error()));
        } else if (context.request.destination.single_page_file) {
            const bool png = options.format == engrave::RenderFormat::PNG;
            if (page_total != 1) {
                return fail(invalid_error(loia::format(
                    "single-file {} path requires a 1-page render (got {} pages; pass a directory path or first_page/last_page)",
                    png ? ".png" : ".svg", page_total)));
            }
            if (auto ok = context.check(cancelled); !ok) return fail(loia::move(ok.error()));
            start = ExportTiming::Clock::now();
            options.last_page = options.first_page;
            options.max_bytes = context.limits.output_bytes - context.total;
            auto output = document.render(options);
            if (!output) return fail(api_error(output.error()));
            timing.add("engine_call", start);
            if (output->pages.size() != 1) {
                return fail(host_error(HostErrorCode::ENGINE_FAILURE, "renderer returned invalid page count"));
            }
            if (auto ok = write("output", png ? "image/png" : "image/svg+xml", output->pages[0]); !ok) {
                return fail(loia::move(ok.error()));
            }
        } else {
            const bool png = options.format == engrave::RenderFormat::PNG;
            const i32 batch = png ? png_batch_pages : 1;
            for (auto page = options.first_page; page <= last; page += batch) {
                if (auto ok = context.check(cancelled); !ok) return fail(loia::move(ok.error()));
                start = ExportTiming::Clock::now();
                options.first_page = page;
                options.last_page = loia::min(last, page + batch - 1);
                options.max_bytes = context.limits.output_bytes - context.total;
                auto output = document.render(options);
                if (!output) return fail(api_error(output.error()));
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
    return {};
}

Result<Json> publish_batch_contexts(loia::Vec<loia::Box<ExportContext>> &contexts, u64 source_revision, PublicationFrame frame,
                                    const ExportLimits &limits, loia::TimePoint submitted, FnRef<bool()> cancelled, ExportTiming &timing,
                                    loia::Optional<BeginPublication> begin_publication, loia::Vec<loia::String> *visible_paths) {
    const bool hooks = test_hooks_enabled();
    Json all_artifacts = make_array();
    Json all_warnings = make_array();
    Json outputs_arr = make_array();
    usize total_staged = 0;
    for (auto &ctx_box : contexts) {
        auto &ctx = *ctx_box;
        Json item_artifacts = make_array();
        for (const auto &file : ctx.staged) {
            if (auto ok = ctx.validate_report_path(file.artifact.path); !ok) return ctx.fail(loia::move(ok.error()), cancelled);
            Json encoded = encode(file.artifact);
            json_push(item_artifacts, encoded);
            json_push(all_artifacts, loia::move(encoded));
            ++total_staged;
        }
        Json item_warnings = encode(ctx.warnings);
        for (const auto &w : item_warnings.elements()) json_push(all_warnings, w);
        Json item_obj = json_obj({{"format", ctx.request.format_name},
                                  {"path", detail::path_text(ctx.destination)},
                                  {"artifacts", loia::move(item_artifacts)},
                                  {"export_warnings", loia::move(item_warnings)}});
        if (!ctx.archive.empty()) json_set(item_obj, "archive", loia::to_json_dom(ctx.archive));
        json_push(outputs_arr, loia::move(item_obj));
    }
    const auto revision = loia::format("{}", source_revision);
    Json success = json_obj({{"ok", true},
                             {"source_revision", revision},
                             {"outputs", loia::move(outputs_arr)},
                             {"artifacts", loia::move(all_artifacts)},
                             {"export_warnings", loia::move(all_warnings)}});
    const auto report_start = ExportTiming::Clock::now();
    const auto bounds = export_report_bounds(success, frame);
    const auto report_bytes = bounds.wire_limit();
    timing.add("report_preflight", report_start);
    usize report_limit = transport_response_limit;
    if (hooks) {
        if (const auto limit = loia::env::get("ENGRAVE_MCP_TEST_REPORT_LIMIT")) {
            if (const auto parsed = loia::from_chars<usize>(*limit)) report_limit = *parsed;
        }
        loia::eprintln("PUBLICATION_REPORT_BOUND {}", report_bytes);
    }
    if (report_bytes > report_limit) {
        return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "export artifact report exceeds transport budget"));
    }
    if (cancelled()) return loia::Unexpected(host_error(HostErrorCode::CANCELLED, "live export cancelled"));
    if (ExportTiming::Clock::now() - submitted >= limits.deadline) {
        return loia::Unexpected(host_error(HostErrorCode::DEADLINE_EXCEEDED, "export deadline exceeded"));
    }
    loia::Vec<loia::String> prepared_paths;
    if (visible_paths) {
        if (!visible_paths->try_reserve(total_staged) || !prepared_paths.try_reserve(total_staged)) {
            return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "insufficient memory to reserve artifact path table"));
        }
        for (const auto &ctx_box : contexts) {
            for (const auto &file : ctx_box->staged) {
                loia::ignore = prepared_paths.try_push_back(detail::path_text(file.artifact.path));
            }
        }
    }
    for (auto &ctx_box : contexts) {
        ctx_box->external_visible_paths = visible_paths != nullptr;
        if (!ctx_box->artifacts.try_reserve(ctx_box->staged.size())) {
            return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "insufficient memory to reserve artifact table"));
        }
    }
    if (begin_publication) {
        const auto admitted =
            (*begin_publication)([&] { return ExportTiming::Clock::now() - submitted >= limits.deadline; }, success, bounds);
        if (admitted == PublicationAdmission::CANCELLED) {
            return loia::Unexpected(host_error(HostErrorCode::CANCELLED, "export cancelled before publication"));
        }
        if (admitted == PublicationAdmission::DEADLINE_EXCEEDED) {
            return loia::Unexpected(host_error(HostErrorCode::DEADLINE_EXCEEDED, "export deadline exceeded"));
        }
        if (admitted == PublicationAdmission::PREPARE_FAILED) {
            return loia::Unexpected(host_error(HostErrorCode::RESOURCE_LIMIT, "insufficient memory to prepare export report"));
        }
    }
    usize published_idx = 0;
    loia::Vec<loia::String> local_visible;
    for (auto &ctx_box : contexts) {
        auto &ctx = *ctx_box;
        for (auto &file : ctx.staged) {
            auto start = ExportTiming::Clock::now();
            auto published = publish_output(file.source, file.artifact.path, [&]() -> loia::IoResult<void> {
                static_assert(loia::is_nothrow_move_constructible_v<Artifact>);
                const auto idx = published_idx++;
                if (visible_paths) {
                    visible_paths->push_back(loia::move(prepared_paths[idx]));
                } else {
                    local_visible.push_back(detail::path_text(file.artifact.path));
                }
                ctx.artifacts.push_back(loia::move(file.artifact));
                return {};
            });
            if (!published) {
                auto err =
                    with_destination(host_error(HostErrorCode::IO, published.error().io.message), ctx.request.destination.requested_path);
                if (!visible_paths) err.published_artifacts = loia::move(local_visible);
                return loia::Unexpected(loia::move(err));
            }
            timing.add("publish", start);
        }
    }
    for (const auto &ctx : contexts) ctx->purge_stale_pages();
    return success;
}

const char *audio_mime(engrave::AudioFormat format) {
    switch (format) {
        case engrave::AudioFormat::WAV: return "audio/wav";
        case engrave::AudioFormat::FLAC: return "audio/flac";
        case engrave::AudioFormat::OPUS: return "audio/ogg";
        case engrave::AudioFormat::MP3: return "audio/mpeg";
    }
    LOIA_DEBUG_ASSERT(false);
    loia::unreachable();
}

void append_audio_warnings(loia::Vec<engrave::ExportWarning> &out, const engrave::AudioRenderResult &audio) {
    if (auto warning = audio.clipping_warning()) out.push_back(loia::move(*warning));
    for (const auto &w : audio.warnings) out.push_back(w);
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
    if (auto ok = context.preflight(cancelled, runtime); !ok) return loia::Unexpected(loia::move(ok.error()));
    if (auto ok = context.stage(cancelled); !ok) return loia::Unexpected(loia::move(ok.error()));
    const auto start = ExportTiming::Clock::now();
    auto options = loia::move(context.request.audio_options);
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
    auto prepared = document.prepare_audio(options);
    if (!prepared) {
        auto error = api_error(prepared.error());
        if (prepared.error().reason == engrave::Reason::ASSET_UNKNOWN) error.message += "; call runtime(scope:\"configure\")";
        return context.fail(loia::move(error), cancelled);
    }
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
    const auto path = loia::path::join(context.cleanup.stage, "output");
    context.audio_running = true;
    const auto poll = [&] { return context.poll(cancelled); };
    auto audio = state->audio->run(path, engrave::FnRef<bool()>(poll));
    context.audio_running = false;
    // Frees the Engine's audio render before any publication or report.
    state->audio.reset();
    if (!audio) return context.fail(api_error(audio.error()), cancelled);
    const auto size = loia::fs::file_size(path);
    if (!size || !audio->bytes || audio->bytes > state->limit || *size != audio->bytes) {
        return context.fail(host_error(HostErrorCode::ENGINE_FAILURE, "invalid audio byte count"), cancelled);
    }
    timing.add("engine_call", start);
    if (auto ok = context.check_artifact_path(context.destination); !ok) return context.fail(loia::move(ok.error()), cancelled);
    append_audio_warnings(context.warnings, *audio);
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
    if (auto ok = context.preflight(cancelled, runtime); !ok) return loia::Unexpected(loia::move(ok.error()));
    if (auto ok = stage_non_audio(context, document, cancelled, timing); !ok) return loia::Unexpected(loia::move(ok.error()));
    return context.publish(document.revision(), cancelled, timing, begin_publication, visible_paths);
}

struct PreparedBatchExport::State {
    PublicationFrame publication_frame;
    ExportLimits limits;
    loia::TimePoint submitted;
    u64 source_revision = 0;
    loia::Vec<loia::Box<ExportContext>> contexts;
    usize pending_audio_index = 0;
    u64 pending_audio_limit = 0;
    const char *pending_audio_mime = "";
    // Destroyed before staging cleanup runs.
    loia::Optional<engrave::PreparedAudio> pending_audio;
};

PreparedBatchExport::PreparedBatchExport(loia::Box<State> state) noexcept : state(loia::move(state)) {}

PreparedBatchExport::PreparedBatchExport(PreparedBatchExport &&) noexcept = default;
PreparedBatchExport &PreparedBatchExport::operator=(PreparedBatchExport &&) noexcept = default;
PreparedBatchExport::~PreparedBatchExport() = default;

Result<PreparedBatchExport> prepare_batch_export(engrave::Document &document, const ExportBatchRequest &batch, const ExportLimits &limits,
                                                 FnRef<bool()> cancelled, loia::TimePoint submitted, ExportTiming &timing,
                                                 const RuntimeOptions &runtime) {
    auto state = loia::make_box<PreparedBatchExport::State>();
    state->publication_frame = batch.publication_frame;
    state->limits = limits;
    state->submitted = submitted;
    state->source_revision = document.revision();
    state->contexts.reserve(batch.items.size());

    usize last_audio = batch.items.size();
    for (usize i = 0; i < batch.items.size(); ++i) {
        auto ctx = loia::make_box<ExportContext>(batch.items[i], limits, submitted);
        if (auto ok = ctx->preflight(cancelled, runtime); !ok) return loia::Unexpected(loia::move(ok.error()));
        for (usize j = 0; j < i; ++j) {
            const auto &previous = *state->contexts[j];
            if (previous.conflicts_with(*ctx) || ctx->conflicts_with(previous)) {
                return ctx->invalid_destination(loia::format("outputs[{}] conflicts with outputs[{}] destination", i, j), cancelled);
            }
        }
        state->contexts.push_back(loia::move(ctx));
        if (batch.items[i].kind == ExportKind::AUDIO) last_audio = i;
    }

    for (usize i = 0; i < batch.items.size(); ++i) {
        auto &ctx = state->contexts[i];
        if (batch.items[i].kind != ExportKind::AUDIO) {
            if (auto ok = stage_non_audio(*ctx, document, cancelled, timing); !ok) return loia::Unexpected(loia::move(ok.error()));
        } else {
            if (auto ok = ctx->stage(cancelled); !ok) return loia::Unexpected(loia::move(ok.error()));
            const auto start = ExportTiming::Clock::now();
            auto options = ctx->request.audio_options;
            if (auto ok = ctx->check(cancelled); !ok) return ctx->fail(loia::move(ok.error()), cancelled);
            const u64 limit = audio_file_budget(limits.output_bytes);
            options.max_bytes = limit;
            options.max_write_bytes = audio_write_budget(limit);
            const auto poll = [&] { return ctx->poll(cancelled); };
            options.cancelled = engrave::FnRef<bool()>(poll);
            auto prepared = document.prepare_audio(options);
            if (!prepared) {
                auto error = api_error(prepared.error());
                if (prepared.error().reason == engrave::Reason::ASSET_UNKNOWN) error.message += "; call runtime(scope:\"configure\")";
                return ctx->fail(loia::move(error), cancelled);
            }
            timing.add("engine_call", start);
            const char *mime = audio_mime(options.format);
            if (i == last_audio) {
                state->pending_audio_index = i;
                state->pending_audio_limit = limit;
                state->pending_audio_mime = mime;
                state->pending_audio.emplace(loia::move(*prepared));
            } else {
                const auto run_start = ExportTiming::Clock::now();
                const auto staged_path = loia::path::join(ctx->cleanup.stage, "output");
                ctx->audio_running = true;
                auto audio = [&] {
                    auto pa = loia::move(*prepared);
                    return pa.run(staged_path, engrave::FnRef<bool()>(poll));
                }();
                ctx->audio_running = false;
                if (!audio) return ctx->fail(api_error(audio.error()), cancelled);
                const auto size = loia::fs::file_size(staged_path);
                if (!size || !audio->bytes || audio->bytes > limit || *size != audio->bytes) {
                    return ctx->fail(host_error(HostErrorCode::ENGINE_FAILURE, "invalid audio byte count"), cancelled);
                }
                timing.add("engine_call", run_start);
                if (auto ok = ctx->check_artifact_path(ctx->destination); !ok) return ctx->fail(loia::move(ok.error()), cancelled);
                append_audio_warnings(ctx->warnings, *audio);
                ctx->staged.push_back({staged_path, {mime, ctx->destination, audio->bytes}});
            }
        }
    }
    return PreparedBatchExport(loia::move(state));
}

Result<Json> finish_batch_export(PreparedBatchExport prepared, FnRef<bool()> cancelled, ExportTiming &timing,
                                 loia::Optional<BeginPublication> begin_publication, loia::Vec<loia::String> *visible_paths) {
    auto state_opt = loia::move(prepared.state);
    if (!state_opt) return loia::Unexpected(host_error(HostErrorCode::ENGINE_FAILURE, "batch export is not prepared"));
    auto &state = *state_opt;
    if (state->pending_audio) {
        auto &ctx = *state->contexts[state->pending_audio_index];
        if (auto ok = ctx.check(cancelled); !ok) return ctx.fail(loia::move(ok.error()), cancelled);
        const auto start = ExportTiming::Clock::now();
        const auto staged_path = loia::path::join(ctx.cleanup.stage, "output");
        ctx.audio_running = true;
        const auto poll = [&] { return ctx.poll(cancelled); };
        auto audio = state->pending_audio->run(staged_path, engrave::FnRef<bool()>(poll));
        ctx.audio_running = false;
        state->pending_audio.reset();
        if (!audio) return ctx.fail(api_error(audio.error()), cancelled);
        const auto size = loia::fs::file_size(staged_path);
        if (!size || !audio->bytes || audio->bytes > state->pending_audio_limit || *size != audio->bytes) {
            return ctx.fail(host_error(HostErrorCode::ENGINE_FAILURE, "invalid audio byte count"), cancelled);
        }
        timing.add("engine_call", start);
        if (auto ok = ctx.check_artifact_path(ctx.destination); !ok) return ctx.fail(loia::move(ok.error()), cancelled);
        append_audio_warnings(ctx.warnings, *audio);
        ctx.staged.push_back({staged_path, {state->pending_audio_mime, ctx.destination, audio->bytes}});
    }
    return publish_batch_contexts(state->contexts, state->source_revision, state->publication_frame, state->limits, state->submitted,
                                  cancelled, timing, begin_publication, visible_paths);
}

Result<Json> live_export_batch(engrave::Document &document, const ExportBatchRequest &batch, const ExportLimits &limits,
                               FnRef<bool()> cancelled, loia::TimePoint submitted, ExportTiming &timing, const RuntimeOptions &runtime,
                               loia::Optional<BeginPublication> begin_publication, loia::Vec<loia::String> *visible_paths) {
    if (!batch.batch && batch.items.size() == 1) {
        return live_export(document, batch.items[0], limits, cancelled, submitted, timing, runtime, begin_publication, visible_paths);
    }
    auto prepared = prepare_batch_export(document, batch, limits, cancelled, submitted, timing, runtime);
    if (!prepared) return loia::Unexpected(loia::move(prepared.error()));
    return finish_batch_export(loia::move(*prepared), cancelled, timing, begin_publication, visible_paths);
}

} // namespace music::api
