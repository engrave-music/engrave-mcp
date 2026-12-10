module engrave_mcp.registry;

import engrave_mcp.json;
import engrave_mcp.types;
import loia.containers.hash;
import loia.core;
import loia.sys;
import loia.text;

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
    loia::panic("missing tool definition");
}
} // namespace

loia::String ToolSpec::description() const {
    const auto *desc = definition(name)["description"].try_string();
    if (!desc) loia::panic("missing tool description");
    return *desc;
}

const Json &ToolSpec::input_schema() const {
    const Json *schema = definition(name).find("inputSchema");
    if (!schema) loia::panic("missing tool inputSchema");
    return *schema;
}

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

loia::Expected<void, loia::StrView> validate_registry() noexcept {
    if (schemas().size() != specs.size()) return loia::Unexpected(loia::StrView("tool count mismatch"));
    HashSet<loia::String> names;
    for (const auto &tool : schemas().elements()) {
        const auto name = tool["name"].try_str();
        if (!name) return loia::Unexpected(loia::StrView("schema definition missing string name"));
        if (!names.insert(loia::String(*name)).second || !find_tool(*name)) {
            return loia::Unexpected(loia::StrView("duplicate or unknown schema definition"));
        }
    }
    return {};
}
} // namespace music::api
