/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#include "trace.h"

#include "elf.h"
#include "rc.h"
#include "root.h"
#include "walk.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <set>

namespace {

constexpr std::uint64_t kStringScan = 32ull << 20;

struct Evidence {
    std::set<std::string> paths;
    std::map<std::string, std::set<std::string>> why;
    std::vector<std::string> notes;
};

void Add(Evidence* ev, const std::string& path, const char* mechanism) {
    if (path.empty() || path.find("${") != std::string::npos) {
        return;
    }
    ev->paths.insert(path);
    ev->why[path].insert(mechanism);
}

bool Has(const std::vector<std::string>& names, const char* name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

bool UnderPartition(const std::string& path, const std::vector<std::string>& partitions) {
    for (const std::string& name : partitions) {
        if (path == name || StartsWith(path, name + "/")) {
            return true;
        }
    }
    return false;
}

bool Inside(const std::string& parent, const std::string& child) {
    return child.size() > parent.size() && child.compare(0, parent.size(), parent) == 0 &&
           child[parent.size()] == '/';
}

struct Baseline {
    std::set<std::string> paths;
    // Module names from module-info.json that install each path. Empty for a
    // plain path list.
    std::map<std::string, std::set<std::string>> modules;
    // Every module the source tree defines. Used to detect a prebuilt whose
    // generated name would clash.
    std::set<std::string> module_names;
};

void AddBaselinePath(Baseline* out, std::string path, const std::string& module) {
    while (!path.empty() && path.front() == '/') {
        path.erase(path.begin());
    }
    if (path.empty()) {
        return;
    }
    path = CanonicalPartitionPath(std::move(path));
    out->paths.insert(path);
    if (!module.empty()) {
        out->modules[path].insert(module);
    }
}

Status LoadBaseline(const std::string& path, Baseline* out) {
    std::ifstream in(path);
    if (!in) {
        return Status::Fail("baseline " + path + ": " + std::strerror(errno));
    }
    std::string line;
    while (std::getline(in, line)) {
        auto hash = line.find('#');
        if (hash != std::string::npos) {
            line.resize(hash);
        }
        line = Trim(line);
        if (line.empty()) {
            continue;
        }
        AddBaselinePath(out, std::move(line), "");
    }
    return Status::Ok();
}

bool IsInstallPartition(std::string_view name) {
    static const char* kPartitions[] = {"system",     "system_ext", "product",     "vendor",
                                        "odm",        "vendor_dlkm", "odm_dlkm",   "system_dlkm"};
    for (const char* partition : kPartitions) {
        if (name == partition) {
            return true;
        }
    }
    return false;
}

// installed entries look like out/target/product/<device>/vendor/lib/libfoo.so.
// Keep the partition-relative device path. Host, data, and test installs are not
// images of a partition.
std::optional<std::string> InstalledDevicePath(std::string_view installed) {
    std::vector<std::string> parts;
    std::string token;
    for (char ch : installed) {
        if (ch == '/') {
            if (!token.empty()) {
                parts.push_back(token);
                token.clear();
            }
            continue;
        }
        token.push_back(ch);
    }
    if (!token.empty()) {
        parts.push_back(token);
    }
    if (parts.empty()) {
        return std::nullopt;
    }
    std::size_t start = parts.size();
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i >= 2 && parts[i - 2] == "product" && IsInstallPartition(parts[i])) {
            start = i;
            break;
        }
    }
    if (start == parts.size() && IsInstallPartition(parts[0])) {
        start = 0;
    }
    if (start == parts.size()) {
        return std::nullopt;
    }
    std::string path;
    for (std::size_t i = start; i < parts.size(); ++i) {
        if (!path.empty()) {
            path.push_back('/');
        }
        path += parts[i];
    }
    return path;
}

// The slice of module-info.json this tool needs: each module's installed paths.
class ModuleInfoParser {
  public:
    explicit ModuleInfoParser(std::string_view text) : text_(text) {}

    Status Parse(Baseline* out) {
        out_ = out;
        SkipWs();
        Status status = ParseModuleObject();
        if (!status.ok) {
            return status;
        }
        SkipWs();
        if (i_ != text_.size()) {
            return Fail("trailing data");
        }
        return Status::Ok();
    }

  private:
    Status Fail(const std::string& message) const {
        return Status::Fail("module-info: " + message + " at offset " + std::to_string(i_));
    }

    void SkipWs() {
        while (i_ < text_.size() && (text_[i_] == ' ' || text_[i_] == '\t' || text_[i_] == '\n' ||
                                     text_[i_] == '\r')) {
            ++i_;
        }
    }

    bool Consume(char ch) {
        SkipWs();
        if (i_ < text_.size() && text_[i_] == ch) {
            ++i_;
            return true;
        }
        return false;
    }

    Status Expect(char ch) {
        if (!Consume(ch)) {
            return Fail(std::string("expected '") + ch + "'");
        }
        return Status::Ok();
    }

