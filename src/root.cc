/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#include "root.h"

#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace {

bool HasMarker(const std::string& host_dir) {
    static const char* kMarkers[] = {"bin", "etc", "lib", "lib64", "app", "framework", "firmware"};
    for (const char* marker : kMarkers) {
        std::string path = JoinPath(host_dir, marker);
        struct stat st;
        bool present = false;
        Status status = LstatPath(path, &st, &present);
        if (!status.ok || !present || IsSymlink(st)) {
            continue;
        }
        if (IsDirectory(st)) {
            return true;
        }
    }
    return false;
}

}  // namespace

const char* RootKindName(RootKind kind) {
    switch (kind) {
        case RootKind::kSiblingPartitions:
            return "sibling-partitions";
        case RootKind::kPartitionImages:
            return "partition-images";
        case RootKind::kAndroidTree:
            return "android-tree";
    }
    return "unknown";
}

Status Root::Open(std::string path, Root* out) {
    char* canonical = realpath(path.c_str(), nullptr);
    if (canonical == nullptr) {
        return Status::Fail("root " + path + ": " + std::strerror(errno));
    }
    out->host_ = canonical;
    free(canonical);

    struct stat st;
    bool present = false;
    Status status = LstatPath(out->host_, &st, &present);
    if (!status.ok) {
        return status;
    }
    if (!present || !IsDirectory(st)) {
        return Status::Fail("root is not a directory: " + out->host_);
    }

    const bool system_content = out->RealContent("system");
    const bool system_image = out->RealContent("system/system");
    const bool android_markers = out->Exists("init") || out->Exists("init.environ.rc") ||
                                 out->Exists("default.prop");
    struct stat bin_st;
    bool bin_present = false;
    status = LstatPath(JoinPath(out->host_, "bin"), &bin_st, &bin_present);
    if (!status.ok) {
        return status;
    }
    const bool bin_is_link = bin_present && IsSymlink(bin_st);

    // A chroot or a live device has the Android mount tree. Partition images
    // and product output directories do not have init at the top.
    if ((system_content || system_image || out->Exists("system")) &&
        (android_markers || bin_is_link)) {
        out->kind_ = RootKind::kAndroidTree;
    } else if (system_image && !system_content) {
        out->kind_ = RootKind::kPartitionImages;
    } else {
        out->kind_ = RootKind::kSiblingPartitions;
    }
    return Status::Ok();
}

bool Root::RealContent(std::string_view device_dir) const {
    auto host = HostPath(device_dir);
    if (!host) {
        // HostPath follows links. Real content must be a real directory at this
        // relative path, not a symlink.
        std::string direct = JoinPath(host_, device_dir);
        struct stat st;
        bool present = false;
        if (!LstatPath(direct, &st, &present).ok || !present || !IsDirectory(st) ||
            IsSymlink(st)) {
            return false;
        }
        return HasMarker(direct);
    }
    std::string direct = JoinPath(host_, device_dir);
    struct stat st;
    bool present = false;
    if (!LstatPath(direct, &st, &present).ok || !present || IsSymlink(st) || !IsDirectory(st)) {
        return false;
    }
    return HasMarker(direct);
}

std::optional<std::string> Root::ResolvedDir(std::string_view device_dir) const {
    auto host = HostPath(device_dir);
    if (!host) {
        return std::nullopt;
    }
    struct stat st;
    bool present = false;
    if (!LstatPath(*host, &st, &present).ok || !present || !IsDirectory(st)) {
        return std::nullopt;
    }
    if (!HasMarker(*host)) {
        return std::nullopt;
    }
    return host;
}

std::optional<std::string> Root::DevicePathForLink(std::string_view link_device_path,
                                                   std::string_view target) const {
    std::string joined;
    if (!target.empty() && target.front() == '/') {
        const std::string host_prefix = host_ + "/";
        if (target == host_ || StartsWith(target, host_prefix)) {
            joined = std::string(target.substr(host_.size()));
            if (joined.empty()) {
                joined = "/";
            }
        } else {
            joined = std::string(target);
        }
    } else {
        std::string base(link_device_path);
        auto slash = base.rfind('/');
        if (slash == std::string::npos) {
            base.clear();
        } else {
            base.resize(slash);
        }
        joined = base.empty() ? std::string(target) : JoinPath(base, target);
        if (joined.empty() || joined.front() != '/') {
            joined = "/" + joined;
        }
    }
    auto normalized = NormalizePath(joined);
    if (!normalized || normalized->empty() || (*normalized)[0] != '/') {
        return std::nullopt;
    }
    if (*normalized == "/") {
        return std::string();
    }
    return normalized->substr(1);
}

