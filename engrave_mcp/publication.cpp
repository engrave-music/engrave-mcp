#include "publication.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <system_error>

#include <loia/charconv.h>
#include <loia/fmt.h>
#include <loia/rng.h>
#include <loia/span.h>
#include <loia/string.h>
#include <loia/thread.h>
#include <loia/time.h>
#include <loia/utility.h>
#include <loia/vec.h>

#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#include <engrave/fs_win32.h>
#pragma comment(lib, "advapi32.lib")
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "test_hooks.h"

namespace music {
namespace {

#ifdef _WIN32
struct Handle {
    HANDLE value;

    explicit Handle(HANDLE v) : value(v) {}

    ~Handle() { reset(); }

    void reset() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = nullptr;
    }

    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
};

[[noreturn]] void windows_error(const char *what) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), what);
}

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

    PrivateDirectorySecurity() {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) windows_error("OpenProcessToken failed");
        DWORD needed = 0;
        if (!GetTokenInformation(token, TokenUser, nullptr, 0, &needed) && GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            const auto error = GetLastError();
            CloseHandle(token);
            throw std::system_error(static_cast<int>(error), std::system_category(), "GetTokenInformation failed");
        }
        token_buffer.resize(needed);
        if (!GetTokenInformation(token, TokenUser, token_buffer.data(), needed, &needed)) {
            const auto error = GetLastError();
            CloseHandle(token);
            throw std::system_error(static_cast<int>(error), std::system_category(), "GetTokenInformation failed");
        }
        CloseHandle(token);
        const auto *user = reinterpret_cast<const TOKEN_USER *>(token_buffer.data());
        const auto acl_size = static_cast<DWORD>(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) + GetLengthSid(user->User.Sid));
        acl_buffer.resize(acl_size);
        auto *acl = reinterpret_cast<ACL *>(acl_buffer.data());
        if (!InitializeAcl(acl, acl_size, ACL_REVISION)) windows_error("InitializeAcl failed");
        if (!AddAccessAllowedAceEx(acl, ACL_REVISION, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE, GENERIC_ALL, user->User.Sid)) {
            windows_error("AddAccessAllowedAceEx failed");
        }
        if (!InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION)) windows_error("InitializeSecurityDescriptor failed");
        if (!SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE)) windows_error("SetSecurityDescriptorDacl failed");
        if (!SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) {
            windows_error("SetSecurityDescriptorControl failed");
        }
        attributes.nLength = sizeof(attributes);
        attributes.lpSecurityDescriptor = &descriptor;
        attributes.bInheritHandle = FALSE;
    }
};
#endif
} // namespace

loia::String current_executable_path() {
#ifdef _WIN32
    loia::Vec<wchar_t> buffer(512);
    for (;;) {
        const auto count = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (!count) windows_error("GetModuleFileNameW failed");
        if (count < buffer.size()) {
            auto utf8 = engrave::fs::from_wide(std::wstring_view(buffer.data(), count));
            if (!utf8) throw std::system_error(utf8.error().code, utf8.error().message.c_str());
            return engrave::fs::to_generic(*utf8);
        }
        if (buffer.size() >= 65536) throw std::runtime_error("Executable path too long");
        buffer.resize(buffer.size() * 2);
    }
#else
    loia::Vec<char> buffer(512);
    for (;;) {
        const auto count = ::readlink("/proc/self/exe", buffer.data(), buffer.size());
        if (count < 0) throw std::system_error(errno, std::generic_category(), "readlink failed");
        if (static_cast<usize>(count) < buffer.size()) return loia::String(buffer.data(), static_cast<usize>(count));
        if (buffer.size() >= 65536) throw std::runtime_error("Executable path too long");
        buffer.resize(buffer.size() * 2);
    }
#endif
}

loia::String unique_child_name(loia::StrView parent, loia::StrView prefix) {
    u8 bytes[16]{};
    if (!loia::os_random_bytes(loia::Span<u8>(bytes))) {
        throw std::runtime_error("OS random source failed");
    }
    static constexpr char hex[] = "0123456789abcdef";
    loia::String name(prefix);
    name.reserve(prefix.size() + 32);
    for (const u8 b : bytes) {
        name.push_back(hex[b >> 4]);
        name.push_back(hex[b & 15]);
    }
    return engrave::fs::join(parent, name);
}

