#pragma once

#include <cstdlib>
#include <stdexcept>

#include <base/fmt.h>
#include <base/string.h>
#include <base/utility.h>

#include "json.h"
#include "runtime_limits.h"
#include "test_hooks.h"
#include "types.h"
#include "version.h"

namespace music {

inline Json server_info() { return {{"name", "engrave-mcp"}, {"version", to_std_sv(host_version)}}; }

inline Json server_info_meta() { return {{"io.modelcontextprotocol/serverInfo", server_info()}}; }

inline void add_modern_result_fields(Json &result) {
    result["resultType"] = "complete";
    if (!result.contains("_meta") || !result.at("_meta").is_object()) result["_meta"] = make_object<Json>();
    result.at("_meta")["io.modelcontextprotocol/serverInfo"] = server_info();
}

// The text cap leaves room for the typed payload within the wire budget.
inline Json make_tool_result(Json payload, bool publication = false) {
    if (test_hooks_enabled() && publication && std::getenv("ENGRAVE_MCP_TEST_THROW_WRAPPER")) {
        throw std::runtime_error("Injected failure inside completed export wrapper");
    }
    base::String text;
    if (payload.contains("summary")) {
        text = json_string(payload.at("summary"));
        json_erase(payload, "summary");
    }
    if (text.empty()) {
        const auto dumped = dump_json(payload);
        text.assign(dumped.data(), dumped.size());
    }
    if (text.size() > (256u * 1024u)) {
        if (payload.contains("error")) {
            const auto &e = payload.at("error");
            text = base::format("{}: {}", json_sv(e.at("code")), json_sv(e.at("message")));
        } else {
            text = "Result exceeds the text budget. Read structuredContent or request a smaller range.";
            for (const auto &[key, field] : payload.get_object()) {
                if (field.is_array()) base::format_to(text, " {}={} items.", base::StrView(key), field.size());
            }
            if (payload.contains("next_cursor")) {
                base::format_to(text, " next_cursor={}", base::StrView(dump_json(payload.at("next_cursor"))));
            }
            for (auto key : {"document", "revision", "source_revision"}) {
                if (payload.contains(key)) base::format_to(text, " {}={}", key, base::StrView(dump_json(payload.at(key))));
            }
        }
    }
    Json content_item = make_object<Json>();
    content_item["type"] = "text";
    content_item["text"] = to_std_sv(text);

    Json result = make_object<Json>();
    result["content"] = json_array(base::move(content_item));
    result["isError"] = payload.contains("ok") && payload["ok"].is_boolean() && !payload["ok"].get<bool>();
    result["structuredContent"] = base::move(payload);
    return result;
}

inline usize export_report_bound(const Json &payload) {
    // Budget the full payload as text so the bound remains monotonic when a
    // smaller visible subset falls below the text cutoff.
    auto result = make_tool_result(payload);
    result["content"][0]["text"] = dump_json(payload);
    add_modern_result_fields(result);
    // Reserve the request-line budget for a string RPC id and room for the
    // JSON-RPC frame and publication wrapper fallback.
    return dump_json(result).size() + api::transport_request_limit + 1024;
}

} // namespace music
