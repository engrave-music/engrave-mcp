#include <cstdio>
#include <stdexcept>

#include <engrave/fs.h>
#include <loia/fmt.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/utility.h>
#include <loia/vec.h>

#include "api_output.h"
#include "export_timing.h"

using namespace music::api;

template <class T>
T value(engrave::Result<T> r) {
    if (!r.is_ok()) throw std::runtime_error(r.error().message.c_str());
    return loia::move(*r);
}

template <class T>
T value_fs(engrave::fs::Result<T> r) {
    if (!r.is_ok()) throw std::runtime_error(r.error().message.c_str());
    return loia::move(*r);
}

void value_fs(engrave::fs::Result<void> r) {
    if (!r) throw std::runtime_error(r.error().message.c_str());
}

loia::Vec<loia::u8> read(loia::StrView p) { return value_fs(engrave::fs::read_file_bytes(p)); }

int main(int argc, char **argv) {
    try {
        if (argc != 6 || loia::StrView(argv[1]) != "--partial-write") {
            throw std::runtime_error(
                "partial: no content comparison; use tests/integration/test_live_export.py --direct-binary BINARY (file-writing "
                "mode: live_export_test --partial-write RESOURCES OUTPUT DATA_ROOT CREATED_MUSICXML)");
        }
        engrave::EngineOptions options;
        options.resources = value_fs(engrave::fs::absolute(argv[2]));
        options.deterministic_ids = true;
        auto engine = value(engrave::Engine::create(options));
        auto root = value_fs(engrave::fs::absolute(argv[3]));
        value_fs(engrave::fs::create_directories(root));
        const auto data_root = value_fs(engrave::fs::absolute(argv[4]));
        const auto created_fixture = value_fs(engrave::fs::absolute(argv[5]));
        loia::Vec<loia::String> fixtures;
        for (auto &entry : value_fs(engrave::fs::list_directory(engrave::fs::join(data_root, "inputs/golden")))) {
            fixtures.push_back(loia::move(entry.path));
        }
        fixtures.push_back(engrave::fs::join(data_root, "inputs/evening.musicxml"));
        fixtures.push_back(created_fixture);
        for (const char *name : {"engine/two-notes.mnx", "project_examples/tupletSimple.mnx", "project_examples/percussionKit.mnx",
                                 "project_examples/graceArps.mnx"}) {
            fixtures.push_back(engrave::fs::join("vendor/engrave/src/importexport/mnx/tests/data", name));
        }
        for (const auto &fixture : fixtures) {
            const auto ext = engrave::fs::extension(fixture);
            if (ext != ".mscx" && ext != ".mscz" && ext != ".musicxml" && ext != ".mid" && ext != ".gp" && ext != ".mnx") continue;
            auto doc = value(engine->open(value_fs(engrave::fs::absolute(fixture))));
            const auto out = engrave::fs::join(root, engrave::fs::path_equal(fixture, created_fixture) ? loia::StrView("created.json") :
                                                                                                         engrave::fs::filename(fixture));
            value_fs(engrave::fs::create_directories(out));
            for (const char *fmt : {"svg", "pdf", "png", "mscx", "mscz", "midi"}) {
                const loia::StrView fmt_sv(fmt);
                const bool svg = fmt_sv == "svg" || fmt_sv == "png", pdf = fmt_sv == "pdf";
                auto target = engrave::fs::join(out, fmt);
                if (svg) value_fs(engrave::fs::create_directories(target));
                auto request = decode_export(music::json_obj(
                    {{"document", "doc-oracle-1"},
                     {"format", fmt},
                     {"options", svg || pdf ? music::json_obj({{"first_page", 0}, {"last_page", pdf ? -1 : 0}}) : music::make_object()},
                     {"path", engrave::fs::to_generic(target)}}));
                if (!request) throw std::runtime_error(request.error().message.c_str());
                loia::Vec<loia::u8> expected;
                if (svg || pdf) {
                    auto rendered = value(doc->render(request->render_options));
                    expected = pdf ? loia::move(rendered.document) : loia::move(rendered.pages[0]);
                } else {
                    expected = value(doc->export_score(request->score_options));
                }
                ExportTiming timing("oracle", target);
                auto actual = live_export(*doc, *request, ExportLimits{}, [] { return false; }, ExportTiming::Clock::now(), timing);
                if (!actual) throw std::runtime_error(actual.error().message.c_str());
                auto denied_request = *request;
                denied_request.destination.path = engrave::fs::join(out, svg ? "cancel-dir" : "cancel-file");
                if (svg) value_fs(engrave::fs::create_directories(denied_request.destination.path));
                auto cancelled = live_export(*doc, denied_request, ExportLimits{}, [] { return true; }, ExportTiming::Clock::now(), timing);
                if (cancelled || cancelled.error().code != music::api::HostErrorCode::CANCELLED) {
                    throw std::runtime_error("cancellation failed");
                }
                if (svg ? !value_fs(engrave::fs::is_empty_directory(denied_request.destination.path)) :
                          engrave::fs::exists(denied_request.destination.path)) {
                    throw std::runtime_error("cancel published an artifact");
                }
                ExportLimits tiny;
                tiny.output_bytes = 1;
                auto limited = live_export(*doc, denied_request, tiny, [] { return false; }, ExportTiming::Clock::now(), timing);
                if (limited || limited.error().code != music::api::HostErrorCode::RESOURCE_LIMIT) {
                    throw std::runtime_error("output limit failed");
                }
                const auto path = music::json_string((*actual)["artifacts"][0]["path"]);
                if (fmt_sv == "mscz" || pdf) {
                    // PDF has volatile Cairo metadata, including compressed streams.
                    // The Python harness compares complete golden.describe_pdf descriptors.
                    value_fs(engrave::fs::write_file_bytes(engrave::fs::join(out, pdf ? "direct.pdf" : "direct.mscz"), expected));
                } else if (read(path) != expected) {
                    throw std::runtime_error(loia::format("direct byte mismatch: {}/{}", fixture, fmt).c_str());
                }
            }
        }
        std::fputs("partial: no content comparison for PDF/MSCZ; run tests/integration/test_live_export.py\n", stdout);
        return 3;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
