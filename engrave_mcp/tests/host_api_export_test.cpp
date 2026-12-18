#include <loia/macros/test.h>

import engrave;
import engrave_mcp.host;
import engrave_mcp.host_api_test_support;
import engrave_mcp.json;
import engrave_mcp.test_json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.mem;
import loia.reflect;
import loia.sys;
import loia.test;
import loia.text;

using namespace host_api_test;
using music::api::HostApi;
using music::api::HostErrorCode;
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

namespace {

loia::String read(loia::StrView p) { return require_fs(loia::fs::read_file_string(p), loia::format("cannot read {}", p)); }

Json export_score(HostApi &host, const Json &doc, loia::StrView format, loia::StrView path, Json options) {
    const auto request = music::api::decode_export(
        json_obj({{"document", doc}, {"format", format}, {"path", path_text(path)}, {"options", loia::move(options)}}));
    if (!request) return music::api::error_envelope(request.error());
    Json report;
    const auto result = host.with_document(music::json_sv(doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
        music::api::ExportTiming timing("test", loia::String(path));
        auto output = music::api::live_export(document, *request, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing);
        if (!output) return loia::Unexpected(loia::move(output.error()));
        report = loia::move(*output);
        return {};
    });
    return result ? report : music::api::error_envelope(result.error());
}
} // namespace

TEST("HostApiTest/OnlyUncompressedScoreFilesMayExceedTheByteInputLimit") {
    HostApiTest fx;
    auto &api = fx.session();
    const auto limits = json_at(ok(api, "runtime", music::make_object()), "limits");
    CHECK(json_as<loia::usize>(json_at(limits, "input_bytes")) == 8u * 1024 * 1024);
    CHECK(json_as<loia::usize>(json_at(limits, "uncompressed_file_bytes")) == 64u * 1024 * 1024);

    const auto created = ok(api, "score_create", json_obj({{"title", "Large native score"}}));
    const auto doc = music::json_string(json_at(created, "document"));
    const auto exported = [&](engrave::Format format) {
        loia::String bytes;
        const auto done = api.with_document(doc, {}, [&](engrave::Document &d) -> music::api::Result<void> {
            auto exported = d.export_score({.format = format});
            if (!exported) return loia::Unexpected(music::api::api_error(exported.error()));
            bytes.assign(reinterpret_cast<const char *>(exported->data()), exported->size());
            return {};
        });
        if (!done) CHECK(false, "{}", done.error().message);
        return bytes;
    };
    auto xml = exported(engrave::Format::MSCX);
    const auto archive = exported(engrave::Format::MSCZ);

    ScratchDir scratch("host-api-input-limit");
    const auto write = [](loia::StrView p, loia::StrView bytes) {
        require_fs(loia::fs::write_file_string(p, bytes), loia::format("cannot write {}", p));
    };

    // Trailing whitespace after the root element keeps the score readable while passing the byte limit.
    xml.resize((8u * 1024 * 1024) + 1, ' ');
    const auto large = scratch.child("large.MSCX");
    write(large, xml);
    const auto opened = ok(api, "score_open", json_obj({{"path", path_text(large)}}));
    CHECK(json_at(json_at(opened, "outline"), "measure_count") == json_at(json_at(created, "outline"), "measure_count"));
    error(api, "score_open", json_obj({{"path", path_text(large)}, {"format", "mscz"}}), "ResourceLimit");
    // Called directly: the shared helper would log the 11 MiB base64 argument.
    const auto inline_data = api.open(json_obj({{"data", b64(xml)}, {"format", "mscx"}}));
    REQUIRE(json_at(inline_data, "ok") == false);
    CHECK(json_at(json_at(inline_data, "error"), "code") == "ResourceLimit");

    const auto compressed = scratch.child("large.mscz");
    write(compressed, archive);
    require_fs(loia::fs::resize_file(compressed, (8u * 1024 * 1024) + 1), "resize compressed");
    error(api, "score_open", json_obj({{"path", path_text(compressed)}}), "ResourceLimit");

    require_fs(loia::fs::resize_file(large, (64u * 1024 * 1024) + 1), "resize large");
    error(api, "score_open", json_obj({{"path", path_text(large)}}), "ResourceLimit");
}

TEST("HostApi/ExportOptionEligibilityFollowsTheFormatEvenForFalseAndZero") {
    const auto decode = [](loia::StrView format, const Json &options) {
        return music::api::decode_export(json_obj({{"document", "doc"}, {"format", format}, {"path", "out"}, {"options", options}}));
    };
    const auto midi = json_obj({{"midi_rpns", false}, {"expand_repeats", false}});
    const auto pages = json_obj({{"first_page", 1}, {"background", false}});
    const auto png = json_obj({{"transparent", false}, {"dpi", 72}});
    const auto audio = json_obj({{"reverb", false}, {"expand_repeats", true}});
    const auto midi_req = decode("midi", midi);
    REQUIRE(midi_req);
    CHECK(midi_req->score_options.midi_expand_repeats == false);
    CHECK(!decode("pdf", pages));
    CHECK(decode("pdf", json_obj({{"background", true}})));
    CHECK(!decode("mp3", json_obj({{"bit_depth", 16}})));
    CHECK(!decode("wav", json_obj({{"bitrate_kbps", 128}})));
    CHECK(decode("svg", pages));
    CHECK(decode("png", png));
    const auto flac_req = decode("flac", audio);
    REQUIRE(flac_req);
    CHECK(flac_req->audio_options.use_repeats == true);
    CHECK(decode("mxl", music::make_object()));
    CHECK(!decode("musicxml", midi));
    CHECK(!decode("measure_positions", pages));
    CHECK(!decode("svg", png));
    CHECK(!decode("pdf", json_obj({{"transparent", false}})));
    CHECK(!decode("midi", audio));
    CHECK(!decode("mp3", pages));
    CHECK(decode("pdf", json_obj({{"transparent", nullptr}})));
    // Retired mixer and split repeat options are rejected.
    CHECK(!decode("midi", json_obj({{"midi_expand_repeats", true}})));
    CHECK(!decode("wav", json_obj({{"use_repeats", true}})));
    CHECK(!decode("wav", json_obj({{"master_volume_db", 0}})));
    CHECK(!decode("wav", json_obj({{"master_balance", 0}})));
    CHECK(!decode("wav", json_obj({{"tracks", music::make_array()}})));
}

TEST("HostApi/FailOnLossRequiresNative470") {
    const auto reject = [](loia::StrView format, const Json &options, loia::StrView reason) {
        const auto request =
            music::api::decode_export(json_obj({{"document", "doc"}, {"format", format}, {"path", "out"}, {"options", options}}));
        REQUIRE(!request);
        CHECK(request.error().code == HostErrorCode::INVALID_ARGUMENT);
        CHECK(request.error().message.contains(reason), "{}", request.error().message);
    };
    constexpr loia::StrView native_formats[] = {"mscx", "mscz"};
    for (const auto fmt : native_formats) {
        const auto implicit = music::api::decode_export(json_obj({{"document", "doc"}, {"format", fmt}, {"path", "out"}}));
        REQUIRE(implicit, "{}", implicit.error().message);
        CHECK(implicit->score_options.native_version == "4.70");
        CHECK(!implicit->score_options.fail_on_loss);
        const auto explicit_500 = music::api::decode_export(
            json_obj({{"document", "doc"}, {"format", fmt}, {"path", "out"}, {"options", json_obj({{"native_version", "5.00"}})}}));
        REQUIRE(explicit_500, "{}", explicit_500.error().message);
        CHECK(explicit_500->score_options.native_version == "5.00");
        CHECK(!explicit_500->score_options.fail_on_loss);
    }
    constexpr bool flags[] = {false, true};
    for (bool flag : flags) {
        for (const auto fmt : native_formats) {
            const auto accepted = music::api::decode_export(
                json_obj({{"document", "doc"}, {"format", fmt}, {"path", "out"}, {"options", json_obj({{"fail_on_loss", flag}})}}));
            REQUIRE(accepted, "{}", accepted.error().message);
            CHECK(accepted->score_options.native_version == "4.70");
            CHECK(accepted->score_options.fail_on_loss == flag);
        }
        reject("mscz", json_obj({{"native_version", "5.00"}, {"fail_on_loss", flag}}),
               "options.fail_on_loss: expected options.native_version to be 4.70");
        reject("musicxml", json_obj({{"fail_on_loss", flag}}), "options.fail_on_loss: unsupported for musicxml");
        reject("pdf", json_obj({{"fail_on_loss", flag}}), "options.fail_on_loss: unsupported for pdf");
        reject("wav", json_obj({{"fail_on_loss", flag}}), "options.fail_on_loss: unsupported for wav");
    }
    reject("mscx", json_obj({{"native_version", "4.70"}, {"fail_on_loss", "true"}}), "fail_on_loss");
}