    Status ParseString(std::string* out) {
        SkipWs();
        if (i_ >= text_.size() || text_[i_] != '"') {
            return Fail("expected string");
        }
        ++i_;
        out->clear();
        while (i_ < text_.size()) {
            char ch = text_[i_++];
            if (ch == '"') {
                return Status::Ok();
            }
            if (ch != '\\') {
                out->push_back(ch);
                continue;
            }
            if (i_ >= text_.size()) {
                return Fail("truncated escape");
            }
            char esc = text_[i_++];
            switch (esc) {
                case '"':
                case '\\':
                case '/':
                    out->push_back(esc);
                    break;
                case 'b':
                    out->push_back('\b');
                    break;
                case 'f':
                    out->push_back('\f');
                    break;
                case 'n':
                    out->push_back('\n');
                    break;
                case 'r':
                    out->push_back('\r');
                    break;
                case 't':
                    out->push_back('\t');
                    break;
                case 'u':
                    if (i_ + 4 > text_.size()) {
                        return Fail("truncated unicode escape");
                    }
                    out->push_back('?');
                    i_ += 4;
                    break;
                default:
                    return Fail("bad escape");
            }
        }
        return Fail("unterminated string");
    }

    Status SkipString() {
        std::string ignored;
        return ParseString(&ignored);
    }

    Status SkipValue() {
        SkipWs();
        if (i_ >= text_.size()) {
            return Fail("expected value");
        }
        char ch = text_[i_];
        if (ch == '"') {
            return SkipString();
        }
        if (ch == '{') {
            return SkipObject();
        }
        if (ch == '[') {
            return SkipArray();
        }
        if (ch == 't' || ch == 'f' || ch == 'n' || ch == '-' || (ch >= '0' && ch <= '9')) {
            while (i_ < text_.size() && text_[i_] != ',' && text_[i_] != '}' && text_[i_] != ']' &&
                   text_[i_] != ' ' && text_[i_] != '\n' && text_[i_] != '\r' && text_[i_] != '\t') {
                ++i_;
            }
            return Status::Ok();
        }
        return Fail("expected value");
    }

    Status SkipObject() {
        Status status = Expect('{');
        if (!status.ok) {
            return status;
        }
        SkipWs();
        if (Consume('}')) {
            return Status::Ok();
        }
        while (true) {
            status = SkipString();
            if (!status.ok) {
                return status;
            }
            status = Expect(':');
            if (!status.ok) {
                return status;
            }
            status = SkipValue();
            if (!status.ok) {
                return status;
            }
            SkipWs();
            if (Consume('}')) {
                return Status::Ok();
            }
            status = Expect(',');
            if (!status.ok) {
                return status;
            }
        }
    }

    Status SkipArray() {
        Status status = Expect('[');
        if (!status.ok) {
            return status;
        }
        SkipWs();
        if (Consume(']')) {
            return Status::Ok();
        }
        while (true) {
            status = SkipValue();
            if (!status.ok) {
                return status;
            }
            SkipWs();
            if (Consume(']')) {
                return Status::Ok();
            }
            status = Expect(',');
            if (!status.ok) {
                return status;
            }
        }
    }

    Status ParseInstalledArray(const std::string& module) {
        Status status = Expect('[');
        if (!status.ok) {
            return status;
        }
        SkipWs();
        if (Consume(']')) {
            return Status::Ok();
        }
        while (true) {
            std::string installed;
            status = ParseString(&installed);
            if (!status.ok) {
                return status;
            }
            if (auto device = InstalledDevicePath(installed)) {
                AddBaselinePath(out_, *device, module);
            }
            SkipWs();
            if (Consume(']')) {
                return Status::Ok();
            }
            status = Expect(',');
            if (!status.ok) {
                return status;
            }
        }
    }

    Status ParseModuleObject() {
        Status status = Expect('{');
        if (!status.ok) {
            return status;
        }
        SkipWs();
        if (Consume('}')) {
            return Status::Ok();
        }
        while (true) {
            std::string module;
            status = ParseString(&module);
            if (!status.ok) {
                return status;
            }
            out_->module_names.insert(module);
            status = Expect(':');
            if (!status.ok) {
                return status;
            }
            SkipWs();
            if (i_ < text_.size() && text_[i_] == '{') {
                status = ParseModuleBody(module);
            } else {
                status = SkipValue();
            }
            if (!status.ok) {
                return status;
            }
            SkipWs();
            if (Consume('}')) {
                return Status::Ok();
            }
            status = Expect(',');
            if (!status.ok) {
                return status;
            }
        }
    }

    Status ParseModuleBody(const std::string& module) {
        Status status = Expect('{');
        if (!status.ok) {
            return status;
        }
        SkipWs();
        if (Consume('}')) {
            return Status::Ok();
        }
        while (true) {
            std::string key;
            status = ParseString(&key);
            if (!status.ok) {
                return status;
            }
            status = Expect(':');
            if (!status.ok) {
                return status;
            }
            if (key == "installed") {
                SkipWs();
                if (i_ < text_.size() && text_[i_] == '[') {
                    status = ParseInstalledArray(module);
                } else {
                    status = SkipValue();
                }
            } else {
                status = SkipValue();
            }
            if (!status.ok) {
                return status;
            }
            SkipWs();
            if (Consume('}')) {
                return Status::Ok();
            }
            status = Expect(',');
            if (!status.ok) {
                return status;
            }
        }
    }

