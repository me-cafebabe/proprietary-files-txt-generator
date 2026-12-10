/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#include "walk.h"

#include <dirent.h>
#include <stdlib.h>

#include <cerrno>
#include <cstring>

#include <set>

namespace {

bool IsToyboxProgramName(std::string_view name) {
    auto slash = name.rfind('/');
    if (slash != std::string_view::npos) {
        name.remove_prefix(slash + 1);
    }
    return name == "toybox" || StartsWith(name, "toybox_");
}

void StripTrailingSlash(std::string* path) {
    while (path->size() > 1 && path->back() == '/') {
        path->pop_back();
    }
}

// /proc/mounts encodes space, tab, newline, and backslash as octal escapes.
std::string UnescapeMountField(std::string_view field) {
    std::string out;
    for (std::size_t i = 0; i < field.size(); ++i) {
        if (field[i] == '\\' && i + 3 < field.size() && field[i + 1] >= '0' && field[i + 1] <= '7' &&
            field[i + 2] >= '0' && field[i + 2] <= '7' && field[i + 3] >= '0' && field[i + 3] <= '7') {
            int value = (field[i + 1] - '0') * 64 + (field[i + 2] - '0') * 8 + (field[i + 3] - '0');
            out.push_back(static_cast<char>(value));
            i += 3;
            continue;
        }
        out.push_back(field[i]);
    }
    return out;
}

std::vector<std::string> MountFields(std::string_view line) {
    std::vector<std::string> fields;
    std::string current;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (line[i] == ' ' || line[i] == '\t') {
            if (!current.empty()) {
                fields.push_back(UnescapeMountField(current));
                current.clear();
            }
            continue;
        }
        current.push_back(line[i]);
    }
    if (!current.empty()) {
        fields.push_back(UnescapeMountField(current));
    }
    return fields;
}

bool IsListedMount(const std::string& host, const std::set<std::string>& mounts) {
    if (mounts.count(host) != 0) {
        return true;
    }
    char* canonical = realpath(host.c_str(), nullptr);
    if (canonical == nullptr) {
        return false;
    }
    std::string path = canonical;
    free(canonical);
    StripTrailingSlash(&path);
    return mounts.count(path) != 0;
}

bool SkipHost(const std::vector<std::string>& skip, const std::string& host) {
    for (const std::string& item : skip) {
        if (item == host) {
            return true;
        }
    }
    return false;
}

Status WalkDir(const Root& root, const Partition& partition, const std::string& host_dir,
               const std::string& device_dir, const std::vector<std::string>& skip_host_dirs,
               const std::set<std::string>& mounts, std::set<std::string>* seen, WalkResult* out) {
    if (!seen->insert(device_dir).second) {
        return Status::Ok();
    }
    DIR* dir = opendir(host_dir.c_str());
    if (dir == nullptr) {
        out->notes.push_back("unreadable " + device_dir + ": " + std::strerror(errno));
        return Status::Ok();
    }
    while (dirent* ent = readdir(dir)) {
        std::string name = ent->d_name;
        if (name == "." || name == ".." || name == "lost+found") {
            continue;
        }
        std::string child_host = JoinPath(host_dir, name);
        std::string child_device = JoinPath(device_dir, name);
        if (SkipHost(skip_host_dirs, child_host)) {
            continue;
        }
        struct stat st;
        bool present = false;
        Status status = LstatPath(child_host, &st, &present);
        if (!status.ok) {
            closedir(dir);
            return status;
        }
        if (!present) {
            continue;
        }
        if (IsSymlink(st)) {
            auto target = ReadLink(child_host);
            if (target && IsToyboxProgramName(*target)) {
                continue;
            }
            // /vendor/odm -> /odm is how a dedicated odm partition is reached
            // from vendor. Folding that link path yields the name "odm" and
            // nothing else, which is not a file. Files under the partition
            // are listed when that partition is walked.
            const std::string folded = CanonicalPartitionPath(child_device);
            if (folded.find('/') != std::string::npos || folded == child_device) {
                out->files.push_back(child_device);
            }
            if (!target) {
                out->notes.push_back("unreadable symlink " + child_device);
                continue;
            }
            auto linked = root.DevicePathForLink(child_device, *target);
            if (!linked) {
                out->notes.push_back("symlink leaves the root: " + child_device + " -> " + *target);
                continue;
            }
            auto host = root.HostPath(*linked);
            if (!host) {
                out->notes.push_back("dangling symlink " + child_device + " -> " + *target);
                continue;
            }
            struct stat target_st;
            bool target_present = false;
            status = LstatPath(*host, &target_st, &target_present);
            if (!status.ok) {
                closedir(dir);
                return status;
            }
            const bool inside = *linked == partition.name ||
                                StartsWith(*linked, partition.name + "/");
            if (target_present && IsDirectory(target_st) && !IsSymlink(target_st) && inside &&
                !SkipHost(skip_host_dirs, *host)) {
                if (*host != partition.host_dir && IsListedMount(*host, mounts)) {
                    // Several vendor symlinks share one firmware mount. Name the
                    // link, or every one of them is reported as that mount.
                    out->notes.push_back("mount point " + child_device + " -> " + *linked);
                    continue;
                }
                status = WalkDir(root, partition, *host, *linked, skip_host_dirs, mounts, seen, out);
                if (!status.ok) {
                    closedir(dir);
                    return status;
                }
            }
            continue;
        }
        if (IsDirectory(st)) {
            if (child_host != partition.host_dir && IsListedMount(child_host, mounts)) {
                out->notes.push_back("mount point " + child_device);
                continue;
            }
            status = WalkDir(root, partition, child_host, child_device, skip_host_dirs, mounts, seen,
                             out);
            if (!status.ok) {
                closedir(dir);
                return status;
            }
            continue;
        }
        if (IsRegular(st)) {
            out->files.push_back(child_device);
        }
    }
    closedir(dir);
    return Status::Ok();
}

}  // namespace

