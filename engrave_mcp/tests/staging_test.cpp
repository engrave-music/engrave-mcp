// Direct regression for the private staging and publication ACL contract.
#include <engrave/fs.h>
#include <gtest/gtest.h>
#include <loia/fmt.h>
#include <loia/io.h>
#include <loia/str_view.h>
#include <loia/string.h>
#include <loia/utility.h>
#include <loia/vec.h>

#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#else
#include <sys/stat.h>
#endif

#include "containers.h"
#include "publication.h"
#include "utf8_text.h"

namespace {

#ifdef _WIN32
engrave::fs::WideString to_wide_or_fail(loia::StrView path) {
    auto wide = engrave::fs::to_wide(path);
    if (!wide) {
        ADD_FAILURE() << wide.error().message.c_str();
        loia::panic(wide.error().message);
    }
    return loia::move(*wide);
}

music::HashSet<loia::String> dacl_sids(loia::StrView path, bool *protected_dacl = nullptr) {
    const auto wpath = to_wide_or_fail(path);
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto result =
        GetNamedSecurityInfoW(wpath.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &descriptor);
    if (result != ERROR_SUCCESS) {
        const auto msg = loia::format("GetNamedSecurityInfoW failed ({})", static_cast<loia::u32>(result));
        ADD_FAILURE() << msg.c_str();
        loia::panic(msg);
    }

    struct FreeDescriptor {
        PSECURITY_DESCRIPTOR value;

        ~FreeDescriptor() {
            if (value) LocalFree(value);
        }
    } free_descriptor{descriptor};

    if (!dacl) return {};

    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    EXPECT_NE(GetSecurityDescriptorControl(descriptor, &control, &revision), FALSE);
    if (protected_dacl) *protected_dacl = (control & SE_DACL_PROTECTED) != 0;

    ACL_SIZE_INFORMATION size{};
    EXPECT_NE(GetAclInformation(dacl, &size, sizeof(size), AclSizeInformation), FALSE);
    music::HashSet<loia::String> sids;
    for (DWORD i = 0; i < size.AceCount; ++i) {
        LPVOID ace = nullptr;
        EXPECT_NE(GetAce(dacl, i, &ace), FALSE);
        const auto *header = static_cast<const ACE_HEADER *>(ace);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
        auto *allowed = static_cast<ACCESS_ALLOWED_ACE *>(ace);
        LPWSTR raw = nullptr;
        EXPECT_NE(ConvertSidToStringSidW(reinterpret_cast<PSID>(&allowed->SidStart), &raw), FALSE);
        if (raw) {
            auto sid = engrave::fs::from_wide_z(raw);
            LocalFree(raw);
            EXPECT_TRUE(sid.has_value());
            if (sid) sids.insert(loia::move(*sid));
        }
    }
    return sids;
}

loia::String dacl_sddl(loia::StrView path) {
    const auto wpath = to_wide_or_fail(path);
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const auto result =
        GetNamedSecurityInfoW(wpath.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &descriptor);
    if (result != ERROR_SUCCESS) {
        const auto msg = loia::format("GetNamedSecurityInfoW failed ({})", static_cast<loia::u32>(result));
        ADD_FAILURE() << msg.c_str();
        loia::panic(msg);
    }

    struct FreeDescriptor {
        PSECURITY_DESCRIPTOR value;

        ~FreeDescriptor() {
            if (value) LocalFree(value);
        }
    } free_descriptor{descriptor};

    // SE_DACL_AUTO_INHERITED ("AI") only records that inherited ACEs were propagated automatically. SetSecurityInfo
    // always sets it, while a normally created file gets it only when its parent has it (the GitHub Windows runner's
    // %TEMP% does not). It grants nothing, so compare ACEs and protection without it.
    EXPECT_NE(SetSecurityDescriptorControl(descriptor, SE_DACL_AUTO_INHERITED, 0), FALSE);

    LPWSTR text = nullptr;
    EXPECT_NE(ConvertSecurityDescriptorToStringSecurityDescriptorW(descriptor, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr),
              FALSE);
    if (!text) return {};
    auto sddl = engrave::fs::from_wide_z(text);
    LocalFree(text);
    if (!sddl) {
        ADD_FAILURE() << sddl.error().message.c_str();
        loia::panic(sddl.error().message);
    }
    return loia::move(*sddl);
}

void check_private_acl(loia::StrView stage, bool require_protected = true) {
    bool protected_dacl = false;
    const auto sids = dacl_sids(stage, &protected_dacl);
    EXPECT_FALSE(sids.empty()) << "staging directory has no access ACE";
    EXPECT_TRUE(protected_dacl || !require_protected) << "staging DACL still inherits parent ACEs";
    EXPECT_FALSE(sids.contains("S-1-1-0")) << "staging grants Everyone";
    EXPECT_FALSE(sids.contains("S-1-5-11")) << "staging grants Authenticated Users";
    EXPECT_FALSE(sids.contains("S-1-5-32-545")) << "staging grants BUILTIN\\Users";
}

void grant_users_full(loia::StrView path, bool protect = false) {
    const auto wpath = to_wide_or_fail(path);
    loia::Vec<wchar_t> mutable_wpath;
    mutable_wpath.reserve(wpath.size() + 1);
    mutable_wpath.append_range(wpath.view());
    mutable_wpath.push_back(L'\0');
    PSID users = nullptr;
    ASSERT_NE(ConvertStringSidToSidW(L"S-1-5-32-545", &users), FALSE);

    struct FreeSid {
        PSID value;

        ~FreeSid() {
            if (value) LocalFree(value);
        }
    } free_sid{users};

    const auto acl_size = static_cast<DWORD>(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) + GetLengthSid(users));
    loia::Vec<loia::u8> buffer(acl_size);
    auto *acl = reinterpret_cast<ACL *>(buffer.data());
    ASSERT_NE(InitializeAcl(acl, acl_size, ACL_REVISION), FALSE);
    ASSERT_NE(AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, users), FALSE);
    const SECURITY_INFORMATION information =
        DACL_SECURITY_INFORMATION | (protect ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION);
    const auto result = SetNamedSecurityInfoW(mutable_wpath.data(), SE_FILE_OBJECT, information, nullptr, nullptr, acl, nullptr);
    ASSERT_EQ(result, ERROR_SUCCESS);
}