TEST("HostApi/Native470FailOnLoss") {
    REQUIRE(g_args.size() == 4u);
    HostApiTest fx;
    auto &host = fx.session();
    ScratchDir scratch("host-api-470");
    const auto fixtures = loia::path::lexically_normal(loia::path::join(g_args[3], "../../engrave/tests/data/write470"));
    const auto open = [&](loia::StrView name) {
        return json_at(ok(host, "score_open", json_obj({{"path", path_text(loia::path::join(fixtures, name))}})), "document");
    };
    const auto run = [&](const Json &doc, const loia::String &target, const Json &options) {
        const auto request =
            music::api::decode_export(json_obj({{"document", doc}, {"format", "mscx"}, {"path", path_text(target)}, {"options", options}}));
        if (!request) return music::api::error_envelope(request.error());
        Json report;
        const auto result = host.with_document(request->document, {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("test", target);
            auto output =
                music::api::live_export(document, *request, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing);
            if (!output) return loia::Unexpected(loia::move(output.error()));
            report = loia::move(*output);
            return {};
        });
        return result ? loia::move(report) : music::api::error_envelope(result.error());
    };

    const auto defaults = music::make_object();
    const auto lenient = json_obj({{"fail_on_loss", false}});
    const auto strict = json_obj({{"fail_on_loss", true}});
    const auto lossy = open("four_flutes.mscx");
    const auto first = scratch.child("default.mscx"), second = scratch.child("lenient.mscx");
    const auto baseline = run(lossy, first, defaults);
    REQUIRE(json_at(baseline, "ok") == true);
    const auto &warnings = json_at(baseline, "export_warnings");
    REQUIRE(warnings.size() == 4u);
    CHECK(warnings[0]["code"].str_or() == "B470_INSTRUMENT_GROUP_NAME_DROPPED");
    const auto allowed = run(lossy, second, lenient);
    REQUIRE(json_at(allowed, "ok") == true);
    CHECK(json_at(allowed, "export_warnings") == warnings);
    const auto first_bytes = read(first);
    CHECK(first_bytes.contains("version=\"4.70\""));
    CHECK(read(second) == first_bytes);

    const auto v500_path = scratch.child("v500.mscx");
    const auto v500 = run(lossy, v500_path, json_obj({{"native_version", "5.00"}}));
    REQUIRE(json_at(v500, "ok") == true);
    CHECK(json_at(v500, "export_warnings") == music::make_array());
    CHECK(read(v500_path).contains("version=\"5.00\""));

    const auto target = scratch.child("strict.mscx");
    const auto check_refusal = [&] {
        const auto refused = run(lossy, target, strict);
        REQUIRE(json_at(refused, "ok") == false);
        const auto &failure = json_at(refused, "error");
        CHECK(json_at(failure, "code") == "Unsupported");
        CHECK(json_at(failure, "message") == "4.70 export refused because fail_on_loss is set");
        CHECK(json_at(failure, "export_warnings") == warnings);
    };
    check_refusal();
    CHECK(!loia::fs::exists(target));
    require_fs(loia::fs::write_file_string(target, "original"), "write existing destination");
    check_refusal();
    CHECK(read(target) == "original");

    const auto sung = short_score(host, 1);
    ok(host, "score_edit", phrase_ops(sung, music::json_array({json_obj({{"measure", 1}, {"content", "C4:w"}})})));
    ok(host, "score_edit",
       edit_ops(sung, {json_obj({{"op", "add_lyrics"}, {"at", pos(1)}, {"text", "blue"}}),
                       json_obj({{"op", "add_mark"}, {"type", "dynamic"}, {"value", "mf"}, {"at", pos(1)}})}));
    const auto lyrics_path = scratch.child("lyrics.mscx");
    const auto lyrics = run(sung, lyrics_path, lenient);
    REQUIRE(json_at(lyrics, "ok") == true, "{}", music::dump_json(lyrics));
    REQUIRE(lyrics["export_warnings"].size() == 1u);
    CHECK(lyrics["export_warnings"][0]["code"].str_or() == "B470_LYRICS_STACKING_STYLE_DROPPED");
    const auto restored = json_at(ok(host, "score_open", json_obj({{"path", path_text(lyrics_path)}})), "document");
    const auto window = ok(host, "score_read", json_obj({{"document", restored}, {"format", "both"}, {"count", 1}}));
    CHECK(music::json_sv(json_at(window, "summary")).contains("blue"));
    const auto refused_path = scratch.child("lyrics-strict.mscx");
    const auto refused = run(sung, refused_path, strict);
    CHECK(refused["error"]["code"].str_or() == "Unsupported");
    CHECK(json_at(refused["error"], "export_warnings") == json_at(lyrics, "export_warnings"));
    CHECK(!loia::fs::exists(refused_path));

    const auto clean = open("minimal.mscx");
    const auto normal = run(clean, first, defaults);
    REQUIRE(json_at(normal, "ok") == true);
    const auto safe = run(clean, target, strict);
    REQUIRE(json_at(safe, "ok") == true);
    CHECK(json_at(safe, "export_warnings") == music::make_array());
    CHECK(read(target) == read(first));
}

TEST("HostApi/ExportRejectsOutOfRangeReverbSendDuringDecode") {
    const auto request = music::api::decode_export(
        json_obj({{"document", "doc"}, {"format", "wav"}, {"path", "test.wav"}, {"options", json_obj({{"reverb_send", 2.5}})}}));
    REQUIRE(!request);
    CHECK(request.error().code == HostErrorCode::INVALID_ARGUMENT);
    CHECK(request.error().message.contains("options.reverb_send"), "{}", request.error().message);
}

TEST("HostApi/UnsupportedAudioPreset") {
    auto request = music::api::decode_export(
        json_obj({{"document", "doc"},
                  {"format", "wav"},
                  {"path", "test.wav"},
                  {"options", json_obj({{"tracks", music::json_array(json_obj({{"part", 1}, {"preset", "piano"}}))}})}}));
    REQUIRE(!request);
    CHECK(request.error().code == HostErrorCode::INVALID_ARGUMENT);
}

TEST("HostApi/AudioPartSelectorFollowsInstrumentWhenHarmonyAddsATrack") {
    HostApiTest fx;
    auto &host = fx.session();
    ScratchDir scratch("host-api-audio-part");
    const auto doc = short_score(host, 1);
    const auto paths = contract_paths();
    ok(host, "runtime", json_obj({{"soundfonts", music::json_array({path_text(paths.original_sf)})}}));
    const auto runtime = host.runtime_options();
    REQUIRE(runtime);
    ok(host, "score_edit", edit_ops(doc, {json_obj({{"op", "add_part"}, {"instrument_id", "violin"}})}));
    ok(host, "score_edit",
       phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"staff", 1}, {"content", "C4"}}),
                                          json_obj({{"measure", 1}, {"staff", 2}, {"content", "G4"}})})));
    const auto tracks = [&] {
        const auto response = ok(host, "score_read", json_obj({{"document", doc}, {"mode", "audio_mix"}}));
        return json_at(response["audio_tracks"], "tracks");
    };
    const auto target = scratch.child("part.wav");
    const auto render = [&]() -> music::api::Result<void> {
        const auto decoded = music::api::decode_export(
            json_obj({{"document", doc}, {"format", "wav"}, {"path", path_text(target)}, {"options", json_obj({{"reverb", false}})}}));
        if (!decoded) return loia::Unexpected(decoded.error());
        return host.with_document(music::json_sv(doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("test", target);
            const auto result = music::api::live_export(
                document, *decoded, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *runtime);
            if (!result) return loia::Unexpected(result.error());
            return {};
        });
    };
    const auto before = tracks();
    REQUIRE(before.size() == 2u);
    CHECK(json_at(before[1], "part") == 2);
    const auto solo = json_obj({{"part", 2}, {"solo", true}});
    ok(host, "score_edit", edit_ops(doc, {json_obj({{"op", "set_mix"}, {"tracks", music::json_array(solo)}})}));
    REQUIRE(render());
    const auto original = read(target);
    CHECK(original.starts_with("RIFF"));
    ok(host, "score_edit", edit_ops(doc, {json_obj({{"op", "add_mark"}, {"type", "harmony"}, {"at", pos(1)}, {"text", "C7"}})}));
    const auto after = tracks();
    REQUIRE(after.size() == 3u);
    CHECK(json_at(after[1], "part") == 1);
    CHECK(json_at(after[1], "chord_symbols") == true);
    CHECK(json_at(after[2], "part") == 2);
    CHECK(json_at(after[2], "part_eid") == json_at(before[1], "part_eid"));
    ok(host, "score_edit", edit_ops(doc, {json_obj({{"op", "set_mix"}, {"tracks", music::json_array(solo)}})}));
    REQUIRE(render());
    CHECK(read(target) == original);
    // A track is the same with its part EID and instrument, however many tracks come before it.
    ok(host, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_mix"},
                                {"tracks", music::json_array(json_obj({{"part", json_at(after[2], "part_eid")},
                                                                       {"instrument_id", json_at(after[2], "instrument_id")},
                                                                       {"solo", true}}))}})}));
    REQUIRE(render());
    CHECK(read(target) == original);
}

TEST("HostApi/EmptyConfigurationNamesBothOptionsWithoutBlamingAField") {
    HostApiTest fx;
    const auto result = error(fx.session(), "runtime", json_obj({{"scope", "configure"}}), "InvalidArgument");
    const auto message = result["error"]["message"].str_or();
    CHECK(message.contains("empty configuration"));
    CHECK(!message.starts_with("add_font"));
}

