#include "registry.h"

#include <stdexcept>

#include <loia/array.h>

#include "containers.h"

namespace music::api {

namespace {
constexpr loia::Array specs = {ToolSpec{"score_open", HandlerId::OPEN},
                               ToolSpec{"score_create", HandlerId::CREATE},
                               ToolSpec{"score_close", HandlerId::CLOSE},
                               ToolSpec{"score_outline", HandlerId::OUTLINE},
                               ToolSpec{"score_query", HandlerId::QUERY},
                               ToolSpec{"score_read_music", HandlerId::READ_MUSIC},
                               ToolSpec{"score_edit", HandlerId::EDIT},
                               ToolSpec{"score_export", HandlerId::EXPORT},
                               ToolSpec{"runtime_info", HandlerId::RUNTIME_INFO},
                               ToolSpec{"checkpoint", HandlerId::CHECKPOINT},
                               ToolSpec{"restore_checkpoint", HandlerId::RESTORE_CHECKPOINT},
                               ToolSpec{"drop_checkpoint", HandlerId::DROP_CHECKPOINT},
                               ToolSpec{"score_write_phrase", HandlerId::WRITE_PHRASE},
                               ToolSpec{"runtime_configure", HandlerId::CONFIGURE}};

consteval bool complete() {
    loia::Array<int, static_cast<loia::usize>(HandlerId::COUNT)> counts{};
    for (auto &s : specs) ++counts[static_cast<loia::usize>(s.handler)];
    for (auto count : counts) {
        if (count != 1) return false;
    }
    return true;
}

static_assert(complete());

const Json &schemas() {
    static const Json tools = declared_tools();
    return tools;
}

const Json &definition(loia::StrView name) {
    for (const auto &tool : schemas().elements()) {
        if (tool["name"].str_or() == name) return tool;
    }
    throw std::logic_error("missing tool definition");
}
} // namespace

loia::String ToolSpec::description() const { return json_string(json_at(definition(name), "description")); }

const Json &ToolSpec::input_schema() const { return json_at(definition(name), "inputSchema"); }

loia::Span<const ToolSpec> registry() noexcept { return specs; }

const ToolSpec *find_tool(loia::StrView name) noexcept {
    for (auto &s : specs) {
        if (s.name == name) return &s;
    }
    return nullptr;
}

Json tools_json() {
    Json tools = make_array();
    for (auto &spec : specs) json_push(tools, definition(spec.name));
    return tools;
}

void validate_registry() {
    if (schemas().size() != specs.size()) throw std::logic_error("tool count mismatch");
    HashSet<loia::String> names;
    for (const auto &tool : schemas().elements()) {
        const auto name = json_string(tool["name"]);
        if (!names.insert(name).second || !find_tool(name)) throw std::logic_error("duplicate or unknown schema definition");
    }
}
} // namespace music::api
