/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#ifndef PROPRIETARY_FILES_TXT_GENERATOR_ELF_H_
#define PROPRIETARY_FILES_TXT_GENERATOR_ELF_H_

#include "util.h"

#include <cstdint>
#include <string>
#include <vector>

// Little-endian ELF32 and ELF64. Big-endian is reported and not interpreted.
// machine is e_machine. Android's ABIs are arm (40), arm64 (183), x86 (3),
// x86_64 (62), and riscv64 (243).
struct ElfInfo {
    bool is_elf = false;
    int elf_class = 0;
    int machine = 0;
    std::string soname;
    // PT_INTERP, when the file has one. Absolute, as stored in the ELF.
    std::string interp;
    std::vector<std::string> needed;
    std::vector<std::string> runpaths;
    // Absolute path-shaped strings from the file. The caller decides which exist.
    std::vector<std::string> path_strings;
    std::string note;
};

Status InspectElf(const std::string& host_path, std::uint64_t string_scan_limit, ElfInfo* out);

#endif
