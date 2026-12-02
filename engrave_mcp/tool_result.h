#pragma once

#include <cstdlib>
#include <stdexcept>

#include <loia/fmt.h>
#include <loia/string.h>
#include <loia/utility.h>

#include "json.h"
#include "runtime_limits.h"
#include "test_hooks.h"
#include "types.h"
#include "version.h"

namespace music {

inline Json server_info() { return json_obj({{"name", "engrave-mcp"}, {"version", host_version}}); }

inline Json server_info_meta() { return json_obj({{"io.modelcontextprotocol/serverInfo", server_info()}}); }

inline void add_modern_result_fields(Json &result) {
    auto *obj = result.try_object();
    if (!obj) return;
    obj->set("resultType", "complete");
    Json *meta = obj->find_value("_meta");
    if (!meta || !meta->is_object()) meta = &obj->set("_meta", Json::sorted_object());
    meta->try_object()->set("io.modelcontextprotocol/serverInfo", server_info());
}

// The text cap leaves room for the typed payload within the wire budget.
inline Json make_tool_result(Json payload, bool publication = false) {
    if (test_hooks_enabled() && publication && std::getenv("ENGRAVE_MCP_TEST_THROW_WRAPPER")) {
        throw std::runtime_error("Injected failure inside completed export wrapper");
    }
    loia::String text;
    if (const Json *summary = payload.find("summary")) {
        text = json_string(*summary);
        json_erase(payload, "summary");
    }
    if (text.empty()) {
        const auto dumped = music::dump_json(payload);
        text.assign(dumped.data(), dumped.size());
    }
    if (text.size() > (256u * 1024u)) {
        if (const loia::JsonRef e = payload["error"]) {
            text = loia::format("{}: {}", json_sv(e["code"]), json_sv(e["message"]));
        } else {
            text = "Result exceeds the text budget. Read structuredContent or request a smaller range.";
            for (const auto &[key, field] : payload.members()) {
                if (field.is_array()) loia::format_to(text, " {}={} items.", key.view(), field.size());
            }
            if (const Json *cursor = payload.find("next_cursor")) {
                loia::format_to(text, " next_cursor={}", loia::StrView(music::dump_json(*cursor)));
            }
            for (auto key : {"document", "revision", "source_revision"}) {
                if (const Json *val = payload.find(key)) loia::format_to(text, " {}={}", key, loia::StrView(music::dump_json(*val)));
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
    auto result = make_tool_result(payload);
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