TEST("HostApi/AudioExportReportsPostMasterClippingOnlyAboveFullScale") {
    HostApiTest fx;
    auto &host = fx.session();
    ScratchDir scratch("host-api-clipping");
    const auto doc = short_score(host, 1);
    ok(host, "runtime", json_obj({{"soundfonts", music::json_array({path_text(contract_paths().original_sf)})}}));
    ok(host, "score_edit", phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"staff", 1}, {"content", "C4:w"}})})));
    const auto runtime = host.runtime_options();
    REQUIRE(runtime);

    struct DepthCase {
        int gain;
        const char *depth;
        bool preserved;
    };

    const DepthCase depth_cases[] = {
        {-60, nullptr, true}, {24, nullptr, true}, {24, "float32", true}, {24, "16", false}, {24, "32", true},
    };
    for (const auto &[gain, depth, preserved] : depth_cases) {
        const auto path = scratch.child(loia::format("gain-{}-depth-{}.wav", gain, depth ? depth : "default"));
        ok(host, "score_edit",
           edit_ops(doc, {json_obj({{"op", "set_mix"},
                                    {"master", json_obj({{"volume_db", static_cast<double>(gain)}})},
                                    {"tracks", music::json_array(json_obj({{"part", 1}, {"volume_db", 24.0}}))},
                                    {"reverb", false}})}));
        auto options = json_obj({{"reverb", false}});
        if (depth) music::json_set(options, "bit_depth", depth);
        const auto request =
            music::api::decode_export(json_obj({{"document", doc}, {"format", "wav"}, {"path", path_text(path)}, {"options", options}}));
        REQUIRE(request, "{}", request.error().message.c_str());
        Json report;
        const auto result = host.with_document(music::json_sv(doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("test", path);
            auto output = music::api::live_export(
                document, *request, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *runtime);
            if (!output) return loia::Unexpected(loia::move(output.error()));
            report = loia::move(*output);
            return {};
        });
        REQUIRE(result, "{}", result.error().message);
        const auto warnings = json_at(report, "export_warnings");
        if (gain < 0) {
            CHECK(warnings.empty());
        } else {
            REQUIRE(warnings.size() == 1u, "{}", music::dump_json(report));
            CHECK(warnings[0]["code"].str_or() == "AUDIO_CLIPPING");
            const auto message = warnings[0]["message"].str_or();
            CHECK(message.contains("exceeded 0 dBFS"));
            CHECK(message.contains("preserved") == preserved);
            CHECK(json_as<double>(warnings[0]["peak_dbfs"]) > 0.);
            CHECK(json_as<int>(warnings[0]["clipped_samples"]) > 0);
        }
    }
}

TEST("HostApi/SoundFontSelectorBounds") {
    const loia::String selectors[] = {loia::String::repeated('x', 4096), loia::String::repeated('x', 4097), loia::String("kit\0.sf3", 8)};
    for (const auto &selector : selectors) {
        const auto request = music::api::detail::decode_runtime(json_obj({{"soundfonts", music::json_array({selector})}}));
        CHECK(request.has_value() == (selector.size() == 4096), "{}", selector.size());
    }
}

TEST("HostApi/CustomValidatorAndCodecRepairHints") {
    const auto missing_target = music::api::detail::decode_score_read(json_obj({{"document", "doc"}, {"mode", "properties"}}));
    REQUIRE(!missing_target);
    CHECK(missing_target.error().message == "target: missing field; expected an EID, selector or address");

    const auto bad_excerpt = music::api::detail::decode_score_read(json_obj({{"document", "doc"}, {"mode", "elements"}, {"excerpt", 9}}));
    REQUIRE(!bad_excerpt);
    CHECK(bad_excerpt.error().message == "excerpt: invalid element ID; expected a canonical EID");

    // ScoreReadArgs v5: default mode music, printed bar + pitch_mode, measure/bar mutual exclusion,
    // removed expected_revision, and names restricted to mode=styles.
    const auto read_bar = music::api::detail::decode_score_read(json_obj({{"document", "doc"}, {"bar", 0}, {"pitch_mode", "both"}}));
    REQUIRE(read_bar, "{}", read_bar.error().message.c_str());
    CHECK(read_bar->bar == loia::Optional<music::i32>(0));
    CHECK(read_bar->pitch_mode == loia::Optional<engrave::ReadPitchMode>(engrave::ReadPitchMode::BOTH));
    CHECK(!music::api::detail::decode_score_read(json_obj({{"document", "doc"}, {"measure", 1}, {"bar", 1}})));
    CHECK(!music::api::detail::decode_score_read(json_obj({{"document", "doc"}, {"expected_revision", "1"}})));
    CHECK(!music::api::detail::decode_score_read(
        json_obj({{"document", "doc"}, {"mode", "outline"}, {"names", music::json_array({"pageWidth"})}})));
    const auto read_styles = music::api::detail::decode_score_read(
        json_obj({{"document", "doc"}, {"mode", "styles"}, {"names", music::json_array({"pageWidth"})}}));
    REQUIRE(read_styles, "{}", read_styles.error().message.c_str());

    const auto whole = loia::from_json_dom<engrave::Fraction>(Json(5));
    REQUIRE(whole);
    CHECK((whole->num == 5 && whole->den == 1));
    const auto bad_offset = loia::from_json_dom<engrave::Fraction>(Json(0.5));
    REQUIRE(!bad_offset);
    CHECK(music::api::detail::decode_error(bad_offset.error(), "offset").message ==
          "offset: invalid fraction; expected 0 or numerator/positive-denominator");
}

TEST("HostApi/ToolContractOpenDataAndRecovery") {
    REQUIRE(g_args.size() == 4u, "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT");
    const auto paths = contract_paths();
    ScratchDir scratch("host-api-open");
    auto made = HostApi::create({.resources = paths.assets});
    REQUIRE(made, "{}", made.error().message);
    auto &host = **made;

    const auto info = ok(host, "runtime", json_obj({{"scope", "templates"}}));
    const auto doc = json_at(ok(host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}})), "document");
    const auto linked_doc = json_at(ok(host, "score_open", json_obj({{"path", path_text(paths.linked_input)}})), "document");

    auto bytes = read(paths.linked_input);
    auto opened_bytes = ok(host, "score_open", json_obj({{"data", b64(bytes)}, {"format", "mscx"}}));
    ok(host, "score_close", json_obj({{"document", json_at(opened_bytes, "document")}}));
    const auto version_pos = bytes.find("version=\"4.70\"");
    REQUIRE(version_pos.has_value(), "fixture version missing");
    const auto old = bytes.substr(0, *version_pos) + "version=\"4.50\"" + bytes.substr(*version_pos + 14);
    error(host, "score_open", json_obj({{"data", b64(old)}, {"format", "mscx"}}), "Unsupported");
    const auto old_path = scratch.child("old.mscx");
    require_fs(loia::fs::write_file_string(old_path, old), "write old_path");
    error(host, "score_open", json_obj({{"path", path_text(old_path)}}), "Unsupported");
    ok(host, "score_close", json_obj({{"document", linked_doc}}));
    error(host, "score_read", json_obj({{"document", linked_doc}, {"mode", "outline"}}), "NotFound");
    auto by_template_path = ok(host, "score_create", json_obj({{"template_path", json_at(json_at(info, "templates")[0], "path")}}));
    REQUIRE((json_at(by_template_path, "document") != linked_doc), "closed token was reused");
    ok(host, "score_close", json_obj({{"document", json_at(by_template_path, "document")}}));

    // Reject a genuinely corrupt score without damaging another open document.
    const auto corrupt_path = scratch.child("corrupt.mscx");
    require_fs(loia::fs::write_file_string(corrupt_path, "not a MuseScore score"), "write corrupt_path");
    error(host, "score_open", json_obj({{"path", path_text(corrupt_path)}}), "InvalidInput");
    ok(host, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));

    // A public callback failure exercises the host's recovery probe and
    // lifetime guard without access to the engine's private edit hooks.
    auto recovery = ok(host, "score_open", json_obj({{"path", path_text(paths.linked_input)}}));
    const auto recovery_doc = json_at(recovery, "document");
    auto failed = host.with_document(music::json_sv(recovery_doc), {}, [](engrave::Document &) -> music::api::Result<void> {
        return loia::Unexpected(music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "callback failure"});
    });
    REQUIRE((!failed && failed.error().code == HostErrorCode::ENGINE_FAILURE), "callback failure was not reported");
    ok(host, "score_read", json_obj({{"document", recovery_doc}, {"mode", "audio_mix"}}));
    bool reached = false;
    REQUIRE((bool(host.with_document(music::json_sv(recovery_doc), {},
                                     [&](engrave::Document &) -> music::api::Result<void> {
                                         reached = true;
                                         return {};
                                     })) &&
             reached),
            "healthy document was not recovered after callback failure");
    // An engine error returned from inside with_document must also unwind the borrowed Guard cleanly.
    auto eh_failed = host.with_document(music::json_sv(recovery_doc), {}, [](engrave::Document &d) -> music::api::Result<void> {
        auto out = d.outline(engrave::ScoreSel{engrave::ElementId{0x1234, 0x5678}});
        if (!out) return loia::Unexpected(music::api::api_error(out.error()));
        return {};
    });
    REQUIRE(!eh_failed);
    CHECK(eh_failed.error().code == HostErrorCode::NOT_FOUND);
    bool reborrowed = false;
    REQUIRE((bool(host.with_document(music::json_sv(recovery_doc), {},
                                     [&](engrave::Document &) -> music::api::Result<void> {
                                         reborrowed = true;
                                         return {};
                                     })) &&
             reborrowed),
            "document remained borrowed after engine error inside with_document");
    const Json style = json_obj({{"op", "set_style"}, {"style", "staffDistance"}, {"value", 9.0}});
    ok(host, "score_edit", json_obj({{"document", recovery_doc}, {"ops", music::json_array({style})}}));
    ok(host, "score_close", json_obj({{"document", recovery_doc}}));
    require_fs(loia::fs::remove(corrupt_path), "remove corrupt_path");
}

