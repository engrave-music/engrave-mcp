#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <system_error>

#include <engrave/fs.h>

#include "types.h"

namespace music {

template <class T>
using PathResult = std::expected<T, std::string_view>;

// Pure platform syntax check, before metadata probes or directory creation.
PathResult<void> validate_output_path_syntax(std::string_view path);

// Missing paths return not_found; non-directory components are invalid inputs.
// Other filesystem errors propagate as system_error (API code Io).
PathResult<engrave::fs::FileStatus> output_path_status(std::string_view path);

// Create missing directories recursively, after the caller validates syntax and encoding.
// Creation errors are Io; any parents already created may remain.
PathResult<void> require_output_directory(std::string_view path);

// Canonical form used for export destinations. Rejects a
// missing, "." or ".." filename. Does not create directories.
// Returns canonical(path) when the file already exists, otherwise
// weakly_canonical(absolute(path)), resolving existing prefixes.
PathResult<std::string> normalize_output_path(std::string_view path);

[[nodiscard]] std::string current_executable_path();

// A directory-sync failure occurs after visibility commits. Callers must
// include that destination in published_artifacts even though durability failed.
struct PublicationError : std::system_error {
    PublicationError(int code, const char *message, bool visible)
        : std::system_error(code, std::generic_category(), message), visible(visible) {}

    bool visible;
};

// POSIX: sync staged contents, rename, then sync destination directory.
void publish_output(std::string_view staged, std::string_view destination, FnRef<void()> on_visible = {});

// Creates a fresh directory under parent with an unpredictable name (and
// owner-only permissions on POSIX).
std::string create_private_directory(std::string_view parent);

} // namespace music
