/*
 *
 * SPDX-FileCopyrightText: Yumi Yukimura
 * SPDX-License-Identifier: Apache-2.0
 *
 */

#ifndef PROPRIETARY_FILES_TXT_GENERATOR_RC_H_
#define PROPRIETARY_FILES_TXT_GENERATOR_RC_H_

#include "root.h"

#include <map>
#include <string>
#include <vector>

// The subset of init's rc grammar that names a file: service executables,
// exec commands, service `file` actions, and imports. Line continuation, quotes,
// and comments match init. A directory import is one level, as init does.
struct Service {
    std::string name;
    std::string binary;
    std::vector<std::string> files;
    bool disabled = false;
    std::string source;
};

struct RcFile {
    std::vector<Service> services;
    std::vector<std::string> execs;
    std::vector<std::string> imports;
    std::vector<std::string> notes;
};

struct RcImage {
    std::map<std::string, std::vector<Service>> services;
    std::vector<std::string> execs;
    std::vector<std::string> notes;
};

Status ParseRc(const Root& root, std::string_view device_path, RcFile* out);

// Files init loads: /system/etc/init/hw/init.rc, then /{partition}/etc/init/*.rc,
// then the highest APEX rc whose version does not exceed sdk. Imports are followed.
// extra is parsed too. The scan is one directory level and does not expand
// ${property}, so a hardware rc under etc/init/hw/ is reached only this way.
// A missing extra path is noted as "rc not found".
Status LoadInit(const Root& root, int sdk, const std::vector<std::string>& extra, RcImage* out);

// The same import following, without the init scan.
Status LoadNamedRc(const Root& root, const std::vector<std::string>& paths, RcImage* out);

#endif
