/*
 * SPDX-FileCopyrightText: 2026 ZeroSpot contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <filesystem>
#include <string>

namespace spotify {

// Makes sure `path` is a private directory we can safely write into: creates
// it (mode 0700) if missing, then checks it is a real directory (not a
// symlink), owned by us, and makes it 0700. Matters for the /tmp fallbacks,
// where another local user could have created the folder first and planted
// symlinks in it. Returns false if the folder can't be trusted.
inline bool ensure_private_dir(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    const std::filesystem::path p(path);
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) return false;
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) return false;
    if (!S_ISDIR(st.st_mode) || st.st_uid != ::geteuid()) return false;
    if ((st.st_mode & 0777) != 0700 && ::chmod(path.c_str(), 0700) != 0) return false;
    return ::access(path.c_str(), W_OK) == 0;
}

} // namespace spotify
