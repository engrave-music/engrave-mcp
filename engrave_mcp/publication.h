#pragma once

#include <system_error>

#include <engrave/fs.h>
#include <loia/expected.h>
#include <loia/optional.h>
#include <loia/str_view.h>
#include <loia/string.h>

#include "types.h"

namespace music {

template <class T>
using PathResult = loia::Expected<T, loia::StrView>;

// Pure platform syntax check, before metadata probes or directory creation.
PathResult<void> validate_output_path_syntax(loia::StrView path);

// Missing paths return not_found; non-directory components are invalid inputs.
// Other filesystem errors propagate as system_error (API code Io).
PathResult<engrave::fs::FileStatus> output_path_status(loia::StrView path);

// Create missing directories recursively, after the caller validates syntax and encoding.
// Creation errors are Io; any parents already created may remain.
PathResult<void> require_output_directory(loia::StrView path);

// Canonical form used for export destinations. Rejects a
// missing, "." or ".." filename. Does not create directories.
// Returns canonical(path) when the file already exists, otherwise
// weakly_canonical(absolute(path)), resolving existing prefixes.
PathResult<loia::String> normalize_output_path(loia::StrView path);

[[nodiscard]] loia::String current_executable_path();

// A directory-sync failure occurs after visibility commits. Callers must
// include that destination in published_artifacts even though durability failed.
struct PublicationError : std::system_error {
    PublicationError(int code, const char *message, bool visible)
        : std::system_error(code, std::generic_category(), message), visible(visible) {}

    bool visible;
};

// POSIX: sync staged contents, rename, then sync destination directory.
void publish_output(loia::StrView staged, loia::StrView destination, loia::Optional<FnRef<void()>> on_visible = loia::nullopt);

// Creates a fresh directory under parent with an unpredictable name (and
// owner-only permissions on POSIX).
loia::String create_private_directory(loia::StrView parent);

// parent joined with prefix and 32 random hex digits. Callers create the path
// exclusively and retry on a name collision.
loia::String unique_child_name(loia::StrView parent, loia::StrView prefix);

inline constexpr int unique_name_attempts = 16;

} // namespace music