loia::String create_private_directory(loia::StrView parent) {
#ifdef _WIN32
    PrivateDirectorySecurity security;
    for (int i = 0; i != unique_name_attempts; ++i) {
        auto path = unique_child_name(parent, ".engrave-stage-");
        auto wpath = engrave::fs::to_native_wide(path);
        if (!wpath) throw std::system_error(wpath.error().code, wpath.error().message.c_str());
        if (CreateDirectoryW(wpath->c_str(), &security.attributes)) return path;
        const auto error = GetLastError();
        if (error == ERROR_ALREADY_EXISTS) continue;
        throw std::system_error(static_cast<int>(error), std::system_category(), "Cannot create staging directory");
    }
#else
    for (int i = 0; i != unique_name_attempts; ++i) {
        auto path = unique_child_name(parent, ".engrave-stage-");
        // mkdir(0700) never grants group or other access, even under a permissive
        // umask; chmod only restores owner bits that a restrictive umask removed.
        if (::mkdir(path.c_str(), 0700) == 0) {
            if (::chmod(path.c_str(), 0700) != 0) {
                const auto error = errno;
                ::rmdir(path.c_str());
                throw std::system_error(error, std::generic_category(), "Cannot restrict staging directory permissions");
            }
            return path;
        }
        if (errno == EEXIST) continue;
        throw std::system_error(errno, std::generic_category(), "Cannot create staging directory");
    }
#endif
    throw std::runtime_error("Cannot allocate unique staging directory");
}

