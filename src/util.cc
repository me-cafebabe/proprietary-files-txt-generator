/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#include "util.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>

#include <cerrno>
#include <cstring>

std::string Trim(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' ||
                                   text[begin] == '\n')) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' ||
                           text[end - 1] == '\n')) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

bool StartsWith(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

std::string JoinPath(std::string_view left, std::string_view right) {
    if (left.empty()) {
        return std::string(right);
    }
    if (right.empty()) {
        return std::string(left);
    }
    if (left.back() == '/') {
        return std::string(left) + std::string(right);
    }
    return std::string(left) + "/" + std::string(right);
}

std::optional<std::string> NormalizePath(std::string_view path) {
    const bool absolute = !path.empty() && path.front() == '/';
    std::vector<std::string> parts;
    std::string token;
    auto flush = [&]() {
        if (token.empty() || token == ".") {
            token.clear();
            return true;
        }
        if (token == "..") {
            if (parts.empty()) {
                token.clear();
                // An absolute path stays at its root. A relative path would leave it.
                return absolute;
            }
            parts.pop_back();
            token.clear();
            return true;
        }
        parts.push_back(token);
        token.clear();
        return true;
    };
    for (char ch : path) {
        if (ch == '/') {
            if (!flush()) {
                return std::nullopt;
            }
        } else {
            token.push_back(ch);
        }
    }
    if (!flush()) {
        return std::nullopt;
    }
    if (parts.empty()) {
        return absolute ? std::string("/") : std::string(".");
    }
    std::string out = absolute ? "/" : "";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i != 0) {
            out.push_back('/');
        }
        out += parts[i];
    }
    return out;
}

bool IsDirectory(const struct stat& st) {
    return S_ISDIR(st.st_mode);
}

bool IsRegular(const struct stat& st) {
    return S_ISREG(st.st_mode);
}

bool IsSymlink(const struct stat& st) {
    return S_ISLNK(st.st_mode);
}

Status LstatPath(const std::string& path, struct stat* st, bool* present) {
    *present = false;
    if (lstat(path.c_str(), st) == 0) {
        *present = true;
        return Status::Ok();
    }
    if (errno == ENOENT) {
        return Status::Ok();
    }
    return Status::Fail("lstat " + path + ": " + std::strerror(errno));
}

std::optional<std::string> ReadLink(const std::string& path) {
    std::string buf(256, '\0');
    while (true) {
        ssize_t n = readlink(path.c_str(), buf.data(), buf.size());
        if (n < 0) {
            return std::nullopt;
        }
        if (static_cast<std::size_t>(n) < buf.size()) {
            buf.resize(static_cast<std::size_t>(n));
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

Status ReadFile(const std::string& path, std::vector<std::uint8_t>* out, std::uint64_t max_bytes,
                bool* truncated) {
    *truncated = false;
    out->clear();
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return Status::Fail("open " + path + ": " + std::strerror(errno));
    }
    std::uint8_t block[1 << 16];
    while (out->size() < max_bytes) {
        std::uint64_t room = max_bytes - out->size();
        std::size_t want = sizeof(block);
        if (room < want) {
            want = static_cast<std::size_t>(room);
        }
        ssize_t n = read(fd, block, want);
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            int err = errno;
            close(fd);
            return Status::Fail("read " + path + ": " + std::strerror(err));
        }
        out->insert(out->end(), block, block + n);
    }
    if (out->size() == max_bytes) {
        std::uint8_t extra;
        ssize_t n = read(fd, &extra, 1);
        if (n > 0) {
            *truncated = true;
        }
    }
    close(fd);
    return Status::Ok();
}

bool FilesEqual(const std::string& left, const std::string& right) {
    int fd_left = open(left.c_str(), O_RDONLY | O_CLOEXEC);
    int fd_right = open(right.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_left < 0 || fd_right < 0) {
        if (fd_left >= 0) {
            close(fd_left);
        }
        if (fd_right >= 0) {
            close(fd_right);
        }
        return false;
    }
    std::uint8_t a[1 << 16];
    std::uint8_t b[1 << 16];
    bool equal = true;
    while (true) {
        ssize_t na = read(fd_left, a, sizeof(a));
        ssize_t nb = read(fd_right, b, sizeof(b));
        if (na < 0 || nb < 0) {
            equal = false;
            break;
        }
        if (na != nb || (na > 0 && std::memcmp(a, b, static_cast<std::size_t>(na)) != 0)) {
            equal = false;
            break;
        }
        if (na == 0) {
            break;
        }
    }
    close(fd_left);
    close(fd_right);
    return equal;
}

std::string CanonicalPartitionPath(std::string path) {
    // Longest prefix first. system/vendor/odm must win over system/vendor.
    struct Fold {
        const char* prefix;
        const char* name;
    };
    static const Fold kFolds[] = {
            {"system/vendor/odm_dlkm", "odm_dlkm"},
            {"system/vendor/vendor_dlkm", "vendor_dlkm"},
            {"system/vendor/odm", "odm"},
            {"vendor/odm_dlkm", "odm_dlkm"},
            {"vendor/vendor_dlkm", "vendor_dlkm"},
            {"vendor/odm", "odm"},
            {"system/system_ext", "system_ext"},
            {"system/system_dlkm", "system_dlkm"},
            {"system/product", "product"},
            {"system/vendor", "vendor"},
    };
    for (const Fold& fold : kFolds) {
        std::string_view prefix = fold.prefix;
        if (path == prefix) {
            return fold.name;
        }
        if (StartsWith(path, std::string(prefix) + "/")) {
            return std::string(fold.name) + path.substr(prefix.size());
        }
    }
    return path;
}

std::vector<std::string> FoldStoredPaths(const std::string& canonical) {
    std::string partition = canonical;
    std::string rest;
    auto slash = canonical.find('/');
    if (slash != std::string::npos) {
        partition = canonical.substr(0, slash);
        rest = canonical.substr(slash);
    }
    std::vector<std::string> stored;
    struct Fold {
        const char* prefix;
        const char* name;
    };
    static const Fold kFolds[] = {
            {"system/vendor/odm_dlkm", "odm_dlkm"},
            {"system/vendor/vendor_dlkm", "vendor_dlkm"},
            {"system/vendor/odm", "odm"},
            {"vendor/odm_dlkm", "odm_dlkm"},
            {"vendor/vendor_dlkm", "vendor_dlkm"},
            {"vendor/odm", "odm"},
            {"system/system_ext", "system_ext"},
            {"system/system_dlkm", "system_dlkm"},
            {"system/product", "product"},
            {"system/vendor", "vendor"},
    };
    for (const Fold& fold : kFolds) {
        if (partition != fold.name) {
            continue;
        }
        std::string prefix = fold.prefix;
        stored.push_back(prefix + rest);
        constexpr std::string_view kSystem = "system/";
        constexpr std::string_view kVendor = "vendor/";
        if (StartsWith(prefix, kSystem)) {
            stored.push_back("system/system/" + prefix.substr(kSystem.size()) + rest);
        } else if (StartsWith(prefix, kVendor)) {
            stored.push_back("vendor/vendor/" + prefix.substr(kVendor.size()) + rest);
        }
    }
    // Prefer vendor/odm over system/vendor/odm when both exist.
    std::sort(stored.begin(), stored.end(), [](const std::string& left, const std::string& right) {
        return left.size() < right.size();
    });
    return stored;
}
