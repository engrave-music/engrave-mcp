#pragma once

#include <engrave/fs.h>
#include <loia/expected.h>
#include <loia/io_error.h>
#include <loia/optional.h>
#include <loia/str_view.h>
#include <loia/string.h>

#include "types.h"

namespace music {

template <class T>
using PathResult = loia::Expected<T, loia::StrView>;

struct OutputPathError {
    bool io = false;
    loia::String message;
};

template <class T>
using OutputPathResult = loia::Expected<T, OutputPathError>;

// Pure platform syntax check, before metadata probes or directory creation.
PathResult<void> validate_output_path_syntax(loia::StrView path);

// Missing paths return NotFound; non-directory components are invalid inputs.
// Other filesystem errors are tagged io=true (API code Io).
OutputPathResult<engrave::fs::FileStatus> output_path_status(loia::StrView path);

// Create missing directories recursively, after the caller validates syntax and encoding.
// Creation errors are io=true; any parents already created may remain.
OutputPathResult<void> require_output_directory(loia::StrView path);

// Canonical form used for export destinations. Rejects a
// missing, "." or ".." filename. Does not create directories.
// Returns canonical(path) when the file already exists, otherwise
// weakly_canonical(absolute(path)), resolving existing prefixes.
OutputPathResult<loia::String> normalize_output_path(loia::StrView path);

[[nodiscard]] loia::IoResult<loia::String> current_executable_path();

// A directory-sync failure occurs after visibility commits. Callers must
// include that destination in published_artifacts even though durability failed.
struct PublicationError {
    loia::IoError io;
    bool visible = false;
};

// POSIX: sync staged contents, rename, then sync destination directory.
loia::Expected<void, PublicationError> publish_output(loia::StrView staged, loia::StrView destination,
                                                      loia::Optional<FnRef<loia::IoResult<void>()>> on_visible = loia::nullopt);

// Creates a fresh directory under parent with an unpredictable name (and
// owner-only permissions on POSIX).
loia::IoResult<loia::String> create_private_directory(loia::StrView parent);

// parent joined with prefix and 32 random hex digits. Callers create the path
// exclusively and retry on a name collision.
[[nodiscard]] loia::IoResult<loia::String> unique_child_name(loia::StrView parent, loia::StrView prefix);

inline constexpr int unique_name_attempts = 16;

} // namespace music
