/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#include "elf.h"

#include <cstdint>
#include <cstring>
#include <set>

namespace {

constexpr std::uint32_t kPtLoad = 1;
constexpr std::uint32_t kPtDynamic = 2;
constexpr std::uint32_t kPtInterp = 3;
constexpr std::int64_t kDtNull = 0;
constexpr std::int64_t kDtNeeded = 1;
constexpr std::int64_t kDtStrtab = 5;
constexpr std::int64_t kDtStrsz = 10;
constexpr std::int64_t kDtSoname = 14;
constexpr std::int64_t kDtRpath = 15;
constexpr std::int64_t kDtRunpath = 29;

struct Load {
    std::uint64_t vaddr;
    std::uint64_t offset;
    std::uint64_t filesz;
};

std::uint16_t Read16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t Read32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

std::uint64_t Read64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(Read32(p)) | (static_cast<std::uint64_t>(Read32(p + 4)) << 32);
}

bool InRange(std::uint64_t off, std::uint64_t len, std::uint64_t size) {
    return off <= size && len <= size - off;
}

const std::uint8_t* Vaddr(const std::vector<std::uint8_t>& bytes, const std::vector<Load>& loads,
                          std::uint64_t vaddr, std::uint64_t len) {
    for (const Load& load : loads) {
        if (vaddr < load.vaddr || vaddr - load.vaddr >= load.filesz) {
            continue;
        }
        std::uint64_t delta = vaddr - load.vaddr;
        if (len > load.filesz - delta) {
            return nullptr;
        }
        std::uint64_t off = load.offset + delta;
        if (!InRange(off, len, bytes.size())) {
            return nullptr;
        }
        return bytes.data() + off;
    }
    return nullptr;
}

std::string CStringAt(const std::vector<std::uint8_t>& bytes, std::uint64_t off) {
    if (off >= bytes.size()) {
        return {};
    }
    std::size_t end = off;
    while (end < bytes.size() && bytes[end] != 0) {
        ++end;
        if (end - off > 4096) {
            break;
        }
    }
    return std::string(reinterpret_cast<const char*>(bytes.data() + off), end - off);
}

void SplitRunpath(const std::string& text, std::vector<std::string>* out) {
    std::string token;
    for (char ch : text) {
        if (ch == ':' || ch == ';') {
            if (!token.empty()) {
                out->push_back(token);
                token.clear();
            }
            continue;
        }
        token.push_back(ch);
    }
    if (!token.empty()) {
        out->push_back(token);
    }
}

void CollectPathStrings(const std::vector<std::uint8_t>& bytes, std::uint64_t limit,
                        std::vector<std::string>* out) {
    std::set<std::string> seen;
    std::uint64_t n = bytes.size() < limit ? bytes.size() : limit;
    std::size_t i = 0;
    while (i < n) {
        if (bytes[i] != '/') {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (end < n && bytes[end] >= 0x20 && bytes[end] < 0x7f && bytes[end] != ' ') {
            ++end;
            if (end - i > 512) {
                break;
            }
        }
        if (end - i >= 4 && end < bytes.size() && bytes[end] == 0) {
            std::string path(reinterpret_cast<const char*>(bytes.data() + i), end - i);
            if (path.find("//") == std::string::npos && seen.insert(path).second) {
                out->push_back(path);
            }
        }
        i = end + 1;
    }
}

}  // namespace

