#include <exception>

#include <loia/io.h>

#include "registry.h"

int main() {
    if (!loia::io::set_stdout_binary()) return 1;
    try {
        music::api::validate_registry();
        auto text = music::dump_json(music::api::tools_json(), 2);
        text.push_back('\n');
        if (!loia::io::write_stdout(text)) return 1;
    } catch (const std::exception &error) {
        loia::eprintln("{}", error.what());
        return 1;
    } catch (...) {
        loia::eprintln("Unexpected error");
        return 1;
    }
}