    std::string_view text_;
    std::size_t i_ = 0;
    Baseline* out_ = nullptr;
};

Status LoadModuleInfo(const std::string& path, Baseline* out) {
    std::vector<std::uint8_t> bytes;
    bool truncated = false;
    Status status = ReadFile(path, &bytes, 512ull << 20, &truncated);
    if (!status.ok) {
        return status;
    }
    if (truncated) {
        return Status::Fail("module-info " + path + " is larger than 512MiB");
    }
    std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    ModuleInfoParser parser(text);
    status = parser.Parse(out);
    if (!status.ok) {
        return Status::Fail(status.message + " in " + path);
    }
    return Status::Ok();
}

// extract-utils applies MODULE_SUFFIX only for shared libraries and binaries.
// The package name is the .so stem, or the full basename of a file under bin/.
std::optional<std::string> SuffixPackageName(const std::string& path) {
    std::vector<std::string> parts;
    std::string token;
    for (char ch : path) {
        if (ch == '/') {
            if (!token.empty()) {
                parts.push_back(token);
                token.clear();
            }
            continue;
        }
        token.push_back(ch);
    }
    if (!token.empty()) {
        parts.push_back(token);
    }
    if (parts.size() < 2) {
        return std::nullopt;
    }
    for (std::size_t i = 1; i + 1 < parts.size(); ++i) {
        if (parts[i] == "lib" && parts[i + 1] == "rfsa") {
            return std::nullopt;
        }
    }
    bool in_bin = false;
    bool in_lib = false;
    for (std::size_t i = 1; i + 1 < parts.size(); ++i) {
        if (parts[i] == "bin") {
            in_bin = true;
        }
        if (parts[i] == "lib" || parts[i] == "lib64") {
            in_lib = true;
        }
    }
    const std::string& base = parts.back();
    if (in_bin) {
        return base;
    }
    constexpr std::string_view kSo = ".so";
    if (in_lib && base.size() > kSo.size() &&
        base.compare(base.size() - kSo.size(), kSo.size(), kSo) == 0) {
        return base.substr(0, base.size() - kSo.size());
    }
    return std::nullopt;
}

std::string WithModuleSuffix(const std::string& path, const Baseline& baseline, Evidence* ev) {
    auto package = SuffixPackageName(path);
    if (!package || baseline.module_names.count(*package) == 0) {
        return path;
    }
    const std::string suffixed = *package + "_vendor";
    if (baseline.module_names.count(suffixed) != 0) {
        ev->notes.push_back("warning: not suffixing " + path + "; source module " + suffixed +
                            " already exists");
        return path;
    }
    return path + ";MODULE_SUFFIX=_vendor";
}

void NoteFiltered(Evidence* ev, const std::string& path, const Baseline& baseline) {
    std::string note = "warning: filtered by baseline: " + path;
    auto it = baseline.modules.find(path);
    if (it != baseline.modules.end() && !it->second.empty()) {
        note += " (";
        bool first = true;
        for (const std::string& module : it->second) {
            if (!first) {
                note += ", ";
            }
            first = false;
            note += module;
        }
        note += ")";
    }
    ev->notes.push_back(std::move(note));
}

// Android installs every 32-bit ABI in lib/ and every 64-bit ABI in lib64/.
// A DSP or other firmware ELF is neither, even when its ELF class matches.
std::optional<std::string> AndroidLibDir(int elf_class, int machine) {
    constexpr int kEm386 = 3;
    constexpr int kEmArm = 40;
    constexpr int kEmX86_64 = 62;
    constexpr int kEmAarch64 = 183;
    constexpr int kEmRiscv = 243;
    if (elf_class == 1 && (machine == kEm386 || machine == kEmArm)) {
        return std::string("lib");
    }
    if (elf_class == 2 &&
        (machine == kEmX86_64 || machine == kEmAarch64 || machine == kEmRiscv)) {
        return std::string("lib64");
    }
    return std::nullopt;
}

std::string ReplaceOrigin(std::string path, const std::string& origin) {
    const std::string token = "$ORIGIN";
    std::size_t at = 0;
    while ((at = path.find(token, at)) != std::string::npos) {
        path.replace(at, token.size(), origin);
        at += origin.size();
    }
    return path;
}

std::string DirName(std::string path) {
    auto slash = path.rfind('/');
    if (slash == std::string::npos) {
        return {};
    }
    path.resize(slash);
    return path;
}

