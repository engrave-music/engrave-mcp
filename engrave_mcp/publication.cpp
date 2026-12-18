module;

#include <errno.h>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

module engrave_mcp.publication;

import engrave_mcp.types;
import engrave_mcp.win32;
import loia.containers.seq;
import loia.core;
import loia.sys;
import loia.text;

namespace music {
namespace {

#ifdef _WIN32
using namespace win32;

struct Handle {
    HANDLE value;

    explicit Handle(HANDLE v) : value(v) {}

    ~Handle() { reset(); }

    void reset() {
        if (value && value != invalid_handle_value()) CloseHandle(value);
        value = nullptr;
    }

    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
};

loia::IoError make_win32_error(DWORD error, loia::StrView what) { return loia::io_error_from_os(static_cast<i32>(error), what); }

struct LocalSecurity {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    PACL dacl = nullptr;
    bool protected_dacl = false;

    ~LocalSecurity() {
        if (descriptor) LocalFree(descriptor);
    }
};

// A protected DACL that grants only the current user full control and lets
// children inherit it. Without this, a staging directory created under a
// permissive destination inherits Authenticated Users:Modify on Windows.
struct PrivateDirectorySecurity {
    loia::Vec<u8> token_buffer;
    loia::Vec<u8> acl_buffer;
    SECURITY_DESCRIPTOR descriptor{};
    SECURITY_ATTRIBUTES attributes{};

    loia::IoResult<void> init() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
            return loia::Unexpected(make_win32_error(GetLastError(), "OpenProcessToken failed"));
        }
        Handle token_guard(token);
        DWORD needed = 0;
        if (!GetTokenInformation(token, TokenUser, nullptr, 0, &needed) && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            return loia::Unexpected(make_win32_error(GetLastError(), "GetTokenInformation failed"));
        }
        token_buffer.resize(needed);
        if (!GetTokenInformation(token, TokenUser, token_buffer.data(), needed, &needed)) {
            return loia::Unexpected(make_win32_error(GetLastError(), "GetTokenInformation failed"));
        }
        token_guard.reset();
        const auto *user = reinterpret_cast<const TOKEN_USER *>(token_buffer.data());
        const auto acl_size = static_cast<DWORD>(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) + GetLengthSid(user->User.Sid));
        acl_buffer.resize(acl_size);
        auto *acl = reinterpret_cast<ACL *>(acl_buffer.data());
        if (!InitializeAcl(acl, acl_size, ACL_REVISION)) {
            return loia::Unexpected(make_win32_error(GetLastError(), "InitializeAcl failed"));
        }
        if (!AddAccessAllowedAceEx(acl, ACL_REVISION, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE, GENERIC_ALL, user->User.Sid)) {
            return loia::Unexpected(make_win32_error(GetLastError(), "AddAccessAllowedAceEx failed"));
        }
        if (!InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION)) {
            return loia::Unexpected(make_win32_error(GetLastError(), "InitializeSecurityDescriptor failed"));
        }
        if (!SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE)) {
            return loia::Unexpected(make_win32_error(GetLastError(), "SetSecurityDescriptorDacl failed"));
        }
        if (!SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) {
            return loia::Unexpected(make_win32_error(GetLastError(), "SetSecurityDescriptorControl failed"));
        }
        attributes.nLength = sizeof(attributes);
        attributes.lpSecurityDescriptor = &descriptor;
        attributes.bInheritHandle = FALSE;
        return {};
    }
};
#else
loia::IoError make_errno_error(int error, loia::StrView what) { return loia::io_error_from_os(error, what); }
#endif
} // namespace

loia::IoResult<loia::String> current_executable_path() { return loia::env::exe_path(); }

