#include "registry.h"

#include <stdexcept>

#include <base/algo.h>

#include "api_json.h"
#include "containers.h"
#include "op_defs.h"

namespace music::api {

namespace {
constexpr base::Array specs = {ToolSpec{"score_open", HandlerId::OPEN},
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
    base::Array<int, static_cast<base::usize>(HandlerId::COUNT)> counts{};
    for (auto &s : specs) ++counts[static_cast<base::usize>(s.handler)];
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

const Json &definition(base::StrView name) {
    for (const auto &tool : schemas().elements()) {
        if (tool["name"].str_or() == name) return tool;
    }
    throw std::logic_error("missing tool definition");
}
} // namespace

base::String ToolSpec::description() const { return json_string(json_at(definition(name), "description")); }

const Json &ToolSpec::input_schema() const { return json_at(definition(name), "inputSchema"); }

base::Span<const ToolSpec> registry() noexcept { return specs; }

const ToolSpec *find_tool(base::StrView name) noexcept {
    for (auto &s : specs) {
        if (s.name == name) return &s;
    }
    return nullptr;
}

Json tools_json() {
    Json tools = make_array<Json>();
    for (auto &spec : specs) json_push(tools, definition(spec.name));
    return tools;
}

void validate_handlers(const HandlerTable &handlers) {
    for (auto handler : handlers) {
        if (!handler) throw std::logic_error("unbound tool handler");
    }
}

void validate_registry() {
    auto tools = tools_json();
    if (schemas().size() != specs.size()) throw std::logic_error("tool count mismatch");
    HashSet<base::String> names;
    for (const auto &tool : schemas().elements()) {
        const auto name = json_string(tool["name"]);
        if (!names.insert(name).second || !find_tool(name)) throw std::logic_error("duplicate or unknown schema definition");
    }
    const base::JsonRef published = definition("score_edit")["inputSchema"]["properties"]["ops"]["items"]["properties"]["op"]["enum"];
    if (published.size() != operation_names.size() || op_specs().size() != operation_names.size()) {
        throw std::logic_error("edit operation count mismatch");
    }
    for (usize i = 0; i < op_specs().size(); ++i) {
        if (!published[i].is_string() || published[i].str_or() != op_specs()[i].name) {
            throw std::logic_error("edit operation wire order mismatch");
        }
    }
    const auto published_elems = published.elements();
    for (auto name : operation_names) {
        if (base::none_of(published_elems.begin(), published_elems.end(),
                          [&](const Json &entry) { return entry.is_string() && entry.str_or() == name; })) {
            throw std::logic_error("missing edit operation");
        }
    }
    names.clear();
    for (usize i = 0; i < specs.size(); ++i) {
        const auto tool_name = tools[i]["name"].try_str();
        if (!tool_name || *tool_name != specs[i].name || !names.insert(base::String(specs[i].name)).second) {
            throw std::logic_error("tool table mismatch");
        }
    }
}
} // namespace music::api
