#pragma once

#include <loia/array.h>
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

struct ToolSpec {
    loia::StrView name;
    HandlerId handler;
    loia::String description() const;
    const Json &input_schema() const;
};

loia::Span<const ToolSpec> registry() noexcept;
const ToolSpec *find_tool(loia::StrView name) noexcept;
Json tools_json();

// Throws on duplicate/missing handlers, mismatched schema table, or Op coverage.
void validate_registry();

// Known-tool decode failures return the error envelope with MCP isError=true;
// unknown tools remain JSON-RPC invalid parameters. structuredContent is the
// authoritative envelope; the text representation remains bounded by transport.
using Handler = Json (*)(void *context, const Json &arguments);
using HandlerTable = loia::Array<Handler, static_cast<loia::usize>(HandlerId::COUNT)>;

void validate_handlers(const HandlerTable &);

} // namespace music::api
