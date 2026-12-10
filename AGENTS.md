# AGENTS.md

Agent notes for `proprietary-files-txt-generator`. Human usage is in `README.md`.

## What this tree is

A standalone C++20 program. It does not live in an AOSP tree and must not be
built with one. `Makefile` uses the system `g++` for the host. `make android`
builds one static binary per Android ABI: arm, arm64, x86, x86_64, riscv64.
`make android-arm64` builds one. The compiler is that ABI's system cross g++,
or the host `g++` when `uname -m` is already that ABI. Do not add a Soong
rule, a prebuilt Clang from `prebuilts/`, `libbase`, or `libelf`.

Failures return `Status`. The build uses `-fno-exceptions` and `-fno-rtti`, so
do not throw and do not use `std::filesystem`. Read and walk with POSIX calls.

There is no device, SoC, or vendor filter. A path is a path. Do not special-case
a camera stack, an audio calibration tree, or a face library.

## Layout

| File | Role |
| --- | --- |
| `src/main.cc` | Argument parsing. Exit 2 on usage, otherwise `Run` |
| `src/root.cc` | Classify `--root` and resolve a device path to a host path |
| `src/walk.cc` | List regular files and symlinks under one partition. Skip a symlink to `toybox` or `toybox_*`. Skip a mount from `/proc/mounts` that is strictly inside the partition. A symlink onto that mount is noted as `mount point <link> -> <target>` |
| `src/rc.cc` | The init rc subset that names a file |
| `src/elf.cc` | Little-endian ELF32 and ELF64 dynamic segment, plus path-shaped strings |
| `src/trace.cc` | Union the selected mechanisms and write the list |
| `src/util.cc` | Paths, `lstat`, and bounded reads |
| `tests/run_tests.sh` | Sibling, partition-image, and Android-tree fixtures |

## Roots

`Root::Open` realpaths only the directory the user passed. Children are
`lstat`'d. `realpath` on a child would follow a link onto the host.

Detection order for a partition `NAME`:

1. `NAME/` when it is a real directory containing a real `bin`, `etc`, `lib`,
   `lib64`, `app`, `framework`, or `firmware` (a symlink does not count).
2. `NAME/NAME/` on the same test. This is a system-as-root partition image,
   where the device's `/system` is `system/system`.
3. `NAME` as a symlink resolved inside the root. `/odm` -> `/vendor/odm` is the
   usual chroot case. The target may dangle; report it and do not invent files.
4. `system/NAME` and `system/system/NAME`, so a partition stored under the
   system image is still found.

A symlink target is a device path when it is absolute (`/vendor/...`) or
relative to the link. A target that begins with the root's host path is a path
inside the root (some dumps store host-absolute links). Any other absolute
target leaves the root and is dangling.

The output prefix is the partition name, not the host directory. Files under
`vendor/vendor/bin` are listed as `vendor/bin/...`. A folded copy-out path is
rewritten to that partition: `system/vendor` to `vendor`, `system/product` to
`product`, `system/system_ext` to `system_ext`, `vendor/odm` to `odm`, and the
`dlkm` folds the same way (`system/vendor/odm` is `odm`). These are the
`TARGET_COPY_OUT_*` values. The longer prefix wins. `Root::HostPath` tries
those stored paths when the canonical path is not a real directory, so
`Locate` finds `odm` at `vendor/odm`. Baseline lines are rewritten with the
same function before they are compared.

When two selected partitions share a host directory (odm's directory is
`vendor/odm`), the walk of the parent skips that directory so the files are
emitted once, under `odm/`. A symlink that is only the fold prefix, such as
`vendor/odm` -> `/odm` on a device with its own odm partition, is not an
entry. Folding it would emit the partition name with no file after it.

## Mechanisms

`filelist` is the default and the full set. Other mechanisms add paths. They
do not remove paths unless `--only-reached` is set, in which case a path must
carry `rc`, `static`, `ldd`, or `proc`.

`--write-baseline` is the same walk as `filelist` and exits before tracing.
`--baseline` subtracts paths. `--module-info` subtracts `installed` paths from
`module-info.json` (partition paths only) and is the set of modules the tree
can build, not the set this product installs. A path that is left out is a
`warning: filtered by baseline` line, with the module name when it came from
`module-info.json`. A shared library or `bin/` file that remains, but whose
extract-utils package name is one of those module names, is written with
`;MODULE_SUFFIX=_vendor`. `lib` and `lib64` share that name. If `<name>_vendor`
is already a source module, do not invent another suffix; warn and leave the
line unchanged. A `content` hit (same relative path, different bytes, against
`--baseline-root`) is kept anyway.

`static` resolves `DT_NEEDED` for one Android ABI. Search the runpath (with
`$ORIGIN` replaced by the referring file's directory), then that file's own
directory, then the ABI directory: `lib/` for arm and x86 (e_machine 40 and
3), `lib64/` for arm64, x86_64, and riscv64 (183, 62, and 243). Do not search
the other bitness, and do not use either directory for any other e_machine. A
vendor image often ships the unused bitness, and a DSP ELF is not an Android
userspace ABI. An absolute string is kept only when that path exists in the
root.

`ldd` is `<PT_INTERP> --list <file>`. Current bionic ignores
`LD_TRACE_LOADED_OBJECTS` and would run the program, so do not exec the file
itself. A shared object has no `PT_INTERP`; use a `linker` or `linker64` under
`system/bin` (one directory level down included) whose `e_machine` matches. On
a workstation the exec fails; say so and do not invent a closure. `proc` reads
`proc/` under the root only. `comm:` matches `/proc/pid/comm` exactly and the
executable name in `cmdline`. `comm` keeps 15 bytes, and `android.hardware.*`
share that prefix, so the prefix is a match only when cmdline cannot be read.

`rc` follows init: line continuation, quotes, one-level directory imports, the
first service of a given name, APEX rc version at most `--sdk`. `disabled` is
not a reason to drop a binary. A `${...}` path is unresolved. The `etc/init`
scan is one directory level and does not expand `${ro.hardware}`, so
`etc/init/hw/init.<hardware>.rc` is reached only when some parsed file imports
it by a literal path, or the user passes `--entry rc:PATH`. That entry follows
imports. With `--mechanism rc` or `--entries-from rc` it is added to the init
scan; otherwise it is the only rc input. A missing named file is `rc not found`.

Names that are built at runtime, and firmware that no file names, stay off the
reached set. They remain on the default file list. That is intentional.

## Tests

`make test` covers the three root layouts, baseline subtraction, content,
rc continuation, and `DT_NEEDED` for each Android ABI plus a non-Android
machine. It does not cover a live `ldd` or `proc`; those need an Android root
of the matching ABI. Extend `tests/run_tests.sh` when changing resolution or
the list format.
