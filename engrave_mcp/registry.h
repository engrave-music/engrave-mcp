#pragma once

#include <loia/expected.h>
#include <loia/span.h>
#include <loia/str_view.h>
#include <loia/string.h>

#include "schema_defs.h"

namespace music::api {

enum class HandlerId {
    OPEN,
    CREATE,
    CLOSE,
    OUTLINE,
    QUERY,
    READ_MUSIC,
    EDIT,
    EXPORT,
    RUNTIME_INFO,
    CHECKPOINT,
    RESTORE_CHECKPOINT,
    DROP_CHECKPOINT,
    WRITE_PHRASE,
    CONFIGURE,
    COUNT
};

// Known-tool decode failures return the error envelope with MCP isError=true;
// unknown tools remain JSON-RPC invalid parameters. structuredContent is the
// authoritative envelope; the text representation remains bounded by transport.
struct ToolSpec {
    loia::StrView name;
    HandlerId handler;
    loia::String description() const;
    const Json &input_schema() const;
};

loia::Span<const ToolSpec> registry() noexcept;
const ToolSpec *find_tool(loia::StrView name) noexcept;
Json tools_json();

// The schema table (declared_tools) and the handler table are written separately;
// returns an error unless they name the same tools exactly once.
[[nodiscard]] loia::Expected<void, loia::StrView> validate_registry() noexcept;

} // namespace music::api
