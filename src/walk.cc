/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#include "walk.h"

#include <dirent.h>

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
               std::set<std::string>* seen, WalkResult* out) {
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
            out->files.push_back(child_device);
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
                status = WalkDir(root, partition, *host, *linked, skip_host_dirs, seen, out);
                if (!status.ok) {
                    closedir(dir);
                    return status;
                }
            }
            continue;
        }
        if (IsDirectory(st)) {
            status = WalkDir(root, partition, child_host, child_device, skip_host_dirs, seen, out);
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
                     const std::vector<std::string>& skip_host_dirs, WalkResult* out) {
    if (partition.dangling) {
        out->notes.push_back("dangling partition " + partition.name +
                             (partition.link_target.empty() ? "" : " -> " + partition.link_target));
    }
    if (partition.host_dir.empty()) {
        out->notes.push_back("partition not in this root: " + partition.name);
        return Status::Ok();
    }
    std::set<std::string> seen;
    return WalkDir(root, partition, partition.host_dir, partition.name, skip_host_dirs, &seen, out);
}
