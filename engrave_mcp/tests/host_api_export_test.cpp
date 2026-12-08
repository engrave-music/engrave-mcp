#include <engrave/fs.h>
#include <loia/expected.h>
#include <loia/fmt.h>
#include <loia/optional.h>
#include <loia/utility.h>

#include "api_json_internal.h"
#include "arguments.h"
#include "engine_eh_bridge.h"
#include "export_timing.h"
#include "json_enum.h"
#include "tests/host_api_test_support.h"

using namespace host_api_test;
using music::api::HostApi;
using music::api::HostErrorCode;
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

namespace {

loia::String read(loia::StrView p) { return require_fs(engrave::fs::read_file_string(p), loia::format("cannot read {}", p)); }

} // namespace

TEST_F(HostApiTest, OnlyUncompressedScoreFilesMayExceedTheByteInputLimit) {
    auto &api = session();
    const auto limits = json_at(ok(api, "runtime_info", music::make_object()), "limits");
    EXPECT_EQ(json_as<loia::usize>(json_at(limits, "input_bytes")), 8u * 1024 * 1024);
    EXPECT_EQ(json_as<loia::usize>(json_at(limits, "uncompressed_file_bytes")), 64u * 1024 * 1024);

    const auto created = ok(api, "score_create", json_obj({{"title", "Large native score"}}));
    const auto doc = music::json_string(json_at(created, "document"));
    const auto exported = [&](engrave::Format format) {
        loia::String bytes;
        const auto done = api.with_document(doc, {}, [&](engrave::Document &d) -> music::api::Result<void> {
            auto bridged = music::api::engine_eh::export_score(d, {.format = format});
            if (!bridged) return loia::Unexpected(loia::move(bridged.error()));
            if (!*bridged) return loia::Unexpected(music::api::api_error(bridged->error()));
            bytes.assign(reinterpret_cast<const char *>((*bridged)->data()), (*bridged)->size());
            return {};
        });
        if (!done) ADD_FAILURE() << done.error().message;
        return bytes;
    };
    auto xml = exported(engrave::Format::MSCX);
    const auto archive = exported(engrave::Format::MSCZ);

    ScratchDir scratch("host-api-input-limit");
    const auto write = [](loia::StrView p, loia::StrView bytes) {
        require_fs(engrave::fs::write_file_string(p, bytes), loia::format("cannot write {}", p));
    };

    // Trailing whitespace after the root element keeps the score readable while passing the byte limit.
    xml.resize((8u * 1024 * 1024) + 1, ' ');
    const auto large = scratch.child("large.MSCX");
    write(large, xml);
    const auto opened = ok(api, "score_open", json_obj({{"path", path_text(large)}}));
    EXPECT_EQ(json_at(json_at(opened, "outline"), "measure_count"), json_at(json_at(created, "outline"), "measure_count"));
    error(api, "score_open", json_obj({{"path", path_text(large)}, {"format", "mscz"}}), "ResourceLimit");
    // Called directly: the shared helper would log the 11 MiB base64 argument.
    const auto inline_data = api.open(json_obj({{"data", b64(xml)}, {"format", "mscx"}}));
    ASSERT_EQ(json_at(inline_data, "ok"), false);
    EXPECT_EQ(json_at(json_at(inline_data, "error"), "code"), "ResourceLimit");

    const auto compressed = scratch.child("large.mscz");
    write(compressed, archive);
    require_fs(engrave::fs::resize_file(compressed, (8u * 1024 * 1024) + 1), "resize compressed");
    error(api, "score_open", json_obj({{"path", path_text(compressed)}}), "ResourceLimit");

    require_fs(engrave::fs::resize_file(large, (64u * 1024 * 1024) + 1), "resize large");
    error(api, "score_open", json_obj({{"path", path_text(large)}}), "ResourceLimit");
}