Status LoadMountPoints(std::set<std::string>* out) {
    out->clear();
    std::vector<std::uint8_t> bytes;
    bool truncated = false;
    Status status = ReadFile("/proc/mounts", &bytes, 1 << 20, &truncated);
    if (!status.ok) {
        return status;
    }
    if (truncated) {
        return Status::Fail("/proc/mounts is larger than 1MiB");
    }
    std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        std::string_view line = text.substr(begin, end == std::string_view::npos ? std::string_view::npos
                                                                                  : end - begin);
        begin = end == std::string_view::npos ? text.size() : end + 1;
        if (line.empty() || line.front() == '#') {
            continue;
        }
        std::vector<std::string> fields = MountFields(line);
        if (fields.size() < 2 || fields[1].empty() || fields[1].front() != '/') {
            continue;
        }
        StripTrailingSlash(&fields[1]);
        char* canonical = realpath(fields[1].c_str(), nullptr);
        if (canonical == nullptr) {
            continue;
        }
        std::string path = canonical;
        free(canonical);
        StripTrailingSlash(&path);
        out->insert(path);
    }
    return Status::Ok();
}

std::optional<std::string> CanonicalPath(const std::string& host) {
    char* canonical = realpath(host.c_str(), nullptr);
    if (canonical == nullptr) {
        return std::nullopt;
    }
    std::string path = canonical;
    free(canonical);
    StripTrailingSlash(&path);
    return path;
}

bool OnInnerMount(const Root& root, const std::string& device_path,
                  const std::vector<std::string>& partition_hosts,
                  const std::set<std::string>& mounts) {
    std::vector<std::string> partitions;
    for (const std::string& partition_host : partition_hosts) {
        if (auto canonical = CanonicalPath(partition_host)) {
            partitions.push_back(*canonical);
        }
    }
    std::string ancestor = device_path;
    while (true) {
        auto slash = ancestor.rfind('/');
        if (slash == std::string::npos) {
            return false;
        }
        ancestor.resize(slash);
        if (ancestor.empty()) {
            return false;
        }
        auto host = CanonicalPath(JoinPath(root.host(), ancestor));
        if (!host || mounts.count(*host) == 0) {
            continue;
        }
        for (const std::string& partition_host : partitions) {
            if (*host == partition_host) {
                continue;
            }
            if (host->size() > partition_host.size() &&
                host->compare(0, partition_host.size(), partition_host) == 0 &&
                (*host)[partition_host.size()] == '/') {
                return true;
            }
        }
    }
}

bool PointsAtToybox(const Root& root, const std::string& device_path) {
    std::string host = JoinPath(root.host(), device_path);
    struct stat st;
    bool present = false;
    if (!LstatPath(host, &st, &present).ok || !present || !IsSymlink(st)) {
        return false;
    }
    auto target = ReadLink(host);
    return target && IsToyboxProgramName(*target);
}

Status WalkPartition(const Root& root, const Partition& partition,
                     const std::vector<std::string>& skip_host_dirs,
                     const std::set<std::string>& mounts, WalkResult* out) {
    if (partition.dangling) {
        out->notes.push_back("dangling partition " + partition.name +
                             (partition.link_target.empty() ? "" : " -> " + partition.link_target));
    }
    if (partition.host_dir.empty()) {
        out->notes.push_back("partition not in this root: " + partition.name);
        return Status::Ok();
    }
    std::set<std::string> seen;
    return WalkDir(root, partition, partition.host_dir, partition.name, skip_host_dirs, mounts, &seen,
                   out);
}
