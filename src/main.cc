/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#include "trace.h"

#include <iostream>
#include <string>

namespace {

void Usage(std::ostream& out) {
    out << "proprietary-files-txt-generator --root PATH [options]\n"
           "\n"
           "Lists files for a proprietary-files.txt. The default is every file under\n"
           "vendor and odm. Other mechanisms only add paths, unless --only-reached\n"
           "keeps the paths those mechanisms can account for.\n"
           "\n"
           "  --root PATH              image root: product output, partition dump, or Android tree\n"
           "  --partition NAME         partition to list; repeats; replaces vendor and odm\n"
           "  --baseline FILE          paths to leave out, one relative path per line\n"
           "  --module-info FILE       module-info.json; its installed paths are a baseline\n"
           "  --baseline-root PATH     tree compared by --mechanism content\n"
           "  --write-baseline         write the walked path list and exit\n"
           "  --mechanism NAME         filelist, content, rc, static, ldd, or proc; repeats\n"
           "  --entry SPEC             path:REL, rc:REL, service:NAME, pid:N, or comm:NAME; repeats\n"
           "  --entries-from NAME      rc or elf; repeats\n"
           "  --sdk N                  highest APEX rc version to read (default: all)\n"
           "  --only-reached           drop paths no selected tracer can account for\n"
           "  --output FILE            list (default stdout)\n"
           "  --report FILE            notes (default stderr)\n";
}

}  // namespace

int main(int argc, char** argv) {
    Request request;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto need = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                std::cerr << flag << " needs a value\n";
                return nullptr;
            }
            return argv[++i];
        };
        if (arg == "--help" || arg == "-h") {
            Usage(std::cout);
            return 0;
        } else if (arg == "--root") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            request.root = value;
        } else if (arg == "--partition") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            request.partitions.push_back(value);
        } else if (arg == "--baseline") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            request.baseline_file = value;
        } else if (arg == "--module-info") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            request.module_info = value;
        } else if (arg == "--baseline-root") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            request.baseline_root = value;
        } else if (arg == "--write-baseline") {
            request.write_baseline = true;
        } else if (arg == "--mechanism") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            request.mechanisms.push_back(value);
        } else if (arg == "--entry") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            request.entries.push_back(value);
        } else if (arg == "--entries-from") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            if (std::string(value) == "rc") {
                request.entries_from_rc = true;
            } else if (std::string(value) == "elf") {
                request.entries_from_elf = true;
            } else {
                std::cerr << "unknown --entries-from " << value << "\n";
                return 2;
            }
        } else if (arg == "--sdk") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            int sdk = 0;
            for (const char* p = value; *p != '\0'; ++p) {
                if (*p < '0' || *p > '9') {
                    std::cerr << "--sdk needs a number\n";
                    return 2;
                }
                sdk = sdk * 10 + (*p - '0');
            }
            request.sdk = sdk;
        } else if (arg == "--only-reached") {
            request.only_reached = true;
        } else if (arg == "--output" || arg == "-o") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            request.output_path = value;
        } else if (arg == "--report") {
            const char* value = need(arg.c_str());
            if (value == nullptr) {
                return 2;
            }
            request.report_path = value;
        } else {
            std::cerr << "unknown argument " << arg << "\n";
            Usage(std::cerr);
            return 2;
        }
    }
    if (request.root.empty()) {
        std::cerr << "--root is required\n";
        Usage(std::cerr);
        return 2;
    }
    std::string error;
    int code = Run(request, &error);
    if (!error.empty()) {
        std::cerr << error << '\n';
    }
    return code;
}