Status InspectElf(const std::string& host_path, std::uint64_t string_scan_limit, ElfInfo* out) {
    std::vector<std::uint8_t> bytes;
    bool truncated = false;
    // The dynamic segment is near the front of a normal Android ELF. The string
    // scan has its own cap; reading the whole file is bounded by that cap plus
    // a small header so a firmware blob is not pulled in just to be rejected.
    std::uint64_t read_limit = string_scan_limit + (1 << 20);
    Status status = ReadFile(host_path, &bytes, read_limit, &truncated);
    if (!status.ok) {
        return status;
    }
    if (bytes.size() < 64 || bytes[0] != 0x7f || bytes[1] != 'E' || bytes[2] != 'L' ||
        bytes[3] != 'F') {
        return Status::Ok();
    }
    out->is_elf = true;
    if (bytes[5] != 1) {
        out->note = "big-endian ELF is not read";
        return Status::Ok();
    }
    out->elf_class = bytes[4];
    if (bytes.size() >= 20) {
        out->machine = Read16(bytes.data() + 18);
    }
    if (out->elf_class != 1 && out->elf_class != 2) {
        out->note = "unknown ELF class";
        return Status::Ok();
    }
    const bool elf64 = out->elf_class == 2;
    if (bytes.size() < (elf64 ? 64 : 52)) {
        out->note = "truncated ELF header";
        return Status::Ok();
    }
    std::uint64_t phoff = elf64 ? Read64(bytes.data() + 32) : Read32(bytes.data() + 28);
    std::uint16_t phentsize = elf64 ? Read16(bytes.data() + 54) : Read16(bytes.data() + 42);
    std::uint16_t phnum = elf64 ? Read16(bytes.data() + 56) : Read16(bytes.data() + 44);
    if (phnum == 0 || phentsize < (elf64 ? 56 : 32)) {
        CollectPathStrings(bytes, string_scan_limit, &out->path_strings);
        return Status::Ok();
    }
    if (!InRange(phoff, static_cast<std::uint64_t>(phentsize) * phnum, bytes.size())) {
        out->note = "program headers past the bytes read";
        CollectPathStrings(bytes, string_scan_limit, &out->path_strings);
        return Status::Ok();
    }

    std::vector<Load> loads;
    std::uint64_t dyn_off = 0;
    std::uint64_t dyn_size = 0;
    bool have_dyn = false;
    for (std::uint16_t i = 0; i < phnum; ++i) {
        const std::uint8_t* ph = bytes.data() + phoff + static_cast<std::uint64_t>(i) * phentsize;
        std::uint32_t type = Read32(ph);
        std::uint64_t offset = elf64 ? Read64(ph + 8) : Read32(ph + 4);
        std::uint64_t vaddr = elf64 ? Read64(ph + 16) : Read32(ph + 8);
        std::uint64_t filesz = elf64 ? Read64(ph + 32) : Read32(ph + 16);
        if (type == kPtLoad) {
            loads.push_back(Load{vaddr, offset, filesz});
        } else if (type == kPtDynamic) {
            dyn_off = offset;
            dyn_size = filesz;
            have_dyn = true;
        } else if (type == kPtInterp && filesz > 0 && filesz < 4096 &&
                   InRange(offset, filesz, bytes.size())) {
            out->interp = CStringAt(bytes, offset);
        }
    }
    CollectPathStrings(bytes, string_scan_limit, &out->path_strings);
    if (!have_dyn || !InRange(dyn_off, dyn_size, bytes.size())) {
        return Status::Ok();
    }
    const std::uint64_t ent = elf64 ? 16 : 8;
    std::uint64_t strtab = 0;
    std::uint64_t strsz = 0;
    bool have_str = false;
    std::vector<std::uint64_t> needed_off;
    std::uint64_t soname_off = 0;
    bool have_soname = false;
    std::vector<std::uint64_t> path_off;
    for (std::uint64_t at = dyn_off; at + ent <= dyn_off + dyn_size && at + ent <= bytes.size();
         at += ent) {
        std::int64_t tag = elf64 ? static_cast<std::int64_t>(Read64(bytes.data() + at))
                                 : static_cast<std::int32_t>(Read32(bytes.data() + at));
        std::uint64_t val = elf64 ? Read64(bytes.data() + at + 8) : Read32(bytes.data() + at + 4);
        if (tag == kDtNull) {
            break;
        }
        if (tag == kDtStrtab) {
            strtab = val;
            have_str = true;
        } else if (tag == kDtStrsz) {
            strsz = val;
        } else if (tag == kDtNeeded) {
            needed_off.push_back(val);
        } else if (tag == kDtSoname) {
            soname_off = val;
            have_soname = true;
        } else if (tag == kDtRpath || tag == kDtRunpath) {
            path_off.push_back(val);
        }
    }
    if (!have_str) {
        return Status::Ok();
    }
    const std::uint8_t* str = Vaddr(bytes, loads, strtab, strsz == 0 ? 1 : strsz);
    if (str == nullptr) {
        out->note = "dynamic string table is not in a loaded segment";
        return Status::Ok();
    }
    std::uint64_t str_file_off = static_cast<std::uint64_t>(str - bytes.data());
    auto take = [&](std::uint64_t off) -> std::string {
        if (strsz != 0 && off >= strsz) {
            return {};
        }
        return CStringAt(bytes, str_file_off + off);
    };
    if (have_soname) {
        out->soname = take(soname_off);
    }
    for (std::uint64_t off : needed_off) {
        std::string name = take(off);
        if (!name.empty()) {
            out->needed.push_back(name);
        }
    }
    for (std::uint64_t off : path_off) {
        SplitRunpath(take(off), &out->runpaths);
    }
    return Status::Ok();
}
