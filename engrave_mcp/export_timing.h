#pragma once

#include <cstdio>
#include <cstdlib>

#include <base/string.h>
#include <base/time.h>
#include <base/utility.h>
#include <engrave/fs.h>

#include "json.h"

namespace music::api {

// Engine render returns encoded bytes: engine_call includes draw + encode.
// response runs through the synchronous report callback (including transport
// serialization/write) and session resume.
struct ExportTiming {
    using Clock = base::SteadyClock;
    base::JsonObject phases = base::JsonObject::sorted();
    base::String mode;
    base::String destination;
    base::TimePoint last = Clock::now();

    ExportTiming(base::String m, base::String p) : mode(base::move(m)), destination(base::move(p)) {}

    void add(const char *name, base::TimePoint start) {
        const auto now = Clock::now();
        const Json *existing = phases.find_value(name);
        const f64 prev = existing ? existing->f64_or(0.0) : 0.0;
        phases.set(name, prev + static_cast<double>((now - start).as_ns()) * 1e-6);
        last = now;
    }

    void finish() {
        add("response", last);
        if (std::getenv("ENGRAVE_MCP_PROFILE_EXPORT")) {
            auto line = music::dump_json(
                json_obj({{"mode", mode}, {"destination", engrave::fs::to_generic(destination)}, {"phases_ms", Json(phases)}}));
            std::fprintf(stderr, "EXPORT_TIMING %s\n", line.c_str());
        }
    }
};

} // namespace music::api
