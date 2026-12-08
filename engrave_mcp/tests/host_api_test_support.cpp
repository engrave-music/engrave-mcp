#include "tests/host_api_test_support.h"

#include <loia/atomic.h>
#include <loia/env.h>
#include <loia/fmt.h>
#include <loia/io.h>

#include "publication.h"
#include "registry.h"

using music::api::HostApi;
using music::api::Json;
using music::json_as;
using music::json_at;
using music::json_obj;

namespace host_api_test {
namespace {

loia::u64 next_scratch_id() {
    static loia::Atomic<loia::u64> counter{0};
    return counter.fetch_add(1, loia::MemoryOrder::AcqRel) + 1;
}

} // namespace

loia::Vec<loia::String> g_args;

ScratchDir::ScratchDir(loia::StrView prefix) {
    const auto temp = require_fs(engrave::fs::temp_directory_path(), "temp_directory_path");
    const auto scoped = loia::format("{}-{}-{}-", prefix, loia::env::current_pid(), next_scratch_id());
    for (int attempt = 0; attempt < music::unique_name_attempts; ++attempt) {
        auto candidate = music::unique_child_name(temp, scoped);
        if (!candidate) {
            const auto msg = loia::format("cannot generate unique test directory name: {}", candidate.error().message);
            ADD_FAILURE() << msg;
            loia::panic(msg);
        }
        const auto created = engrave::fs::create_directory(*candidate);
        if (created.is_ok() && *created) {
            root = loia::move(*candidate);
            return;
        }
        if (created.is_err() && created.error().code != engrave::fs::ErrorCode::AlreadyExists) {
            const auto msg = loia::format("cannot create test directory: {}", created.error().message);
            ADD_FAILURE() << msg;
            loia::panic(msg);
        }
    }
    const auto msg = loia::format("cannot allocate unique test directory for {}", prefix);
    ADD_FAILURE() << msg;
    loia::panic(msg);
}

ScratchDir::~ScratchDir() {
    if (!root.empty()) loia::ignore = engrave::fs::remove_all(root);
}

loia::String ScratchDir::child(loia::StrView name) const { return engrave::fs::join(root, name); }

ContractPaths contract_paths() {
    const auto assets = require_fs(engrave::fs::absolute(g_args[0]), "assets");
    const auto original_sf = require_fs(engrave::fs::absolute(g_args[1]), "original_sf");
    const auto replacement_sf = require_fs(engrave::fs::absolute(g_args[2]), "replacement_sf");
    const auto golden_root = engrave::fs::join(require_fs(engrave::fs::absolute(g_args[3]), "data_root"), "inputs/golden");
    const auto linked_input = engrave::fs::join(golden_root, "linked_parts.mscx");
    const auto chordline_input = engrave::fs::join(golden_root, "chordline_path.mscx");
    return {assets, original_sf, replacement_sf, golden_root, linked_input, chordline_input};
}

Json b64(loia::StrView s) {
    constexpr char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    loia::String out;
    out.reserve(((s.size() + 2) / 3) * 4);
    for (loia::usize i = 0; i < s.size(); i += 3) {
        unsigned a = static_cast<unsigned char>(s[i]), b = i + 1 < s.size() ? static_cast<unsigned char>(s[i + 1]) : 0,
                 c = i + 2 < s.size() ? static_cast<unsigned char>(s[i + 2]) : 0;
        out += chars[a >> 2];
        out += chars[((a & 3) << 4) | (b >> 4)];
        out += i + 1 < s.size() ? chars[((b & 15) << 2) | (c >> 6)] : '=';
        out += i + 2 < s.size() ? chars[c & 63] : '=';
    }
    return Json(loia::move(out));
}

Json idref(loia::StrView id) { return Json(id); }

Json opref(int op, int item) { return json_obj({{"from_op", op}, {"item", item}}); }

Json fraction(const char *num, const char *den) { return Json(loia::format("{}/{}", num, den)); }

Json address(loia::StrView measure, const char *num, const char *den) {
    return json_obj({{"kind", "segment"},
                     {"measure", measure},
                     {"staff", 1},
                     {"voice", 1},
                     {"tick", fraction(num, den)},
                     {"segment_kind", "ChordRest"}});
}

Json path_text(loia::StrView p) { return Json(engrave::fs::to_generic(p)); }

Json call(HostApi &host, loia::StrView tool, const Json &arg) {
    const auto *spec = music::api::find_tool(tool);
    if (!spec) {
        ADD_FAILURE() << "unknown tool " << tool;
        return Json{};
    }
    Json out = host.call(spec->handler, arg);
    const auto line = loia::format("HOST_CASE {}\n", music::dump_json(json_obj({{"tool", tool}, {"arguments", arg}, {"result", out}})));
    loia::ignore = loia::io::write_stdout(line);
    return out;
}

Json ok(HostApi &host, loia::StrView tool, const Json &arg) {
    auto out = call(host, tool, arg);
    EXPECT_TRUE(music::json_value<bool>(out, "ok", false)) << tool << " failed: " << music::dump_json(out);
    return out;
}

Json error(HostApi &host, loia::StrView tool, const Json &arg, loia::StrView code) {
    auto out = call(host, tool, arg);
    EXPECT_TRUE(!music::json_value<bool>(out, "ok", true) && json_at(json_at(out, "error"), "code") == code)
        << tool << " expected " << code << ": " << music::dump_json(out);
    return out;
}

music::api::Result<engrave::Batch> decode_ops(const Json &ops, const music::api::ValueCatalogue &catalogue) {
    return music::api::decode_batch(ops.elements(), catalogue);
}

Json pos(int measure, const char *offset, int staff, int voice) {
    return json_obj({{"measure", measure}, {"offset", offset}, {"staff", staff}, {"voice", voice}});
}

Json enter_at(const Json &at, int pitch) {
    return json_obj(
        {{"op", "enter_notes"}, {"at", at}, {"duration", "1/4"}, {"pitches", music::json_array({json_obj({{"pitch", pitch}})})}});
}

Json edit_ops(const Json &doc, std::initializer_list<Json> ops) { return json_obj({{"document", doc}, {"ops", music::json_array(ops)}}); }

Json short_score(HostApi &api, int bars) {
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto total = json_as<int>(json_at(json_at(created, "outline"), "measure_count"));
    EXPECT_GT(total, bars) << "template is shorter than the requested score";
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_measures"}, {"first", bars + 1}, {"last", total}})}));
    EXPECT_EQ(json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures").size(),
              static_cast<loia::usize>(bars))
        << "ordinal remove_measures left the wrong bar count";
    return doc;
}

} // namespace host_api_test

void HostApiTest::SetUp() {
    ASSERT_FALSE(host_api_test::g_args.empty()) << "usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT";
    auto made = HostApi::create({.resources = host_api_test::g_args.front()});
    ASSERT_TRUE(made) << made.error().message;
    host_ = loia::move(*made);
}

int main(int argc, char **argv) {
    testing::InitGoogleTest(&argc, argv);
    for (int i = 1; i < argc; ++i) host_api_test::g_args.emplace_back(argv[i]);
    const int result = RUN_ALL_TESTS();
    if (result == 0) loia::println("host_api_test passed");
    return result;
}