TEST("HostApi/RestoreStartupSoundFontsInSelectionOrder") {
    const auto paths = contract_paths();
    // Both lane arguments can name the same fixture. Use a distinct source for the replacement.
    ScratchDir scratch("host-api-default-sf");
    const auto other = scratch.child("other.sf2");
    require_fs(loia::fs::copy_file(paths.replacement_sf, other), "copy replacement");
    const auto defaults = json_obj({{"soundfonts", music::json_array({"default"})}});
    {
        HostApiTest fx;
        error(fx.session(), "runtime", defaults, "InvalidArgument");
    }
    engrave::EngineOptions options;
    options.resources = paths.assets;
    const auto source = scratch.child("startup.sf2");
    require_fs(loia::fs::copy_file(paths.original_sf, source), "copy startup SoundFont");
    const auto original = read(source);
    options.soundfonts.push_back(source);
    auto made = HostApi::create(options);
    REQUIRE(made);
    auto &host = **made;
    const auto initial = host.runtime_options()->soundfonts.front().retained_path;
    ok(host, "runtime", json_obj({{"scope", "configure"}, {"soundfonts", music::json_array({path_text(other)})}}));
    CHECK(loia::fs::exists(initial));
    require_fs(loia::fs::remove(source), "remove startup SoundFont before restore");
    const auto replacement = host.runtime_options()->soundfonts.front().retained_path;
    ok(host, "runtime", defaults);
    CHECK(!loia::fs::exists(replacement));
    const auto restored = host.runtime_options();
    REQUIRE((restored && restored->soundfonts.size() == 1u));
    CHECK(restored->soundfonts.front().source_path == source);
    CHECK(read(restored->soundfonts.front().retained_path) == original);
    ok(host, "runtime", json_obj({{"soundfonts", music::json_array({path_text(other), "default"})}}));
    const auto both = host.runtime_options();
    REQUIRE((both && both->soundfonts.size() == 2u));
    CHECK(both->soundfonts[0].source_path == other);
    CHECK(both->soundfonts[1].source_path == source);
    ok(host, "runtime", json_obj({{"soundfonts", music::make_array()}}));
    CHECK(host.runtime_options()->soundfonts.empty());
    ok(host, "runtime", defaults);
    CHECK(host.runtime_options()->soundfonts.front().source_path == source);
}

TEST("HostApi/ToolContractRuntimeAssetsAndSoundFonts") {
    REQUIRE(g_args.size() == 4u, "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT");
    const auto paths = contract_paths();
    ScratchDir scratch("host-api-assets");
    const auto font_input = scratch.child("font.otf"), add_font_input = scratch.child("another.ttf"),
               sf_input = scratch.child("initial.sf3"), invalid_sf = scratch.child("invalid.sf2");
    require_fs(loia::fs::copy_file(loia::path::join(paths.assets, "fonts/petaluma/PetalumaScript.otf"), font_input), "copy font");
    require_fs(loia::fs::copy_file(loia::path::join(paths.assets, "fonts/FreeSerif.ttf"), add_font_input), "copy add_font");
    require_fs(loia::fs::copy_file(paths.original_sf, sf_input), "copy sf");
    require_fs(loia::fs::write_file_string(invalid_sf, "not a soundfont"), "write invalid_sf");
    engrave::EngineOptions options;
    options.resources = paths.assets;
    options.fonts = loia::Vec<loia::String>::of(font_input);
    options.soundfonts = loia::Vec<loia::String>::of(sf_input);
    auto made = HostApi::create(options);
    REQUIRE(made, "{}", made.error().message);
    loia::Optional<loia::Box<HostApi>> host_slot = loia::move(*made);
    auto *host = (*host_slot).get();
    auto initial = host->runtime_options();
    REQUIRE(bool(initial), "initial capture failed");
    REQUIRE((initial->fonts.size() == 1 && initial->soundfonts.size() == 1), "startup assets absent");
    const auto initial_font = initial->fonts[0], initial_sf = initial->soundfonts[0].retained_path;
    CHECK(initial->soundfonts[0].source_path == sf_input);
    REQUIRE((initial_font != font_input && initial_sf != sf_input), "startup assets were not copied");
    CHECK(loia::path::filename(initial_sf) == "initial.sf3");
    CHECK(!require_fs(loia::fs::status(initial_sf), "stat startup SoundFont").is_writable_perm());
    const auto font_bytes = read(initial_font), sf_bytes = read(initial_sf);
    require_fs(loia::fs::write_file_string(font_input, "changed"), "overwrite font_input");
    require_fs(loia::fs::write_file_string(sf_input, "changed"), "overwrite sf_input");
    require_fs(loia::fs::remove(sf_input), "remove startup source");
    REQUIRE((read(initial_font) == font_bytes && read(initial_sf) == sf_bytes), "startup asset changed with caller input");
    const auto selection = [&] {
        const auto info = ok(*host, "runtime", music::make_object());
        return json_at(json_at(info, "capabilities"), "soundfonts");
    };
    CHECK(selection() == music::json_array(path_text(initial_sf)));

    const auto doc = json_at(ok(*host, "score_open", json_obj({{"path", path_text(paths.chordline_input)}})), "document");
    const auto revision_before_assets = json_at(ok(*host, "score_read", json_obj({{"document", doc}, {"mode", "outline"}})), "revision");
    error(*host, "runtime", json_obj({{"add_font", path_text(add_font_input)}, {"soundfonts", music::json_array({path_text(invalid_sf)})}}),
          "InvalidInput");
    REQUIRE(host->runtime_options()->fonts.size() == 1u);
    ok(*host, "runtime", json_obj({{"add_font", path_text(add_font_input)}}));
    const auto fonts = [&] {
        Json out = music::make_array();
        for (const auto &asset : json_at(ok(*host, "runtime", music::make_object()), "assets").elements()) {
            if (json_at(asset, "kind") == "font") music::json_push(out, asset);
        }
        return out;
    };
    const auto font_info = fonts();
    REQUIRE((font_info.size() == 2), "runtime font missing");
    ok(*host, "runtime", json_obj({{"add_font", path_text(add_font_input)}}));
    REQUIRE((fonts() == font_info), "duplicate font was not idempotent");
    auto font_capture = host->runtime_options();
    REQUIRE(bool(font_capture), "font capture failed");
    const auto new_font = font_capture->fonts[1];
    const auto new_font_bytes = read(new_font);
    require_fs(loia::fs::write_file_string(add_font_input, "changed"), "overwrite add_font_input");
    REQUIRE((read(new_font) == new_font_bytes && initial->fonts.size() == 1), "font snapshot changed");
    error(*host, "runtime", json_obj({{"add_font", path_text(add_font_input)}}), "InvalidInput");
    REQUIRE((host->runtime_options()->fonts.size() == 2), "failed font change altered the selection");
    const auto replacement_input = scratch.child("replacement.sf2");
    require_fs(loia::fs::copy_file(paths.replacement_sf, replacement_input), "copy replacement");
    const auto configured = ok(*host, "runtime", json_obj({{"soundfonts", music::json_array({path_text(replacement_input)})}}));
    require_fs(loia::fs::remove(replacement_input), "remove configured source");
    auto replacement = host->runtime_options();
    REQUIRE((replacement && replacement->soundfonts.size() == 1), "soundfont capture failed");
    const auto selected_path = replacement->soundfonts[0].retained_path;
    CHECK(loia::fs::exists(initial_sf));
    CHECK(replacement->soundfonts[0].source_path == replacement_input);
    CHECK(configured["capabilities"]["soundfonts"][0].str_or() == path_text(selected_path));
    CHECK(selection() == music::json_array(path_text(selected_path)));
    CHECK(loia::path::filename(selected_path) == "replacement.sf2");
    CHECK(!require_fs(loia::fs::status(selected_path), "stat selected SoundFont").is_writable_perm());
    REQUIRE((read(selected_path) == read(paths.replacement_sf)), "selected SoundFont bytes differ");
    error(*host, "runtime", json_obj({{"soundfonts", music::json_array({path_text(invalid_sf)})}}), "InvalidInput");
    auto retained = host->runtime_options();
    REQUIRE((retained && retained->soundfonts[0].retained_path == selected_path), "failed SoundFont change replaced selection");
    error(*host, "runtime", json_obj({{"add_font", path_text(add_font_input)}, {"soundfonts", music::make_array()}}), "InvalidInput");
    REQUIRE(host->runtime_options()->soundfonts[0].retained_path == selected_path);
    CHECK(selection() == music::json_array(path_text(selected_path)));
    REQUIRE(host->runtime_options()->fonts.size() == 2u);

    // Force the real rollback to fail when it tries to reopen the previous private copy.
    require_fs(loia::fs::set_read_only(selected_path, false), "unprotect previous SoundFont");
    require_fs(loia::fs::remove(selected_path), "remove previous SoundFont");
    auto failed = host->runtime(
        json_obj({{"add_font", path_text(add_font_input)}, {"soundfonts", music::json_array({path_text(paths.original_sf)})}}));
    CHECK(failed["error"]["code"].str_or() == "EngineFailure");
    CHECK(failed["error"]["message"].str_or().contains("SoundFont rollback failed"));
    auto committed = host->runtime_options();
    REQUIRE(committed);
    REQUIRE(committed->soundfonts.size() == 1u);
    CHECK(committed->soundfonts[0].source_path == paths.original_sf);
    CHECK(read(committed->soundfonts[0].retained_path) == sf_bytes);
    CHECK(selection() == music::json_array(path_text(committed->soundfonts[0].retained_path)));
    CHECK(committed->fonts.size() == 2u);

    ok(*host, "runtime", json_obj({{"soundfonts", music::make_array()}}));
    CHECK(!loia::fs::exists(committed->soundfonts[0].retained_path));
    REQUIRE((loia::fs::exists(initial_sf) && !loia::fs::exists(selected_path)), "only startup copies should survive deselection");
    auto still_open = ok(*host, "score_read", json_obj({{"document", doc}, {"mode", "outline"}}));
    REQUIRE((json_at(still_open, "revision") == revision_before_assets), "runtime assets changed document revision");
    // Keep a document open: HostApi's destructor must close it before Engine.
    host = nullptr;
    host_slot.reset();
    REQUIRE((!loia::fs::exists(initial_font) && !loia::fs::exists(initial_sf) && !loia::fs::exists(new_font) &&
             !loia::fs::exists(selected_path)),
            "host did not release assets");
}

