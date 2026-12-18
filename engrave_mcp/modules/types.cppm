export module engrave_mcp.types;

import loia.containers.hash;
import loia.core;
import loia.json_meta;
import loia.mem;
import loia.sys;
import loia.text;

export namespace music {

using namespace loia::types;

using loia::FnRef;
using loia::nontype;
using loia::NontypeT;

// loia has no numeric_limits; wire ordinals are bounded by the engine's i32 indices.
inline constexpr i32 max_i32 = 0x7fffffff;

template <class Sig>
using UniqueFn = loia::UniqueFn<Sig>;

inline constexpr loia::StrView host_version = "0.1.0";

template <class Key>
using Hash = loia::Hash<Key>;

using TransparentStringHash = loia::TransparentStrHash;
using TransparentStringEqual = loia::TransparentStrEqual;

template <class Key>
using DefaultHash = loia::DefaultHash<Key>;

template <class Key>
using DefaultKeyEqual = loia::DefaultEqual<Key>;

template <class Key, class Value, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using HashMap = loia::HashMap<Key, Value, Hash, KeyEqual>;

template <class Key, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using HashSet = loia::HashSet<Key, Hash, KeyEqual>;

template <class Key, class Value, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using SegmentedHashMap = loia::SegmentedHashMap<Key, Value, Hash, KeyEqual>;

template <class Key, class Hash = DefaultHash<Key>, class KeyEqual = DefaultKeyEqual<Key>>
using SegmentedHashSet = loia::SegmentedHashSet<Key, Hash, KeyEqual>;

// Escapes backslash, [quote] (0 escapes none), ASCII controls and the Unicode line breaks NEL, LS and PS, so the
// result never breaks a line or closes its quotes in a one-line text rendering.
inline loia::String escape_text(loia::StrView text, char quote = 0) {
    loia::String out;
    out.reserve(text.size());
    for (usize i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        const auto rest = text.substr(i);
        if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20 || c == 0x7f) {
            static constexpr char hex[] = "0123456789abcdef";
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 0x0f];
        } else if (c == '\\' || (quote && c == static_cast<unsigned char>(quote))) {
            out += '\\';
            out += static_cast<char>(c);
        } else if (rest.starts_with("\xc2\x85")) {
            out += "\\u0085";
            i += 1;
        } else if (rest.starts_with("\xe2\x80\xa8") || rest.starts_with("\xe2\x80\xa9")) {
            out += rest[2] == '\xa8' ? "\\u2028" : "\\u2029";
            i += 2;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

inline bool utf8_exceeds_length(loia::StrView text, usize limit) {
    if (text.size() <= limit) return false;
    usize count = 0;
    for (char ch : text) {
        if ((static_cast<unsigned char>(ch) & 0xC0) != 0x80) {
            if (++count > limit) return true;
        }
    }
    return false;
}

// Largest prefix of [text] that ends on a UTF-8 code-point boundary.
inline usize utf8_prefix(loia::StrView text, usize limit) {
    if (text.size() <= limit) return text.size();
    usize cut = limit;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    return cut;
}

// Abbreviate to [limit] bytes, keeping both ends and a UTF-8-safe boundary.
inline loia::String utf8_abbrev(loia::StrView text, usize limit) {
    if (text.size() <= limit) return loia::String(text.data(), text.size());
    constexpr usize ellipsis = 3;
    if (limit <= ellipsis) return loia::String(text.data(), utf8_prefix(text, limit));
    const usize head_budget = (limit - ellipsis) / 2;
    const usize head = utf8_prefix(text, head_budget);
    usize tail_start = text.size() - (limit - ellipsis - head_budget);
    while (tail_start < text.size() && (static_cast<unsigned char>(text[tail_start]) & 0xC0) == 0x80) ++tail_start;
    loia::String result;
    result.reserve(head + ellipsis + (text.size() - tail_start));
    result.append(text.data(), head);
    result.append("...");
    result.append(text.data() + tail_start, text.size() - tail_start);
    return result;
}

inline loia::Atomic<bool> g_test_hooks_enabled{false};

inline bool test_hooks_enabled() noexcept { return g_test_hooks_enabled.load(loia::MemoryOrder::Relaxed); }

inline void enable_test_hooks() noexcept { g_test_hooks_enabled.store(true, loia::MemoryOrder::Relaxed); }

// One stderr line that integration tests wait for; silent unless test hooks are enabled.
inline void test_marker(loia::StrView marker) noexcept {
    if (!test_hooks_enabled()) return;
    loia::eprintln("{}", marker);
}

// A test-only environment override; production ignores the variable.
inline loia::Optional<loia::String> test_env(loia::StrView name) { return test_hooks_enabled() ? loia::env::get(name) : loia::nullopt; }

inline bool has_test_env(loia::StrView name) noexcept { return test_hooks_enabled() && loia::env::has(name); }

// One synchronous nonblocking attempt, no threads or retained messages.
// Pipes that cannot be made nonblocking are deliberately skipped.
bool terminal_diagnostic(loia::StrView message) noexcept;

namespace api {

// Shared by the live transport, export and runtime_info contract.
inline constexpr usize transport_request_limit = 4 * 1024 * 1024;
// One JSON-RPC response line, including its newline.
inline constexpr usize transport_response_limit = 16 * 1024 * 1024;
// Host-built error messages (error text, destinations) stay within this many bytes.
inline constexpr usize diagnostic_max_bytes = 16384;

// Argument limits published in tools.json and enforced by the decoders.
inline constexpr usize document_max_chars = 128;
inline constexpr usize segment_kind_max_chars = 128;
inline constexpr usize text_max_chars = 4096;
inline constexpr usize long_text_max_chars = 65536;
// Padded base64 of engrave::max_input_bytes; host_api.cpp checks the relation.
inline constexpr usize base64_max_chars = 11184812;
inline constexpr usize batch_max_ops = 1024;
inline constexpr i32 window_max_measures = 128;
inline constexpr i32 max_voices = 4;
// engrave::max_query_results; api_json.cpp checks the relation.
inline constexpr usize query_max_results = 4096;

inline constexpr usize owner_queue_limit = 64;
inline constexpr usize max_open_documents = 16;

struct ExportLimits {
    u64 output_bytes = 1024ull * 1024 * 1024;
    u64 batch_output_bytes = 2ull * 1024 * 1024 * 1024;
    loia::Duration deadline = loia::Duration::ms(120000);
};

// PreparedAudio::run encodes straight into host staging, so the staged file
// is the only copy and may use the whole export budget.
inline constexpr u64 audio_file_budget(u64 output_budget) noexcept { return output_budget; }

// Cumulative writes include header rewrites, unlike the file extent. This is a
// write-traffic limit, not additional disk space; the file cap remains strict.
inline constexpr u64 audio_write_budget(u64 file_budget) noexcept {
    constexpr u64 rewrite_slack = 1024 * 1024;
    constexpr u64 maximum = ~u64(0);
    return file_budget > maximum - rewrite_slack ? maximum : file_budget + rewrite_slack;
}

// Every engrave::ErrorCode, in engine order, followed by the outcomes only the host reports.
enum struct HostErrorCode : u8 {
    INVALID_ARGUMENT,
    INVALID_INPUT,
    UNSUPPORTED_FORMAT,
    NOT_FOUND,
    STALE_HANDLE,
    RESOURCE_LIMIT,
    UNSUPPORTED,
    IO,
    REVISION_CONFLICT,
    EDIT_REJECTED,
    POISONED,
    CANCELLED,
    DEADLINE_EXCEEDED,
    ENGINE_FAILURE,
};

} // namespace api

} // namespace music

export namespace loia {

template <>
struct JsonEnum<music::api::HostErrorCode> {
    using C = music::api::HostErrorCode;
    static constexpr Array<Pair<StrView, C>, 14> table{{
        {"InvalidArgument", C::INVALID_ARGUMENT},
        {"InvalidInput", C::INVALID_INPUT},
        {"UnsupportedFormat", C::UNSUPPORTED_FORMAT},
        {"NotFound", C::NOT_FOUND},
        {"StaleHandle", C::STALE_HANDLE},
        {"ResourceLimit", C::RESOURCE_LIMIT},
        {"Unsupported", C::UNSUPPORTED},
        {"Io", C::IO},
        {"RevisionConflict", C::REVISION_CONFLICT},
        {"EditRejected", C::EDIT_REJECTED},
        {"Poisoned", C::POISONED},
        {"Cancelled", C::CANCELLED},
        {"DeadlineExceeded", C::DEADLINE_EXCEEDED},
        {"EngineFailure", C::ENGINE_FAILURE},
    }};
};

} // namespace loia