std::optional<std::string> ResolveNeeded(const Root& root, const std::vector<std::string>& partitions,
                                         const std::string& from,
                                         const std::optional<std::string>& libdir,
                                         const std::vector<std::string>& runpaths,
                                         const std::string& needed) {
    std::vector<std::string> candidates;
    if (!needed.empty() && needed.front() == '/') {
        candidates.push_back(needed.substr(1));
    } else if (needed.find('/') != std::string::npos) {
        candidates.push_back(JoinPath(DirName(from), needed));
    } else {
        std::string origin = DirName(from);
        for (const std::string& runpath : runpaths) {
            std::string dir = ReplaceOrigin(runpath, "/" + origin);
            if (!dir.empty() && dir.front() == '/') {
                dir.erase(dir.begin());
            }
            candidates.push_back(JoinPath(dir, needed));
        }
        candidates.push_back(JoinPath(origin, needed));
        if (libdir) {
            for (const std::string& partition : partitions) {
                candidates.push_back(JoinPath(JoinPath(partition, *libdir), needed));
            }
        }
    }
    for (const std::string& candidate : candidates) {
        auto normalized = NormalizePath("/" + candidate);
        if (!normalized || *normalized == "/") {
            continue;
        }
        std::string device = normalized->substr(1);
        if (root.Exists(device)) {
            return device;
        }
    }
    return std::nullopt;
}

void StaticClosure(const Root& root, const std::vector<std::string>& partitions,
                   const std::vector<std::string>& seeds, Evidence* ev) {
    std::set<std::string> seen;
    std::vector<std::string> queue = seeds;
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const std::string path = queue[i];
        if (!seen.insert(path).second) {
            continue;
        }
        auto host = root.HostPath(path);
        if (!host) {
            ev->notes.push_back("missing " + path);
            continue;
        }
        if (UnderPartition(path, partitions)) {
            Add(ev, path, "static");
        }
        ElfInfo info;
        Status status = InspectElf(*host, kStringScan, &info);
        if (!status.ok) {
            ev->notes.push_back(status.message);
            continue;
        }
        if (!info.note.empty()) {
            ev->notes.push_back(path + ": " + info.note);
        }
        if (!info.is_elf || info.elf_class == 0) {
            continue;
        }
        for (const std::string& abs : info.path_strings) {
            if (abs.empty() || abs.front() != '/') {
                continue;
            }
            std::string device = abs.substr(1);
            auto named = root.HostPath(device);
            if (!named || !UnderPartition(device, partitions)) {
                continue;
            }
            struct stat named_st;
            bool named_present = false;
            if (!LstatPath(*named, &named_st, &named_present).ok || !named_present) {
                continue;
            }
            // A directory is not a proprietary file. Its children are reached
            // only when something names those children.
            if (IsDirectory(named_st) && !IsSymlink(named_st)) {
                continue;
            }
            Add(ev, device, "static");
            queue.push_back(device);
        }
        auto libdir = AndroidLibDir(info.elf_class, info.machine);
        if (!libdir && !info.needed.empty()) {
            ev->notes.push_back(path + ": ELF machine " + std::to_string(info.machine) +
                                " is not an Android ABI");
        }
        for (const std::string& needed : info.needed) {
            auto resolved =
                    ResolveNeeded(root, partitions, path, libdir, info.runpaths, needed);
            if (!resolved) {
                // A soname from a non-Android machine has no lib directory to search.
                if (libdir || needed.find('/') != std::string::npos) {
                    ev->notes.push_back("unresolved " + needed + " from " + path);
                }
                continue;
            }
            queue.push_back(*resolved);
        }
    }
}

// Current bionic does not trace when LD_TRACE_LOADED_OBJECTS is set. That
// variable is ignored and the program runs. ldd is `linker --list`.
std::optional<std::string> LinkerFor(const Root& root, const ElfInfo& info) {
    if (!info.interp.empty()) {
        std::string device = info.interp;
        while (!device.empty() && device.front() == '/') {
            device.erase(device.begin());
        }
        if (root.Exists(device)) {
            return device;
        }
    }
    std::vector<std::string> candidates = {
            "system/bin/linker64",
            "system/bin/linker",
            "system/bin/bootstrap/linker64",
            "system/bin/bootstrap/linker",
            "apex/com.android.runtime/bin/linker64",
            "apex/com.android.runtime/bin/linker",
    };
    auto bin = root.HostPath("system/bin");
    if (bin) {
        DIR* dir = opendir(bin->c_str());
        if (dir != nullptr) {
            while (dirent* ent = readdir(dir)) {
                std::string name = ent->d_name;
                if (name == "." || name == "..") {
                    continue;
                }
                candidates.push_back("system/bin/" + name + "/linker64");
                candidates.push_back("system/bin/" + name + "/linker");
            }
            closedir(dir);
        }
    }
    for (const std::string& candidate : candidates) {
        auto host = root.HostPath(candidate);
        if (!host) {
            continue;
        }
        ElfInfo linker;
        if (!InspectElf(*host, 64, &linker).ok || !linker.is_elf) {
            continue;
        }
        if (linker.machine == info.machine && linker.elf_class == info.elf_class) {
            return candidate;
        }
    }
    return std::nullopt;
}

