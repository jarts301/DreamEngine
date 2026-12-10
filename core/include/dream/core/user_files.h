#pragma once

#include "dream/core/result.h"

#include <functional>
#include <string>
#include <string_view>

namespace dream::core {

// The game's writable files, for modules that keep something between runs, such as the store
// modules' `local` backends (ADR 0094). Paths are relative to the user folder, such as
// "achievements.txt", and use forward slashes. The runtime binds them to "user:/" files; tests can
// keep them in memory.
struct UserFiles {
    // The file's text. Fails with ErrorCode::NotFound when it doesn't exist.
    std::function<Result<std::string>(std::string_view path)> read;
    // Replaces the file with `text`, making it if needed.
    std::function<Result<void>(std::string_view path, std::string_view text)> write;
};

} // namespace dream::core
