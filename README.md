# proprietary-files-txt-generator

Builds a first `proprietary-files.txt` by listing files on a vendor image and,
when asked, keeping only the files a selected tracer can account for.

The default list is every regular file and symlink under `vendor/` and `odm/`.
That is the full set, including files nothing references. A copied list from
another device is only that device's set; this tool reads the image in front of
it instead. It does not assign hashes, pins, or fixups, and it has no
per-device or per-SoC rules.

Apache-2.0.

## Build

The tool does not use an AOSP tree. The host binary is static and links the
system libstdc++:

```sh
make
make test
```

`make android` builds a static binary for every ABI Android builds, for
`/data/local/tmp` on a device. `make android-arm64` builds one. The device does
not need the NDK or a dynamic libstdc++. On Debian each ABI needs its cross
g++, the matching `libc6-dev-*-cross`, and the `libstdc++-*-dev-*-cross` of
that compiler's major version:

| ABI | `make` target | Compiler |
| --- | --- | --- |
| arm | `android-arm` | `arm-linux-gnueabihf-g++` (`-march=armv7-a`, NEON, hard float) |
| arm64 | `android-arm64` | `aarch64-linux-gnu-g++` (`-march=armv8-a`) |
| x86 | `android-x86` | `i686-linux-gnu-g++` (`-march=i686` `-msse3`) |
| x86_64 | `android-x86_64` | `x86_64-linux-gnu-g++` (`-march=x86-64`) |
| riscv64 | `android-riscv64` | `riscv64-linux-gnu-g++` (`-march=rv64gc` `-mabi=lp64d`) |

When this machine already is that ABI, the host `g++` is used instead of the
cross compiler. The x86_64 baseline is the psABI baseline, so a binary built
on a newer workstation still runs on an Android emulator.

## Options

`--root` is required. A flag described as repeatable may be given more than
once. Later sections say how a value is interpreted.

| Option | What it does |
| --- | --- |
| `--root PATH` | Product output directory, partition dump, or an Android tree (`/` on a device). |
| `--partition NAME` | Partition to list. Repeatable. Any use replaces the default `vendor` and `odm`. |
| `--write-baseline` | Print the walked paths and exit, before tracing or baseline subtraction. |
| `--baseline FILE` | Paths to leave out. One relative path per line. `#` starts a comment. |
| `--module-info FILE` | `module-info.json`. Partition paths under `installed` join the baseline. |
| `--baseline-root PATH` | Tree that `--mechanism content` compares against. Required for that mechanism. |
| `--mechanism NAME` | Which source adds paths. Repeatable; the sources are unioned. Default: `filelist`. |
| `--only-reached` | Keep a path only when `rc`, `static`, `ldd`, or `proc` accounted for it. |
| `--entry SPEC` | One starting point, `kind:value`. Repeatable. Kinds are under Entries. |
| `--entries-from NAME` | A set of starting points: `rc` or `elf`. Repeatable. |
| `--sdk N` | Highest APEX rc version to read. `name.N.rc` above `N` is skipped. Default: every version. |
| `-o FILE`, `--output FILE` | Where the list is written. Default: stdout. |
| `--report FILE` | Where notes are written. Default: stderr. |
| `-h`, `--help` | Print the flags and exit. |

`static`, `ldd`, and `proc` require a starting point. That is at least one
`--entry`, or `--entries-from rc`, or `--entries-from elf`. The other
mechanisms have a starting point of their own.

## Roots

`--root` is one of three layouts. The tool picks the layout from the tree.

- Sibling directories. A product `out/target/product/<device>/` or a flat pull
  of partitions. `vendor/bin` is the device's `/vendor/bin`.
- Partition images. A system-as-root image stores `/system` at `system/system/`
  when `system/` itself has no real `bin`, `etc`, `lib`, or `lib64`. The same
  rule applies to `vendor/vendor/` and the other partitions.
- An Android tree. A running device (`--root /`) or a chroot. Absolute links
  such as `/odm` -> `/vendor/odm` are resolved inside the root. A link whose
  target leaves the root is dangling and stays unresolved. A link whose target
  is a host path under the root is a path inside the root.

