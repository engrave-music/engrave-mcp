#pragma once

#include <engrave/fs.h>
#include <loia/env.h>
#include <loia/io.h>
#include <loia/string.h>
#include <loia/time.h>
#include <loia/utility.h>

#include "json.h"

namespace music::api {

// Engine render returns encoded bytes: engine_call includes draw + encode.
// response runs through the synchronous report callback (including transport
// serialization/write) and session resume.
struct ExportTiming {
    using Clock = loia::SteadyClock;
    loia::JsonObject phases = loia::JsonObject::sorted();
    loia::String mode;
    loia::String destination;
    loia::TimePoint last = Clock::now();

    inline ExportTiming(loia::String m, loia::String p) : mode(loia::move(m)), destination(loia::move(p)) {}

    inline void add(const char *name, loia::TimePoint start) {
        const auto now = Clock::now();
        const Json *existing = phases.find_value(name);
        const f64 prev = existing ? existing->f64_or(0.0) : 0.0;
        phases.set(name, prev + static_cast<double>((now - start).as_ns()) * 1e-6);
        last = now;
    }

    inline void finish() {
        add("response", last);
        if (loia::env::has("ENGRAVE_MCP_PROFILE_EXPORT")) {
            auto line = music::dump_json(
                json_obj({{"mode", mode}, {"destination", engrave::fs::to_generic(destination)}, {"phases_ms", Json(phases)}}));
            loia::eprintln("EXPORT_TIMING {}", line);
        }
    }
};

} // namespace music::api