PathResult<void> validate_output_path_syntax([[maybe_unused]] loia::StrView path) {
#ifdef _WIN32
    constexpr auto invalid_syntax = loia::Unexpected(loia::StrView("invalid Windows destination filename syntax"));
    auto wide = engrave::fs::to_wide(path);
    if (!wide) return invalid_syntax;
    const auto &text = *wide;
    auto separator = [](wchar_t c) { return c == L'/' || c == L'\\'; };
    if (text.empty()) return invalid_syntax;
    const bool unc = text.size() >= 2 && separator(text[0]) && separator(text[1]);
    if (unc) {
        // Device namespaces (\\., \\?) are not file destinations.
        if (text.size() >= 4 && (text[2] == L'.' || text[2] == L'?') && separator(text[3])) return invalid_syntax;
        // A UNC destination requires a non-empty server and share.
        const auto rest = text.substr(2);
        const auto first = rest.find_first_of(L"/\\");
        if (first == std::wstring::npos || first + 1 >= rest.size()) return invalid_syntax;
        const auto share_end = rest.find_first_of(L"/\\", first + 1);
        const auto share = rest.substr(first + 1, share_end == std::wstring::npos ? share_end : share_end - first - 1);
        if (share == L"." || share == L"..") return invalid_syntax;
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
        const auto end = text.find_first_of(L"/\\", start);
        const auto component = text.substr(start, end == std::wstring::npos ? end : end - start);
        if (component.empty()) return invalid_syntax;
        if (component != L"." && component != L"..") {
            if (component.back() == L'.' || component.back() == L' ') return invalid_syntax;
            for (auto c : component) {
                if (c < 32 || std::wstring_view(L"<>:\"|?*").find(c) != std::wstring_view::npos) return invalid_syntax;
            }
            auto base = component.substr(0, component.find(L'.'));
            for (auto &c : base) {
                if (c >= L'a' && c <= L'z') c -= L'a' - L'A';
            }
            // Windows also treats the ISO-8859-1 superscript digits as device
            // digits: COM¹/²/³ and LPT¹/²/³ are reserved exactly like COM1–9.
            auto device_digit = [](wchar_t c) { return (c >= L'1' && c <= L'9') || c == L'\u00B9' || c == L'\u00B2' || c == L'\u00B3'; };
            // The UNC server is a hostname, not a filename: a DNS name such as
            // con.example.com is valid even though a file named con is reserved.
            const bool unc_server = unc && component_index == 0;
            if (!unc_server &&
                (base == L"CON" || base == L"PRN" || base == L"AUX" || base == L"NUL" ||
                 (base.size() == 4 && (base.substr(0, 3) == L"COM" || base.substr(0, 3) == L"LPT") && device_digit(base[3])))) {
                return invalid_syntax;
            }
        }
        ++component_index;
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
#endif
    return {};
}

PathResult<engrave::fs::FileStatus> output_path_status(loia::StrView path) {
    const auto st = engrave::fs::status(path);
    if (!st) {
        if (st.error().code == std::errc::not_a_directory) return loia::Unexpected("destination contains a non-directory component");
        throw std::system_error(st.error().code, ("Cannot inspect export destination: " + st.error().message).c_str());
    }
    return *st;
}

PathResult<void> require_output_directory(loia::StrView path) {
    const auto st = output_path_status(path);
    if (!st) return loia::Unexpected(st.error());
    if (st->exists()) {
        if (!st->is_directory()) return loia::Unexpected("destination must be a directory");
        return {};
    }
    // Windows may report PATH_NOT_FOUND for a child of a regular file.
    // Inspect the missing chain before creation so wrong types stay inputs,
    // while access and other metadata errors still propagate as Io.
    for (auto parent = engrave::fs::parent_path(path); !parent.empty();) {
        const auto ancestor = output_path_status(parent);
        if (!ancestor) return loia::Unexpected(ancestor.error());
        if (ancestor->exists()) {
            if (!ancestor->is_directory()) return loia::Unexpected("destination contains a non-directory component");
            break;
        }
        const auto next = engrave::fs::parent_path(parent);
        if (next == parent) break;
        parent = next;
    }
    const auto created = engrave::fs::create_directories(path);
    if (!created.is_ok()) {
        throw std::system_error(created.error().code,
                                ("Cannot create export directory; created parents may remain: " + created.error().message).c_str());
    }
    return {};
}

PathResult<loia::String> normalize_output_path(loia::StrView path) {
    if (path.empty()) return loia::Unexpected("Export path is required");
    const auto filename = engrave::fs::filename(path);
    if (filename.empty() || filename == "." || filename == "..") return loia::Unexpected("Export path must name a file");
    const auto st = output_path_status(path);
    if (!st) return loia::Unexpected(st.error());
    auto resolved = [&]() -> engrave::fs::Result<loia::String> {
        if (st->exists()) return engrave::fs::canonical(path);
        auto abs = engrave::fs::absolute(path);
        if (!abs) return loia::Unexpected(loia::move(abs.error()));
        return engrave::fs::weakly_canonical(*abs);
    }();
    if (!resolved) {
        if (resolved.error().code == std::errc::illegal_byte_sequence) {
            return loia::Unexpected("resolves to a path that is not valid UTF-8; use a destination with a UTF-8 resolved path");
        }
        throw std::system_error(resolved.error().code, resolved.error().message.c_str());
    }
    return loia::move(*resolved);
}

void publish_output(loia::StrView staged, loia::StrView destination, loia::Optional<FnRef<void()>> on_visible) {
    if (test_hooks_enabled()) {
        if (engrave::fs::filename(staged) == "page-0002.svg") {
            const char *barrier = std::getenv("ENGRAVE_MCP_TEST_SECOND_FLUSH_BARRIER");
            if (barrier && *barrier) {
                std::fprintf(stderr, "PUBLICATION_SECOND_FLUSH\n");
                std::fflush(stderr);
                while (!engrave::fs::exists(barrier)) {
                    loia::this_thread::sleep_for(loia::Duration::ms(1));
                }
            } else if (std::getenv("ENGRAVE_MCP_TEST_SLOW_SECOND_FLUSH")) {
                std::fprintf(stderr, "PUBLICATION_SECOND_FLUSH\n");
                std::fflush(stderr);
                auto delay = loia::Duration::ms(7000);
                if (const char *ms = std::getenv("ENGRAVE_MCP_TEST_SLOW_SECOND_FLUSH_MS")) {
                    if (const auto value = loia::from_chars<loia::i64>(ms); value && *value > 0) {
                        delay = loia::Duration::ms(*value);
                    }
                }
                loia::this_thread::sleep_for(delay);
            }
        }
        if (engrave::fs::extension(destination) == ".wav") {
            if (const char *barrier = std::getenv("ENGRAVE_MCP_TEST_AUDIO_PUBLISH_BARRIER"); barrier && *barrier) {
                const auto arm = loia::String(barrier) + ".arm";
                if (engrave::fs::exists(arm)) {
                    loia::ignore = engrave::fs::remove(arm);
                    std::fprintf(stderr, "AUDIO_PUBLISH_BLOCKED\n");
                    std::fflush(stderr);
                    while (!engrave::fs::exists(barrier)) {
                        loia::this_thread::sleep_for(loia::Duration::ms(1));
                    }
                }
            }
        }
        if (std::getenv("ENGRAVE_MCP_TEST_FAIL_FILE_FLUSH")) {
            throw PublicationError(EIO, "Injected staged file flush failure", false);
        }
    }
#ifdef _WIN32
    auto to_wide_or_throw = [](loia::StrView p) {
        auto w = engrave::fs::to_native_wide(p);
        if (!w) throw std::system_error(w.error().code, w.error().message.c_str());
        return loia::move(*w);
    };
    const std::wstring staged_wide = to_wide_or_throw(staged);
    // on_visible moves the Artifact that owns [destination]; keep a stable copy.
    const std::wstring destination_wide = to_wide_or_throw(destination);
    // FlushFileBuffers makes staged contents durable before the name is visible
    // (subject to the filesystem/device honoring flushes). WRITE_THROUGH is kept,
    // but its documented copy/delete guarantee does not establish directory-entry
    // power-loss durability for this same-volume rename. No such promise is made.
    Handle file(CreateFileW(staged_wide.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.value == INVALID_HANDLE_VALUE) windows_error("Cannot open staged output for flush");
    if (!FlushFileBuffers(file.value)) windows_error("Cannot flush staged output");
    file.reset(); // Close before rename; a failed flush never replaces destination.
    // Capture the DACL a normal destination has: the existing file's DACL, or
    // the ACL a new file inherits from the destination directory. A rename
    // preserves the staged file's private DACL, so restore this one once the
    // name is visible.
    LocalSecurity acl;
    if (GetFileAttributesW(destination_wide.c_str()) != INVALID_FILE_ATTRIBUTES) {
        const auto result = GetNamedSecurityInfoW(destination_wide.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                                  &acl.dacl, nullptr, &acl.descriptor);
        if (result != ERROR_SUCCESS) {
            throw std::system_error(static_cast<int>(result), std::system_category(), "Cannot inspect publication ACL");
        }
    } else {
        const auto missing = GetLastError();
        if (missing != ERROR_FILE_NOT_FOUND && missing != ERROR_PATH_NOT_FOUND) {
            throw std::system_error(static_cast<int>(missing), std::system_category(), "Cannot inspect publication destination");
        }
        auto parent = loia::String(engrave::fs::parent_path(destination));
        if (parent.empty()) parent = ".";
        bool created = false;
        for (int attempt = 0; attempt != unique_name_attempts && !created; ++attempt) {
            const auto probe = to_wide_or_throw(unique_child_name(parent, ".engrave-acl-"));
            Handle handle(CreateFileW(probe.c_str(), READ_CONTROL | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                      CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
            if (handle.value == INVALID_HANDLE_VALUE) {
                if (GetLastError() == ERROR_FILE_EXISTS) continue;
                windows_error("Cannot create publication ACL probe");
            }
            const auto result = GetSecurityInfo(handle.value, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &acl.dacl,
                                                nullptr, &acl.descriptor);
            handle.reset(); // delete-on-close removes the probe
            if (result != ERROR_SUCCESS) {
                throw std::system_error(static_cast<int>(result), std::system_category(), "Cannot inspect publication ACL");
            }
            created = true;
        }
        if (!created) throw std::runtime_error("Cannot allocate publication ACL probe");
    }
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(acl.descriptor, &control, &revision)) {
        throw std::runtime_error("Cannot inspect publication DACL control");
    }
    acl.protected_dacl = (control & SE_DACL_PROTECTED) != 0;
    if (!MoveFileExW(staged_wide.c_str(), destination_wide.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        windows_error("Cannot publish output");
    }
    if (on_visible) (*on_visible)();
    Handle published(CreateFileW(destination_wide.c_str(), WRITE_DAC | READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (published.value == INVALID_HANDLE_VALUE) windows_error("Cannot open published output for ACL");
    const SECURITY_INFORMATION dacl_info =
        DACL_SECURITY_INFORMATION | (acl.protected_dacl ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION);
    const auto result = SetSecurityInfo(published.value, SE_FILE_OBJECT, dacl_info, nullptr, nullptr, acl.dacl, nullptr);
    if (result != ERROR_SUCCESS) throw std::system_error(static_cast<int>(result), std::system_category(), "Cannot apply publication ACL");
#else
    struct Descriptor {
        int fd;

        ~Descriptor() {
            if (fd >= 0) ::close(fd);
        }
    };

    loia::String parent(engrave::fs::parent_path(destination));
    if (parent.empty()) parent = ".";
    const loia::String staged_path(staged);
    const loia::String destination_path(destination);
    Descriptor directory{::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)};
    if (directory.fd < 0) throw PublicationError(errno, "Cannot open publication directory", false);
    Descriptor file{::open(staged_path.c_str(), O_RDONLY | O_CLOEXEC)};
    if (file.fd < 0) throw PublicationError(errno, "Cannot open staged output", false);
    auto sync = [](int fd, const char *message, bool visible) {
        int result;
        do {
            result = ::fsync(fd);
        } while (result < 0 && errno == EINTR);
        if (result < 0) throw PublicationError(errno, message, visible);
    };
    sync(file.fd, "Cannot sync staged output", false);
    if (::rename(staged_path.c_str(), destination_path.c_str()) != 0) throw PublicationError(errno, "Cannot publish output", false);
    if (on_visible) (*on_visible)();
    sync(directory.fd, "Cannot sync publication directory", true);
#endif
}
} // namespace music
