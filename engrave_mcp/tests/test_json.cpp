module;

#include <loia/macros/test.h>

module engrave_mcp.test_json;

import loia.core;
import loia.sys;
import loia.test;

namespace music { inline namespace host_json {

[[noreturn]] void test_fatal(loia::StrView msg) noexcept {
    CHECK(false, "{}", msg);
    loia::panic(msg);
}

}} // namespace music::host_json
