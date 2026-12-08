#include <loia/io.h>

#include "registry.h"

int main() {
    if (!loia::io::set_stdout_binary()) return 1;
    if (auto ok = music::api::validate_registry(); !ok) {
        loia::eprintln("{}", ok.error());
        return 1;
    }
    auto text = music::dump_json(music::api::tools_json(), 2);
    text.push_back('\n');
    if (!loia::io::write_stdout(text)) return 1;
}
