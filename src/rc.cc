/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#include "rc.h"

#include <dirent.h>

#include <algorithm>
#include <cstdint>
#include <set>

namespace {

constexpr std::uint64_t kMaxRcBytes = 4 * 1024 * 1024;

bool IsSpace(char ch) {
    return ch == ' ' || ch == '\t';
}

// init's tokenizer: '#' comments, quotes, backslash escapes, odd trailing
// backslash continues the line. Returns false when the line is only a continuation.
bool TokenizeLine(std::string_view line, bool* continued, std::vector<std::string>* tokens) {
    tokens->clear();
    std::string token;
    bool in_token = false;
    bool quote = false;
    bool escape = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        char ch = line[i];
        if (escape) {
            token.push_back(ch);
            in_token = true;
            escape = false;
            continue;
        }
        if (ch == '\\') {
            escape = true;
            continue;
        }
        if (quote) {
            if (ch == '"') {
                quote = false;
            } else {
                token.push_back(ch);
            }
            continue;
        }
        if (ch == '"') {
            quote = true;
            in_token = true;
            continue;
        }
        if (ch == '#' && !in_token) {
            break;
        }
        if (IsSpace(ch)) {
            if (in_token) {
                tokens->push_back(token);
                token.clear();
                in_token = false;
            }
            continue;
        }
        token.push_back(ch);
        in_token = true;
    }
    if (in_token && !escape) {
        tokens->push_back(token);
    }
    *continued = escape;
    return !tokens->empty() || quote;
}

std::string StripSlash(std::string path) {
    while (!path.empty() && path.front() == '/') {
        path.erase(path.begin());
    }
    return path;
}

bool HasProperty(std::string_view path) {
    return path.find("${") != std::string_view::npos;
}

void NoteProperty(std::vector<std::string>* notes, std::string_view path) {
    if (HasProperty(path)) {
        notes->push_back("unexpanded property in " + std::string(path));
    }
}

void ParseTokens(const std::vector<std::string>& tokens, Service** current, RcFile* out) {
    if (tokens.empty()) {
        return;
    }
    const std::string& word = tokens[0];
    if (word == "service" && tokens.size() >= 3) {
        Service service;
        service.name = tokens[1];
        service.binary = StripSlash(tokens[2]);
        NoteProperty(&out->notes, service.binary);
        out->services.push_back(std::move(service));
        *current = &out->services.back();
        return;
    }
    if (word == "on" || word == "import") {
        *current = nullptr;
    }
    if (word == "import" && tokens.size() >= 2) {
        std::string path = StripSlash(tokens[1]);
        NoteProperty(&out->notes, path);
        out->imports.push_back(path);
        return;
    }
    if ((word == "exec" || word == "exec_background") && tokens.size() >= 2) {
        std::size_t cmd = tokens.size();
        for (std::size_t i = 1; i < tokens.size(); ++i) {
            if (tokens[i] == "--") {
                cmd = i + 1;
                break;
            }
        }
        if (cmd < tokens.size()) {
            std::string path = StripSlash(tokens[cmd]);
            NoteProperty(&out->notes, path);
            out->execs.push_back(path);
        }
        return;
    }
    if (*current != nullptr && word == "file" && tokens.size() >= 2) {
        (*current)->files.push_back(StripSlash(tokens[1]));
        return;
    }
    if (*current != nullptr && word == "disabled") {
        (*current)->disabled = true;
    }
}

Status ParseText(std::string_view text, RcFile* out) {
    std::string pending;
    Service* current = nullptr;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        std::size_t end = text.find('\n', begin);
        std::string_view line = text.substr(begin, end == std::string_view::npos ? std::string_view::npos
                                                                                  : end - begin);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        begin = end == std::string_view::npos ? text.size() + 1 : end + 1;
        std::vector<std::string> tokens;
        bool continued = false;
        bool any = TokenizeLine(line, &continued, &tokens);
        if (!pending.empty()) {
            // A continued line's tokens belong to the pending command. Rebuild
            // by joining the raw remainder; the previous line already ended in '\'.
        }
        if (continued) {
            pending.append(line);
            if (!pending.empty() && pending.back() == '\\') {
                pending.pop_back();
            }
            pending.push_back(' ');
            if (end == std::string_view::npos) {
                break;
            }
            continue;
        }
        if (!pending.empty()) {
            std::string joined = pending;
            joined.append(line);
            pending.clear();
            std::vector<std::string> joined_tokens;
            bool ignored = false;
            TokenizeLine(joined, &ignored, &joined_tokens);
            if (!joined_tokens.empty()) {
                ParseTokens(joined_tokens, &current, out);
            }
            if (end == std::string_view::npos) {
                break;
            }
            continue;
        }
        if (any && !tokens.empty()) {
            ParseTokens(tokens, &current, out);
        }
        if (end == std::string_view::npos) {
            break;
        }
    }
    return Status::Ok();
}

void ListRcInDir(const std::string& host_dir, std::vector<std::string>* names) {
    DIR* dir = opendir(host_dir.c_str());
    if (dir == nullptr) {
        return;
    }
    while (dirent* ent = readdir(dir)) {
        std::string name = ent->d_name;
        if (name.size() >= 3 && name.substr(name.size() - 3) == ".rc") {
            names->push_back(name);
        }
    }
    closedir(dir);
    std::sort(names->begin(), names->end());
}

int RcVersion(std::string_view name) {
    // name.rc is version 0. name.N.rc is version N.
    if (name.size() < 3 || name.substr(name.size() - 3) != ".rc") {
        return -1;
    }
    std::string_view stem = name.substr(0, name.size() - 3);
    auto dot = stem.rfind('.');
    if (dot == std::string_view::npos) {
        return 0;
    }
    int value = 0;
    for (std::size_t i = dot + 1; i < stem.size(); ++i) {
        if (stem[i] < '0' || stem[i] > '9') {
            return 0;
        }
        value = value * 10 + (stem[i] - '0');
    }
    return value;
}