Status TraceLoaded(const Root& root, const std::string& device_path, const std::string& host_path,
                   std::vector<std::string>* paths, std::string* note) {
    ElfInfo info;
    // Program headers, including PT_INTERP, sit just past the ELF header.
    Status status = InspectElf(host_path, 1 << 20, &info);
    if (!status.ok) {
        return status;
    }
    if (!info.is_elf) {
        *note = host_path + " is not an ELF";
        return Status::Ok();
    }
    auto linker_device = LinkerFor(root, info);
    if (!linker_device) {
        *note = "no Android linker matches " + device_path;
        return Status::Ok();
    }
    auto linker_host = root.HostPath(*linker_device);
    if (!linker_host) {
        *note = "no Android linker matches " + device_path;
        return Status::Ok();
    }
    int pipes[2];
    if (pipe(pipes) != 0) {
        return Status::Fail(std::string("pipe: ") + std::strerror(errno));
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipes[0]);
        close(pipes[1]);
        return Status::Fail(std::string("fork: ") + std::strerror(errno));
    }
    if (pid == 0) {
        dup2(pipes[1], STDOUT_FILENO);
        dup2(pipes[1], STDERR_FILENO);
        close(pipes[0]);
        close(pipes[1]);
        // Never exec the target. A trace that fails open must not become the program.
        alarm(10);
        char* argv[] = {const_cast<char*>(linker_host->c_str()), const_cast<char*>("--list"),
                        const_cast<char*>(host_path.c_str()), nullptr};
        execv(linker_host->c_str(), argv);
        _exit(127);
    }
    close(pipes[1]);
    std::string text;
    char buf[1024];
    while (true) {
        ssize_t n = read(pipes[0], buf, sizeof(buf));
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        text.append(buf, buf + n);
    }
    close(pipes[0]);
    int waited = 0;
    waitpid(pid, &waited, 0);
    if (!WIFEXITED(waited) || WEXITSTATUS(waited) == 127) {
        *note = "this host cannot execute " + *linker_host + " --list " + host_path;
        return Status::Ok();
    }
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        std::string line = text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        begin = end == std::string::npos ? text.size() : end + 1;
        auto arrow = line.find("=>");
        if (arrow == std::string::npos) {
            continue;
        }
        std::string rest = Trim(line.substr(arrow + 2));
        auto space = rest.find(' ');
        if (space != std::string::npos) {
            rest.resize(space);
        }
        if (!rest.empty() && rest.front() == '/') {
            paths->push_back(rest.substr(1));
        }
    }
    return Status::Ok();
}

void ReadProc(const Root& root, const std::string& pid, Evidence* ev) {
    auto maps = root.HostPath("proc/" + pid + "/maps");
    if (!maps) {
        ev->notes.push_back("proc/" + pid + "/maps is not in this root");
        return;
    }
    std::vector<std::uint8_t> bytes;
    bool truncated = false;
    Status status = ReadFile(*maps, &bytes, 8ull << 20, &truncated);
    if (!status.ok) {
        ev->notes.push_back(status.message);
        return;
    }
    std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::size_t begin = 0;
    while (begin < text.size()) {
        std::size_t end = text.find('\n', begin);
        std::string line = text.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
        begin = end == std::string::npos ? text.size() : end + 1;
        auto slash = line.rfind(" /");
        if (slash == std::string::npos) {
            continue;
        }
        std::string path = line.substr(slash + 2);
        auto extra = path.find(' ');
        if (extra != std::string::npos) {
            path.resize(extra);
        }
        if (!path.empty() && path.front() != '[') {
            Add(ev, path, "proc");
        }
    }
    auto fd_dir = root.HostPath("proc/" + pid + "/fd");
    if (!fd_dir) {
        return;
    }
    // The walk lists symlink targets. A maps entry is the path the process has
    // mapped; an fd entry is a file it has open that is not necessarily mapped.
    DIR* dir = opendir(fd_dir->c_str());
    if (dir == nullptr) {
        return;
    }
    while (dirent* ent = readdir(dir)) {
        std::string name = ent->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        auto target = ReadLink(JoinPath(*fd_dir, name));
        if (!target || target->empty() || (*target)[0] != '/') {
            continue;
        }
        Add(ev, target->substr(1), "proc");
    }
    closedir(dir);
}