loia::IoResult<loia::String> unique_child_name(loia::StrView parent, loia::StrView prefix) {
    u8 bytes[16]{};
    if (!loia::os_random_bytes(loia::Span<u8>(bytes))) {
        return loia::Unexpected(loia::IoError{.code = loia::IoErrorCode::Other, .message = "OS random source failed"});
    }
    static constexpr char hex[] = "0123456789abcdef";
    loia::String name(prefix);
    name.reserve(prefix.size() + 32);
    for (const u8 b : bytes) {
        name.push_back(hex[b >> 4]);
        name.push_back(hex[b & 15]);
    }
    return loia::path::join(parent, name);
}

loia::IoResult<loia::String> create_private_directory(loia::StrView parent) {
#ifdef _WIN32
    PrivateDirectorySecurity security;
    if (auto ok = security.init(); !ok) return loia::Unexpected(loia::move(ok.error()));
    for (int i = 0; i != unique_name_attempts; ++i) {
        auto path = unique_child_name(parent, ".engrave-stage-");
        if (!path) return loia::Unexpected(loia::move(path.error()));
        auto wpath = loia::fs::to_native_wide(*path);
        if (!wpath) return loia::Unexpected(loia::move(wpath.error()));
        if (CreateDirectoryW(wpath->c_str(), &security.attributes)) return loia::move(*path);
        const auto error = GetLastError();
        if (error == ERROR_ALREADY_EXISTS) continue;
        return loia::Unexpected(make_win32_error(error, "Cannot create staging directory"));
    }
#else
    for (int i = 0; i != unique_name_attempts; ++i) {
        auto path = unique_child_name(parent, ".engrave-stage-");
        if (!path) return loia::Unexpected(loia::move(path.error()));
        // mkdir(0700) never grants group or other access, even under a permissive
        // umask; chmod only restores owner bits that a restrictive umask removed.
        if (::mkdir(path->c_str(), 0700) == 0) {
            if (::chmod(path->c_str(), 0700) != 0) {
                const auto error = errno;
                ::rmdir(path->c_str());
                return loia::Unexpected(make_errno_error(error, "Cannot restrict staging directory permissions"));
            }
            return loia::move(*path);
        }
        const auto error = errno;
        if (error == EEXIST) continue;
        return loia::Unexpected(make_errno_error(error, "Cannot create staging directory"));
    }
#endif
    return loia::Unexpected(loia::IoError{.code = loia::IoErrorCode::Io, .message = "Cannot allocate unique staging directory"});
}

