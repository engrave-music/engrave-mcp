export module engrave_mcp.host_api_test_support;

import engrave;
import engrave_mcp.host;
import engrave_mcp.json;
import engrave_mcp.test_json;
import loia.containers.seq;
import loia.core;
import loia.mem;
import loia.sys;
import loia.text;

export namespace host_api_test {

extern loia::Vec<loia::String> g_args;

template <class T>
T require_fs(loia::IoResult<T> r, loia::StrView context) {
    if (!r.is_ok()) {
        music::test_fatal(loia::format("{}: {}", context, r.error().message));
    }
    return loia::move(*r);
}

inline void require_fs(loia::IoResult<void> r, loia::StrView context) {
    if (!r) {
        music::test_fatal(loia::format("{}: {}", context, r.error().message));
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

// The tool that publishes an operation object's op.
music::api::OpTool tool_of(const music::api::Json &op);
// The production decoders take the ops array that argument decoding already extracted; without a tool, the first
// operation's tool decodes them. write_phrase and set_mix bind their bars and tracks against `document`.
music::api::Result<engrave::Batch> decode_ops(const music::api::Json &ops, const music::api::ValueCatalogue &catalogue = {},
                                              loia::Optional<music::api::OpTool> tool = loia::nullopt,
                                              engrave::Document *document = nullptr);

music::api::Json pos(int measure, const char *offset = "0", int staff = 1, int voice = 1);
music::api::Json enter_at(const music::api::Json &at, int pitch);
music::api::Json edit_ops(const music::api::Json &doc, loia::Span<const music::api::Json> ops);

template <loia::usize N>
inline music::api::Json edit_ops(const music::api::Json &doc, const music::api::Json (&ops)[N]) {
    return edit_ops(doc, loia::Span<const music::api::Json>(ops, N));
}

// score_edit arguments that write one phrase of these lanes.
music::api::Json phrase_ops(const music::api::Json &doc, music::api::Json lanes);

// A default score cut down to its first `bars` bars by an ordinal remove_measures.
music::api::Json short_score(music::api::HostApi &api, int bars);

} // namespace host_api_test

// A fresh HostApi per test, created and destroyed on the test thread that owns it.
export struct HostApiTest {
    HostApiTest();

    inline music::api::HostApi &session() { return *host_; }

private:
    loia::Box<music::api::HostApi> host_;
};