std::vector<std::string> PidsForComm(const Root& root, const std::string& comm) {
    std::vector<std::string> pids;
    auto proc = root.HostPath("proc");
    if (!proc) {
        return pids;
    }
    DIR* dir = opendir(proc->c_str());
    if (dir == nullptr) {
        return pids;
    }
    while (dirent* ent = readdir(dir)) {
        std::string name = ent->d_name;
        if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos) {
            continue;
        }
        auto host = root.HostPath("proc/" + name + "/comm");
        if (!host) {
            continue;
        }
        std::vector<std::uint8_t> bytes;
        bool truncated = false;
        if (!ReadFile(*host, &bytes, 256, &truncated).ok) {
            continue;
        }
        std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        text = Trim(text);
        // comm keeps 15 bytes, so android.hardware.* all share one prefix.
        // cmdline has the executable name. Use the prefix only when cmdline
        // cannot be read.
        bool match = text == comm;
        bool cmdline_read = false;
        auto cmdline = root.HostPath("proc/" + name + "/cmdline");
        std::vector<std::uint8_t> args;
        bool args_truncated = false;
        if (cmdline && ReadFile(*cmdline, &args, 4096, &args_truncated).ok) {
            cmdline_read = true;
            std::string argv0(reinterpret_cast<const char*>(args.data()),
                              strnlen(reinterpret_cast<const char*>(args.data()), args.size()));
            auto slash = argv0.rfind('/');
            if (slash != std::string::npos) {
                argv0.erase(0, slash + 1);
            }
            match = match || argv0 == comm;
        }
        if (!match && !cmdline_read && comm.size() > 15 && text == comm.substr(0, 15)) {
            match = true;
        }
        if (match) {
            pids.push_back(name);
        }
    }
    closedir(dir);
    return pids;
}

struct Entry {
    std::string kind;
    std::string value;
};

Status ParseEntry(const std::string& text, Entry* out) {
    auto colon = text.find(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= text.size()) {
        return Status::Fail("entry must be kind:value, got " + text);
    }
    out->kind = text.substr(0, colon);
    out->value = text.substr(colon + 1);
    if (out->kind != "path" && out->kind != "rc" && out->kind != "service" && out->kind != "pid" &&
        out->kind != "comm") {
        return Status::Fail("unknown entry kind " + out->kind);
    }
    return Status::Ok();
}

void WriteLines(std::ostream& out, const std::vector<std::string>& lines) {
    for (const std::string& line : lines) {
        out << line << '\n';
    }
}

}  // namespace

