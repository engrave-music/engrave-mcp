module;

#include <loia/macros/test.h>

module engrave_mcp.host_api_test_support;

import engrave;
import engrave_mcp.host;
import engrave_mcp.json;
import engrave_mcp.publication;
import engrave_mcp.registry;
import engrave_mcp.test_json;
import engrave_mcp.types;
import loia.containers.seq;
import loia.core;
import loia.json;
import loia.mem;
import loia.sys;
import loia.test;
import loia.text;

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
    const auto temp = require_fs(loia::fs::temp_directory_path(), "temp_directory_path");
    const auto scoped = loia::format("{}-{}-{}-", prefix, loia::env::current_pid(), next_scratch_id());
    for (int attempt = 0; attempt < music::unique_name_attempts; ++attempt) {
        auto candidate = music::unique_child_name(temp, scoped);
        if (!candidate) music::test_fatal(loia::format("cannot generate unique test directory name: {}", candidate.error().message));
        const auto created = loia::fs::create_directory(*candidate);
        if (created.is_ok() && *created) {
            root = loia::move(*candidate);
            return;
        }
        if (created.is_err() && created.error().code != loia::IoErrorCode::AlreadyExists) {
            music::test_fatal(loia::format("cannot create test directory: {}", created.error().message));
        }
    }
    music::test_fatal(loia::format("cannot allocate unique test directory for {}", prefix));
}

ScratchDir::~ScratchDir() {
    if (!root.empty()) loia::ignore = loia::fs::remove_all(root);
}

loia::String ScratchDir::child(loia::StrView name) const { return loia::path::join(root, name); }

ContractPaths contract_paths() {
    const auto assets = require_fs(loia::fs::absolute(g_args[0]), "assets");
    const auto original_sf = require_fs(loia::fs::absolute(g_args[1]), "original_sf");
    const auto replacement_sf = require_fs(loia::fs::absolute(g_args[2]), "replacement_sf");
    const auto golden_root = loia::path::join(require_fs(loia::fs::absolute(g_args[3]), "data_root"), "inputs/golden");
    const auto linked_input = loia::path::join(golden_root, "linked_parts.mscx");
    const auto chordline_input = loia::path::join(golden_root, "chordline_path.mscx");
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

Json path_text(loia::StrView p) { return Json(loia::path::to_generic(p)); }

Json call(HostApi &host, loia::StrView tool, const Json &arg) {
    const auto *spec = music::api::find_tool(tool);
    if (!spec) {
        CHECK(false, "unknown tool {}", tool);
        return Json{};
    }
    Json out = host.call(spec->handler, arg);
    const auto line = loia::format("HOST_CASE {}\n", music::dump_json(json_obj({{"tool", tool}, {"arguments", arg}, {"result", out}})));
    loia::ignore = loia::io::write_stdout(line);
    return out;
}

Json ok(HostApi &host, loia::StrView tool, const Json &arg) {
    auto out = call(host, tool, arg);
    CHECK(music::json_value<bool>(out, "ok", false), "{} failed: {}", tool, music::dump_json(out));
    return out;
}

Json error(HostApi &host, loia::StrView tool, const Json &arg, loia::StrView code) {
    auto out = call(host, tool, arg);
    CHECK((!music::json_value<bool>(out, "ok", true) && json_at(json_at(out, "error"), "code") == code), "{} expected {}: {}", tool, code,
          music::dump_json(out));
    return out;
}

music::api::OpTool tool_of(const Json &op) {
    const auto name = op["op"].try_str();
    for (const auto &spec : music::api::tweak_op_specs) {
        if (name && spec.name == *name) return music::api::OpTool::TWEAK;
    }
    return music::api::OpTool::EDIT;
}

music::api::Result<engrave::Batch> decode_ops(const Json &ops, const music::api::ValueCatalogue &catalogue,
                                              loia::Optional<music::api::OpTool> tool, engrave::Document *document) {
    const auto resolved = tool ? *tool : ops.empty() ? music::api::OpTool::EDIT : tool_of(ops.elements()[0]);
    return music::api::decode_batch(ops.elements(), {.tool = resolved, .catalogue = catalogue, .document = document});
}

Json pos(int measure, const char *offset, int staff, int voice) {
    return json_obj({{"measure", measure}, {"offset", offset}, {"staff", staff}, {"voice", voice}});
}

Json enter_at(const Json &at, int pitch) {
    return json_obj(
        {{"op", "enter_notes"}, {"at", at}, {"duration", "1/4"}, {"pitches", music::json_array({json_obj({{"pitch", pitch}})})}});
}

Json edit_ops(const Json &doc, loia::Span<const Json> ops) { return json_obj({{"document", doc}, {"ops", music::json_array(ops)}}); }

Json phrase_ops(const Json &doc, Json lanes) { return edit_ops(doc, {json_obj({{"op", "write_phrase"}, {"lanes", loia::move(lanes)}})}); }

Json short_score(HostApi &api, int bars) {
    const auto created = ok(api, "score_create", music::make_object());
    const auto doc = json_at(created, "document");
    const auto total = json_as<int>(json_at(json_at(created, "outline"), "measure_count"));
    CHECK(total > bars, "template is shorter than the requested score");
    ok(api, "score_edit", edit_ops(doc, {json_obj({{"op", "remove_measures"}, {"first", bars + 1}, {"last", total}})}));
    CHECK(json_at(json_at(ok(api, "score_outline", json_obj({{"document", doc}})), "outline"), "measures").size() ==
              static_cast<loia::usize>(bars),
          "ordinal remove_measures left the wrong bar count");
    return doc;
}

} // namespace host_api_test

namespace {

loia::Box<HostApi> make_host() {
    if (host_api_test::g_args.empty()) music::test_fatal("usage: host_api_test ASSETS SOUNDFONT REPLACEMENT_SOUNDFONT DATA_ROOT");
    auto made = HostApi::create({.resources = host_api_test::g_args.front()});
    if (!made) music::test_fatal(made.error().message);
    return loia::move(*made);
}

// `-f`/`-x`/`-j` take their value from the next argument.
bool takes_value(loia::StrView flag) {
    return flag == "-f" || flag == "--filter" || flag == "-x" || flag == "--exclude" || flag == "-j" || flag == "--jobs";
}

} // namespace

HostApiTest::HostApiTest() : host_(make_host()) {}

// Positional arguments are the host_api_test paths; every other argument is a test-runner flag. The tests share engine
// state per process, so they run serially unless the caller passes -j.
extern "C++" int main(int argc, char **argv) {
    static char jobs_flag[] = "-j";
    static char jobs_one[] = "1";
    loia::Vec<char *> runner_args;
    runner_args.push_back(argv[0]);
    runner_args.push_back(jobs_flag);
    runner_args.push_back(jobs_one);
    for (int i = 1; i < argc; ++i) {
        if (argv[i][0] != '-') {
            host_api_test::g_args.emplace_back(argv[i]);
            continue;
        }
        runner_args.push_back(argv[i]);
        if (takes_value(argv[i]) && i + 1 < argc) runner_args.push_back(argv[++i]);
    }
    const int result = loia::test::run_all(static_cast<int>(runner_args.size()), runner_args.data());
    if (result == 0) loia::println("host_api_test passed");
    return result;
}
