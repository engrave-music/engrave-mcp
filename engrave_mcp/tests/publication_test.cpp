// Linux durability ordering and error visibility; link with --wrap=fsync.
#include <errno.h>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <loia/macros/test.h>

import engrave.fs;
import engrave_mcp.publication;
import loia.containers.seq;
import loia.core;
import loia.test;
import loia.text;

#ifndef _WIN32
namespace {

int g_calls = 0;
int g_fail_at = 0;
bool g_order_error = false;
loia::String g_root;

} // namespace

extern "C" int __real_fsync(int); // NOLINT(readability-identifier-naming)

extern "C" int __wrap_fsync(int fd) { // NOLINT(readability-identifier-naming)
    struct stat info{};
    if (::fstat(fd, &info)) {
        g_order_error = true;
        errno = EINVAL;
        return -1;
    }
    ++g_calls;
    if ((g_calls == 1 && !S_ISREG(info.st_mode)) || (g_calls == 2 && !S_ISDIR(info.st_mode))) {
        g_order_error = true;
        errno = EINVAL;
        return -1;
    }
    if (g_calls == g_fail_at) {
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

TEST("Publication/FsyncOrderingAndErrorVisibility") {
    REQUIRE(!g_root.empty(), "pass scratch directory as positional argument");
    REQUIRE(engrave::fs::create_directories(g_root).is_ok());
    const auto staged = engrave::fs::join(g_root, "staged"), dest = engrave::fs::join(g_root, "destination");
    for (int failure = 0; failure < 3; ++failure) {
        REQUIRE(engrave::fs::write_file_string(staged, "new"));
        REQUIRE(engrave::fs::write_file_string(dest, "old"));
        REQUIRE(::chmod(staged.c_str(), 0644) == 0);
        REQUIRE(::chmod(dest.c_str(), 0600) == 0);
        g_calls = 0;
        g_fail_at = failure;
        g_order_error = false;
        const auto published = music::publish_output(staged, dest);
        CHECK(!g_order_error);
        if (failure == 0) {
            CHECK(published, "{}", published.error().io.message.c_str());
        } else {
            REQUIRE(!published, "expected PublicationError for failure={}", failure);
            CHECK(published.error().io.os_error == EIO);
            CHECK(published.error().visible == (failure == 2));
        }
        struct stat info{};
        REQUIRE(::stat(dest.c_str(), &info) == 0);
        CHECK((info.st_mode & 0777) == 0600);
        CHECK(g_calls == (failure == 1 ? 1 : 2));
        CHECK(engrave::fs::exists(staged) == (failure == 1));
        const auto contents = engrave::fs::read_file_string(dest);
        REQUIRE(contents);
        CHECK(*contents == (failure == 1 ? "old" : "new"));
    }
}

// The scratch directory is an optional leading positional argument; the rest are test-runner flags.
int main(int argc, char **argv) {
    int first = 1;
    if (argc > 1 && argv[1][0] != '-') g_root = argv[first++];
    loia::Vec<char *> args;
    args.push_back(argv[0]);
    for (int i = first; i < argc; ++i) args.push_back(argv[i]);
    return loia::test::run_all(static_cast<int>(args.size()), args.data());
}
#else
int main(int argc, char **argv) { return loia::test::run_all(argc, argv); }
#endif