TEST("HostApi/ToolContractLiveExportAndCancellation") {
    REQUIRE(g_args.size() == 4u, "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT");
    const auto paths = contract_paths();
    ScratchDir scratch("host-api-export");
    auto made = HostApi::create({.resources = paths.assets});
    REQUIRE(made, "{}", made.error().message);
    auto &host = **made;

    const auto source = scratch.child("live.sf2");
    require_fs(loia::fs::copy_file(paths.replacement_sf, source), "copy live SoundFont");
    ok(host, "runtime", json_obj({{"soundfonts", music::json_array({path_text(source)})}}));
    require_fs(loia::fs::remove(source), "remove live SoundFont source");
    const auto invalid_font = scratch.child("invalid.ttf");
    require_fs(loia::fs::write_file_string(invalid_font, "invalid"), "write invalid text font");
    error(host, "runtime", json_obj({{"add_font", path_text(invalid_font)}, {"soundfonts", music::make_array()}}), "InvalidInput");
    const auto retained = host.runtime_options();
    REQUIRE((retained && !retained->soundfonts.empty()), "soundfont capture failed");
    const Json phrase_lane = json_obj({{"measure", 1}, {"content", "Eb4"}});

    const auto short_template = loia::path::join(paths.golden_root, "ghost_note.mscx");
    const auto export_doc = json_at(ok(host, "score_create", json_obj({{"template_path", path_text(short_template)}})), "document");
    REQUIRE(json_as<bool>(json_at(host.edit(phrase_ops(export_doc, music::json_array({phrase_lane}))), "ok")));

    {
        auto target = scratch.child("soundfont-selection.wav");
        auto request = music::api::decode_export(json_obj(
            {{"document", export_doc}, {"format", "wav"}, {"path", path_text(target)}, {"options", json_obj({{"expand_repeats", true}})}}));
        REQUIRE(request, "{}", request.error().message.c_str());
        const auto rendered =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", target);
                auto result = music::api::live_export(
                    document, *request, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *retained);
                if (!result) return loia::Unexpected(result.error());
                return {};
            });
        REQUIRE(rendered, "{}", rendered.error().message.c_str());
        CHECK(read(target).starts_with("RIFF"));
        require_fs(loia::fs::remove(target), "remove target");
    }

    error(host, "runtime", json_obj({{"soundfonts", music::json_array({4294967295u})}}), "NotFound");

    // Publication gate rejection must preserve exact Cancelled vs DeadlineExceeded
    // status even when request_cancel has not yet flipped to true.
    {
        const auto cancel_target = scratch.child("gate-cancel.pdf");
        auto cancel_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "pdf"}, {"path", path_text(cancel_target)}}));
        REQUIRE(cancel_req, "{}", cancel_req.error().message.c_str());
        const auto res = host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("test", cancel_target);
            auto output = music::api::live_export(
                document, *cancel_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *retained,
                [](music::FnRef<bool()>, const Json &, music::PublicationReportBounds) {
                    return music::api::PublicationAdmission::CANCELLED;
                });
            if (output) {
                return loia::Unexpected(music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected Cancelled"});
            }
            if (output.error().code != HostErrorCode::CANCELLED) return loia::Unexpected(output.error());
            return {};
        });
        REQUIRE(res, "{}: {}", music::json_enum_name(res.error().code), res.error().message.c_str());
        CHECK(!loia::fs::exists(cancel_target));

        const auto deadline_target = scratch.child("gate-deadline.pdf");
        auto deadline_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "pdf"}, {"path", path_text(deadline_target)}}));
        REQUIRE(deadline_req, "{}", deadline_req.error().message.c_str());
        const auto dl_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", deadline_target);
                auto output = music::api::live_export(
                    document, *deadline_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *retained,
                    [](music::FnRef<bool()>, const Json &, music::PublicationReportBounds) {
                        return music::api::PublicationAdmission::DEADLINE_EXCEEDED;
                    });
                if (output) {
                    return loia::Unexpected(
                        music::api::HostError{.code = HostErrorCode::ENGINE_FAILURE, .message = "expected DeadlineExceeded"});
                }
                if (output.error().code != HostErrorCode::DEADLINE_EXCEEDED) return loia::Unexpected(output.error());
                return {};
            });
        REQUIRE(dl_res, "{}: {}", music::json_enum_name(dl_res.error().code), dl_res.error().message.c_str());
        CHECK(!loia::fs::exists(deadline_target));
    }
    {
        const auto midi_target = scratch.child("bounded-export.mid");
        auto midi_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "midi"}, {"path", path_text(midi_target)}}));
        REQUIRE(midi_req, "{}", midi_req.error().message.c_str());
        const auto midi_res =
            host.with_document(music::json_sv(export_doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
                music::api::ExportTiming timing("test", midi_target);
                auto output =
                    music::api::live_export(document, *midi_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing);
                if (!output) return loia::Unexpected(output.error());
                return {};
            });
        REQUIRE(midi_res, "{}: {}", music::json_enum_name(midi_res.error().code), midi_res.error().message.c_str());
        CHECK(read(midi_target).starts_with("MThd"));
        require_fs(loia::fs::remove(midi_target), "remove midi_target");

        const auto midi_cancel_target = scratch.child("cancelled-export.mid");
        auto midi_cancel_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "midi"}, {"path", path_text(midi_cancel_target)}}));
        REQUIRE(midi_cancel_req, "{}", midi_cancel_req.error().message.c_str());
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
        REQUIRE(cancel_res, "{}: {}", music::json_enum_name(cancel_res.error().code), cancel_res.error().message.c_str());
        CHECK(!loia::fs::exists(midi_cancel_target));

        const auto midi_limit_target = scratch.child("over-limit-export.mid");
        auto midi_limit_req =
            music::api::decode_export(json_obj({{"document", export_doc}, {"format", "midi"}, {"path", path_text(midi_limit_target)}}));
        REQUIRE(midi_limit_req, "{}", midi_limit_req.error().message.c_str());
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
        REQUIRE(limit_res, "{}: {}", music::json_enum_name(limit_res.error().code), limit_res.error().message.c_str());
        CHECK(!loia::fs::exists(midi_limit_target));
    }
    ok(host, "score_close", json_obj({{"document", export_doc}}));
}

TEST("HostApi/ExportPagesCountFromOneAndMsczReportsItsArchive") {
    HostApiTest fx;
    auto &host = fx.session();
    ScratchDir scratch("host-api-pages");
    const auto doc = short_score(host, 2);
    ok(host, "score_edit", edit_ops(doc, {json_obj({{"op", "set_break"}, {"measure", 1}, {"kind", "page"}, {"on", true}})}));
    const auto run = [&](loia::StrView format, loia::StrView path, Json options) {
        return export_score(host, doc, format, path, loia::move(options));
    };
    const auto query = json_obj({{"types", music::json_array({"Measure"})}, {"measure", 2}, {"count", 1}});
    const auto bars = ok(host, "score_layout", json_obj({{"document", doc}, {"mode", "boxes"}, {"query", query}}));
    REQUIRE(json_at(bars, "elements").size() == 1u, "{}", music::dump_json(bars));
    const auto page = json_at(bars["elements"][0]["box"], "page");
    REQUIRE(page == 2, "{}", music::dump_json(bars));
    const auto second = run("svg", scratch.child("second"), json_obj({{"first_page", page}, {"last_page", page}}));
    REQUIRE(json_at(second, "ok") == true, "{}", music::dump_json(second));
    REQUIRE(json_at(second, "artifacts").size() == 1u);
    CHECK(loia::path::filename(music::json_sv(json_at(second["artifacts"][0], "path"))) == "page-0002.svg");
    CHECK(json_at(json_at(run("svg", scratch.child("zero"), json_obj({{"first_page", 0}})), "error"), "code") == "InvalidArgument");
    const auto past = run("svg", scratch.child("past"), json_obj({{"first_page", 3}}));
    CHECK(music::json_sv(json_at(json_at(past, "error"), "message")).contains("(2 pages)"), "{}", music::dump_json(past));

    // An .mscz export reports what it did with each member of the archive.
    const auto saved = run("mscz", scratch.child("score.mscz"), music::make_object());
    REQUIRE(json_at(saved, "ok") == true, "{}", music::dump_json(saved));
    REQUIRE(saved.contains("archive"), "{}", music::dump_json(saved));
    static constexpr loia::StrView action_names[] = {"PRESERVED", "PATCHED", "REGENERATED", "DROPPED_STALE", "DROPPED_ORPHAN"};
    const loia::Span<const loia::StrView> actions(action_names);
    for (const auto &member : saved["archive"].elements()) {
        CHECK(!music::json_sv(json_at(member, "path")).empty());
        CHECK(loia::find(actions.begin(), actions.end(), music::json_sv(json_at(member, "action"))) != actions.end(), "{}",
              music::dump_json(member));
    }
}