void check_publication_acl(loia::StrView parent) {
    const auto directory = engrave::fs::join(parent, "publication");
    ASSERT_TRUE(engrave::fs::create_directories(directory).is_ok());
    const auto reference = engrave::fs::join(directory, "reference.pdf");
    ASSERT_TRUE(engrave::fs::write_file_string(reference, "reference"));
    const auto existing = engrave::fs::join(directory, "existing.pdf");
    ASSERT_TRUE(engrave::fs::write_file_string(existing, "old"));
    grant_users_full(existing);
    ASSERT_TRUE(dacl_sids(existing).contains("S-1-5-32-545"));
    const auto ordinary_before = dacl_sddl(existing);

    const auto stage_res = music::create_private_directory(directory);
    ASSERT_TRUE(stage_res) << stage_res.error().message.c_str();
    const auto &stage = *stage_res;
    const auto staged_new = engrave::fs::join(stage, "new");
    ASSERT_TRUE(engrave::fs::write_file_string(staged_new, "new"));
    const auto new_pdf = engrave::fs::join(directory, "new.pdf");
    const auto pub_new = music::publish_output(staged_new, new_pdf);
    ASSERT_TRUE(pub_new) << pub_new.error().io.message.c_str();
    EXPECT_EQ(dacl_sddl(new_pdf), dacl_sddl(reference));

    const auto staged_replacement = engrave::fs::join(stage, "replacement");
    ASSERT_TRUE(engrave::fs::write_file_string(staged_replacement, "replacement"));
    const auto pub_replacement = music::publish_output(staged_replacement, existing);
    ASSERT_TRUE(pub_replacement) << pub_replacement.error().io.message.c_str();
    EXPECT_EQ(dacl_sddl(existing), ordinary_before);

    const auto protected_existing = engrave::fs::join(directory, "protected.pdf");
    ASSERT_TRUE(engrave::fs::write_file_string(protected_existing, "old protected"));
    grant_users_full(protected_existing, true);
    const auto protected_before = dacl_sddl(protected_existing);
    const auto staged_protected = engrave::fs::join(stage, "protected");
    ASSERT_TRUE(engrave::fs::write_file_string(staged_protected, "new protected"));
    const auto pub_protected = music::publish_output(staged_protected, protected_existing);
    ASSERT_TRUE(pub_protected) << pub_protected.error().io.message.c_str();
    EXPECT_EQ(dacl_sddl(protected_existing), protected_before);
}
#else
void check_private_acl(loia::StrView stage, bool = true) {
    const auto st = engrave::fs::status(stage);
    ASSERT_TRUE(st);
    EXPECT_EQ(st->perms & 0700u, 0700u);
    EXPECT_EQ(st->perms & 0077u, 0u);
}
#endif

TEST(Staging, Utf8PrefixNeverSplitsCodePoint) {
    loia::String text;
    text.append_repeated('a', 1023);
    text += "\xF0\x9F\x98\x80"; // U+1F600, four bytes
    const auto cut = music::utf8_prefix(text, 1024);
    EXPECT_EQ(cut, 1023u);
}

#ifdef _WIN32
TEST(Staging, WindowsPathGrammar) {
    EXPECT_TRUE(music::validate_output_path_syntax("\\\\con.example.com\\share\\out.pdf"));
    EXPECT_TRUE(music::validate_output_path_syntax("\\\\server\\share"));
    for (const char *text : {"\\\\.\\device\\out.pdf", "\\\\", "\\\\server"}) {
        const auto result = music::validate_output_path_syntax(text);
        ASSERT_FALSE(result);
        EXPECT_EQ(result.error(), "invalid Windows destination filename syntax");
    }
}
#endif

TEST(Staging, PrivateDirectoryAndPublicationAcl) {
    const auto temp = engrave::fs::temp_directory_path();
    ASSERT_TRUE(temp);
    const auto parent_res = music::unique_child_name(*temp, "engrave-staging-test-");
    ASSERT_TRUE(parent_res) << parent_res.error().message.c_str();
    const auto &parent = *parent_res;
    ASSERT_TRUE(engrave::fs::create_directories(parent).is_ok());

    struct Cleanup {
        loia::String path;

        ~Cleanup() { loia::ignore = engrave::fs::remove_all(path); }
    } cleanup{parent};

#ifndef _WIN32
    const auto previous_umask = ::umask(0);
#endif
    const auto stage_res = music::create_private_directory(parent);
#ifndef _WIN32
    ::umask(previous_umask);
#endif
    ASSERT_TRUE(stage_res) << stage_res.error().message.c_str();
    const auto &stage = *stage_res;
    check_private_acl(stage);
    const auto probe = engrave::fs::join(stage, "probe");
    ASSERT_TRUE(engrave::fs::write_file_string(probe, "probe"));
    ASSERT_TRUE(engrave::fs::exists(probe));
#ifdef _WIN32
    check_private_acl(probe, false);
    check_publication_acl(parent);
#endif
}

} // namespace

int main(int argc, char **argv) {
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
