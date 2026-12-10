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

## Roots

`--root` is one of three layouts. The tool picks the layout from the tree.

- Sibling directories. A product `out/target/product/<device>/` or a flat pull
  of partitions. `vendor/bin` is the device's `/vendor/bin`.
- Partition images. A system-as-root image stores `/system` at `system/system/`
  when `system/` itself has no real `bin`, `etc`, `lib`, or `lib64`. The same
  rule applies to `vendor/vendor/` and the other partitions.
- An Android tree. A running device (`--root /`) or a chroot. Absolute links
  such as `/odm` -> `/vendor/odm` are resolved inside the root. A link that
  points outside the root is dangling; it is never followed onto the host. A
  link that points at a host path under the root is treated as a path inside
  the root.

`--partition NAME` replaces the default `vendor` plus `odm`. Repeat it for
`system`, `system_ext`, `product`, or any other directory that is a partition.
A partition folded into another is written under its own name, and the root
is searched the same way. `odm/etc/foo` is opened at `vendor/odm/etc/foo` or
`system/vendor/odm/etc/foo` when that is where the directory actually is.
`system/vendor` is `vendor`, `system/product` is `product`, `system/system_ext`
is `system_ext`, and `vendor/odm` is `odm`. The `dlkm` partitions fold the same
way (`system/vendor/odm` is `odm`, not `vendor/odm`). A doubled partition image
(`system/system/vendor`, `vendor/vendor/odm`) is the same fold. `--baseline`
and `--module-info` rewrite those prefixes before comparing, so
`vendor/odm/etc/foo` filters `odm/etc/foo`. `lost+found` is skipped. A symlink to the toybox program (`toybox` or
`toybox_*`, such as `toybox_vendor`) is skipped; the toybox binary itself
stays. `/proc/mounts` is read, and a filesystem mounted inside the partition
is not walked. The partition's own mount is still walked. The report names
each skipped mount point.

## Baseline

`--write-baseline` prints the walked list and exits. That list is the file to
pass as `--baseline` for a later tree: paths in the baseline are left out,
except where `--mechanism content` shows the same path with different bytes.
Each path left out is reported as `warning: filtered by baseline`. Baseline
lines are one relative path each. `#` starts a comment.

`--module-info` reads `module-info.json`. Every `installed` path under a
partition (`system`, `system_ext`, `product`, `vendor`, `odm`, and the `dlkm`
partitions) is a baseline path. That list is every module the tree can install,
not only the modules this product installs, so a filtered path is one that can
be built from source. The warning names the module. Host, data, and test
installs are ignored.

A shared library or a `bin/` file whose module name is already one of those
modules gets `;MODULE_SUFFIX=_vendor`. `lib` and `lib64` copies of one library
are one module, so both lines get it. The name is the `.so` stem, or the full
basename under `bin/`. If `<name>_vendor` is also a source module, the line is
left unchanged and the report says why. Other files are copied without a
module name, so they are not suffixed.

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

## Mechanisms

Repeat `--mechanism`. With none, the mechanism is `filelist`. Selected
mechanisms are unioned: adding one does not drop files found by another.
`--only-reached` is the accuracy cut. It keeps a path only when `rc`, `static`,
`ldd`, or `proc` accounted for it.

| Name | What it adds |
| --- | --- |
| `filelist` | Every file and symlink under the selected partitions |
| `content` | Same path in `--baseline-root`, different bytes |
| `rc` | Service binaries, `exec` commands, and service `file` lines from init rc |
| `static` | `DT_NEEDED`, `DT_RUNPATH` / `DT_RPATH`, and absolute path strings that exist |
| `ldd` | What the Android linker prints for `LD_TRACE_LOADED_OBJECTS` |
| `proc` | `/proc/<pid>/maps` and open fds, read inside the root |

`static`, `ldd`, and `proc` need a starting point: `--entry`, or
`--entries-from rc`, or `--entries-from elf`.

`--entry path:vendor/bin/foo` starts at that file. `rc:vendor/etc/init/hw/init.qcom.rc`
parses that file and the imports it names. A leading `/` is ignored. `service:name`
limits `rc` to that service (init's first definition; a later duplicate is reported,
not used). `pid:N` and `comm:name` are for `proc`. `comm` also matches the executable
name, because the kernel keeps only 15 bytes in `/proc/pid/comm`.
`--entries-from rc` starts from
every service init would load. `--entries-from elf` starts from every ELF under
the selected partitions.

`rc` reads `/system/etc/init/hw/init.rc`, each `/{system,system_ext,vendor,odm,product}/etc/init/*.rc`,
and the highest APEX `etc/*.N.rc` whose `N` is at most `--sdk`. A directory
import is one level. `${property}` paths are reported and not expanded, so
`init.${ro.hardware}.rc` is not opened unless `--entry rc:` names the file.
The `etc/init` scan is one level, so `etc/init/hw/*.rc` is not opened either
unless a parsed file imports it or `--entry rc:` names it. With `--mechanism rc`
or `--entries-from rc`, a named file is added to that scan. Without either, the
named file and its imports are the only rc input, which is enough to seed
`static`, `ldd`, or `proc`. A missing named file is `rc not found`.
`disabled` does not drop a binary.

`static` resolves a library only for the Android ABI that names it. arm and x86
look in `lib/`. arm64, x86_64, and riscv64 look in `lib64/`. The other bitness
is left alone, including when the image ships it unused. An ELF for any other
machine, such as a DSP, is not given either directory. `$ORIGIN` is the
referring file's directory. Big-endian ELF is reported and not decoded. A
string scan stops at 32MiB; the file is still eligible for the list.

`ldd` runs that file's Android linker as `linker --list`, using `PT_INTERP`
or a same-machine `linker`/`linker64` under `system/bin`. It does not exec the
file and it does not run the host `ldd`. A workstation cannot execute an
Android linker, and the report says so. On a device, `--root /` can.

`proc` reads `proc/` under the root. A dump with no mounted proc is reported,
not filled in from the host.

## Output

The list goes to stdout, or to `--output`. Notes go to stderr, or to
`--report`: which root layout was detected, where each partition was found,
dangling links, missing binaries, unresolved imports, and unresolved
`DT_NEEDED`. Exit 0 is success, 1 is a runtime failure (the root is unusable,
or every selected partition is missing), 2 is usage.
