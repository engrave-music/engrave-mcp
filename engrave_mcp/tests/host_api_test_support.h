#pragma once

#include <initializer_list>
#include <ostream>

#include <engrave/fs.h>
#include <gtest/gtest.h>
#include <loia/box.h>
#include <loia/fmt.h>
#include <loia/io.h>
#include <loia/optional.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/utility.h>
#include <loia/vec.h>

#include "api_json.h"
#include "host_api.h"
#include "tests/test_json.h"

namespace loia {
// GTest failure messages stream loia text.
inline std::ostream &operator<<(std::ostream &out, StrView text) {
    return out.write(text.data(), static_cast<std::streamsize>(text.size()));
}
} // namespace loia

namespace host_api_test {

extern loia::Vec<loia::String> g_args;

template <class T>
T require_fs(engrave::fs::Result<T> r, loia::StrView context) {
    if (!r.is_ok()) {
        const auto msg = loia::format("{}: {}", context, r.error().message);
        ADD_FAILURE() << msg;
        loia::panic(msg);
    }
    return loia::move(*r);
}

inline void require_fs(engrave::fs::Result<void> r, loia::StrView context) {
    if (!r) {
        const auto msg = loia::format("{}: {}", context, r.error().message);
        ADD_FAILURE() << msg;
        loia::panic(msg);
    }
}

struct ScratchDir {
    loia::String root;

    explicit ScratchDir(loia::StrView prefix);
    ~ScratchDir();

    ScratchDir(const ScratchDir &) = delete;
    ScratchDir &operator=(const ScratchDir &) = delete;

    loia::String child(loia::StrView name) const;
};

struct ContractPaths {
    loia::String assets;
    loia::String original_sf;
    loia::String replacement_sf;
    loia::String golden_root;
    loia::String linked_input;
    loia::String chordline_input;
};

ContractPaths contract_paths();

music::api::Json b64(loia::StrView s);
music::api::Json idref(loia::StrView id);
music::api::Json opref(int op, int item);
music::api::Json fraction(const char *num, const char *den);
music::api::Json address(loia::StrView measure, const char *num, const char *den);
music::api::Json path_text(loia::StrView p);

// Every call is echoed as a HOST_CASE line; tests/integration/test_host_api.py checks each against tools.json.
music::api::Json call(music::api::HostApi &host, loia::StrView tool, const music::api::Json &arg);
music::api::Json ok(music::api::HostApi &host, loia::StrView tool, const music::api::Json &arg);
music::api::Json error(music::api::HostApi &host, loia::StrView tool, const music::api::Json &arg, loia::StrView code);

// The production decoders take the ops array that argument decoding already extracted.
music::api::Result<engrave::Batch> decode_ops(const music::api::Json &ops, const music::api::ValueCatalogue &catalogue = {});

music::api::Json pos(int measure, const char *offset = "0", int staff = 1, int voice = 1);
music::api::Json enter_at(const music::api::Json &at, int pitch);
music::api::Json edit_ops(const music::api::Json &doc, std::initializer_list<music::api::Json> ops);

// A default score cut down to its first `bars` bars by an ordinal remove_measures.
music::api::Json short_score(music::api::HostApi &api, int bars);

} // namespace host_api_test

// A fresh HostApi per test, created and destroyed on the test thread that owns it.
struct HostApiTest : testing::Test {
    void SetUp() override;

    music::api::HostApi &session() { return **host_; }

    loia::Optional<loia::Box<music::api::HostApi>> host_;
};