int Run(const Request& request, std::string* error) {
    Root root;
    Status status = Root::Open(request.root, &root);
    if (!status.ok) {
        *error = status.message;
        return 1;
    }
    std::vector<std::string> partitions = request.partitions;
    if (partitions.empty()) {
        partitions.push_back("vendor");
        partitions.push_back("odm");
    }
    std::vector<std::string> mechanisms = request.mechanisms;
    if (mechanisms.empty()) {
        mechanisms.push_back("filelist");
    }
    for (const std::string& name : mechanisms) {
        if (name != "filelist" && name != "content" && name != "rc" && name != "static" &&
            name != "ldd" && name != "proc") {
            *error = "unknown mechanism " + name;
            return 2;
        }
    }
    if (Has(mechanisms, "content") && request.baseline_root.empty() && !request.write_baseline) {
        *error = "--mechanism content needs --baseline-root";
        return 2;
    }

    std::vector<Entry> entries;
    for (const std::string& text : request.entries) {
        Entry entry;
        status = ParseEntry(text, &entry);
        if (!status.ok) {
            *error = status.message;
            return 2;
        }
        entries.push_back(entry);
    }
    const bool wants_seed = Has(mechanisms, "static") || Has(mechanisms, "ldd") || Has(mechanisms, "proc");
    const bool has_seed = !entries.empty() || request.entries_from_rc || request.entries_from_elf;
    if (wants_seed && !has_seed && !request.write_baseline) {
        *error = "static, ldd, and proc need --entry or --entries-from";
        return 2;
    }

    std::vector<Partition> located;
    bool any = false;
    for (const std::string& name : partitions) {
        Partition partition = root.Locate(name);
        if (!partition.host_dir.empty()) {
            any = true;
        }
        located.push_back(partition);
    }
    if (!any && !Has(mechanisms, "proc") && !Has(mechanisms, "rc")) {
        *error = "none of the partitions are in " + root.host();
        return 1;
    }

    std::set<std::string> mounts;
    Status mount_status = LoadMountPoints(&mounts);
    Evidence ev;
    ev.notes.push_back(std::string("root ") + RootKindName(root.kind()) + " " + root.host());
    if (!mount_status.ok) {
        ev.notes.push_back(mount_status.message);
    }
    for (const Partition& partition : located) {
        if (partition.dangling && partition.host_dir.empty()) {
            ev.notes.push_back("partition " + partition.name + " dangles" +
                               (partition.link_target.empty() ? "" : " -> " + partition.link_target));
        } else if (partition.host_dir.empty()) {
            ev.notes.push_back("partition " + partition.name + " is absent");
        } else {
            ev.notes.push_back("partition " + partition.name + " at " + partition.host_dir);
        }
    }

    auto walk_all = [&](const Root& which, std::vector<std::string>* files) -> Status {
        std::vector<std::string> skip;
        std::vector<Partition> parts;
        for (const std::string& name : partitions) {
            parts.push_back(which.Locate(name));
        }
        for (const Partition& partition : parts) {
            if (partition.host_dir.empty()) {
                continue;
            }
            for (const Partition& other : parts) {
                if (other.name == partition.name || other.host_dir.empty()) {
                    continue;
                }
                if (Inside(partition.host_dir, other.host_dir)) {
                    skip.push_back(other.host_dir);
                }
            }
            WalkResult walked;
            Status walked_status = WalkPartition(which, partition, skip, mounts, &walked);
            if (!walked_status.ok) {
                return walked_status;
            }
            files->insert(files->end(), walked.files.begin(), walked.files.end());
            ev.notes.insert(ev.notes.end(), walked.notes.begin(), walked.notes.end());
            skip.clear();
        }
        std::sort(files->begin(), files->end());
        files->erase(std::unique(files->begin(), files->end()), files->end());
        return Status::Ok();
    };

    std::vector<std::string> listed;
    if (request.write_baseline || Has(mechanisms, "filelist") || Has(mechanisms, "content") ||
        request.entries_from_elf) {
        status = walk_all(root, &listed);
        if (!status.ok) {
            *error = status.message;
            return 1;
        }
    }
    if (request.write_baseline) {
        std::ostream* out = &std::cout;
        std::ofstream file;
        if (!request.output_path.empty()) {
            file.open(request.output_path);
            if (!file) {
                *error = "output " + request.output_path + ": " + std::strerror(errno);
                return 1;
            }
            out = &file;
        }
        for (std::string& path : listed) {
            path = CanonicalPartitionPath(std::move(path));
        }
        std::sort(listed.begin(), listed.end());
        listed.erase(std::unique(listed.begin(), listed.end()), listed.end());
        WriteLines(*out, listed);
        return 0;
    }
    if (Has(mechanisms, "filelist")) {
        for (const std::string& path : listed) {
            Add(&ev, path, "filelist");
        }
    }

    Baseline baseline;
    if (!request.baseline_file.empty()) {
        status = LoadBaseline(request.baseline_file, &baseline);
        if (!status.ok) {
            *error = status.message;
            return 1;
        }
    }
    if (!request.module_info.empty()) {
        status = LoadModuleInfo(request.module_info, &baseline);
        if (!status.ok) {
            *error = status.message;
            return 1;
        }
    }
    if (Has(mechanisms, "content")) {
        Root other;
        status = Root::Open(request.baseline_root, &other);
        if (!status.ok) {
            *error = status.message;
            return 1;
        }
        std::vector<std::string> other_files;
        status = walk_all(other, &other_files);
        if (!status.ok) {
            *error = status.message;
            return 1;
        }
        std::set<std::string> other_set(other_files.begin(), other_files.end());
        for (const std::string& path : listed) {
            if (!other_set.count(path)) {
                continue;
            }
            auto left = root.HostPath(path);
            auto right = other.HostPath(path);
            if (left && right && !FilesEqual(*left, *right)) {
                Add(&ev, path, "content");
            }
        }
    }

    std::vector<std::string> service_filters;
    std::vector<std::string> rc_paths;
    for (const Entry& entry : entries) {
        if (entry.kind == "service") {
            service_filters.push_back(entry.value);
        } else if (entry.kind == "rc") {
            std::string path = entry.value;
            while (!path.empty() && path.front() == '/') {
                path.erase(path.begin());
            }
            if (path.empty()) {
                *error = "rc path is empty";
                return 2;
            }
            rc_paths.push_back(path);
        }
    }

    RcImage image;
    // The init scan stays one directory deep and does not expand ${property}.
    // A named rc is how a file outside that scan, such as etc/init/hw/, gets in.
    const bool scan_init = Has(mechanisms, "rc") || request.entries_from_rc;
    if (scan_init || !rc_paths.empty()) {
        if (scan_init) {
            status = LoadInit(root, request.sdk, rc_paths, &image);
        } else {
            status = LoadNamedRc(root, rc_paths, &image);
        }
        if (!status.ok) {
            *error = status.message;
            return 1;
        }
        ev.notes.insert(ev.notes.end(), image.notes.begin(), image.notes.end());
    }
    std::vector<std::string> seeds;
    auto take_named = [&](const std::string& path) {
        if (path.empty()) {
            return;
        }
        seeds.push_back(path);
        if (!Has(mechanisms, "rc") || !UnderPartition(path, partitions)) {
            return;
        }
        if (!root.Exists(path)) {
            ev.notes.push_back("missing " + path);
            return;
        }
        Add(&ev, path, "rc");
    };
    auto take_service = [&](const Service& service) {
        take_named(service.binary);
        for (const std::string& file : service.files) {
            take_named(file);
        }
    };
    if (scan_init || !rc_paths.empty()) {
        if (service_filters.empty()) {
            for (const auto& item : image.services) {
                if (!item.second.empty()) {
                    take_service(item.second.front());
                }
            }
            for (const std::string& exec_path : image.execs) {
                take_named(exec_path);
            }
        } else {
            for (const std::string& name : service_filters) {
                auto it = image.services.find(name);
                if (it == image.services.end() || it->second.empty()) {
                    ev.notes.push_back("service not defined: " + name);
                    continue;
                }
                take_service(it->second.front());
            }
        }
    }
    for (const Entry& entry : entries) {
        if (entry.kind == "path") {
            std::string path = entry.value;
            while (!path.empty() && path.front() == '/') {
                path.erase(path.begin());
            }
            seeds.push_back(path);
        }
    }
    if (request.entries_from_elf) {
        for (const std::string& path : listed) {
            auto host = root.HostPath(path);
            if (!host) {
                continue;
            }
            ElfInfo info;
            if (InspectElf(*host, 64, &info).ok && info.is_elf) {
                seeds.push_back(path);
            }
        }
    }

    if (Has(mechanisms, "static")) {
        StaticClosure(root, partitions, seeds, &ev);
    }
    if (Has(mechanisms, "ldd")) {
        bool warned = false;
        for (const std::string& path : seeds) {
            auto host = root.HostPath(path);
            if (!host) {
                ev.notes.push_back("missing " + path);
                continue;
            }
            std::vector<std::string> loaded;
            std::string note;
            status = TraceLoaded(root, path, *host, &loaded, &note);
            if (!status.ok) {
                *error = status.message;
                return 1;
            }
            if (!note.empty() && !warned) {
                ev.notes.push_back(note);
                warned = true;
            }
            for (const std::string& loaded_path : loaded) {
                if (UnderPartition(loaded_path, partitions)) {
                    Add(&ev, loaded_path, "ldd");
                }
            }
            if (UnderPartition(path, partitions) && note.empty()) {
                Add(&ev, path, "ldd");
            }
        }
    }
    if (Has(mechanisms, "proc")) {
        if (!root.HostPath("proc")) {
            ev.notes.push_back("proc is not mounted in this root");
        }
        for (const Entry& entry : entries) {
            if (entry.kind == "pid") {
                ReadProc(root, entry.value, &ev);
            } else if (entry.kind == "comm") {
                auto pids = PidsForComm(root, entry.value);
                if (pids.empty()) {
                    ev.notes.push_back("no process named " + entry.value);
                }
                for (const std::string& pid : pids) {
                    ReadProc(root, pid, &ev);
                }
            }
        }
    }

    std::vector<std::string> partition_hosts;
    for (const Partition& partition : located) {
        if (!partition.host_dir.empty()) {
            partition_hosts.push_back(partition.host_dir);
        }
    }
    struct Canon {
        std::set<std::string> why;
        bool reached = false;
        bool filelist = false;
        bool differs = false;
    };
    std::map<std::string, Canon> grouped;
    for (const std::string& path : ev.paths) {
        if (!UnderPartition(path, partitions) || PointsAtToybox(root, path) ||
            OnInnerMount(root, path, partition_hosts, mounts)) {
            continue;
        }
        const std::set<std::string>& why = ev.why[path];
        Canon& canon = grouped[CanonicalPartitionPath(path)];
        canon.why.insert(why.begin(), why.end());
        if (why.count("filelist")) {
            canon.filelist = true;
        }
        if (why.count("rc") || why.count("static") || why.count("ldd") || why.count("proc")) {
            canon.reached = true;
        }
        if (why.count("content")) {
            canon.differs = true;
        }
    }
    std::vector<std::string> emitted;
    std::vector<std::string> unreached;
    for (const auto& item : grouped) {
        const std::string& path = item.first;
        const Canon& canon = item.second;
        if (request.only_reached && !canon.reached) {
            if (canon.filelist) {
                unreached.push_back(path);
            }
            continue;
        }
        if (baseline.paths.count(path) && !canon.differs) {
            NoteFiltered(&ev, path, baseline);
            continue;
        }
        ev.why[path] = canon.why;
        emitted.push_back(path);
    }
    if (request.only_reached && Has(mechanisms, "filelist")) {
        ev.notes.push_back("unreached " + std::to_string(unreached.size()));
        ev.notes.insert(ev.notes.end(), unreached.begin(), unreached.end());
    }

    std::ostream* out = &std::cout;
    std::ofstream file;
    if (!request.output_path.empty()) {
        file.open(request.output_path);
        if (!file) {
            *error = "output " + request.output_path + ": " + std::strerror(errno);
            return 1;
        }
        out = &file;
    }
    std::vector<std::string> lines;
    lines.reserve(emitted.size());
    for (const std::string& path : emitted) {
        lines.push_back(WithModuleSuffix(path, baseline, &ev));
    }
    WriteLines(*out, lines);

    std::ostream* report = &std::cerr;
    std::ofstream report_file;
    if (!request.report_path.empty()) {
        report_file.open(request.report_path);
        if (!report_file) {
            *error = "report " + request.report_path + ": " + std::strerror(errno);
            return 1;
        }
        report = &report_file;
    }
    for (const std::string& note : ev.notes) {
        *report << note << '\n';
    }
    for (const std::string& path : emitted) {
        const std::set<std::string>& why = ev.why[path];
        if (why.size() == 1 && why.count("filelist")) {
            continue;
        }
        *report << path;
        for (const std::string& mechanism : why) {
            *report << '\t' << mechanism;
        }
        *report << '\n';
    }
    return 0;
}
