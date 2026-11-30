#pragma once

#include <base/array.h>
#include <base/span.h>
#include <base/str_view.h>
#include <base/string.h>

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

struct ToolSpec {
    base::StrView name;
    HandlerId handler;
    base::String description() const;
    const Json &input_schema() const;
};

base::Span<const ToolSpec> registry() noexcept;
const ToolSpec *find_tool(base::StrView name) noexcept;
Json tools_json();

// Throws on duplicate/missing handlers, mismatched schema table, or Op coverage.
void validate_registry();

// Known-tool decode failures return the error envelope with MCP isError=true;
// unknown tools remain JSON-RPC invalid parameters. structuredContent is the
// authoritative envelope; the text representation remains bounded by transport.
using Handler = Json (*)(void *context, const Json &arguments);
using HandlerTable = base::Array<Handler, static_cast<base::usize>(HandlerId::COUNT)>;

void validate_handlers(const HandlerTable &);

} // namespace music::api