TEST("HostApi/ExportPreflightRejectsCollisionsAndInvalidOptionsBeforeStaging") {
    HostApiTest fx;
    auto &host = fx.session();
    ScratchDir scratch("host-api-preflight");
    const auto doc = short_score(host, 1);
    const auto runtime = host.runtime_options();
    REQUIRE(runtime);
    const auto dir = scratch.child("uncreated");
    const auto existing = scratch.child("keep.pdf");
    require_fs(loia::fs::write_file_string(existing, "keep"), "write original");
    const auto item = [](loia::StrView format, loia::StrView path, Json options = music::make_object()) {
        return json_obj({{"format", format}, {"path", path_text(path)}, {"options", loia::move(options)}});
    };
    const auto reject = [&](const Json &a, const Json &b) {
        const auto batch = music::api::decode_export_batch(
            json_obj({{"document", doc}, {"outputs", music::json_array({item("pdf", loia::path::join(dir, "first.pdf")), a, b})}}));
        REQUIRE(batch, "{}", batch.error().message);
        const auto result = host.with_document(music::json_sv(doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("batch", dir);
            auto output = music::api::live_export_batch(
                document, *batch, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *runtime);
            if (!output) return loia::Unexpected(loia::move(output.error()));
            return {};
        });
        REQUIRE(!result);
        CHECK(result.error().code == HostErrorCode::INVALID_ARGUMENT);
        CHECK(!loia::fs::exists(dir));
        CHECK(read(existing) == "keep");
    };
    reject(item("pdf", existing), item("midi", existing));
    reject(item("pdf", existing), item("pdf", scratch.child("uncreated/../keep.pdf")));
    reject(item("svg", dir, json_obj({{"last_page", 1}})), item("svg", dir, json_obj({{"first_page", 2}})));
    reject(item("svg", dir), item("svg", loia::path::join(dir, "page-0001.svg")));
    reject(item("png", loia::path::join(dir, "page-3.png")), item("png", dir));
    reject(item("pdf", dir), item("midi", loia::path::join(dir, "child.mid")));
#ifdef _WIN32
    reject(item("pdf", scratch.child("Case.pdf")), item("pdf", scratch.child("CASE.PDF")));
    reject(item("svg", dir), item("svg", scratch.child("UNCREATED/PAGE-0001.SVG")));
#endif
    const auto mismatch = json_obj({{"sample_rate", runtime->audio_sample_rate == 48000 ? 44100 : 48000}});
    reject(item("pdf", existing), item("wav", scratch.child("sound.wav"), mismatch));
    const auto check_invalid = [&](loia::StrView format, const Json &options) {
        const auto response = export_score(host, doc, format, loia::path::join(dir, "bad"), options);
        CHECK(json_at(response["error"], "code") == "InvalidArgument");
        CHECK(!loia::fs::exists(dir));
    };
    check_invalid("wav", mismatch);
    check_invalid("pdf", json_obj({{"background", false}}));
    for (const auto &depth : loia::Array{Json("float32"), Json("32"), Json(32)}) check_invalid("flac", json_obj({{"bit_depth", depth}}));
}

TEST("HostApi/AudioHeadersMatchRequestedBitDepth") {
    HostApiTest fx;
    auto &host = fx.session();
    ScratchDir scratch("host-api-headers");
    const auto doc = short_score(host, 1);
    ok(host, "runtime", json_obj({{"soundfonts", music::json_array({path_text(contract_paths().original_sf)})}}));
    ok(host, "score_edit", phrase_ops(doc, music::json_array({json_obj({{"measure", 1}, {"content", "C4:w"}})})));
    const auto runtime = host.runtime_options();
    REQUIRE(runtime);

    struct Encoding {
        loia::StrView format;
        loia::StrView depth;
        int bits;
    };

    constexpr Encoding cases[] = {{"wav", "16", 16},      {"wav", "24", 24},  {"wav", "32", 32},
                                  {"wav", "float32", 32}, {"flac", "16", 16}, {"flac", "24", 24}};
    for (const auto &[format, depth, bits] : cases) {
        const auto path = scratch.child(loia::format("audio-{}.{}", depth, format));
        const auto request = music::api::decode_export(
            json_obj({{"document", doc},
                      {"format", format},
                      {"path", path_text(path)},
                      {"options", json_obj({{"bit_depth", depth}, {"sample_rate", runtime->audio_sample_rate}})}}));
        REQUIRE(request);
        const auto result = host.with_document(music::json_sv(doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("test", path);
            auto output = music::api::live_export(
                document, *request, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *runtime);
            if (!output) return loia::Unexpected(loia::move(output.error()));
            return {};
        });
        REQUIRE(result, "{}", result.error().message);
        const auto bytes = read(path);
        REQUIRE(bytes.size() >= 42u);
        const auto byte = [&](loia::usize offset) { return static_cast<unsigned char>(bytes[offset]); };
        if (format == "wav") {
            REQUIRE(bytes.starts_with("RIFF"));
            REQUIRE(bytes.view().substr(8, 8) == "WAVEfmt ");
            CHECK((byte(20) | (byte(21) << 8)) == (bits == 32 ? 3 : 1));
            CHECK((byte(34) | (byte(35) << 8)) == bits);
        } else {
            REQUIRE(bytes.starts_with("fLaC"));
            REQUIRE((byte(4) & 127) == 0);
            // STREAMINFO stores bits per sample minus one across bytes 12 and 13 of its payload.
            CHECK((((byte(20) & 1) << 4) | (byte(21) >> 4)) + 1 == bits);
        }
    }
}

TEST("HostApi/V5ExportBatchSinglePageAndStalePurge") {
    HostApiTest fx;
    auto &host = fx.session();
    ScratchDir scratch("host-api-v5-export");
    const auto paths = contract_paths();
    ok(host, "runtime", json_obj({{"soundfonts", music::json_array({path_text(paths.original_sf)})}}));
    const auto runtime = host.runtime_options();
    REQUIRE(runtime);

    const auto doc = short_score(host, 2);
    ok(host, "score_edit",
       edit_ops(doc, {json_obj({{"op", "write_phrase"},
                                {"lanes", music::json_array({json_obj({{"measure", 1}, {"content", "C4:q D4:q E4:q F4:q | G4:w"}})})}}),
                      json_obj({{"op", "set_break"}, {"measure", 1}, {"kind", "page"}, {"on", true}})}));

    // 1. Batch outputs[]: pdf + midi (expand_repeats) + wav (expand_repeats) + mscz in one call.
    const auto pdf_path = scratch.child("batch.pdf");
    const auto mid_path = scratch.child("batch.mid");
    const auto wav_path = scratch.child("batch.wav");
    const auto mscz_path = scratch.child("batch.mscz");
    const auto batch_req = music::api::decode_export_batch(json_obj(
        {{"document", doc},
         {"outputs", music::json_array(
                         {json_obj({{"format", "pdf"}, {"path", path_text(pdf_path)}}),
                          json_obj({{"format", "midi"}, {"path", path_text(mid_path)}, {"options", json_obj({{"expand_repeats", true}})}}),
                          json_obj({{"format", "wav"}, {"path", path_text(wav_path)}, {"options", json_obj({{"expand_repeats", true}})}}),
                          json_obj({{"format", "mscz"}, {"path", path_text(mscz_path)}})})}}));
    REQUIRE(batch_req, "{}", batch_req.error().message.c_str());
    CHECK(batch_req->batch);
    CHECK(batch_req->has_audio());
    Json batch_report;
    const auto batch_res = host.with_document(music::json_sv(doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
        music::api::ExportTiming timing("batch", pdf_path);
        auto output = music::api::live_export_batch(
            document, *batch_req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *runtime);
        if (!output) return loia::Unexpected(loia::move(output.error()));
        batch_report = loia::move(*output);
        return {};
    });
    REQUIRE(batch_res, "{}", batch_res.error().message.c_str());
    CHECK(json_at(batch_report, "ok") == true);
    REQUIRE(batch_report["outputs"].size() == 4u, "{}", music::dump_json(batch_report));
    REQUIRE(batch_report["artifacts"].size() == 4u, "{}", music::dump_json(batch_report));
    CHECK(json_at(batch_report["outputs"][0], "format") == "pdf");
    CHECK(json_at(batch_report["outputs"][1], "format") == "midi");
    CHECK(json_at(batch_report["outputs"][2], "format") == "wav");
    CHECK(json_at(batch_report["outputs"][3], "format") == "mscz");
    CHECK(batch_report["outputs"][3].contains("archive"));
    CHECK(read(pdf_path).starts_with("%PDF"));
    CHECK(read(mid_path).starts_with("MThd"));
    CHECK(read(wav_path).starts_with("RIFF"));
    CHECK(read(mscz_path).starts_with("PK"));

    // 2. Single-page .svg / .png path writes directly to the requested file; multi-page refuses single-file path.
    const auto run_single = [&](loia::StrView format, loia::StrView target, Json options) -> Json {
        const auto req = music::api::decode_export(
            json_obj({{"document", doc}, {"format", format}, {"path", path_text(target)}, {"options", loia::move(options)}}));
        if (!req) return music::api::error_envelope(req.error());
        Json rep;
        const auto r = host.with_document(music::json_sv(doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("single", loia::String(target));
            auto out = music::api::live_export(document, *req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing);
            if (!out) return loia::Unexpected(loia::move(out.error()));
            rep = loia::move(*out);
            return {};
        });
        return r ? rep : music::api::error_envelope(r.error());
    };
    const auto single_svg = scratch.child("page2.svg");
    const auto svg_ok = run_single("svg", single_svg, json_obj({{"first_page", 2}, {"last_page", 2}}));
    REQUIRE(json_at(svg_ok, "ok") == true, "{}", music::dump_json(svg_ok));
    REQUIRE(svg_ok["artifacts"].size() == 1u);
    CHECK(loia::path::filename(music::json_sv(svg_ok["artifacts"][0]["path"])) == "page2.svg");
    CHECK(read(single_svg).contains("<svg"));

    const auto single_png = scratch.child("page1.png");
    const auto png_ok = run_single("png", single_png, json_obj({{"first_page", 1}, {"last_page", 1}, {"dpi", 72}}));
    REQUIRE(json_at(png_ok, "ok") == true, "{}", music::dump_json(png_ok));
    REQUIRE(png_ok["artifacts"].size() == 1u);
    CHECK(loia::path::filename(music::json_sv(png_ok["artifacts"][0]["path"])) == "page1.png");
    CHECK(read(single_png).starts_with("\x89PNG"));

    const auto multi_refused = run_single("svg", scratch.child("all.svg"), music::make_object());
    CHECK(json_at(multi_refused, "ok") == false);
    CHECK(json_at(json_at(multi_refused, "error"), "code") == "InvalidArgument");
    CHECK(music::json_sv(json_at(json_at(multi_refused, "error"), "message")).contains("1-page render"));

    // 3. Stale page-*.svg / page-*.png purge in directory export leaves unrelated files intact.
    const auto dir = scratch.child("pages_dir");
    require_fs(loia::fs::create_directories(dir), "create pages_dir");
    const auto stale_svg = loia::path::join(dir, "page-0099.svg");
    const auto stale_png = loia::path::join(dir, "page-3.png");
    const auto keep_txt = loia::path::join(dir, "keep.txt");
    const auto cover = loia::path::join(dir, "page-cover.svg");
    const auto notes = loia::path::join(dir, "page-notes.png");
    const auto empty = loia::path::join(dir, "page-.svg");
    const auto second = loia::path::join(dir, "page-0002.svg");
    for (const auto &path : loia::Array{cover, notes, empty, second}) {
        require_fs(loia::fs::write_file_string(path, "original"), "write page");
    }
    require_fs(loia::fs::write_file_string(stale_svg, "stale svg"), "write stale_svg");
    require_fs(loia::fs::write_file_string(stale_png, "stale png"), "write stale_png");
    require_fs(loia::fs::write_file_string(keep_txt, "keep"), "write keep_txt");

    const auto dir_svg = run_single("svg", dir, json_obj({{"first_page", 1}, {"last_page", 1}}));
    REQUIRE(json_at(dir_svg, "ok") == true, "{}", music::dump_json(dir_svg));
    CHECK(loia::fs::exists(loia::path::join(dir, "page-0001.svg")));
    CHECK(read(stale_svg) == "stale svg");
    CHECK(read(second) == "original");
    REQUIRE(json_at(run_single("svg", dir, json_obj({{"first_page", 1}})), "ok") == true);
    CHECK(read(stale_svg) == "stale svg");
    REQUIRE(json_at(run_single("svg", dir, music::make_object()), "ok") == true);
    CHECK(!loia::fs::exists(stale_svg));
    CHECK(read(second).contains("<svg"));
    CHECK(loia::fs::exists(stale_png));
    CHECK(loia::fs::exists(keep_txt));

    const auto dir_png = run_single("png", dir, json_obj({{"first_page", 1}, {"last_page", 1}, {"dpi", 72}}));
    REQUIRE(json_at(dir_png, "ok") == true, "{}", music::dump_json(dir_png));
    CHECK(loia::fs::exists(loia::path::join(dir, "page-0001.png")));
    CHECK(read(stale_png) == "stale png");
    REQUIRE(json_at(run_single("png", dir, json_obj({{"dpi", 72}})), "ok") == true);
    CHECK(!loia::fs::exists(stale_png));
    for (const auto &path : loia::Array{cover, notes, empty}) CHECK(read(path) == "original");
    CHECK(loia::fs::exists(loia::path::join(dir, "page-0001.svg")));
    CHECK(loia::fs::exists(keep_txt));
}