`--partition` names which of those directories to list. The usual names are
`system`, `system_ext`, `product`, `vendor`, and `odm`, plus the `dlkm`
partitions. A partition folded into another is written under its own name, and
the root is searched the same way. `odm/etc/foo` is opened at
`vendor/odm/etc/foo` or `system/vendor/odm/etc/foo` when that is where the
directory actually is. The folds are `system/vendor` to `vendor`,
`system/product` to `product`, `system/system_ext` to `system_ext`, and
`vendor/odm` to `odm`. The `dlkm` partitions fold the same way, and the longer
prefix wins, so `system/vendor/odm` is `odm`. A doubled partition image
(`system/system/vendor`, `vendor/vendor/odm`) is the same fold. `--baseline`
and `--module-info` rewrite those prefixes before comparing, so a baseline
line `vendor/odm/etc/foo` filters the output line `odm/etc/foo`. A symlink
that is only that prefix, such as `vendor/odm` -> `/odm` when odm is its own
partition, is not an entry.

`lost+found` is skipped. A symlink to the toybox program (`toybox` or
`toybox_*`, such as `toybox_vendor`) is skipped; the toybox binary itself
stays. `/proc/mounts` is read on the host. A filesystem mounted strictly
inside the partition is left out of the walk, and the report names that mount
point. The partition's own mount is walked.

## Baseline

`--write-baseline` is the walked list for one tree. Pass that file as
`--baseline` when listing another tree: a path present in the file is left
out. `--mechanism content` keeps the path anyway when the same relative path
exists in `--baseline-root` and the bytes differ. Each path left out is
`warning: filtered by baseline` on the report.

`--module-info` reads the same kind of list from `module-info.json`. Every
`installed` path under `system`, `system_ext`, `product`, `vendor`, `odm`, or
a `dlkm` partition is a baseline path. The file lists every module the source
tree can install, including modules this product leaves out, so a filtered
path is one that can be built from source. The warning names the module.
Host, data, and test installs are ignored. Both `--baseline` and
`--module-info` may be set; the paths are one set.

A shared library or a `bin/` file that remains, and whose module name is
already in that file, is written with `;MODULE_SUFFIX=_vendor`. `lib` and
`lib64` copies of one library are one module, so both lines get the suffix.
The name is the `.so` stem, or the full basename under `bin/`. When
`<name>_vendor` is also a source module, the line is left unchanged and the
report says why. Other files have no module name, so they carry no suffix.

The file to pass is the merged one, `out/target/product/<product>/module-info.json`.
`m module-info` writes it. Soong also writes
`out/soong/module-info-<product>.json`; that copy has no Make modules.

```sh
proprietary-files-txt-generator --write-baseline --root <product-out> \
    --partition system --partition system_ext --partition product \
    --partition vendor --partition odm -o aosp.txt

proprietary-files-txt-generator --root <device-dump> --baseline aosp.txt \
    -o proprietary-files.txt

proprietary-files-txt-generator --root <device-dump> \
    --module-info out/target/product/<product>/module-info.json \
    -o proprietary-files.txt
```

## Entries

`--entry` names one starting file or process. `--entries-from` names a set.
`static`, `ldd`, and `proc` walk outward from those starts. `rc` uses
`service:` and `rc:` to choose which init text to read.

The value is `kind:value`. A leading `/` on a path is stripped, so
`path:vendor/bin/foo` and `path:/vendor/bin/foo` are the same file.

| Kind | What it selects |
| --- | --- |
| `path:REL` | That file, for `static`, `ldd`, or `proc`. |
| `rc:REL` | That init rc, plus each import it names with a literal path. |
| `service:NAME` | That one service from the rc set. Repeat to name another service. |
| `pid:N` | Process `N` under `proc/` in the root, for `proc`. |
| `comm:NAME` | Every process of that name, for `proc`. |