PathResult<void> validate_output_path_syntax([[maybe_unused]] loia::StrView path) {
#ifdef _WIN32
    constexpr auto invalid_syntax = loia::Unexpected(loia::StrView("invalid Windows destination filename syntax"));
    auto wide = loia::fs::to_wide(path);
    if (!wide) return invalid_syntax;
    const loia::Span<const wchar_t> text = wide->view();
    auto separator = [](wchar_t c) { return c == L'/' || c == L'\\'; };
    auto find_sep = [&](loia::Span<const wchar_t> s, usize from) -> usize {
        for (usize i = from; i < s.size(); ++i) {
            if (separator(s[i])) return i;
        }
        return s.size();
    };
    auto eq_ascii = [](loia::Span<const wchar_t> s, loia::StrView ascii) {
        if (s.size() != ascii.size()) return false;
        for (usize i = 0; i < s.size(); ++i) {
            if (s[i] != static_cast<wchar_t>(ascii[i])) return false;
        }
        return true;
    };
    auto ieq_upper = [](loia::Span<const wchar_t> s, loia::StrView upper_ascii) {
        if (s.size() != upper_ascii.size()) return false;
        for (usize i = 0; i < s.size(); ++i) {
            const wchar_t c = (s[i] >= L'a' && s[i] <= L'z') ? static_cast<wchar_t>(s[i] - (L'a' - L'A')) : s[i];
            if (c != static_cast<wchar_t>(upper_ascii[i])) return false;
        }
        return true;
    };
    if (text.empty()) return invalid_syntax;
    const bool unc = text.size() >= 2 && separator(text[0]) && separator(text[1]);
    if (unc) {
        // Device namespaces (\\., \\?) are not file destinations.
        if (text.size() >= 4 && (text[2] == L'.' || text[2] == L'?') && separator(text[3])) return invalid_syntax;
        // A UNC destination requires a non-empty server and share.
        const auto rest = text.subspan(2);
        const usize first = find_sep(rest, 0);
        if (first == rest.size() || first + 1 >= rest.size()) return invalid_syntax;
        const usize share_end = find_sep(rest, first + 1);
        const auto share = rest.subspan(first + 1, share_end - (first + 1));
        if (eq_ascii(share, ".") || eq_ascii(share, "..")) return invalid_syntax;
    }
    usize start = 0;
    // Only the drive designator and root separators are syntax, not filenames.
    if (text.size() >= 2 && ((text[0] >= L'A' && text[0] <= L'Z') || (text[0] >= L'a' && text[0] <= L'z')) && text[1] == L':') start = 2;
    if (start < text.size() && separator(text[start])) {
        ++start;
        if (start == 1 && start < text.size() && separator(text[start])) ++start; // UNC
    }
    if (start == text.size()) return {}; // root directory
    usize component_index = 0;
    for (;;) {
        const usize end = find_sep(text, start);
        const auto component = text.subspan(start, end - start);
        if (component.empty()) return invalid_syntax;
        if (!eq_ascii(component, ".") && !eq_ascii(component, "..")) {
            if (component.back() == L'.' || component.back() == L' ') return invalid_syntax;
            for (const wchar_t c : component) {
                if (c < 32 || c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'|' || c == L'?' || c == L'*') {
                    return invalid_syntax;
                }
            }
            usize dot = 0;
            while (dot < component.size() && component[dot] != L'.') ++dot;
            const auto base = component.subspan(0, dot);
            // Windows also treats the ISO-8859-1 superscript digits as device
            // digits: COM¹/²/³ and LPT¹/²/³ are reserved exactly like COM1–9.
            auto device_digit = [](wchar_t c) { return (c >= L'1' && c <= L'9') || c == L'\u00B9' || c == L'\u00B2' || c == L'\u00B3'; };
            // The UNC server is a hostname, not a filename: a DNS name such as
            // con.example.com is valid even though a file named con is reserved.
            const bool unc_server = unc && component_index == 0;
            if (!unc_server && (ieq_upper(base, "CON") || ieq_upper(base, "PRN") || ieq_upper(base, "AUX") || ieq_upper(base, "NUL") ||
                                ieq_upper(base, "CONIN$") || ieq_upper(base, "CONOUT$") ||
                                (base.size() == 4 && (ieq_upper(base.subspan(0, 3), "COM") || ieq_upper(base.subspan(0, 3), "LPT")) &&
                                 device_digit(base[3])))) {
                return invalid_syntax;
            }
        }
        ++component_index;
        if (end == text.size()) break;
        start = end + 1;
    }
#endif
    return {};
}

OutputPathResult<loia::fs::FileStatus> output_path_status(loia::StrView path) {
    const auto st = loia::fs::status(path);
    if (!st) {
        if (st.error().code == loia::IoErrorCode::NotADirectory) {
            return loia::Unexpected(OutputPathError{.io = false, .message = "destination contains a non-directory component"});
        }
        return loia::Unexpected(OutputPathError{.io = true, .message = "Cannot inspect export destination: " + st.error().message});
    }
    return *st;
}