TEST("HostApi/MsczMixRoutingRoundTripsBothNativeVersions") {
    HostApiTest fx;
    auto &host = fx.session();
    ScratchDir scratch("host-api-mscz-mix");
    const auto paths = contract_paths();
    // The lane can supply the same sine fixture for both fonts. Give the default a distinct routing name.
    const auto default_sf = scratch.child(loia::format("mix-default{}", loia::path::extension(paths.original_sf)));
    require_fs(loia::fs::copy_file(paths.original_sf, default_sf), "copy default SoundFont");
    ok(host, "runtime", json_obj({{"soundfonts", music::json_array({path_text(default_sf), path_text(paths.replacement_sf)})}}));
    const auto doc =
        json_at(ok(host, "score_create", json_obj({{"parts", music::json_array({"piano", "violin"})}, {"measures", 1}})), "document");
    const auto replacement = loia::String(loia::path::filename(paths.replacement_sf));
    const auto original = loia::String(loia::path::filename(default_sf));
    ok(host, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_mix"},
                                {"reverb", true},
                                {"reverb_send", 0.17},
                                {"tracks", music::json_array({json_obj({{"part", 1}, {"soundfont", replacement}})})}})}));
    // A subsequent edit must retain the pending routing writes.
    ok(host, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_mix"}, {"tracks", music::json_array({json_obj({{"part", 2}, {"volume_db", -6}})})}})}));
    const auto before = ok(host, "score_read", json_obj({{"document", doc}, {"mode", "audio_mix"}}));
    constexpr loia::StrView versions[] = {"5.00", "4.70"};
    constexpr loia::StrView routing_fields[] = {"soundfont", "bank", "program"};
    for (const auto version : versions) {
        const auto path = scratch.child(loia::format("mix-{}.mscz", version));
        const auto report = export_score(host, doc, "mscz", path, json_obj({{"native_version", version}}));
        REQUIRE(json_at(report, "ok") == true, "{}", music::dump_json(report));
        // The host API lane inspects the ZIP independently of the engine reader.
        loia::println("HOST_MIX_ARCHIVE {}", music::dump_json(json_obj({{"version", version}, {"data", b64(read(path))}})));
        const auto reopened = json_at(ok(host, "score_open", json_obj({{"path", path_text(path)}})), "document");
        const auto after = ok(host, "score_read", json_obj({{"document", reopened}, {"mode", "audio_mix"}}));
        const auto mix = after["audio_mix"];
        REQUIRE(mix["tracks"].size() == 2u, "{}", music::dump_json(after));
        CHECK(mix["reverb"].bool_or());
        CHECK(mix["reverb_send"].f64_or() == 0.17);
        CHECK(mix["tracks"][0]["soundfont"].str_or() == replacement);
        CHECK(mix["tracks"][1]["soundfont"].str_or() == original);
        CHECK(mix["tracks"][1]["volume_db"].f64_or() == -6);
        for (loia::usize i = 0; i < 2; ++i) {
            for (const auto field : routing_fields) {
                CHECK(json_at(mix["tracks"][i], field) == json_at(before["audio_mix"]["tracks"][i], field));
            }
        }
        ok(host, "score_close", json_obj({{"document", reopened}}));
    }
}

