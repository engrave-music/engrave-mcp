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

inline Json server_info() { return json_obj({{"name", "engrave-mcp"}, {"version", host_version}}); }

inline Json server_info_meta() { return json_obj({{"io.modelcontextprotocol/serverInfo", server_info()}}); }

inline void add_modern_result_fields(Json &result) {
    result["resultType"] = "complete";
    if (!result.contains("_meta") || !json_at(result, "_meta").is_object()) result["_meta"] = make_object<Json>();
    json_at(result, "_meta")["io.modelcontextprotocol/serverInfo"] = server_info();
}

// The text cap leaves room for the typed payload within the wire budget.
inline Json make_tool_result(Json payload, bool publication = false) {
    if (test_hooks_enabled() && publication && std::getenv("ENGRAVE_MCP_TEST_THROW_WRAPPER")) {
        throw std::runtime_error("Injected failure inside completed export wrapper");
    }
    base::String text;
    if (payload.contains("summary")) {
        text = json_string(json_at(payload, "summary"));
        json_erase(payload, "summary");
    }
    if (text.empty()) {
        const auto dumped = music::dump_json(payload);
        text.assign(dumped.data(), dumped.size());
    }
    if (text.size() > (256u * 1024u)) {
        if (payload.contains("error")) {
            const auto &e = json_at(payload, "error");
            text = base::format("{}: {}", json_sv(json_at(e, "code")), json_sv(json_at(e, "message")));
        } else {
            text = "Result exceeds the text budget. Read structuredContent or request a smaller range.";
            if (payload.is_object()) {
                for (const auto &[key, field] : payload.as_object()) {
                    if (field.is_array()) base::format_to(text, " {}={} items.", key.view(), field.size());
                }
            }
            if (payload.contains("next_cursor")) {
                base::format_to(text, " next_cursor={}", base::StrView(music::dump_json(json_at(payload, "next_cursor"))));
            }
            for (auto key : {"document", "revision", "source_revision"}) {
                if (payload.contains(key)) base::format_to(text, " {}={}", key, base::StrView(music::dump_json(json_at(payload, key))));
            }
        }
    }
    Json content_item = make_object<Json>();
    content_item["type"] = "text";
    content_item["text"] = text;

    const Json *ok = payload.find("ok");
    Json result = make_object<Json>();
    result["content"] = json_array(base::move(content_item));
    result["isError"] = ok && ok->is_bool() && !ok->as_bool();
    result["structuredContent"] = base::move(payload);
    return result;
}

inline usize export_report_bound(const Json &payload) {
    // Budget the full payload as text so the bound remains monotonic when a
    // smaller visible subset falls below the text cutoff.
    auto result = make_tool_result(payload);
    result["content"][0]["text"] = music::dump_json(payload);
    add_modern_result_fields(result);
    // Reserve the request-line budget for a string RPC id and room for the
    // JSON-RPC frame and publication wrapper fallback.
    return music::dump_json(result).size() + api::transport_request_limit + 1024;
}

} // namespace music