OutputPathResult<void> require_output_directory(loia::StrView path) {
    auto st = output_path_status(path);
    if (!st) return loia::Unexpected(loia::move(st.error()));
    if (st->exists()) {
        if (!st->is_directory()) return loia::Unexpected(OutputPathError{.io = false, .message = "destination must be a directory"});
        return {};
    }
    // Windows may report PATH_NOT_FOUND for a child of a regular file.
    // Inspect the missing chain before creation so wrong types stay inputs,
    // while access and other metadata errors still propagate as Io.
    for (auto parent = loia::path::parent(path); !parent.empty();) {
        auto ancestor = output_path_status(parent);
        if (!ancestor) return loia::Unexpected(loia::move(ancestor.error()));
        if (ancestor->exists()) {
            if (!ancestor->is_directory()) {
                return loia::Unexpected(OutputPathError{.io = false, .message = "destination contains a non-directory component"});
            }
            break;
        }
        const auto next = loia::path::parent(parent);
        if (next == parent) break;
        parent = next;
    }
    const auto created = loia::fs::create_directories(path);
    if (!created.is_ok()) {
        return loia::Unexpected(OutputPathError{
            .io = true, .message = "Cannot create export directory; created parents may remain: " + created.error().message});
    }
    return {};
}

bool same_output_path(loia::StrView a, loia::StrView b) {
    if (a == b) return true;
#ifdef _WIN32
    const auto left = loia::fs::to_wide(a);
    const auto right = loia::fs::to_wide(b);
    return left && right && CompareStringOrdinal(left->c_str(), -1, right->c_str(), -1, TRUE) == CSTR_EQUAL;
#else
    return false;
#endif
}

OutputPathResult<loia::String> normalize_output_path(loia::StrView path) {
    if (path.empty()) return loia::Unexpected(OutputPathError{.io = false, .message = "Export path is required"});
    const auto filename = loia::path::filename(path);
    if (filename.empty() || filename == "." || filename == "..") {
        return loia::Unexpected(OutputPathError{.io = false, .message = "Export path must name a file"});
    }
    auto st = output_path_status(path);
    if (!st) return loia::Unexpected(loia::move(st.error()));
    auto resolved = [&]() -> loia::IoResult<loia::String> {
        if (st->exists()) return loia::fs::canonical(path);
        auto abs = loia::fs::absolute(path);
        if (!abs) return loia::Unexpected(loia::move(abs.error()));
        return loia::fs::weakly_canonical(*abs);
    }();
    if (!resolved) {
        if (resolved.error().code == loia::IoErrorCode::InvalidUtf8) {
            return loia::Unexpected(OutputPathError{
                .io = false,
                .message = "resolves to a path that is not valid UTF-8; use a destination with a UTF-8 resolved path",
            });
        }
        return loia::Unexpected(OutputPathError{.io = true, .message = loia::move(resolved.error().message)});
    }
    return loia::move(*resolved);
}

