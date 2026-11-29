#include "registry.h"

#include <cstddef>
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
    for (const auto &tool : schemas().get_array()) {
        if (tool.at("name").get<std::string>() == name) return tool;
    }
    throw std::logic_error("missing tool definition");
}
} // namespace

std::string ToolSpec::description() const { return definition(name).at("description").get<std::string>(); }

const Json &ToolSpec::input_schema() const { return definition(name).at("inputSchema"); }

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
    HashSet<std::string> names;
    for (const auto &tool : schemas().get_array()) {
        const auto name = tool.at("name").get<std::string>();
        if (!names.insert(name).second || !find_tool(name)) throw std::logic_error("duplicate or unknown schema definition");
    }
    const auto &published =
        definition("score_edit").at("inputSchema").at("properties").at("ops").at("items").at("properties").at("op").at("enum");
    if (published.size() != operation_names.size() || op_specs().size() != operation_names.size()) {
        throw std::logic_error("edit operation count mismatch");
    }
    for (std::size_t i = 0; i < op_specs().size(); ++i) {
        if (published[i] != op_specs()[i].name) throw std::logic_error("edit operation wire order mismatch");
    }
    const auto &published_arr = published.get_array();
    for (auto name : operation_names) {
        if (base::none_of(published_arr.begin(), published_arr.end(), [&](const Json &entry) { return entry == name; })) {
            throw std::logic_error("missing edit operation");
        }
    }
    names.clear();
    for (std::size_t i = 0; i < specs.size(); ++i) {
        if (tools[i].at("name").get<std::string>() != specs[i].name ||
            !names.insert(std::string(specs[i].name.data(), specs[i].name.size())).second) {
            throw std::logic_error("tool table mismatch");
        }
    }
}
} // namespace music::api