namespace {

std::optional<std::string> HostPathLimited(const Root& root, std::string_view device_path,
                                           int depth) {
    if (depth > 32) {
        return std::nullopt;
    }
    auto normalized = NormalizePath(std::string("/") + std::string(device_path));
    if (!normalized) {
        return std::nullopt;
    }
    std::string relative = *normalized == "/" ? std::string() : normalized->substr(1);
    if (relative.empty()) {
        return root.host();
    }

    std::string walked_device;
    std::string walked_host = root.host();
    std::size_t begin = 0;
    while (begin < relative.size()) {
        std::size_t slash = relative.find('/', begin);
        std::string part =
                relative.substr(begin, slash == std::string::npos ? std::string::npos : slash - begin);
        begin = slash == std::string::npos ? relative.size() : slash + 1;
        if (part.empty()) {
            continue;
        }
        walked_device = walked_device.empty() ? part : JoinPath(walked_device, part);
        walked_host = JoinPath(walked_host, part);
        struct stat st;
        bool present = false;
        Status status = LstatPath(walked_host, &st, &present);
        if (!status.ok || !present) {
            return std::nullopt;
        }
        if (!IsSymlink(st)) {
            continue;
        }
        auto target = ReadLink(walked_host);
        if (!target) {
            return std::nullopt;
        }
        auto linked = root.DevicePathForLink(walked_device, *target);
        if (!linked) {
            return std::nullopt;
        }
        std::string rest = begin < relative.size() ? relative.substr(begin) : std::string();
        std::string next = *linked;
        if (!rest.empty()) {
            next = next.empty() ? rest : JoinPath(next, rest);
        }
        return HostPathLimited(root, next, depth + 1);
    }
    return walked_host;
}

}  // namespace

std::optional<std::string> Root::HostPath(std::string_view device_path) const {
    if (auto direct = HostPathLimited(*this, device_path, 0)) {
        return direct;
    }
    // odm/etc/foo is vendor/odm/etc/foo or system/vendor/odm/etc/foo when that
    // partition is folded into its base. The same table as the output rewrite.
    std::string path(device_path);
    while (!path.empty() && path.front() == '/') {
        path.erase(path.begin());
    }
    std::string canonical = CanonicalPartitionPath(path);
    for (const std::string& stored : FoldStoredPaths(canonical)) {
        if (stored == path) {
            continue;
        }
        if (auto found = HostPathLimited(*this, stored, 0)) {
            return found;
        }
    }
    return std::nullopt;
}

bool Root::Exists(std::string_view device_path) const {
    return HostPath(device_path).has_value();
}

Partition Root::Locate(std::string_view partition) const {
    Partition result;
    result.name = std::string(partition);
    const std::string name(partition);
    const std::string doubled = JoinPath(name, name);
    const std::string under_system = JoinPath("system", name);
    const std::string under_system_image = JoinPath("system/system", name);

    auto consider = [&](std::string_view device_dir, bool real_only) -> bool {
        if (real_only) {
            if (!RealContent(device_dir)) {
                return false;
            }
            auto host = HostPath(device_dir);
            if (!host) {
                return false;
            }
            result.host_dir = *host;
            result.dangling = false;
            return true;
        }
        auto resolved = ResolvedDir(device_dir);
        if (!resolved) {
            std::string direct = JoinPath(host_, device_dir);
            struct stat st;
            bool present = false;
            if (LstatPath(direct, &st, &present).ok && present && IsSymlink(st)) {
                result.dangling = true;
                if (auto target = ReadLink(direct)) {
                    result.link_target = *target;
                }
            }
            return false;
        }
        result.host_dir = *resolved;
        result.dangling = false;
        return true;
    };

    if (consider(name, true) || consider(doubled, true) || consider(name, false) ||
        consider(under_system, true) || consider(under_system_image, true) ||
        consider(under_system, false)) {
        return result;
    }
    return result;
}
