/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#ifndef PROPRIETARY_FILES_TXT_GENERATOR_ROOT_H_
#define PROPRIETARY_FILES_TXT_GENERATOR_ROOT_H_

#include "util.h"

#include <string>
#include <string_view>
#include <vector>

// How the directory passed as --root corresponds to Android paths.
// Sibling directories (product out, or a pull of each partition) store
// /vendor at vendor/. A system-as-root partition image stores /system at
// system/system/. A chroot stores the mount tree, and absolute links such as
// /odm -> /vendor/odm are resolved inside the root or reported dangling.
enum class RootKind {
    kSiblingPartitions,
    kPartitionImages,
    kAndroidTree,
};

const char* RootKindName(RootKind kind);

struct Partition {
    std::string name;
    // Directory whose children are the partition's files. Empty when missing.
    std::string host_dir;
    bool dangling = false;
    std::string link_target;
};

class Root {
  public:
    static Status Open(std::string path, Root* out);

    const std::string& host() const { return host_; }
    RootKind kind() const { return kind_; }

    // Device path "vendor/lib/libfoo.so" -> host path, if every symlink stays
    // inside this root and the final path exists.
    std::optional<std::string> HostPath(std::string_view device_path) const;

    bool Exists(std::string_view device_path) const;

    Partition Locate(std::string_view partition) const;

    // Rewrite a symlink target into a device path. Empty optional when the
    // target leaves the root.
    std::optional<std::string> DevicePathForLink(std::string_view link_device_path,
                                                 std::string_view target) const;

  private:
    bool RealContent(std::string_view device_dir) const;
    std::optional<std::string> ResolvedDir(std::string_view device_dir) const;

    std::string host_;
    RootKind kind_ = RootKind::kSiblingPartitions;
};

#endif
