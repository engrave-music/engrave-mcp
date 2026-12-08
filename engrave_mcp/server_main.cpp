#include "server_main.h"

#include <exception>

#include <engrave/fs.h>
#include <loia/arc.h>
#include <loia/io.h>
#include <loia/optional.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/utility.h>

#include "async_session.h"
#include "mcp_transport.h"
#include "publication.h"
#include "registry.h"
#include "test_hooks.h"
#include "version.h"

namespace music {

namespace {

constexpr const char *usage_text = "Usage: engrave-mcp [--soundfont FILE.sf2|FILE.sf3] [--resources DIR] [-h|--help] [-V|--version]";

enum class EarlyExit { NONE, HELP, VERSION };

struct CliOptions {
    loia::StrView soundfont;
    loia::StrView resources;
    EarlyExit early_exit = EarlyExit::NONE;
};

void print_help() {
    loia::println("{}\n\n"
                  "Options:\n"
                  "  --soundfont FILE   Load SoundFont (.sf2/.sf3); defaults to sibling soundfonts/FluidR3Mono_GM.sf3 if present\n"
                  "  --resources DIR    Override runtime assets directory (default: sibling assets/)\n"
                  "  -h, --help         Show this help message and exit\n"
                  "  -V, --version      Show version and exit",
                  usage_text);
}

loia::Optional<CliOptions> parse_cli(int argc, char **argv) noexcept {
    CliOptions cli;
    for (int i = 1; i < argc; ++i) {
        const loia::StrView arg(argv[i]);
        if (arg == "--soundfont" || arg == "--resources") {
            auto &value = arg == "--soundfont" ? cli.soundfont : cli.resources;
            if (!value.empty() || i + 1 >= argc) return loia::nullopt;
            const loia::StrView next(argv[++i]);
            if (next.empty() || next.starts_with('-')) return loia::nullopt;
            value = next;
        } else if (arg == "--help" || arg == "-h") {
            if (cli.early_exit == EarlyExit::NONE) cli.early_exit = EarlyExit::HELP;
        } else if (arg == "--version" || arg == "-V") {
            if (cli.early_exit == EarlyExit::NONE) cli.early_exit = EarlyExit::VERSION;
        } else {
            return loia::nullopt;
        }
    }
    return cli;
}

} // namespace

int run_server(int argc, char **argv) {
    const auto cli = parse_cli(argc, argv);
    if (!cli) {
        loia::eprintln("{}", usage_text);
        return 1;
    }
    if (cli->early_exit == EarlyExit::HELP) {
        print_help();
        return 0;
    }
    if (cli->early_exit == EarlyExit::VERSION) {
        loia::println("engrave-mcp {}", host_version);
        return 0;
    }
    if (!loia::io::set_stdin_binary() || !loia::io::set_stdout_binary()) {
        loia::eprintln("Cannot configure binary stdio");
        return 1;
    }
    try {
        loia::String exe_dir;
        if (cli->resources.empty()) {
            const auto exe_path = current_executable_path();
            if (!exe_path) {
                loia::eprintln("{}", exe_path.error().message);
                return 1;
            }
            exe_dir = loia::String(engrave::fs::parent_path(*exe_path));
        } else if (cli->soundfont.empty()) {
            if (const auto exe_path = current_executable_path()) {
                exe_dir = loia::String(engrave::fs::parent_path(*exe_path));
            }
        }
        engrave::EngineOptions options;
        if (cli->resources.empty()) {
            options.resources = engrave::fs::join(exe_dir, "assets");
        } else {
            auto abs = engrave::fs::absolute(cli->resources);
            if (!abs) {
                loia::eprintln("{}", abs.error().message);
                return 1;
            }
            options.resources = loia::move(*abs);
        }
        if (!cli->soundfont.empty()) {
            auto abs = engrave::fs::absolute(cli->soundfont);
            if (!abs) {
                loia::eprintln("{}", abs.error().message);
                return 1;
            }
            options.soundfonts.push_back(loia::move(*abs));
        } else if (!exe_dir.empty()) {
            const auto default_soundfont = engrave::fs::join(exe_dir, "soundfonts", "FluidR3Mono_GM.sf3");
            if (engrave::fs::is_regular_file(default_soundfont)) {
                options.soundfonts.push_back(default_soundfont);
            }
        }
        AsyncSession session(loia::move(options));
        const bool hooks = test_hooks_enabled();
        return serve_stdio_async(
            [hooks] {
                auto tools = api::tools_json();
                if (hooks) {
                    json_push(tools, json_obj({{"name", "test_owner_state"},
                                               {"description", "Test-only owner-thread state"},
                                               {"inputSchema", json_obj({{"type", "object"}, {"additionalProperties", false}})}}));
                    json_push(tools,
                              json_obj({{"name", "test_owner_sleep"},
                                        {"description", "Test-only owner-thread stall"},
                                        {"inputSchema",
                                         json_obj({{"type", "object"},
                                                   {"properties",
                                                    json_obj({{"ms", json_obj({{"type", "integer"}, {"minimum", 1}, {"maximum", 60000}})},
                                                              {"barrier", json_obj({{"type", "string"}})}})},
                                                   {"additionalProperties", false}})}}));
                }
                return tools;
            },
            [hooks](loia::StrView name) {
                if (api::find_tool(name)) return true;
                return hooks && (name == "test_owner_state" || name == "test_owner_sleep");
            },
            [&session](EventLoop &loop, loia::String name, Json args, loia::Arc<RequestExecution> execution, loia::Arc<CancelSignal> cancel,
                       ToolCallCallback callback) {
                session.call(loop, loia::move(name), loia::move(args), loia::move(execution), loia::move(cancel), loia::move(callback));
            },
            [&session] { session.shutdown(); });
    } catch (const std::exception &e) {
        loia::eprintln("{}", e.what());
        return 1;
    } catch (...) {
        loia::eprintln("Unexpected error");
        return 1;
    }
}

} // namespace music
