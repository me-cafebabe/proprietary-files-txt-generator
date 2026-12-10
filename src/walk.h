/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#ifndef PROPRIETARY_FILES_TXT_GENERATOR_WALK_H_
#define PROPRIETARY_FILES_TXT_GENERATOR_WALK_H_

#include "root.h"

#include <set>
#include <string>
#include <vector>

struct WalkResult {
    std::vector<std::string> files;
    std::vector<std::string> notes;
};

// Lists every regular file and symlink under the partition. Directory symlinks
// that stay inside the partition are descended, so names that are links still
// appear. lost+found is an ext artifact and is not a partition file.
// A symlink whose target is toybox, or toybox_*, is not listed.
// A symlink whose path is only a folded partition prefix (vendor/odm -> /odm)
// is not listed. The name alone is not a file.
// mounts are canonical paths from /proc/mounts. A mount strictly inside the
// partition is not descended.
Status WalkPartition(const Root& root, const Partition& partition,
                     const std::vector<std::string>& skip_host_dirs,
                     const std::set<std::string>& mounts, WalkResult* out);

// Canonical mount points from /proc/mounts. Failure leaves out empty; the
// walk then has nothing to skip.
Status LoadMountPoints(std::set<std::string>* out);

// True when a proper ancestor of device_path is a mount point inside one of
// partition_hosts. The partition directory itself is not an inner mount.
bool OnInnerMount(const Root& root, const std::string& device_path,
                  const std::vector<std::string>& partition_hosts,
                  const std::set<std::string>& mounts);

// True when device_path is a symlink to the toybox program. The toybox
// binary itself is not.
bool PointsAtToybox(const Root& root, const std::string& device_path);

#endif
