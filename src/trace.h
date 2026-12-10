/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#ifndef PROPRIETARY_FILES_TXT_GENERATOR_TRACE_H_
#define PROPRIETARY_FILES_TXT_GENERATOR_TRACE_H_

#include "util.h"

#include <set>
#include <string>
#include <vector>

struct Request {
    std::string root;
    std::string baseline_root;
    std::string baseline_file;
    std::string module_info;
    std::string output_path;
    std::string report_path;
    std::vector<std::string> partitions;
    std::vector<std::string> mechanisms;
    std::vector<std::string> entries;
    bool entries_from_rc = false;
    bool entries_from_elf = false;
    bool only_reached = false;
    bool write_baseline = false;
    int sdk = 10000;
};

// Exit codes: 0 success, 1 runtime, 2 usage.
int Run(const Request& request, std::string* error);

#endif
