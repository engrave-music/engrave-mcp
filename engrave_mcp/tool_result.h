#pragma once

#include <loia/env.h>
#include <loia/expected.h>
#include <loia/fmt.h>
#include <loia/io.h>
#include <loia/string.h>
#include <loia/utility.h>

#include "json.h"
#include "runtime_limits.h"
#include "test_hooks.h"
#include "types.h"
#include "version.h"

namespace music {

inline Json server_info() { return json_obj({{"name", "engrave-mcp"}, {"version", host_version}}); }

inline void add_modern_result_fields(Json &result) {
    auto *obj = result.try_object();
    if (!obj) return;
    obj->set("resultType", "complete");
    Json *meta = obj->find_value("_meta");
    if (!meta || !meta->is_object()) meta = &obj->set("_meta", Json::sorted_object());
    meta->try_object()->set("io.modelcontextprotocol/serverInfo", server_info());
}

// The text cap leaves room for the typed payload within the wire budget.
[[nodiscard]] inline loia::Expected<Json, loia::String> make_tool_result(Json payload, bool publication = false) {
    if (test_hooks_enabled() && publication && loia::env::has("ENGRAVE_MCP_TEST_THROW_WRAPPER")) {
        return loia::err(loia::String("Injected failure inside completed export wrapper"));
    }
    loia::String text;
    if (const Json *summary = payload.find("summary")) {
        const auto *s = summary->try_string();
        if (!s) return loia::err(loia::String("tool summary must be a string"));
        text = *s;
        json_erase(payload, "summary");
    }
    if (text.empty()) text = music::dump_json(payload);
    if (text.size() > (256u * 1024u)) {
        if (const loia::JsonRef e = payload["error"]) {
            const auto code = e["code"].try_str();
            const auto message = e["message"].try_str();
            if (!code || !message) return loia::err(loia::String("tool error requires string code and message"));
            text = loia::format("{}: {}", *code, *message);
        } else {
            text = "Result exceeds the text budget. Read structuredContent or request a smaller range.";
            for (const auto &[key, field] : payload.members()) {
                if (field.is_array()) loia::format_to(text, " {}={} items.", key.view(), field.size());
            }
            if (const Json *cursor = payload.find("next_cursor")) {
                loia::format_to(text, " next_cursor={}", music::dump_json(*cursor));
            }
            static constexpr loia::StrView summary_keys[] = {"document", "revision", "source_revision"};
            for (const loia::StrView key : summary_keys) {
                if (const Json *val = payload.find(key)) loia::format_to(text, " {}={}", key, music::dump_json(*val));
            }
        }
    }
    loia::JsonObject content_item = loia::JsonObject::sorted();
    content_item.set("type", "text");
    content_item.set("text", loia::move(text));

    const auto ok = payload["ok"].try_bool();
    loia::JsonObject result = loia::JsonObject::sorted();
    result.set("content", json_array(Json(loia::move(content_item))));
    result.set("isError", ok.has_value() && !*ok);
    result.set("structuredContent", loia::move(payload));
    return Json(loia::move(result));
}

inline usize export_report_bound(const Json &payload) {
    // Budget the full payload as text so the bound remains monotonic when a
    // smaller visible subset falls below the text cutoff.
    auto result_res = make_tool_result(payload);
    if (!result_res) loia::panic(result_res.error());
    auto result = loia::move(*result_res);
    if (auto *content = result.find("content")) {
        if (auto *arr = content->try_array(); arr && !arr->empty()) {
            json_set((*arr)[0], "text", music::dump_json(payload));
        }
    }
    add_modern_result_fields(result);
    // Reserve the request-line budget for a string RPC id and room for the
    // JSON-RPC frame and publication wrapper fallback.
    return music::dump_json(result).size() + api::transport_request_limit + 1024;
}

} // namespace music