TEST(HostApi, SoundFontSelectorBounds) {
    const loia::String selectors[] = {loia::String::repeated('x', 4096), loia::String::repeated('x', 4097), loia::String("kit\0.sf3", 8)};
    for (const auto &selector : selectors) {
        const auto request = music::api::decode_export(
            json_obj({{"document", "doc"},
                      {"format", "wav"},
                      {"path", "test.wav"},
                      {"options", json_obj({{"tracks", music::json_array({json_obj({{"track", 0}, {"soundfont", selector}})})}})}}));
        EXPECT_EQ(request.has_value(), selector.size() == 4096) << selector.size();
    }
}

TEST(HostApi, CustomValidatorAndCodecRepairHints) {
    const auto missing_target = music::api::detail::decode_score_query(json_obj({{"document", "doc"}, {"mode", "properties"}}));
    ASSERT_FALSE(missing_target);
    EXPECT_EQ(missing_target.error().message, "target: missing field; expected an EID or address");

    const auto bad_excerpt = music::api::detail::decode_score_query(json_obj({{"document", "doc"}, {"mode", "elements"}, {"excerpt", 9}}));
    ASSERT_FALSE(bad_excerpt);
    EXPECT_EQ(bad_excerpt.error().message, "excerpt: invalid element ID; expected a canonical EID");

    const auto bad_offset = loia::from_json_dom<engrave::Fraction>(Json(5));
    ASSERT_FALSE(bad_offset);
    EXPECT_EQ(music::api::detail::decode_error(bad_offset.error(), "offset").message,
              "offset: invalid fraction; expected 0 or numerator/positive-denominator");
}

TEST(HostApi, ToolContractOpenDataAndRecovery) {
    ASSERT_EQ(g_args.size(), 4u) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    const auto paths = contract_paths();
    ScratchDir scratch("host-api-open");
    auto made = HostApi::create({.resources = paths.assets});
    ASSERT_TRUE(made) << made.error().message;
    auto &host = **made;

    const auto info = ok(host, "runtime_info", json_obj({{"scope", "templates"}}));
    const auto doc = json_at(ok(host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}})), "document");
    const auto linked_doc = json_at(ok(host, "score_open", json_obj({{"path", path_text(paths.linked_input)}})), "document");

    auto bytes = read(paths.linked_input);
    auto opened_bytes = ok(host, "score_open", json_obj({{"data", b64(bytes)}, {"format", "mscx"}}));
    ok(host, "score_close", json_obj({{"document", json_at(opened_bytes, "document")}}));
    const auto version_pos = bytes.find("version=\"4.70\"");
    ASSERT_TRUE(version_pos.has_value()) << "fixture version missing";
    const auto old = bytes.substr(0, *version_pos) + "version=\"4.50\"" + bytes.substr(*version_pos + 14);
    error(host, "score_open", json_obj({{"data", b64(old)}, {"format", "mscx"}}), "Unsupported");
    const auto old_path = scratch.child("old.mscx");
    require_fs(engrave::fs::write_file_string(old_path, old), "write old_path");
    error(host, "score_open", json_obj({{"path", path_text(old_path)}}), "Unsupported");
    ok(host, "score_close", json_obj({{"document", linked_doc}}));
    error(host, "score_outline", json_obj({{"document", linked_doc}}), "NotFound");
    auto by_template_path = ok(host, "score_create", json_obj({{"template_path", json_at(json_at(info, "templates")[0], "path")}}));
    ASSERT_TRUE(json_at(by_template_path, "document") != linked_doc) << "closed token was reused";
    ok(host, "score_close", json_obj({{"document", json_at(by_template_path, "document")}}));

    // Reject a genuinely corrupt score without damaging another open document.
    const auto corrupt_path = scratch.child("corrupt.mscx");
    require_fs(engrave::fs::write_file_string(corrupt_path, "not a MuseScore score"), "write corrupt_path");
    error(host, "score_open", json_obj({{"path", path_text(corrupt_path)}}), "InvalidInput");
    ok(host, "score_outline", json_obj({{"document", doc}}));

    // A public callback failure exercises the host's recovery probe and
    // lifetime guard without access to the engine's private edit hooks.
    auto recovery = ok(host, "score_open", json_obj({{"path", path_text(paths.linked_input)}}));
    const auto recovery_doc = json_at(recovery, "document");
    auto failed = host.with_document(music::json_sv(recovery_doc), {}, [](engrave::Document &) -> music::api::Result<void> {
        return loia::Unexpected(music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "callback failure"});
    });
    ASSERT_TRUE(!failed && failed.error().code == HostErrorCode::ENGINE_FAILURE) << "callback failure was not reported";
    ok(host, "score_query", json_obj({{"document", recovery_doc}, {"mode", "audio_tracks"}}));
    bool reached = false;
    ASSERT_TRUE(bool(host.with_document(music::json_sv(recovery_doc), {},
                                        [&](engrave::Document &) -> music::api::Result<void> {
                                            reached = true;
                                            return {};
                                        })) &&
                reached)
        << "healthy document was not recovered after callback failure";
    // An engine_eh error returned from inside with_document must also unwind the borrowed Guard cleanly.
    auto eh_failed = host.with_document(music::json_sv(recovery_doc), {}, [](engrave::Document &d) -> music::api::Result<void> {
        auto bridged = music::api::engine_eh::outline(d, engrave::ScoreSel{engrave::ElementId{0x1234, 0x5678}});
        if (!bridged) return loia::Unexpected(loia::move(bridged.error()));
        if (!*bridged) return loia::Unexpected(music::api::api_error(bridged->error()));
        return {};
    });
    ASSERT_FALSE(eh_failed);
    EXPECT_EQ(eh_failed.error().code, HostErrorCode::NOT_FOUND);
    bool reborrowed = false;
    ASSERT_TRUE(bool(host.with_document(music::json_sv(recovery_doc), {},
                                        [&](engrave::Document &) -> music::api::Result<void> {
                                            reborrowed = true;
                                            return {};
                                        })) &&
                reborrowed)
        << "document remained borrowed after engine_eh error inside with_document";
    const Json style = json_obj({{"op", "set_style"}, {"style", "staffDistance"}, {"value", 9.0}});
    ok(host, "score_edit", json_obj({{"document", recovery_doc}, {"ops", music::json_array({style})}}));
    ok(host, "score_close", json_obj({{"document", recovery_doc}}));
    require_fs(engrave::fs::remove(corrupt_path), "remove corrupt_path");
}