// optional_until: earlier queue entries may be absent (the init scan).
// named: a path the user asked for. Missing named paths are "rc not found";
// missing imports are "unresolved import".
Status FollowRc(const Root& root, std::vector<std::string> queue, std::size_t optional_until,
                const std::set<std::string>& named, RcImage* out) {
    std::set<std::string> seen;
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const std::string path = queue[i];
        if (!seen.insert(path).second) {
            continue;
        }
        if (HasProperty(path)) {
            out->notes.push_back("unresolved import " + path);
            continue;
        }
        auto host = root.HostPath(path);
        if (!host) {
            if (named.count(path) != 0) {
                out->notes.push_back("rc not found: " + path);
            } else if (i >= optional_until) {
                out->notes.push_back("unresolved import " + path);
            }
            continue;
        }
        struct stat st;
        bool present = false;
        Status status = LstatPath(*host, &st, &present);
        if (!status.ok) {
            return status;
        }
        if (present && IsDirectory(st) && !IsSymlink(st)) {
            std::vector<std::string> names;
            ListRcInDir(*host, &names);
            for (const std::string& name : names) {
                queue.push_back(JoinPath(path, name));
            }
            continue;
        }
        RcFile file;
        status = ParseRc(root, path, &file);
        if (!status.ok) {
            return status;
        }
        out->notes.insert(out->notes.end(), file.notes.begin(), file.notes.end());
        for (const Service& service : file.services) {
            out->services[service.name].push_back(service);
        }
        out->execs.insert(out->execs.end(), file.execs.begin(), file.execs.end());
        for (const std::string& imported : file.imports) {
            queue.push_back(imported);
        }
    }
    for (const auto& item : out->services) {
        if (item.second.size() > 1) {
            out->notes.push_back("duplicate service " + item.first + " (" +
                                 std::to_string(item.second.size()) + " definitions; init keeps the first)");
        }
    }
    return Status::Ok();
}

}  // namespace

Status ParseRc(const Root& root, std::string_view device_path, RcFile* out) {
    auto host = root.HostPath(device_path);
    if (!host) {
        out->notes.push_back("rc not found: " + std::string(device_path));
        return Status::Ok();
    }
    struct stat st;
    bool present = false;
    Status status = LstatPath(*host, &st, &present);
    if (!status.ok) {
        return status;
    }
    if (!present || !IsRegular(st)) {
        out->notes.push_back("rc not a file: " + std::string(device_path));
        return Status::Ok();
    }
    std::vector<std::uint8_t> bytes;
    bool truncated = false;
    status = ReadFile(*host, &bytes, kMaxRcBytes, &truncated);
    if (!status.ok) {
        return status;
    }
    if (truncated) {
        out->notes.push_back("rc truncated: " + std::string(device_path));
    }
    std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    status = ParseText(text, out);
    for (Service& service : out->services) {
        service.source = std::string(device_path);
    }
    return status;
}

Status LoadInit(const Root& root, int sdk, const std::vector<std::string>& extra, RcImage* out) {
    std::vector<std::string> queue;
    queue.push_back("system/etc/init/hw/init.rc");
    static const char* kPartitions[] = {"system", "system_ext", "vendor", "odm", "product"};
    for (const char* partition : kPartitions) {
        std::string dir = std::string(partition) + "/etc/init";
        auto host = root.HostPath(dir);
        if (!host) {
            continue;
        }
        std::vector<std::string> names;
        ListRcInDir(*host, &names);
        for (const std::string& name : names) {
            queue.push_back(JoinPath(dir, name));
        }
    }
    auto apex = root.HostPath("apex");
    if (apex) {
        DIR* dir = opendir(apex->c_str());
        if (dir != nullptr) {
            while (dirent* ent = readdir(dir)) {
                std::string name = ent->d_name;
                if (name == "." || name == "..") {
                    continue;
                }
                std::string etc = JoinPath(*apex, name + "/etc");
                std::vector<std::string> names;
                ListRcInDir(etc, &names);
                std::map<std::string, std::string> best;
                std::map<std::string, int> best_version;
                for (const std::string& rc_name : names) {
                    if (rc_name.size() >= 4 && rc_name.substr(0, 2) == ".#") {
                        continue;
                    }
                    int version = RcVersion(rc_name);
                    if (version < 0 || version > sdk) {
                        continue;
                    }
                    std::string stem(rc_name);
                    auto dot = stem.rfind('.');
                    stem.resize(dot);
                    if (version != 0) {
                        auto inner = stem.rfind('.');
                        if (inner != std::string::npos) {
                            stem.resize(inner);
                        }
                    }
                    auto it = best_version.find(stem);
                    if (it == best_version.end() || version > it->second) {
                        best_version[stem] = version;
                        best[stem] = rc_name;
                    }
                }
                for (const auto& item : best) {
                    queue.push_back(JoinPath(JoinPath(JoinPath("apex", name), "etc"), item.second));
                }
            }
            closedir(dir);
        }
    }

    // Paths from the scan may be absent. Paths after that, and imports, may not.
    std::size_t scanned = queue.size();
    std::set<std::string> named(extra.begin(), extra.end());
    queue.insert(queue.end(), extra.begin(), extra.end());
    return FollowRc(root, std::move(queue), scanned, named, out);
}

Status LoadNamedRc(const Root& root, const std::vector<std::string>& paths, RcImage* out) {
    return FollowRc(root, paths, 0, std::set<std::string>(paths.begin(), paths.end()), out);
}
