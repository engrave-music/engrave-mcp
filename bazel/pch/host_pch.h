// SPDX-License-Identifier: GPL-3.0-only
// Stable third-party and standard library precompiled header for Ring 2 (engrave_mcp).
// Project headers are intentionally excluded so host header edits never invalidate the PCH.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include <ankerl/unordered_dense.h>
#include <base/base.h>
#include <glaze/json/generic.hpp>
#include <gtl/btree.hpp>