`service:` uses init's first definition of the name. A later duplicate is
reported and left unused. With any `service:` entry, the rc results are those
services alone: the other services and the `exec` lines stay out of the rc
results. `comm:` matches `/proc/<pid>/comm` exactly, and matches the executable
name in `/proc/<pid>/cmdline`. The kernel keeps 15 bytes in `comm`, and
many processes share that prefix, so a longer name uses the prefix only
when cmdline cannot be read.

`rc:REL` is how a file outside the init scan gets read. The scan is one
directory level, and a path containing `${...}` is left unresolved, so
`etc/init/hw/init.qcom.rc` is reached by naming it:

```sh
proprietary-files-txt-generator --root <device-dump> --partition vendor \
    --mechanism rc --only-reached \
    --entry rc:vendor/etc/init/hw/init.qcom.rc
```

A missing named file is `rc not found` on the report. With `--mechanism rc`
or `--entries-from rc`, the named file is added to the init scan. With
neither, the named file and its imports are the only rc input, which is
enough to seed `static`, `ldd`, or `proc`.

| `--entries-from` | What it selects |
| --- | --- |
| `rc` | Every service binary, `exec` command, and service `file` line from the init scan. |
| `elf` | Every ELF under the selected partitions. |

## Mechanisms

Names for `--mechanism`. Each one adds the paths it can account for.

| Name | What it adds |
| --- | --- |
| `filelist` | Every regular file and symlink under the selected partitions. |
| `content` | A path that also exists in `--baseline-root` and whose bytes differ. |
| `rc` | Service binaries, `exec` commands, and service `file` lines from init rc. |
| `static` | `DT_NEEDED`, `DT_RUNPATH` / `DT_RPATH`, and absolute path strings that exist. |
| `ldd` | Libraries the file's Android linker lists with `linker --list`. |
| `proc` | Files mapped or held open by the selected processes, from `proc/` in the root. |

`filelist` is the whole partition. `content` records a byte difference against
`--baseline-root`. `rc`, `static`, `ldd`, and `proc` record a path that an rc,
a binary, or a running process accounts for. `--only-reached` keeps a path
only when one of those four accounted for it.

`rc` reads `system/etc/init/hw/init.rc`, each `*.rc` directly in
`{system,system_ext,vendor,odm,product}/etc/init/`, and the highest APEX
`etc/name.N.rc` whose `N` is at most `--sdk`. An import of a directory
includes the `*.rc` files in that directory, one level down. A path
containing `${...}` is reported as an unresolved import and is left unread,
which is why `init.${ro.hardware}.rc` needs `--entry rc:`. A `disabled`
service still contributes its binary.

`static` resolves a library only for the Android ABI that names it. arm and
x86 look in `lib/`. arm64, x86_64, and riscv64 look in `lib64/`. The other
bitness is left alone, including when the image ships it unused. An ELF for
any other machine, such as a DSP, is given neither directory. `$ORIGIN` is
the referring file's directory. Big-endian ELF is reported and left
undecoded. A string scan stops at 32MiB; the file itself still counts.

`ldd` runs that file's Android linker as `linker --list`, using `PT_INTERP`
or a same-machine `linker` or `linker64` under `system/bin`. Only that linker
runs. A workstation cannot execute an Android linker; the report says so. On
a device, `--root /` can.

`proc` reads `proc/` under the root. A dump with no `proc` mounted there is
reported as such. The host's `/proc` is left untouched.

## Output

The list is one relative path per line, sorted. `--output` chooses the file;
otherwise it is stdout. A library or `bin/` file that needs a suffix is
written as `path;MODULE_SUFFIX=_vendor` on that line.

`--report` chooses the notes file; otherwise notes go to stderr. The notes
name the root layout, the host directory of each partition, dangling links,
skipped mount points, missing binaries, unresolved imports, unresolved
`DT_NEEDED`, and each path a baseline removed. After the notes, each emitted
path that a tracer accounted for is printed with those mechanism names
separated by tabs. A path found only by `filelist` is omitted from that list.

Exit 0 is success. Exit 1 is a runtime failure: the root is unusable, or
every selected partition is missing. Exit 2 is usage.
