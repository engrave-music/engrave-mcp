// SPDX-License-Identifier: GPL-3.0-only
// Temporary Stage 2 EH bridge: wraps every @engrave call made by -fno-exceptions
// host translation units in an EH-enabled TU until Stage 3 migrates vendor/engrave.
#pragma once

#include <engrave/audio.h>
#include <engrave/describe.h>
#include <engrave/document.h>
#include <engrave/edit.h>
#include <engrave/engine.h>
#include <engrave/music.h>
#include <engrave/output.h>
#include <engrave/query.h>
#include <loia/box.h>
#include <loia/optional.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/vec.h>

#include "api_json.h"
#include "types.h"

namespace music::api::engine_eh {

Result<engrave::Result<loia::Box<engrave::Engine>>> create_engine(const engrave::EngineOptions &options) noexcept;
Result<engrave::Result<loia::Box<engrave::Document>>> open(engrave::Engine &engine, loia::StrView file,
                                                           const engrave::OpenOptions &options = {}) noexcept;
Result<engrave::Result<loia::Box<engrave::Document>>> open(engrave::Engine &engine, loia::Span<const u8> data,
                                                           const engrave::OpenOptions &options = {}) noexcept;
Result<engrave::Result<loia::Box<engrave::Document>>> create_document(engrave::Engine &engine,
                                                                      const engrave::CreateOptions &options) noexcept;
Result<engrave::Result<engrave::TypeInfo>> describe(const engrave::Engine &engine, loia::StrView type) noexcept;
Result<engrave::Result<void>> set_soundfonts(engrave::Engine &engine, const loia::Vec<loia::String> &files) noexcept;
Result<engrave::Result<void>> add_font(engrave::Engine &engine, loia::StrView file) noexcept;

Result<loia::Vec<engrave::TypeInfo>> describe(const engrave::Engine &engine) noexcept;
Result<loia::Vec<engrave::StyleInfo>> describe_styles(const engrave::Engine &engine) noexcept;
Result<loia::Vec<engrave::TemplateInfo>> templates(const engrave::Engine &engine) noexcept;
Result<loia::Vec<engrave::InstrumentInfo>> instruments(const engrave::Engine &engine) noexcept;
Result<engrave::Capabilities> capabilities(const engrave::Engine &engine) noexcept;

Result<engrave::Result<engrave::Outline>> outline(engrave::Document &doc, const engrave::ScoreSel &score = {}) noexcept;
Result<engrave::Result<engrave::QueryResult>> query(engrave::Document &doc, const engrave::Query &request) noexcept;
Result<engrave::Result<loia::Vec<engrave::PropertyRead>>> get(engrave::Document &doc, const engrave::Ref &target,
                                                              const loia::Vec<loia::String> &props = {}) noexcept;
Result<engrave::Result<i32>> page_count(engrave::Document &doc, const engrave::ScoreSel &score = {}) noexcept;
Result<engrave::Result<engrave::AudioTracks>> audio_tracks(engrave::Document &doc, const engrave::ScoreSel &score = {}) noexcept;
Result<engrave::Result<engrave::MusicWindow>> read_music(const engrave::Document &doc, const engrave::MusicRange &range) noexcept;
Result<engrave::Result<engrave::EditResult>> write_phrase(engrave::Document &doc, const engrave::Phrase &phrase,
                                                          const engrave::EditOptions &options = {}) noexcept;
Result<engrave::Result<engrave::EditResult>> edit(engrave::Document &doc, const engrave::Batch &batch,
                                                  const engrave::EditOptions &options) noexcept;
Result<engrave::Result<void>> checkpoint(engrave::Document &doc, loia::StrView name,
                                         loia::Optional<engrave::FnRef<bool()>> cancelled = loia::nullopt) noexcept;
Result<engrave::Result<void>> restore_checkpoint(engrave::Document &doc, loia::StrView name) noexcept;
Result<engrave::Result<void>> drop_checkpoint(engrave::Document &doc, loia::StrView name) noexcept;
Result<engrave::Result<loia::Vec<u8>>> export_score(engrave::Document &doc, const engrave::ExportOptions &options) noexcept;
Result<engrave::Result<engrave::ExportOutput>> export_score_with_warnings(engrave::Document &doc,
                                                                          const engrave::ExportOptions &options) noexcept;
Result<engrave::Result<engrave::Positions>> positions(engrave::Document &doc, engrave::PositionKind kind, const engrave::ScoreSel &score,
                                                      const engrave::CaptureOptions &capture) noexcept;
Result<engrave::Result<engrave::RenderOutput>> render(engrave::Document &doc, const engrave::RenderOptions &options) noexcept;
Result<engrave::Result<engrave::PreparedAudio>> prepare_audio(engrave::Document &doc, const engrave::AudioOptions &options) noexcept;

Result<engrave::Result<engrave::AudioRenderResult>> run_audio(engrave::PreparedAudio &audio, loia::StrView output_path,
                                                              loia::Optional<engrave::FnRef<bool()>> cancelled = loia::nullopt) noexcept;

} // namespace music::api::engine_eh