TEST("HostApi/DogfoodPerTrackSoundFontAudioMixAndMidiMixWarning") {
    HostApiTest fx;
    auto &host = fx.session();
    ScratchDir scratch("host-api-dogfood-audio-midi");
    const auto paths = contract_paths();

    // Build a tiny bank-0-only SF2 (program 0 only) so violin/drumset routing triggers AUDIO_PRESET_SUBSTITUTED.
    const auto minimal_sf = scratch.child("minimal-bank0.sf2");
    {
        const auto push_u16 = [](loia::Vec<loia::u8> &out, loia::u16 v) {
            out.push_back(static_cast<loia::u8>(v & 0xFFu));
            out.push_back(static_cast<loia::u8>((v >> 8) & 0xFFu));
        };
        const auto push_u32 = [](loia::Vec<loia::u8> &out, loia::u32 v) {
            out.push_back(static_cast<loia::u8>(v & 0xFFu));
            out.push_back(static_cast<loia::u8>((v >> 8) & 0xFFu));
            out.push_back(static_cast<loia::u8>((v >> 16) & 0xFFu));
            out.push_back(static_cast<loia::u8>((v >> 24) & 0xFFu));
        };
        const auto push_fourcc = [](loia::Vec<loia::u8> &out, loia::StrView tag) {
            for (loia::usize i = 0; i < 4; ++i) out.push_back(static_cast<loia::u8>(tag[i]));
        };
        const auto push_padded = [](loia::Vec<loia::u8> &out, loia::StrView text, loia::usize width) {
            for (loia::usize i = 0; i < width; ++i) out.push_back(i < text.size() ? static_cast<loia::u8>(text[i]) : 0);
        };
        const auto make_chunk = [&](loia::StrView tag, loia::Span<const loia::u8> body) {
            loia::Vec<loia::u8> out;
            push_fourcc(out, tag);
            push_u32(out, static_cast<loia::u32>(body.size()));
            out.append_range(body);
            if (body.size() & 1u) out.push_back(0);
            return out;
        };
        const auto make_list = [&](loia::StrView form, loia::Span<const loia::u8> body) {
            loia::Vec<loia::u8> payload;
            push_fourcc(payload, form);
            payload.append_range(body);
            return make_chunk("LIST", payload);
        };
        loia::Vec<loia::u8> ifil;
        push_u16(ifil, 2);
        push_u16(ifil, 1);
        const loia::StrView isng_str("EMU8000\0", 8);
        const loia::StrView inam_str("MinimalBank0\0\0", 14);
        loia::Vec<loia::u8> info_body;
        info_body.append_range(make_chunk("ifil", ifil));
        info_body.append_range(make_chunk("isng", isng_str.as_bytes()));
        info_body.append_range(make_chunk("INAM", inam_str.as_bytes()));
        const auto info = make_list("INFO", info_body);

        loia::Vec<loia::u8> smpl;
        for (int i = 0; i < 128; ++i) push_u16(smpl, static_cast<loia::u16>(static_cast<loia::i16>((i % 32) < 16 ? 15000 : -15000)));
        for (int i = 0; i < 64; ++i) push_u16(smpl, 0);
        const auto sdta = make_list("sdta", make_chunk("smpl", smpl));

        loia::Vec<loia::u8> phdr;
        push_padded(phdr, "Piano", 20);
        push_u16(phdr, 0);
        push_u16(phdr, 0);
        push_u16(phdr, 0);
        push_u32(phdr, 0);
        push_u32(phdr, 0);
        push_u32(phdr, 0);
        push_padded(phdr, "EOP", 20);
        push_u16(phdr, 0);
        push_u16(phdr, 0);
        push_u16(phdr, 1);
        push_u32(phdr, 0);
        push_u32(phdr, 0);
        push_u32(phdr, 0);

        loia::Vec<loia::u8> pbag;
        push_u16(pbag, 0);
        push_u16(pbag, 0);
        push_u16(pbag, 1);
        push_u16(pbag, 0);
        loia::Vec<loia::u8> pmod(10);
        loia::Vec<loia::u8> pgen;
        push_u16(pgen, 41);
        push_u16(pgen, 0);
        push_u16(pgen, 0);
        push_u16(pgen, 0);
        loia::Vec<loia::u8> inst;
        push_padded(inst, "Inst", 20);
        push_u16(inst, 0);
        push_padded(inst, "EOI", 20);
        push_u16(inst, 1);
        loia::Vec<loia::u8> ibag;
        push_u16(ibag, 0);
        push_u16(ibag, 0);
        push_u16(ibag, 2);
        push_u16(ibag, 0);
        loia::Vec<loia::u8> imod(10);
        loia::Vec<loia::u8> igen;
        push_u16(igen, 54);
        push_u16(igen, 1);
        push_u16(igen, 53);
        push_u16(igen, 0);
        push_u16(igen, 0);
        push_u16(igen, 0);
        loia::Vec<loia::u8> shdr;
        push_padded(shdr, "Wave", 20);
        push_u32(shdr, 0);
        push_u32(shdr, 128);
        push_u32(shdr, 0);
        push_u32(shdr, 64);
        push_u32(shdr, 44100);
        shdr.push_back(60);
        shdr.push_back(0);
        push_u16(shdr, 0);
        push_u16(shdr, 1);
        for (int i = 0; i < 46; ++i) shdr.push_back(0);

        loia::Vec<loia::u8> pdta_body;
        pdta_body.append_range(make_chunk("phdr", phdr));
        pdta_body.append_range(make_chunk("pbag", pbag));
        pdta_body.append_range(make_chunk("pmod", pmod));
        pdta_body.append_range(make_chunk("pgen", pgen));
        pdta_body.append_range(make_chunk("inst", inst));
        pdta_body.append_range(make_chunk("ibag", ibag));
        pdta_body.append_range(make_chunk("imod", imod));
        pdta_body.append_range(make_chunk("igen", igen));
        pdta_body.append_range(make_chunk("shdr", shdr));
        const auto pdta = make_list("pdta", pdta_body);

        loia::Vec<loia::u8> riff_body;
        push_fourcc(riff_body, "sfbk");
        riff_body.append_range(info);
        riff_body.append_range(sdta);
        riff_body.append_range(pdta);
        require_fs(loia::fs::write_file_bytes(minimal_sf, make_chunk("RIFF", riff_body)), "write minimal sf2");
    }

    // Load GM SoundFont + minimal bank-0 SoundFont so per-track routing can target each independently.
    ok(host, "runtime",
       json_obj({{"scope", "configure"}, {"soundfonts", music::json_array({path_text(paths.original_sf), path_text(minimal_sf)})}}));
    const auto runtime = host.runtime_options();
    REQUIRE(runtime);

    const auto doc =
        json_at(ok(host, "score_create", json_obj({{"parts", music::json_array({"piano", "violin"})}, {"measures", 1}})), "document");
    ok(host, "score_edit",
       edit_ops(doc, {json_obj(
                         {{"op", "write_phrase"},
                          {"lanes", music::json_array({json_obj({{"measure", 1}, {"staff", 1}, {"content", "C4:q D4:q E4:q F4:q"}}),
                                                       json_obj({{"measure", 1}, {"staff", 3}, {"content", "G4:q A4:q B4:q C5:q"}})})}})}));

    // P1 #1: set_mix accepts per-track soundfont and audio_mix exposes resolved soundfont/bank/program.
    const auto replacement_name = loia::String(loia::path::filename(minimal_sf));
    const auto original_name = loia::String(loia::path::filename(paths.original_sf));
    ok(host, "score_edit",
       edit_ops(doc, {json_obj(
                         {{"op", "set_mix"}, {"tracks", music::json_array({json_obj({{"part", 1}, {"soundfont", replacement_name}})})}})}));
    const auto mix_after = ok(host, "score_read", json_obj({{"document", doc}, {"mode", "audio_mix"}}));
    const auto &mix_tracks = json_at(json_at(mix_after, "audio_mix"), "tracks").elements();
    REQUIRE(mix_tracks.size() >= 2u, "{}", music::dump_json(mix_after));
    CHECK(json_at(mix_tracks[0], "soundfont") == replacement_name, "{}", music::dump_json(mix_after));
    CHECK(mix_tracks[0].contains("bank"));
    CHECK(mix_tracks[0].contains("program"));
    CHECK(json_at(mix_tracks[1], "soundfont") == original_name, "{}", music::dump_json(mix_after));

    // Resetting per-track soundfont via null restores default.
    ok(host, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_mix"}, {"tracks", music::json_array({json_obj({{"part", 1}, {"soundfont", nullptr}})})}})}));
    const auto mix_reset = ok(host, "score_read", json_obj({{"document", doc}, {"mode", "audio_mix"}}));
    CHECK(json_at(json_at(json_at(mix_reset, "audio_mix"), "tracks")[0], "soundfont") == original_name, "{}", music::dump_json(mix_reset));

    // Audio export propagates bank/program substitution warnings when violin (prog 40) targets sine.sf2 (only prog 0).
    const auto run_export = [&](loia::StrView format, loia::StrView target) -> Json {
        const auto req = music::api::decode_export(json_obj({{"document", doc}, {"format", format}, {"path", path_text(target)}}));
        if (!req) return music::api::error_envelope(req.error());
        Json rep;
        const auto cur_runtime = host.runtime_options();
        if (!cur_runtime) return music::api::error_envelope(cur_runtime.error());
        const auto r = host.with_document(music::json_sv(doc), {}, [&](engrave::Document &document) -> music::api::Result<void> {
            music::api::ExportTiming timing("dogfood", loia::String(target));
            auto out = music::api::live_export(
                document, *req, {}, [] { return false; }, music::api::ExportTiming::Clock::now(), timing, *cur_runtime);
            if (!out) return loia::Unexpected(loia::move(out.error()));
            rep = loia::move(*out);
            return {};
        });
        return r ? rep : music::api::error_envelope(r.error());
    };
    ok(host, "score_edit",
       edit_ops(doc, {json_obj(
                         {{"op", "set_mix"}, {"tracks", music::json_array({json_obj({{"part", 2}, {"soundfont", replacement_name}})})}})}));
    const auto wav_rep = run_export("wav", scratch.child("violin_sine.wav"));
    REQUIRE(json_at(wav_rep, "ok") == true, "{}", music::dump_json(wav_rep));
    const auto &wav_warnings = json_at(wav_rep, "export_warnings").elements();
    CHECK(loia::any_of(wav_warnings.begin(), wav_warnings.end(),
                       [](const Json &w) { return json_at(w, "code") == "AUDIO_PRESET_SUBSTITUTED"; }),
          "{}", music::dump_json(wav_rep));

    // Removing the overridden SoundFont from runtime emits AUDIO_SOUNDFONT_FALLBACK on export.
    ok(host, "runtime", json_obj({{"scope", "configure"}, {"soundfonts", music::json_array({path_text(paths.original_sf)})}}));
    const auto wav_fallback = run_export("wav", scratch.child("violin_fallback.wav"));
    REQUIRE(json_at(wav_fallback, "ok") == true, "{}", music::dump_json(wav_fallback));
    const auto &fb_warnings = json_at(wav_fallback, "export_warnings").elements();
    CHECK(loia::any_of(fb_warnings.begin(), fb_warnings.end(),
                       [](const Json &w) { return json_at(w, "code") == "AUDIO_SOUNDFONT_FALLBACK"; }),
          "{}", music::dump_json(wav_fallback));

    // Clearing via empty string "" resets part 2 back to original GM SoundFont (no preset/soundfont warnings).
    ok(host, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_mix"}, {"tracks", music::json_array({json_obj({{"part", 2}, {"soundfont", ""}})})}})}));
    const auto wav_clean = run_export("wav", scratch.child("violin_gm.wav"));
    REQUIRE(json_at(wav_clean, "ok") == true, "{}", music::dump_json(wav_clean));
    const auto &clean_warnings = json_at(wav_clean, "export_warnings").elements();
    CHECK(!loia::any_of(clean_warnings.begin(), clean_warnings.end(),
                        [](const Json &w) {
                            const auto c = json_at(w, "code");
                            return c == "AUDIO_PRESET_SUBSTITUTED" || c == "AUDIO_SOUNDFONT_FALLBACK";
                        }),
          "{}", music::dump_json(wav_clean));

    // P2 #8: MIDI export warns only when set_mix has active solo/mute on musical tracks.
    const auto midi_clean = run_export("midi", scratch.child("clean.mid"));
    REQUIRE(json_at(midi_clean, "ok") == true, "{}", music::dump_json(midi_clean));
    CHECK(json_at(midi_clean, "export_warnings").empty(), "{}", music::dump_json(midi_clean));

    ok(host, "score_edit",
       edit_ops(doc, {json_obj({{"op", "set_mix"}, {"tracks", music::json_array({json_obj({{"part", 2}, {"solo", true}})})}})}));
    const auto midi_solo = run_export("midi", scratch.child("solo.mid"));
    REQUIRE(json_at(midi_solo, "ok") == true, "{}", music::dump_json(midi_solo));
    const auto &midi_warnings = json_at(midi_solo, "export_warnings").elements();
    CHECK(loia::any_of(midi_warnings.begin(), midi_warnings.end(), [](const Json &w) { return json_at(w, "code") == "MIDI_MIX_IGNORED"; }),
          "{}", music::dump_json(midi_solo));
}
