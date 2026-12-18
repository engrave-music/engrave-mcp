export module engrave_mcp.win32;

#if defined(_WIN32)
// Private Win64 ABI for transport and publication. Keep the SDK's LLP64
// types, including opaque descriptor pointers and pointer-only OVERLAPPED.
export namespace music::win32 {
// Preserve SDK spellings for import symbols and side-by-side ABI checks.
// NOLINTBEGIN(readability-identifier-naming)
using BOOL = int;
using BYTE = unsigned char;
using WORD = unsigned short;
using DWORD = unsigned long;
using HANDLE = void *;
using LPVOID = void *;
using LPWSTR = wchar_t *;
using PSID = void *;
using PSECURITY_DESCRIPTOR = void *;
using SECURITY_INFORMATION = DWORD;
using SECURITY_DESCRIPTOR_CONTROL = WORD;

static_assert(sizeof(HANDLE) == 8 && sizeof(wchar_t) == 2 && sizeof(BOOL) == 4 && sizeof(DWORD) == 4);

struct OVERLAPPED;

struct SECURITY_ATTRIBUTES {
    DWORD nLength;
    LPVOID lpSecurityDescriptor;
    BOOL bInheritHandle;
};

struct SID_AND_ATTRIBUTES {
    PSID Sid;
    DWORD Attributes;
};

struct TOKEN_USER {
    SID_AND_ATTRIBUTES User;
};

struct ACL {
    BYTE AclRevision;
    BYTE Sbz1;
    WORD AclSize;
    WORD AceCount;
    WORD Sbz2;
};

using PACL = ACL *;

struct ACE_HEADER {
    BYTE AceType;
    BYTE AceFlags;
    WORD AceSize;
};

struct ACCESS_ALLOWED_ACE {
    ACE_HEADER Header;
    DWORD Mask;
    DWORD SidStart;
};

struct ACL_SIZE_INFORMATION {
    DWORD AceCount;
    DWORD AclBytesInUse;
    DWORD AclBytesFree;
};

struct SECURITY_DESCRIPTOR {
    BYTE Revision;
    BYTE Sbz1;
    SECURITY_DESCRIPTOR_CONTROL Control;
    PSID Owner;
    PSID Group;
    PACL Sacl;
    PACL Dacl;
};

static_assert(sizeof(SECURITY_ATTRIBUTES) == 24 && alignof(SECURITY_ATTRIBUTES) == 8);
static_assert(sizeof(SID_AND_ATTRIBUTES) == 16 && alignof(SID_AND_ATTRIBUTES) == 8);
static_assert(sizeof(TOKEN_USER) == 16 && alignof(TOKEN_USER) == 8);
static_assert(sizeof(ACL) == 8 && alignof(ACL) == 2);
static_assert(sizeof(ACE_HEADER) == 4 && alignof(ACE_HEADER) == 2);
static_assert(sizeof(ACCESS_ALLOWED_ACE) == 12 && alignof(ACCESS_ALLOWED_ACE) == 4);
static_assert(__builtin_offsetof(ACCESS_ALLOWED_ACE, SidStart) == 8);
static_assert(sizeof(ACL_SIZE_INFORMATION) == 12 && alignof(ACL_SIZE_INFORMATION) == 4);
static_assert(sizeof(SECURITY_DESCRIPTOR) == 40 && alignof(SECURITY_DESCRIPTOR) == 8);
static_assert(__builtin_offsetof(SECURITY_DESCRIPTOR, Dacl) == 32);

enum TOKEN_INFORMATION_CLASS : unsigned { TokenUser = 1 };

enum ACL_INFORMATION_CLASS : unsigned { AclSizeInformation = 2 };

enum SE_OBJECT_TYPE : unsigned { SE_FILE_OBJECT = 1 };

constexpr BOOL FALSE = 0;
constexpr BOOL TRUE = 1;
constexpr DWORD ERROR_SUCCESS = 0;
constexpr DWORD ERROR_FILE_NOT_FOUND = 2;
constexpr DWORD ERROR_PATH_NOT_FOUND = 3;
constexpr DWORD ERROR_HANDLE_EOF = 38;
constexpr DWORD ERROR_FILE_EXISTS = 80;
constexpr DWORD ERROR_BROKEN_PIPE = 109;
constexpr DWORD ERROR_INSUFFICIENT_BUFFER = 122;
constexpr DWORD ERROR_ALREADY_EXISTS = 183;
constexpr DWORD ERROR_PIPE_NOT_CONNECTED = 233;

inline HANDLE invalid_handle_value() noexcept { return reinterpret_cast<HANDLE>(-1); }

constexpr DWORD STD_INPUT_HANDLE = static_cast<DWORD>(-10);
constexpr DWORD STD_OUTPUT_HANDLE = static_cast<DWORD>(-11);
constexpr DWORD STD_ERROR_HANDLE = static_cast<DWORD>(-12);
constexpr DWORD FILE_TYPE_PIPE = 3;
constexpr DWORD PIPE_NOWAIT = 1;
constexpr DWORD DUPLICATE_SAME_ACCESS = 2;
constexpr DWORD WAIT_TIMEOUT = 258;
constexpr DWORD CTRL_C_EVENT = 0;
constexpr DWORD CTRL_BREAK_EVENT = 1;
constexpr DWORD CTRL_CLOSE_EVENT = 2;

constexpr DWORD GENERIC_WRITE = 0x40000000;
constexpr DWORD GENERIC_ALL = 0x10000000;
constexpr DWORD DELETE = 0x00010000;
constexpr DWORD READ_CONTROL = 0x00020000;
constexpr DWORD WRITE_DAC = 0x00040000;
constexpr DWORD FILE_SHARE_READ = 1;
constexpr DWORD FILE_SHARE_WRITE = 2;
constexpr DWORD FILE_SHARE_DELETE = 4;
constexpr DWORD CREATE_NEW = 1;
constexpr DWORD OPEN_EXISTING = 3;
constexpr DWORD FILE_ATTRIBUTE_NORMAL = 0x80;
constexpr DWORD FILE_ATTRIBUTE_TEMPORARY = 0x100;
constexpr DWORD FILE_FLAG_DELETE_ON_CLOSE = 0x04000000;
constexpr DWORD INVALID_FILE_ATTRIBUTES = 0xffffffff;
constexpr DWORD MOVEFILE_REPLACE_EXISTING = 1;
constexpr DWORD MOVEFILE_WRITE_THROUGH = 8;

constexpr DWORD TOKEN_QUERY = 0x0008;
constexpr DWORD ACL_REVISION = 2;
constexpr DWORD SECURITY_DESCRIPTOR_REVISION = 1;
constexpr DWORD SDDL_REVISION_1 = 1;
constexpr BYTE ACCESS_ALLOWED_ACE_TYPE = 0;
constexpr DWORD OBJECT_INHERIT_ACE = 1;
constexpr DWORD CONTAINER_INHERIT_ACE = 2;
constexpr SECURITY_DESCRIPTOR_CONTROL SE_DACL_AUTO_INHERITED = 0x0400;
constexpr SECURITY_DESCRIPTOR_CONTROL SE_DACL_PROTECTED = 0x1000;
constexpr SECURITY_INFORMATION DACL_SECURITY_INFORMATION = 0x00000004;
constexpr SECURITY_INFORMATION UNPROTECTED_DACL_SECURITY_INFORMATION = 0x20000000;
constexpr SECURITY_INFORMATION PROTECTED_DACL_SECURITY_INFORMATION = 0x80000000;

constexpr int CSTR_EQUAL = 2;

extern "C" {
__declspec(dllimport) BOOL __stdcall SetConsoleCtrlHandler(BOOL(__stdcall *)(DWORD), BOOL);
__declspec(dllimport) int __stdcall CompareStringOrdinal(const wchar_t *, int, const wchar_t *, int, BOOL);
__declspec(dllimport) DWORD __stdcall GetLastError();
__declspec(dllimport) HANDLE __stdcall GetCurrentProcess();
__declspec(dllimport) HANDLE __stdcall GetCurrentThread();
__declspec(dllimport) HANDLE __stdcall GetStdHandle(DWORD);
__declspec(dllimport) BOOL __stdcall CloseHandle(HANDLE);
__declspec(dllimport) BOOL __stdcall DuplicateHandle(HANDLE, HANDLE, HANDLE, HANDLE *, DWORD, BOOL, DWORD);
__declspec(dllimport) HANDLE __stdcall LocalFree(HANDLE);
__declspec(dllimport) DWORD __stdcall WaitForSingleObject(HANDLE, DWORD);
__declspec(dllimport) BOOL __stdcall CancelSynchronousIo(HANDLE);
__declspec(dllimport) DWORD __stdcall GetFileType(HANDLE);
__declspec(dllimport) BOOL __stdcall SetNamedPipeHandleState(HANDLE, DWORD *, DWORD *, DWORD *);
__declspec(dllimport) BOOL __stdcall ReadFile(HANDLE, LPVOID, DWORD, DWORD *, OVERLAPPED *);
__declspec(dllimport) BOOL __stdcall WriteFile(HANDLE, const void *, DWORD, DWORD *, OVERLAPPED *);

__declspec(dllimport) BOOL __stdcall CreateDirectoryW(const wchar_t *, SECURITY_ATTRIBUTES *);
__declspec(dllimport) HANDLE __stdcall CreateFileW(const wchar_t *, DWORD, DWORD, SECURITY_ATTRIBUTES *, DWORD, DWORD, HANDLE);
__declspec(dllimport) DWORD __stdcall GetFileAttributesW(const wchar_t *);
__declspec(dllimport) BOOL __stdcall FlushFileBuffers(HANDLE);
__declspec(dllimport) BOOL __stdcall MoveFileExW(const wchar_t *, const wchar_t *, DWORD);

__declspec(dllimport) BOOL __stdcall OpenProcessToken(HANDLE, DWORD, HANDLE *);
__declspec(dllimport) BOOL __stdcall GetTokenInformation(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID, DWORD, DWORD *);
__declspec(dllimport) DWORD __stdcall GetLengthSid(PSID);
__declspec(dllimport) BOOL __stdcall InitializeAcl(PACL, DWORD, DWORD);
__declspec(dllimport) BOOL __stdcall AddAccessAllowedAce(PACL, DWORD, DWORD, PSID);
__declspec(dllimport) BOOL __stdcall AddAccessAllowedAceEx(PACL, DWORD, DWORD, DWORD, PSID);
__declspec(dllimport) BOOL __stdcall GetAce(PACL, DWORD, LPVOID *);
__declspec(dllimport) BOOL __stdcall GetAclInformation(PACL, LPVOID, DWORD, ACL_INFORMATION_CLASS);
__declspec(dllimport) BOOL __stdcall InitializeSecurityDescriptor(PSECURITY_DESCRIPTOR, DWORD);
__declspec(dllimport) BOOL __stdcall SetSecurityDescriptorDacl(PSECURITY_DESCRIPTOR, BOOL, PACL, BOOL);
__declspec(dllimport) BOOL __stdcall GetSecurityDescriptorControl(PSECURITY_DESCRIPTOR, SECURITY_DESCRIPTOR_CONTROL *, DWORD *);
__declspec(dllimport) BOOL __stdcall SetSecurityDescriptorControl(PSECURITY_DESCRIPTOR, SECURITY_DESCRIPTOR_CONTROL,
                                                                  SECURITY_DESCRIPTOR_CONTROL);
__declspec(dllimport) DWORD __stdcall GetSecurityInfo(HANDLE, SE_OBJECT_TYPE, SECURITY_INFORMATION, PSID *, PSID *, PACL *, PACL *,
                                                      PSECURITY_DESCRIPTOR *);
__declspec(dllimport) DWORD __stdcall GetNamedSecurityInfoW(const wchar_t *, SE_OBJECT_TYPE, SECURITY_INFORMATION, PSID *, PSID *, PACL *,
                                                            PACL *, PSECURITY_DESCRIPTOR *);
__declspec(dllimport) DWORD __stdcall SetSecurityInfo(HANDLE, SE_OBJECT_TYPE, SECURITY_INFORMATION, PSID, PSID, PACL, PACL);
__declspec(dllimport) DWORD __stdcall SetNamedSecurityInfoW(LPWSTR, SE_OBJECT_TYPE, SECURITY_INFORMATION, PSID, PSID, PACL, PACL);
__declspec(dllimport) BOOL __stdcall ConvertSidToStringSidW(PSID, LPWSTR *);
__declspec(dllimport) BOOL __stdcall ConvertStringSidToSidW(const wchar_t *, PSID *);
__declspec(dllimport) BOOL __stdcall ConvertSecurityDescriptorToStringSecurityDescriptorW(PSECURITY_DESCRIPTOR, DWORD, SECURITY_INFORMATION,
                                                                                          LPWSTR *, DWORD *);
}
// NOLINTEND(readability-identifier-naming)
} // namespace music::win32
#endif
