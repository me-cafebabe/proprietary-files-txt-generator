/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#ifndef PROPRIETARY_FILES_TXT_GENERATOR_UTIL_H_
#define PROPRIETARY_FILES_TXT_GENERATOR_UTIL_H_

#include <sys/stat.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Failures are returned as text. The program is built with -fno-exceptions.
struct Status {
    bool ok = true;
    std::string message;

    static Status Ok() { return {}; }

    static Status Fail(std::string message) {
        Status status;
        status.ok = false;
        status.message = std::move(message);
        return status;
    }
};

std::string Trim(std::string_view text);
bool StartsWith(std::string_view text, std::string_view prefix);
std::string JoinPath(std::string_view left, std::string_view right);

// Collapse //, ., and .. . A leading slash is preserved. ".." above the root
// yields an empty optional so a symlink cannot escape the tree being walked.
std::optional<std::string> NormalizePath(std::string_view path);

bool IsDirectory(const struct stat& st);
bool IsRegular(const struct stat& st);
bool IsSymlink(const struct stat& st);

// lstat. Missing path is not an error; *present is false.
Status LstatPath(const std::string& path, struct stat* st, bool* present);

std::optional<std::string> ReadLink(const std::string& path);
Status ReadFile(const std::string& path, std::vector<std::uint8_t>* out, std::uint64_t max_bytes,
                bool* truncated);

bool FilesEqual(const std::string& left, const std::string& right);

#endif
