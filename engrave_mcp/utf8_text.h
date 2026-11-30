#pragma once

#include <base/str_view.h>
#include <base/string.h>

#include "types.h"

namespace music {

// Escapes backslash, [quote] (0 escapes none), ASCII controls and the Unicode line breaks NEL, LS and PS, so the
// result never breaks a line or closes its quotes in a one-line text rendering.
inline base::String escape_text(base::StrView text, char quote = 0) {
    base::String out;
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

inline bool utf8_exceeds_length(base::StrView text, usize limit) {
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
inline usize utf8_prefix(base::StrView text, usize limit) {
    if (text.size() <= limit) return text.size();
    usize cut = limit;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    return cut;
}

// Abbreviate to [limit] bytes, keeping both ends and a UTF-8-safe boundary.
inline base::String utf8_abbrev(base::StrView text, usize limit) {
    if (text.size() <= limit) return base::String(text.data(), text.size());
    constexpr usize ellipsis = 3;
    if (limit <= ellipsis) return base::String(text.data(), utf8_prefix(text, limit));
    const usize head_budget = (limit - ellipsis) / 2;
    const usize head = utf8_prefix(text, head_budget);
    usize tail_start = text.size() - (limit - ellipsis - head_budget);
    while (tail_start < text.size() && (static_cast<unsigned char>(text[tail_start]) & 0xC0) == 0x80) ++tail_start;
    base::String result;
    result.reserve(head + ellipsis + (text.size() - tail_start));
    result.append(text.data(), head);
    result.append("...");
    result.append(text.data() + tail_start, text.size() - tail_start);
    return result;
}

} // namespace music