TEST(HostApi, ToolContractRuntimeAssetsAndSoundFonts) {
    ASSERT_EQ(g_args.size(), 4u) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    const auto paths = contract_paths();
    ScratchDir scratch("host-api-assets");
    const auto font_input = scratch.child("font.otf"), add_font_input = scratch.child("another.ttf"),
               sf_input = scratch.child("initial.sf3"), invalid_sf = scratch.child("invalid.sf2");
    require_fs(engrave::fs::copy_file(engrave::fs::join(paths.assets, "fonts/petaluma/PetalumaScript.otf"), font_input), "copy font");
    require_fs(engrave::fs::copy_file(engrave::fs::join(paths.assets, "fonts/FreeSerif.ttf"), add_font_input), "copy add_font");
    require_fs(engrave::fs::copy_file(paths.original_sf, sf_input), "copy sf");
    require_fs(engrave::fs::write_file_string(invalid_sf, "not a soundfont"), "write invalid_sf");
    engrave::EngineOptions options;
    options.resources = paths.assets;
    options.fonts = loia::Vec<loia::String>::of(font_input);
    options.soundfonts = loia::Vec<loia::String>::of(sf_input);
    auto made = HostApi::create(options);
    ASSERT_TRUE(made) << made.error().message;
    loia::Optional<loia::Box<HostApi>> host_slot = loia::move(*made);
    auto *host = (*host_slot).get();
    auto initial = host->runtime_options();
    ASSERT_TRUE(bool(initial)) << "initial capture failed";
    ASSERT_TRUE(initial->fonts.size() == 1 && initial->soundfonts.size() == 1) << "startup assets absent";
    const auto initial_font = initial->fonts[0], initial_sf = initial->soundfonts[0].copy;
    EXPECT_EQ(initial->soundfonts[0].source, sf_input);
    ASSERT_TRUE(initial_font != font_input && initial_sf != sf_input) << "startup assets were not copied";
    const auto font_bytes = read(initial_font), sf_bytes = read(initial_sf);
    require_fs(engrave::fs::write_file_string(font_input, "changed"), "overwrite font_input");
    require_fs(engrave::fs::write_file_string(sf_input, "changed"), "overwrite sf_input");
    ASSERT_TRUE(read(initial_font) == font_bytes && read(initial_sf) == sf_bytes) << "startup asset changed with caller input";

    const auto doc = json_at(ok(*host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}})), "document");
    const auto revision_before_assets = json_at(ok(*host, "score_outline", json_obj({{"document", doc}})), "revision");
    error(*host, "runtime_configure",
          json_obj({{"add_font", path_text(add_font_input)}, {"soundfonts", music::json_array({path_text(invalid_sf)})}}), "InvalidInput");
    ASSERT_EQ(host->runtime_options()->fonts.size(), 1u);
    ok(*host, "runtime_configure", json_obj({{"add_font", path_text(add_font_input)}}));
    auto font_info = ok(*host, "runtime_info", music::make_object());
    ASSERT_TRUE(json_at(font_info, "fonts").size() == 2) << "runtime font missing";
    ok(*host, "runtime_configure", json_obj({{"add_font", path_text(add_font_input)}}));
    auto duplicate_font = ok(*host, "runtime_info", music::make_object());
    ASSERT_TRUE(json_at(duplicate_font, "fonts") == json_at(font_info, "fonts")) << "duplicate font was not idempotent";
    auto font_capture = host->runtime_options();
    ASSERT_TRUE(bool(font_capture)) << "font capture failed";
    const auto new_font = font_capture->fonts[1];
    const auto new_font_bytes = read(new_font);
    require_fs(engrave::fs::write_file_string(add_font_input, "changed"), "overwrite add_font_input");
    ASSERT_TRUE(read(new_font) == new_font_bytes && initial->fonts.size() == 1) << "font snapshot changed";
    error(*host, "runtime_configure", json_obj({{"add_font", path_text(add_font_input)}}), "InvalidInput");
    ASSERT_TRUE(host->runtime_options()->fonts.size() == 2) << "failed font change altered the selection";
    ok(*host, "runtime_configure", json_obj({{"soundfonts", music::json_array({path_text(paths.replacement_sf)})}}));
    auto replacement = host->runtime_options();
    ASSERT_TRUE(bool(replacement)) << "soundfont capture failed";
    const auto selected_path = replacement->soundfonts[0].copy;
    ASSERT_TRUE(read(selected_path) == read(paths.replacement_sf)) << "selected SoundFont bytes differ";
    error(*host, "runtime_configure", json_obj({{"soundfonts", music::json_array({path_text(invalid_sf)})}}), "InvalidInput");
    auto retained = host->runtime_options();
    ASSERT_TRUE(retained && retained->soundfonts[0].copy == selected_path) << "failed SoundFont change replaced selection";
    error(*host, "runtime_configure", json_obj({{"add_font", path_text(add_font_input)}, {"soundfonts", music::make_array()}}),
          "InvalidInput");
    ASSERT_EQ(host->runtime_options()->soundfonts[0].copy, selected_path);
    ASSERT_EQ(host->runtime_options()->fonts.size(), 2u);

    ok(*host, "runtime_configure", json_obj({{"soundfonts", music::make_array()}}));
    ASSERT_TRUE(!engrave::fs::exists(initial_sf) && !engrave::fs::exists(selected_path)) << "replaced assets survived selection removal";
    auto still_open = ok(*host, "score_outline", json_obj({{"document", doc}}));
    ASSERT_TRUE(json_at(still_open, "revision") == revision_before_assets) << "runtime assets changed document revision";
    // Keep a document open: HostApi's destructor must close it before Engine.
    host = nullptr;
    host_slot.reset();
    ASSERT_TRUE(!engrave::fs::exists(initial_font) && !engrave::fs::exists(initial_sf) && !engrave::fs::exists(new_font) &&
                !engrave::fs::exists(selected_path))
        << "host did not release assets";
}