loia::Expected<void, PublicationError> publish_output(loia::StrView staged, loia::StrView destination,
                                                      loia::Optional<FnRef<loia::IoResult<void>()>> on_visible) {
    if (test_hooks_enabled()) {
        if (loia::path::filename(staged) == "page-0002.svg") {
            const auto barrier = loia::env::get("ENGRAVE_MCP_TEST_SECOND_FLUSH_BARRIER");
            if (barrier && !barrier->empty()) {
                loia::eprintln("PUBLICATION_SECOND_FLUSH");
                while (!loia::fs::exists(*barrier)) {
                    loia::this_thread::sleep_for(loia::Duration::ms(1));
                }
            } else if (loia::env::has("ENGRAVE_MCP_TEST_SLOW_SECOND_FLUSH")) {
                loia::eprintln("PUBLICATION_SECOND_FLUSH");
                auto delay = loia::Duration::ms(7000);
                if (const auto ms = loia::env::get("ENGRAVE_MCP_TEST_SLOW_SECOND_FLUSH_MS")) {
                    if (const auto value = loia::from_chars<loia::i64>(*ms); value && *value > 0) {
                        delay = loia::Duration::ms(*value);
                    }
                }
                loia::this_thread::sleep_for(delay);
            }
        }
        if (loia::path::extension(destination) == ".wav") {
            if (const auto barrier = loia::env::get("ENGRAVE_MCP_TEST_AUDIO_PUBLISH_BARRIER"); barrier && !barrier->empty()) {
                const auto arm = *barrier + ".arm";
                if (loia::fs::exists(arm)) {
                    loia::ignore = loia::fs::remove(arm);
                    loia::eprintln("AUDIO_PUBLISH_BLOCKED");
                    while (!loia::fs::exists(*barrier)) {
                        loia::this_thread::sleep_for(loia::Duration::ms(1));
                    }
                }
            }
        }
        if (loia::env::has("ENGRAVE_MCP_TEST_FAIL_FILE_FLUSH")) {
            return loia::Unexpected(PublicationError{
                .io = loia::IoError{.code = loia::IoErrorCode::Io, .os_error = EIO, .message = "Injected staged file flush failure"},
                .visible = false,
            });
        }
    }
#ifdef _WIN32
    auto pub_err = [](DWORD err, loia::StrView what, bool visible) {
        return loia::Unexpected(PublicationError{.io = make_win32_error(err, what), .visible = visible});
    };
    auto staged_wide = loia::fs::to_native_wide(staged);
    if (!staged_wide) return loia::Unexpected(PublicationError{.io = loia::move(staged_wide.error()), .visible = false});
    // on_visible moves the Artifact that owns [destination]; keep a stable copy.
    auto destination_wide = loia::fs::to_native_wide(destination);
    if (!destination_wide) return loia::Unexpected(PublicationError{.io = loia::move(destination_wide.error()), .visible = false});
    // FlushFileBuffers makes staged contents durable before the name is visible
    // (subject to the filesystem/device honoring flushes). WRITE_THROUGH is kept,
    // but its documented copy/delete guarantee does not establish directory-entry
    // power-loss durability for this same-volume rename. No such promise is made.
    Handle file(CreateFileW(staged_wide->c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.value == invalid_handle_value()) return pub_err(GetLastError(), "Cannot open staged output for flush", false);
    if (!FlushFileBuffers(file.value)) return pub_err(GetLastError(), "Cannot flush staged output", false);
    file.reset(); // Close before rename; a failed flush never replaces destination.
    // Capture the DACL a normal destination has: the existing file's DACL, or
    // the ACL a new file inherits from the destination directory. A rename
    // preserves the staged file's private DACL, so restore this one once the
    // name is visible.
    LocalSecurity acl;
    if (GetFileAttributesW(destination_wide->c_str()) != INVALID_FILE_ATTRIBUTES) {
        const auto result = GetNamedSecurityInfoW(destination_wide->c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                                  &acl.dacl, nullptr, &acl.descriptor);
        if (result != ERROR_SUCCESS) return pub_err(result, "Cannot inspect publication ACL", false);
    } else {
        const auto missing = GetLastError();
        if (missing != ERROR_FILE_NOT_FOUND && missing != ERROR_PATH_NOT_FOUND) {
            return pub_err(missing, "Cannot inspect publication destination", false);
        }
        auto parent = loia::String(loia::path::parent(destination));
        if (parent.empty()) parent = ".";
        bool created = false;
        for (int attempt = 0; attempt != unique_name_attempts && !created; ++attempt) {
            auto probe_name = unique_child_name(parent, ".engrave-acl-");
            if (!probe_name) return loia::Unexpected(PublicationError{.io = loia::move(probe_name.error()), .visible = false});
            auto probe = loia::fs::to_native_wide(*probe_name);
            if (!probe) return loia::Unexpected(PublicationError{.io = loia::move(probe.error()), .visible = false});
            Handle handle(CreateFileW(probe->c_str(), READ_CONTROL | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
            if (handle.value == invalid_handle_value()) {
                const auto err = GetLastError();
                if (err == ERROR_FILE_EXISTS) continue;
                return pub_err(err, "Cannot create publication ACL probe", false);
            }
            const auto result = GetSecurityInfo(handle.value, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &acl.dacl,
                                                nullptr, &acl.descriptor);
            handle.reset(); // delete-on-close removes the probe
            if (result != ERROR_SUCCESS) return pub_err(result, "Cannot inspect publication ACL", false);
            created = true;
        }
        if (!created) {
            return loia::Unexpected(PublicationError{
                .io = loia::IoError{.code = loia::IoErrorCode::Io, .message = "Cannot allocate publication ACL probe"},
                .visible = false,
            });
        }
    }
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(acl.descriptor, &control, &revision)) {
        return pub_err(GetLastError(), "Cannot inspect publication DACL control", false);
    }
    acl.protected_dacl = (control & SE_DACL_PROTECTED) != 0;
    if (!MoveFileExW(staged_wide->c_str(), destination_wide->c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return pub_err(GetLastError(), "Cannot publish output", false);
    }
    if (on_visible) {
        if (auto ok = (*on_visible)(); !ok) {
            return loia::Unexpected(PublicationError{.io = loia::move(ok.error()), .visible = true});
        }
    }
    Handle published(CreateFileW(destination_wide->c_str(), WRITE_DAC | READ_CONTROL,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                                 nullptr));
    if (published.value == invalid_handle_value()) return pub_err(GetLastError(), "Cannot open published output for ACL", true);
    const SECURITY_INFORMATION dacl_info =
        DACL_SECURITY_INFORMATION | (acl.protected_dacl ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION);
    const auto result = SetSecurityInfo(published.value, SE_FILE_OBJECT, dacl_info, nullptr, nullptr, acl.dacl, nullptr);
    if (result != ERROR_SUCCESS) return pub_err(result, "Cannot apply publication ACL", true);
#else
    struct Descriptor {
        int fd;

        ~Descriptor() {
            if (fd >= 0) ::close(fd);
        }
    };

    auto pub_err = [](int err, loia::StrView message, bool visible) {
        return loia::Unexpected(PublicationError{.io = make_errno_error(err, message), .visible = visible});
    };
    loia::String parent(loia::path::parent(destination));
    if (parent.empty()) parent = ".";
    const loia::String staged_path(staged);
    Descriptor directory{::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (directory.fd < 0) return pub_err(errno, "Cannot open publication directory", false);
    Descriptor file{::open(staged_path.c_str(), O_RDONLY | O_CLOEXEC)};
    if (file.fd < 0) return pub_err(errno, "Cannot open staged output", false);
    const loia::String dest_name(loia::path::filename(destination));
    struct stat existing{};
    if (::fstatat(directory.fd, dest_name.c_str(), &existing, AT_SYMLINK_NOFOLLOW) == 0) {
        if (S_ISREG(existing.st_mode) && ::fchmod(file.fd, existing.st_mode & 0777) < 0) {
            return pub_err(errno, "Cannot preserve publication permissions", false);
        }
    } else if (errno != ENOENT) {
        return pub_err(errno, "Cannot inspect publication destination", false);
    }
    auto sync = [&](int fd, const char *message, bool visible) -> loia::Expected<void, PublicationError> {
        int result;
        do {
            result = ::fsync(fd);
        } while (result < 0 && errno == EINTR);
        if (result < 0) return pub_err(errno, message, visible);
        return {};
    };
    if (auto ok = sync(file.fd, "Cannot sync staged output", false); !ok) return loia::Unexpected(loia::move(ok.error()));
    if (auto moved = loia::fs::rename(staged, destination); !moved) {
        return loia::Unexpected(PublicationError{.io = loia::IoError{moved.error().code, moved.error().os_error,
                                                                     loia::format("Cannot publish output: {}", moved.error().message)},
                                                 .visible = false});
    }
    if (on_visible) {
        if (auto ok = (*on_visible)(); !ok) {
            return loia::Unexpected(PublicationError{.io = loia::move(ok.error()), .visible = true});
        }
    }
    if (auto ok = sync(directory.fd, "Cannot sync publication directory", true); !ok) return loia::Unexpected(loia::move(ok.error()));
#endif
    return {};
}
} // namespace music
