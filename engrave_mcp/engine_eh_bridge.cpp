// SPDX-License-Identifier: GPL-3.0-only
// Compiled WITHOUT -fno-exceptions and WITHOUT :host_pch (temporary Stage 2 bridge).
#include "engine_eh_bridge.h"

#include <exception>

namespace music::api::engine_eh {
namespace {

template <class Fn>
auto catch_engine(Fn &&fn) noexcept -> Result<decltype(fn())> {
    try {
        return fn();
    } catch (const std::exception &e) {
        return loia::Unexpected(HostError{
            .code = HostErrorCode::ENGINE_FAILURE,
            .message = e.what() ? loia::String(e.what()) : loia::String("unknown engine failure"),
        });
    } catch (...) {
        return loia::Unexpected(HostError{
            .code = HostErrorCode::ENGINE_FAILURE,
            .message = "unknown engine failure",
        });
    }
}

} // namespace

Result<engrave::Result<loia::Box<engrave::Engine>>> create_engine(const engrave::EngineOptions &options) noexcept {
    return catch_engine([&] { return engrave::Engine::create(options); });
}

Result<engrave::Result<loia::Box<engrave::Document>>> open(engrave::Engine &engine, loia::StrView file,
                                                           const engrave::OpenOptions &options) noexcept {
    return catch_engine([&] { return engine.open(file, options); });
}

Result<engrave::Result<loia::Box<engrave::Document>>> open(engrave::Engine &engine, loia::Span<const u8> data,
                                                           const engrave::OpenOptions &options) noexcept {
    return catch_engine([&] { return engine.open(data, options); });
}

Result<engrave::Result<loia::Box<engrave::Document>>> create_document(engrave::Engine &engine,
                                                                      const engrave::CreateOptions &options) noexcept {
    return catch_engine([&] { return engine.create_document(options); });
}

Result<engrave::Result<engrave::TypeInfo>> describe(const engrave::Engine &engine, loia::StrView type) noexcept {
    return catch_engine([&] { return engine.describe(type); });
}

Result<engrave::Result<void>> set_soundfonts(engrave::Engine &engine, const loia::Vec<loia::String> &files) noexcept {
    return catch_engine([&] { return engine.set_soundfonts(files); });
}

Result<engrave::Result<void>> add_font(engrave::Engine &engine, loia::StrView file) noexcept {
    return catch_engine([&] { return engine.add_font(file); });
}

Result<loia::Vec<engrave::TypeInfo>> describe(const engrave::Engine &engine) noexcept {
    return catch_engine([&] { return engine.describe(); });
}

Result<loia::Vec<engrave::StyleInfo>> describe_styles(const engrave::Engine &engine) noexcept {
    return catch_engine([&] { return engine.describe_styles(); });
}

Result<loia::Vec<engrave::TemplateInfo>> templates(const engrave::Engine &engine) noexcept {
    return catch_engine([&] { return engine.templates(); });
}

Result<loia::Vec<engrave::InstrumentInfo>> instruments(const engrave::Engine &engine) noexcept {
    return catch_engine([&] { return engine.instruments(); });
}

Result<engrave::Capabilities> capabilities(const engrave::Engine &engine) noexcept {
    return catch_engine([&] { return engine.capabilities(); });
}

Result<engrave::Result<engrave::Outline>> outline(engrave::Document &doc, const engrave::ScoreSel &score) noexcept {
    return catch_engine([&] { return doc.outline(score); });
}

Result<engrave::Result<engrave::QueryResult>> query(engrave::Document &doc, const engrave::Query &request) noexcept {
    return catch_engine([&] { return doc.query(request); });
}

Result<engrave::Result<loia::Vec<engrave::PropertyRead>>> get(engrave::Document &doc, const engrave::Ref &target,
                                                              const loia::Vec<loia::String> &props) noexcept {
    return catch_engine([&] { return doc.get(target, props); });
}

Result<engrave::Result<i32>> page_count(engrave::Document &doc, const engrave::ScoreSel &score) noexcept {
    return catch_engine([&] { return doc.page_count(score); });
}

Result<engrave::Result<engrave::AudioTracks>> audio_tracks(engrave::Document &doc, const engrave::ScoreSel &score) noexcept {
    return catch_engine([&] { return doc.audio_tracks(score); });
}

Result<engrave::Result<engrave::MusicWindow>> read_music(const engrave::Document &doc, const engrave::MusicRange &range) noexcept {
    return catch_engine([&] { return doc.read_music(range); });
}

Result<engrave::Result<engrave::EditResult>> write_phrase(engrave::Document &doc, const engrave::Phrase &phrase,
                                                          const engrave::EditOptions &options) noexcept {
    return catch_engine([&] { return doc.write_phrase(phrase, options); });
}

Result<engrave::Result<engrave::EditResult>> edit(engrave::Document &doc, const engrave::Batch &batch,
                                                  const engrave::EditOptions &options) noexcept {
    return catch_engine([&] { return doc.edit(batch, options); });
}

Result<engrave::Result<void>> checkpoint(engrave::Document &doc, loia::StrView name,
                                         loia::Optional<engrave::FnRef<bool()>> cancelled) noexcept {
    return catch_engine([&] { return doc.checkpoint(name, cancelled); });
}

Result<engrave::Result<void>> restore_checkpoint(engrave::Document &doc, loia::StrView name) noexcept {
    return catch_engine([&] { return doc.restore_checkpoint(name); });
}

Result<engrave::Result<void>> drop_checkpoint(engrave::Document &doc, loia::StrView name) noexcept {
    return catch_engine([&] { return doc.drop_checkpoint(name); });
}

Result<engrave::Result<loia::Vec<u8>>> export_score(engrave::Document &doc, const engrave::ExportOptions &options) noexcept {
    return catch_engine([&] { return doc.export_score(options); });
}

Result<engrave::Result<engrave::ExportOutput>> export_score_with_warnings(engrave::Document &doc,
                                                                          const engrave::ExportOptions &options) noexcept {
    return catch_engine([&] { return doc.export_score_with_warnings(options); });
}

Result<engrave::Result<engrave::Positions>> positions(engrave::Document &doc, engrave::PositionKind kind, const engrave::ScoreSel &score,
                                                      const engrave::CaptureOptions &capture) noexcept {
    return catch_engine([&] { return doc.positions(kind, score, capture); });
}

Result<engrave::Result<engrave::RenderOutput>> render(engrave::Document &doc, const engrave::RenderOptions &options) noexcept {
    return catch_engine([&] { return doc.render(options); });
}

Result<engrave::Result<engrave::PreparedAudio>> prepare_audio(engrave::Document &doc, const engrave::AudioOptions &options) noexcept {
    return catch_engine([&] { return doc.prepare_audio(options); });
}

Result<engrave::Result<engrave::AudioRenderResult>> run_audio(engrave::PreparedAudio &audio, loia::StrView output_path,
                                                              loia::Optional<engrave::FnRef<bool()>> cancelled) noexcept {
    return catch_engine([&] { return audio.run(output_path, cancelled); });
}

} // namespace music::api::engine_eh
