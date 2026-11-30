#include "server_main.h"

#include <cstdio>
#include <exception>
#include <memory>
#include <stdexcept>
#include <system_error>

#include <base/optional.h>
#include <base/str_view.h>
#include <base/string.h>
#include <base/utility.h>
#include <engrave/fs.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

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
    base::StrView soundfont;
    base::StrView resources;
    EarlyExit early_exit = EarlyExit::NONE;
};

void print_help() {
    std::printf("%s\n\n"
                "Options:\n"
                "  --soundfont FILE   Load SoundFont (.sf2/.sf3); defaults to sibling soundfonts/FluidR3Mono_GM.sf3 if present\n"
                "  --resources DIR    Override runtime assets directory (default: sibling assets/)\n"
                "  -h, --help         Show this help message and exit\n"
                "  -V, --version      Show version and exit\n",
                usage_text);
}

base::Optional<CliOptions> parse_cli(int argc, char **argv) noexcept {
    CliOptions cli;
    for (int i = 1; i < argc; ++i) {
        const base::StrView arg(argv[i]);
        if (arg == "--soundfont" || arg == "--resources") {
            auto &value = arg == "--soundfont" ? cli.soundfont : cli.resources;
            if (!value.empty() || i + 1 >= argc) return base::nullopt;
            const base::StrView next(argv[++i]);
            if (next.empty() || next.starts_with('-')) return base::nullopt;
            value = next;
        } else if (arg == "--help" || arg == "-h") {
            if (cli.early_exit == EarlyExit::NONE) cli.early_exit = EarlyExit::HELP;
        } else if (arg == "--version" || arg == "-V") {
            if (cli.early_exit == EarlyExit::NONE) cli.early_exit = EarlyExit::VERSION;
        } else {
            return base::nullopt;
        }
    }
    return cli;
}

} // namespace

int run_server(int argc, char **argv) {
    const auto cli = parse_cli(argc, argv);
    if (!cli) {
        std::fprintf(stderr, "%s\n", usage_text);
        return 1;
    }
    if (cli->early_exit == EarlyExit::HELP) {
        print_help();
        return 0;
    }
    if (cli->early_exit == EarlyExit::VERSION) {
        std::printf("engrave-mcp %.*s\n", static_cast<int>(host_version.size()), host_version.data());
        return 0;
    }
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) {
        std::fprintf(stderr, "Cannot configure binary stdio\n");
        return 1;
    }
#endif
    try {
        base::String exe_dir;
        if (cli->resources.empty()) {
            const auto exe_path = current_executable_path();
            exe_dir = base::String(engrave::fs::parent_path(exe_path));
        } else if (cli->soundfont.empty()) {
            try {
                const auto exe_path = current_executable_path();
                exe_dir = base::String(engrave::fs::parent_path(exe_path));
            } catch (const std::runtime_error &) {
                // Explicit resources allow startup without sibling SoundFont discovery.
            }
        }
        engrave::EngineOptions options;
        if (cli->resources.empty()) {
            options.resources = engrave::fs::join(exe_dir, "assets");
        } else {
            auto abs = engrave::fs::absolute(cli->resources);
            if (!abs) throw std::system_error(abs.error().code, abs.error().message.c_str());
            options.resources = base::move(*abs);
        }
        if (!cli->soundfont.empty()) {
            auto abs = engrave::fs::absolute(cli->soundfont);
            if (!abs) throw std::system_error(abs.error().code, abs.error().message.c_str());
            options.soundfonts.push_back(base::move(*abs));
        } else if (!exe_dir.empty()) {
            const auto default_soundfont = engrave::fs::join(exe_dir, "soundfonts", "FluidR3Mono_GM.sf3");
            if (engrave::fs::is_regular_file(default_soundfont)) {
                options.soundfonts.push_back(default_soundfont);
            }
        }
        AsyncSession session(base::move(options));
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
            [hooks](base::StrView name) {
                if (api::find_tool(name)) return true;
                return hooks && (name == "test_owner_state" || name == "test_owner_sleep");
            },
            [&session](base::String name, Json args, std::shared_ptr<RequestExecution> execution) {
                return session.call(base::move(name), base::move(args), base::move(execution));
            },
            [&session] { session.shutdown(); });
    } catch (const std::exception &e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "Unexpected error\n");
        return 1;
    }
}

} // namespace music