TEST(HostApi, ToolContractLiveExportAndCancellation) {
    ASSERT_EQ(g_args.size(), 4u) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    const auto paths = contract_paths();
    ScratchDir scratch("host-api-export");
    auto made = HostApi::create({.resources = paths.assets});
    ASSERT_TRUE(made) << made.error().message;
    auto &host = **made;

    ok(host, "runtime_configure", json_obj({{"soundfonts", music::json_array({path_text(paths.replacement_sf)})}}));
    const auto retained = host.runtime_options();
    ASSERT_TRUE(retained && !retained->soundfonts.empty()) << "soundfont capture failed";
    const auto selected_path = retained->soundfonts[0].copy;
    const Json phrase_lane = json_obj({{"measure", 1}, {"content", "Eb4"}});

    const auto short_template = engrave::fs::join(paths.golden_root, "ghost_note.mscx");
    const auto export_doc = json_at(ok(host, "score_create", json_obj({{"template_path", path_text(short_template)}})), "document");
    ASSERT_TRUE(
        json_as<bool>(json_at(host.write_phrase(json_obj({{"document", export_doc}, {"lanes", music::json_array({phrase_lane})}})), "ok")));
    loia::Vec<loia::String> selectors = loia::Vec<loia::String>::of(
        paths.replacement_sf,
        engrave::fs::join(engrave::fs::parent_path(paths.replacement_sf), ".", engrave::fs::filename(paths.replacement_sf)), selected_path,
        loia::String(engrave::fs::filename(paths.replacement_sf)), loia::String(engrave::fs::stem(paths.replacement_sf)));
    if (const auto cwd = engrave::fs::current_path()) {
        if (const auto rel = engrave::fs::relative(paths.replacement_sf, *cwd); rel && !rel->empty()) {
            selectors.push_back(*rel);
        }
    }
    for (const auto &selector : selectors) {
        auto target = scratch.child("soundfont-selection.wav");
        auto request = music::api::decode_export(json_obj(
            {{"document", export_doc},
             {"format", "wav"},
             {"path", path_text(target)},
             {"options", json_obj({{"tracks", music::json_array({json_obj({{"track", 0}, {"soundfont", path_text(selector)}})})}})}}));
        ASSERT_TRUE(request) << request.error().message.c_str();
        const auto rendered =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", target);
                auto result = music::api::live_export(
                    document, *request, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *retained);
                if (!result) return loia::Unexpected(result.error());
                return {};
            });
        ASSERT_TRUE(rendered) << engrave::fs::to_generic(selector).c_str() << ": " << rendered.error().message.c_str();
        EXPECT_TRUE(read(target).starts_with("RIFF"));
        require_fs(engrave::fs::remove(target), "remove target");
    }

    // Publication gate rejection must preserve exact Cancelled vs DeadlineExceeded
    // status even when request_cancel has not yet flipped to true.
    {
        const auto cancel_target = scratch.child("gate-cancel.pdf");
        auto cancel_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "pdf"}, {"path", path_text(cancel_target)}}));
        ASSERT_TRUE(cancel_req) << cancel_req.error().message.c_str();
        const auto res = host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("test", cancel_target);
            auto output = music::api::live_export(
                document, *cancel_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *retained,
                [](music::FnRef<bool()>, const Json &, music::usize) { return music::api::PublicationAdmission::CANCELLED; });
            if (output) {
                return loia::Unexpected(music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected Cancelled"});
            }
            if (output.error().code != HostErrorCode::CANCELLED) return loia::Unexpected(output.error());
            return {};
        });
        ASSERT_TRUE(res) << music::json_enum_name(res.error().code) << ": " << res.error().message.c_str();
        EXPECT_FALSE(engrave::fs::exists(cancel_target));

        const auto deadline_target = scratch.child("gate-deadline.pdf");
        auto deadline_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "pdf"}, {"path", path_text(deadline_target)}}));
        ASSERT_TRUE(deadline_req) << deadline_req.error().message.c_str();
        const auto dl_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", deadline_target);
                auto output = music::api::live_export(
                    document, *deadline_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *retained,
                    [](music::FnRef<bool()>, const Json &, music::usize) { return music::api::PublicationAdmission::DEADLINE_EXCEEDED; });
                if (output) {
                    return loia::Unexpected(
                        music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected DeadlineExceeded"});
                }
                if (output.error().code != HostErrorCode::DEADLINE_EXCEEDED) return loia::Unexpected(output.error());
                return {};
            });
        ASSERT_TRUE(dl_res) << music::json_enum_name(dl_res.error().code) << ": " << dl_res.error().message.c_str();
        EXPECT_FALSE(engrave::fs::exists(deadline_target));
    }
    {
        const auto midi_target = scratch.child("bounded-export.mid");
        auto midi_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "midi"}, {"path", path_text(midi_target)}}));
        ASSERT_TRUE(midi_req) << midi_req.error().message.c_str();
        const auto midi_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", midi_target);
                auto output =
                    music::api::live_export(document, *midi_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing);
                if (!output) return loia::Unexpected(output.error());
                return {};
            });
        ASSERT_TRUE(midi_res) << music::json_enum_name(midi_res.error().code) << ": " << midi_res.error().message.c_str();
        EXPECT_TRUE(read(midi_target).starts_with("MThd"));
        require_fs(engrave::fs::remove(midi_target), "remove midi_target");

        const auto midi_cancel_target = scratch.child("cancelled-export.mid");
        auto midi_cancel_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "midi"}, {"path", path_text(midi_cancel_target)}}));
        ASSERT_TRUE(midi_cancel_req) << midi_cancel_req.error().message.c_str();
        const auto cancel_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", midi_cancel_target);
                auto output = music::api::live_export(
                    document, *midi_cancel_req, {}, [] { return true; }, music::api::ExportTiming::Clock::now(), timing);
                if (output) {
                    return loia::Unexpected(music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected Cancelled"});
                }
                if (output.error().code != HostErrorCode::CANCELLED) return loia::Unexpected(output.error());
                return {};
            });
        ASSERT_TRUE(cancel_res) << music::json_enum_name(cancel_res.error().code) << ": " << cancel_res.error().message.c_str();
        EXPECT_FALSE(engrave::fs::exists(midi_cancel_target));

        const auto midi_limit_target = scratch.child("over-limit-export.mid");
        auto midi_limit_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "midi"}, {"path", path_text(midi_limit_target)}}));
        ASSERT_TRUE(midi_limit_req) << midi_limit_req.error().message.c_str();
        music::api::ExportLimits tiny;
        tiny.output_bytes = 1;
        const auto limit_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", midi_limit_target);
                auto output = music::api::live_export(
                    document, *midi_limit_req, tiny, [] { return false; }, music::api::ExportTiming::Clock::now(), timing);
                if (output) {
                    return loia::Unexpected(
                        music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected ResourceLimit"});
                }
                if (output.error().code != HostErrorCode::RESOURCE_LIMIT) return loia::Unexpected(output.error());
                return {};
            });
        ASSERT_TRUE(limit_res) << music::json_enum_name(limit_res.error().code) << ": " << limit_res.error().message.c_str();
        EXPECT_FALSE(engrave::fs::exists(midi_limit_target));
    }
    ok(host, "score_close", json_obj({{"document", export_doc}}));
}
