#!/usr/bin/env bash
# Install the pinned Linux x86-64 linter for GitHub-hosted runners.
set -euo pipefail
archive=clice-1.2.0.x86_64-unknown-linux-gnu.tar.gz
dest="$RUNNER_TEMP/clice"
mkdir -p "$dest"
cd "$dest"
curl --fail --location --retry 3 --output "$archive" "https://github.com/clice-io/clice/releases/download/v1.2.0/$archive"
echo "a85066b2161cbbb254bb2ee1caf457b595328d8f6c99981b29a1484844503c3d  $archive" | sha256sum --check
tar -xzf "$archive"
bin=$(find "$dest" -type f -name clice -executable)
test -x "$bin"
echo "CLICE_BIN=$bin" >> "$GITHUB_ENV"
