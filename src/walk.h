/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#ifndef PROPRIETARY_FILES_TXT_GENERATOR_WALK_H_
#define PROPRIETARY_FILES_TXT_GENERATOR_WALK_H_

#include "root.h"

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
Status WalkPartition(const Root& root, const Partition& partition,
                     const std::vector<std::string>& skip_host_dirs, WalkResult* out);

// True when device_path is a symlink to the toybox program. The toybox
// binary itself is not.
bool PointsAtToybox(const Root& root, const std::string& device_path);

#endif
