#!/bin/sh
# Exercises root shapes and the mechanisms that do not need a device.
set -eu

if [ "$#" -ne 1 ]; then
    echo "usage: run_tests.sh BINARY" >&2
    exit 2
fi

BIN=$1
HERE=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
TMP=$(mktemp -d)
HIDDEN=
cleanup() {
    if [ -n "$HIDDEN" ]; then
        umount "$HIDDEN" 2>/dev/null || true
    fi
    rm -rf "$TMP"
}
trap cleanup EXIT
fail=0

# Keep mechanism notes out of the test log unless a command names its own report.
gen() {
    for arg in "$@"; do
        if [ "$arg" = "--report" ]; then
            "$BIN" "$@"
            return
        fi
    done
    "$BIN" "$@" --report "$TMP/report.txt"
}

check() {
    name=$1
    want=$2
    got=$3
    if [ "$want" = "$got" ]; then
        echo "ok  $name"
    else
        echo "FAIL $name" >&2
        echo "want:" >&2
        printf '%s\n' "$want" >&2
        echo "got:" >&2
        printf '%s\n' "$got" >&2
        fail=1
    fi
}

# Sibling partition directories, as in a product out directory or a flat pull.
sib=$TMP/sibling
mkdir -p "$sib/system/bin" "$sib/vendor/bin" "$sib/vendor/etc" "$sib/odm/etc"
echo system > "$sib/system/bin/sh"
echo vendor > "$sib/vendor/bin/a"
echo toybox > "$sib/vendor/bin/toybox_vendor"
ln -s toybox_vendor "$sib/vendor/bin/ls"
ln -s /system/bin/toybox "$sib/vendor/bin/sh"
echo cfg > "$sib/vendor/etc/keep.cfg"
echo odm > "$sib/odm/etc/b"
ln -s /vendor "$sib/system/vendor"
ln -s /etc/hostname "$sib/vendor/bin/escape"

got=$(gen --root "$sib")
want=$(printf '%s\n' odm/etc/b vendor/bin/a vendor/bin/escape vendor/bin/toybox_vendor \
    vendor/etc/keep.cfg)
check sibling "$want" "$got"

mkdir -p "$sib/vendor/etc/init"
echo 'service vendor.ls /vendor/bin/ls' > "$sib/vendor/etc/init/ls.rc"
got=$(gen --root "$sib" --mechanism rc --only-reached --entries-from rc)
check sibling-toybox-rc "" "$got"

mnt=$TMP/mounted
mkdir -p "$mnt/vendor/bin" "$mnt/vendor/extra/data" "$mnt/vendor/payload"
echo bin > "$mnt/vendor/bin/a"
echo payload > "$mnt/vendor/payload/file"
echo hidden > "$mnt/vendor/extra/data/secret"
if unshare -m -r true 2>/dev/null; then
    got=$(unshare -m -r sh -c '
        mount --bind "$1/vendor/extra/data" "$1/vendor/payload"
        "$2" --root "$1" --partition vendor --report /dev/null
    ' sh "$mnt" "$BIN")
    want=$(printf '%s\n' vendor/bin/a vendor/extra/data/secret)
    check mount-skip "$want" "$got"
else
    echo "ok  mount-skip-skipped"
fi

got=$(gen --root "$sib" --write-baseline --partition system)
want=$(printf '%s\n' system/bin/sh)
check sibling-system "$want" "$got"

# /vendor/odm -> /odm is the dedicated partition, not a file named odm.
alias=$TMP/alias
mkdir -p "$alias/vendor/bin" "$alias/odm/etc"
echo vendor > "$alias/vendor/bin/a"
echo odm > "$alias/odm/etc/b"
ln -s /odm "$alias/vendor/odm"
got=$(gen --root "$alias" --partition vendor --partition odm)
want=$(printf '%s\n' odm/etc/b vendor/bin/a)
check partition-alias "$want" "$got"

fold=$TMP/fold
mkdir -p "$fold/system/bin" "$fold/system/product/etc" "$fold/system/vendor/odm/etc" \
    "$fold/vendor/odm/etc" "$fold/vendor/bin"
echo sh > "$fold/system/bin/sh"
echo product > "$fold/system/product/etc/a"
echo from-system > "$fold/system/vendor/odm/etc/b"
echo from-vendor > "$fold/vendor/odm/etc/c"
echo vendor > "$fold/vendor/bin/a"
got=$(gen --root "$fold" --partition system --partition vendor)
want=$(printf '%s\n' odm/etc/b odm/etc/c product/etc/a system/bin/sh vendor/bin/a)
check fold "$want" "$got"

printf '%s\n' 'system/vendor/odm/etc/b' 'vendor/odm/etc/c' > "$TMP/fold-baseline.txt"
got=$(gen --root "$fold" --partition system --partition vendor --baseline "$TMP/fold-baseline.txt" \
    --report "$TMP/fold-baseline.report")
want=$(printf '%s\n' product/etc/a system/bin/sh vendor/bin/a)
check fold-baseline "$want" "$got"
if ! grep -q 'warning: filtered by baseline: odm/etc/b$' "$TMP/fold-baseline.report" ||
    ! grep -q 'warning: filtered by baseline: odm/etc/c$' "$TMP/fold-baseline.report"; then
    echo "FAIL fold-baseline-warning" >&2
    fail=1
else
    echo "ok  fold-baseline-warning"
fi

got=$(gen --root "$fold" --partition odm --report "$TMP/fold-odm.report")
want=$(printf '%s\n' odm/etc/c)
check fold-locate-odm "$want" "$got"
if ! grep -q 'partition odm at .*/vendor/odm$' "$TMP/fold-odm.report"; then
    echo "FAIL fold-locate-odm-report" >&2
    cat "$TMP/fold-odm.report" >&2
    fail=1
else
    echo "ok  fold-locate-odm-report"
fi

got=$(gen --root "$fold" --partition product --report "$TMP/fold-product.report")
want=$(printf '%s\n' product/etc/a)
check fold-locate-product "$want" "$got"
if ! grep -q 'partition product at .*/system/product$' "$TMP/fold-product.report"; then
    echo "FAIL fold-locate-product-report" >&2
    cat "$TMP/fold-product.report" >&2
    fail=1
else
    echo "ok  fold-locate-product-report"
fi

# A system-as-root image stores /system at system/system.
img=$TMP/images
mkdir -p "$img/system/system/bin" "$img/vendor/vendor/bin"
echo sh > "$img/system/system/bin/sh"
ln -s system/bin "$img/system/bin"
echo vendor > "$img/vendor/vendor/bin/a"
got=$(gen --root "$img" --partition system --partition vendor)
want=$(printf '%s\n' system/bin/sh vendor/bin/a)
check images "$want" "$got"

# Android mount tree. /odm -> /vendor/odm is a real directory here, and the
# same link dangles in the next tree.
tree=$TMP/tree
mkdir -p "$tree/system/bin" "$tree/vendor/bin" "$tree/vendor/odm/etc" "$tree/vendor/etc/init"
echo init > "$tree/init"
ln -s /system/bin "$tree/bin"
echo vendor > "$tree/vendor/bin/a"
echo cfg > "$tree/vendor/etc/keep.cfg"
echo odm > "$tree/vendor/odm/etc/b"
ln -s /vendor/odm "$tree/odm"
cat > "$tree/vendor/etc/init/foo.rc" <<'EOF'
service vendor.foo /vendor/bin/foo \
    arg
    disabled
    file /vendor/etc/keep.cfg 0644

import /vendor/etc/init/extra.rc
EOF
echo 'service vendor.extra /vendor/bin/extra' > "$tree/vendor/etc/init/extra.rc"
python3 "$HERE/make_elf.py" 2 183 libneeded.so '$ORIGIN/../lib64' "$tree/vendor/bin/foo" /vendor/etc/keep.cfg
mkdir -p "$tree/vendor/lib64"
echo lib > "$tree/vendor/lib64/libneeded.so"
echo extra > "$tree/vendor/bin/extra"
ln -s "$tree/vendor/bin/a" "$tree/vendor/bin/abs"
echo unused > "$tree/vendor/etc/unused.txt"
# 32-bit and 64-bit copies. A 32-bit referrer must not take the 64-bit one.
mkdir -p "$tree/vendor/lib"
echo l32 > "$tree/vendor/lib/libonly.so"
echo l64 > "$tree/vendor/lib64/libonly.so"
python3 "$HERE/make_elf.py" 1 3 libonly.so '$ORIGIN' "$tree/vendor/bin/foo32"

got=$(gen --root "$tree")
want=$(printf '%s\n' \
    odm/etc/b \
    vendor/bin/a \
    vendor/bin/abs \
    vendor/bin/extra \
    vendor/bin/foo \
    vendor/bin/foo32 \
    vendor/etc/init/extra.rc \
    vendor/etc/init/foo.rc \
    vendor/etc/keep.cfg \
    vendor/etc/unused.txt \
    vendor/lib/libonly.so \
    vendor/lib64/libneeded.so \
    vendor/lib64/libonly.so)
check tree-full "$want" "$got"

got=$(gen --root "$tree" --mechanism rc --only-reached --entries-from rc --report "$TMP/rc.txt")
want=$(printf '%s\n' vendor/bin/extra vendor/bin/foo vendor/etc/keep.cfg)
check rc "$want" "$got"

# etc/init/hw is outside the one-level scan. A named rc is parsed, and so is
# an import it names with a literal path.
mkdir -p "$tree/vendor/etc/init/hw"
echo qcom > "$tree/vendor/bin/qcom"
echo target > "$tree/vendor/bin/target"
cat > "$tree/vendor/etc/init/hw/init.qcom.rc" <<'EOF'
import /vendor/etc/init/hw/init.target.rc
import /vendor/etc/init/hw/init.missing.rc
service vendor.qcom /vendor/bin/qcom
EOF
echo 'service vendor.target /vendor/bin/target' > "$tree/vendor/etc/init/hw/init.target.rc"

got=$(gen --root "$tree" --mechanism rc --only-reached --entries-from rc)
check rc-skips-hw "$want" "$got"

got=$(gen --root "$tree" --mechanism rc --only-reached \
    --entry rc:/vendor/etc/init/hw/init.qcom.rc --report "$TMP/rc-named.txt")
want=$(printf '%s\n' vendor/bin/extra vendor/bin/foo vendor/bin/qcom vendor/bin/target \
    vendor/etc/keep.cfg)
check rc-named "$want" "$got"
if ! grep -q 'unresolved import vendor/etc/init/hw/init.missing.rc' "$TMP/rc-named.txt"; then
    echo "FAIL rc-named-import" >&2
    fail=1
else
    echo "ok  rc-named-import"
fi

got=$(gen --root "$tree" --mechanism static --only-reached \
    --entry rc:vendor/etc/init/hw/init.qcom.rc)
want=$(printf '%s\n' vendor/bin/qcom vendor/bin/target)
check rc-named-only "$want" "$got"

got=$(gen --root "$tree" --mechanism rc --only-reached \
    --entry rc:vendor/etc/init/no-such.rc --report "$TMP/rc-missing.txt")
want=$(printf '%s\n' vendor/bin/extra vendor/bin/foo vendor/etc/keep.cfg)
check rc-missing-keeps-scan "$want" "$got"
if ! grep -q 'rc not found: vendor/etc/init/no-such.rc' "$TMP/rc-missing.txt"; then
    echo "FAIL rc-missing-note" >&2
    fail=1
else
    echo "ok  rc-missing-note"
fi

# comm keeps 15 bytes. Two android.hardware.* processes share that prefix.
# cmdline tells them apart.
procroot=$TMP/procroot
mkdir -p "$procroot/vendor/bin/hw" "$procroot/proc/1" "$procroot/proc/2"
echo foo > "$procroot/vendor/bin/hw/android.hardware.foo"
echo km > "$procroot/vendor/bin/hw/android.hardware.keymaster@4.1-service-qti"
printf 'android.hardwar\n' > "$procroot/proc/1/comm"
printf 'android.hardware.foo\0' > "$procroot/proc/1/cmdline"
printf '%s\n' '7f000000-7f001000 r-xp 00000000 00:00 1 /vendor/bin/hw/android.hardware.foo' \
    > "$procroot/proc/1/maps"
printf 'keymaster@4.1-s\n' > "$procroot/proc/2/comm"
printf 'android.hardware.keymaster@4.1-service-qti\0' > "$procroot/proc/2/cmdline"
printf '%s\n' '7f000000-7f001000 r-xp 00000000 00:00 1 /vendor/bin/hw/android.hardware.keymaster@4.1-service-qti' \
    > "$procroot/proc/2/maps"
got=$(gen --root "$procroot" --partition vendor --mechanism proc --only-reached \
    --entry comm:android.hardware.keymaster@4.1-service-qti)
want=$(printf '%s\n' vendor/bin/hw/android.hardware.keymaster@4.1-service-qti)
check proc-comm "$want" "$got"

got=$(gen --root "$tree" --mechanism static --only-reached \
    --entry path:vendor/bin/foo --report "$TMP/static.txt")
want=$(printf '%s\n' vendor/bin/foo vendor/etc/keep.cfg vendor/lib64/libneeded.so)
check static64 "$want" "$got"

got=$(gen --root "$tree" --mechanism static --only-reached --entry path:vendor/bin/foo32)
want=$(printf '%s\n' vendor/bin/foo32 vendor/lib/libonly.so)
check static32 "$want" "$got"

# Each Android ABI resolves into its own bitness directory. A DSP ELF is neither.
abi=$TMP/abi
mkdir -p "$abi/vendor/bin" "$abi/vendor/lib" "$abi/vendor/lib64"
echo l32 > "$abi/vendor/lib/libneeded.so"
echo l64 > "$abi/vendor/lib64/libneeded.so"
check_abi() {
    cls=$1
    mach=$2
    name=$3
    wantlib=$4
    python3 "$HERE/make_elf.py" "$cls" "$mach" libneeded.so '$ORIGIN' "$abi/vendor/bin/$name"
    got=$(gen --root "$abi" --mechanism static --only-reached --entry "path:vendor/bin/$name")
    if [ -n "$wantlib" ]; then
        want=$(printf '%s\n' "vendor/bin/$name" "vendor/$wantlib/libneeded.so")
    else
        want=$(printf '%s\n' "vendor/bin/$name")
    fi
    check "abi-$name" "$want" "$got"
}
check_abi 1 40 arm lib
check_abi 2 183 arm64 lib64
check_abi 1 3 x86 lib
check_abi 2 62 x86_64 lib64
check_abi 2 243 riscv64 lib64
check_abi 1 164 hexagon ""
if ! grep -q 'not an Android ABI' "$TMP/report.txt"; then
    echo "FAIL abi-hexagon-note" >&2
    fail=1
else
    echo "ok  abi-hexagon-note"
fi

printf '%s\n' vendor/etc/unused.txt '# comment' > "$TMP/baseline.txt"
got=$(gen --root "$tree" --baseline "$TMP/baseline.txt" --report "$TMP/baseline.report")
want=$(printf '%s\n' \
    odm/etc/b \
    vendor/bin/a \
    vendor/bin/abs \
    vendor/bin/extra \
    vendor/bin/foo \
    vendor/bin/foo32 \
    vendor/bin/qcom \
    vendor/bin/target \
    vendor/etc/init/extra.rc \
    vendor/etc/init/foo.rc \
    vendor/etc/init/hw/init.qcom.rc \
    vendor/etc/init/hw/init.target.rc \
    vendor/etc/keep.cfg \
    vendor/lib/libonly.so \
    vendor/lib64/libneeded.so \
    vendor/lib64/libonly.so)
check baseline "$want" "$got"
if ! grep -q 'warning: filtered by baseline: vendor/etc/unused.txt$' "$TMP/baseline.report"; then
    echo "FAIL baseline-warning" >&2
    fail=1
else
    echo "ok  baseline-warning"
fi

cat > "$TMP/module-info.json" <<'EOF'
{
  "libneeded": {
    "module_name": "libneeded",
    "installed": [
      "out/target/product/dev/vendor/lib64/libneeded.so",
      "out/host/linux-x86/bin/not-a-partition"
    ]
  },
  "unused_etc": {
    "installed": ["out/target/product/dev/data/nativetest/unused.txt"]
  }
}
EOF
got=$(gen --root "$tree" --module-info "$TMP/module-info.json" --report "$TMP/module-info.report")
want=$(printf '%s\n' \
    odm/etc/b \
    vendor/bin/a \
    vendor/bin/abs \
    vendor/bin/extra \
    vendor/bin/foo \
    vendor/bin/foo32 \
    vendor/bin/qcom \
    vendor/bin/target \
    vendor/etc/init/extra.rc \
    vendor/etc/init/foo.rc \
    vendor/etc/init/hw/init.qcom.rc \
    vendor/etc/init/hw/init.target.rc \
    vendor/etc/keep.cfg \
    vendor/etc/unused.txt \
    vendor/lib/libonly.so \
    vendor/lib64/libonly.so)
check module-info "$want" "$got"
if ! grep -q 'warning: filtered by baseline: vendor/lib64/libneeded.so (libneeded)$' \
    "$TMP/module-info.report"; then
    echo "FAIL module-info-warning" >&2
    cat "$TMP/module-info.report" >&2
    fail=1
else
    echo "ok  module-info-warning"
fi

mkdir -p "$tree/vendor/lib/rfsa/adsp"
echo skel > "$tree/vendor/lib/rfsa/adsp/libneeded.so"
cat > "$TMP/suffix.json" <<'EOF'
{
  "libneeded": {
    "installed": ["out/target/product/dev/system/lib64/libneeded.so"]
  },
  "foo": {
    "installed": ["out/target/product/dev/system/bin/foo"]
  },
  "keep": {
    "installed": ["out/target/product/dev/system/etc/keep"]
  }
}
EOF
got=$(gen --root "$tree" --module-info "$TMP/suffix.json" --report "$TMP/suffix.report")
for line in \
    'vendor/lib64/libneeded.so;MODULE_SUFFIX=_vendor' \
    'vendor/bin/foo;MODULE_SUFFIX=_vendor' \
    'vendor/etc/keep.cfg' \
    'vendor/lib64/libonly.so' \
    'vendor/lib/rfsa/adsp/libneeded.so'
 do
    if ! printf '%s\n' "$got" | grep -F -x -q "$line"; then
        echo "FAIL module-suffix ($line)" >&2
        printf '%s\n' "$got" >&2
        fail=1
    else
        echo "ok  module-suffix ($line)"
    fi
done

cat > "$TMP/suffix-clash.json" <<'EOF'
{
  "libneeded": {
    "installed": ["out/target/product/dev/system/lib64/libneeded.so"]
  },
  "libneeded_vendor": {
    "installed": ["out/target/product/dev/system/lib64/libneeded_vendor.so"]
  }
}
EOF
got=$(gen --root "$tree" --module-info "$TMP/suffix-clash.json" --report "$TMP/suffix-clash.report")
if printf '%s\n' "$got" | grep -F -x -q 'vendor/lib64/libneeded.so;MODULE_SUFFIX=_vendor'; then
    echo "FAIL module-suffix-clash" >&2
    fail=1
elif ! grep -q 'warning: not suffixing vendor/lib64/libneeded.so; source module libneeded_vendor already exists' \
    "$TMP/suffix-clash.report"; then
    echo "FAIL module-suffix-clash-warning" >&2
    cat "$TMP/suffix-clash.report" >&2
    fail=1
else
    echo "ok  module-suffix-clash"
fi

base=$TMP/base
mkdir -p "$base/vendor/etc"
echo other > "$base/vendor/etc/keep.cfg"
echo same > "$tree/vendor/etc/same.txt"
echo same > "$base/vendor/etc/same.txt"
got=$(gen --root "$tree" --baseline-root "$base" --mechanism content)
want=$(printf '%s\n' vendor/etc/keep.cfg)
check content "$want" "$got"

dangle=$TMP/dangle
mkdir -p "$dangle/system/bin" "$dangle/vendor/bin"
echo init > "$dangle/init"
ln -s /system/bin "$dangle/bin"
echo vendor > "$dangle/vendor/bin/a"
ln -s /vendor/odm "$dangle/odm"
got=$(gen --root "$dangle" --report "$TMP/dangle.txt")
want=$(printf '%s\n' vendor/bin/a)
check dangling "$want" "$got"
if ! grep -q 'dangles' "$TMP/dangle.txt"; then
    echo "FAIL dangling-note" >&2
    fail=1
else
    echo "ok  dangling-note"
fi

# A link whose target is an absolute host path stays inside the root only when
# that path is under the root. /etc/hostname must not be opened as a hit.
if grep -q 'etc/hostname' "$TMP/static.txt"; then
    echo "FAIL no-host-escape" >&2
    fail=1
else
    echo "ok  no-host-escape"
fi

if gen --mechanism static --root "$tree" >/dev/null 2>"$TMP/usage.txt"; then
    echo "FAIL usage-static" >&2
    fail=1
else
    echo "ok  usage-static"
fi

if gen --root "$TMP/missing" >/dev/null 2>"$TMP/missing.txt"; then
    echo "FAIL missing-root" >&2
    fail=1
else
    echo "ok  missing-root"
fi

got=$(gen --root "$tree" --mechanism ldd --entry path:vendor/bin/foo --report "$TMP/ldd.txt" \
    --only-reached || true)
if ! grep -q 'no Android linker matches' "$TMP/ldd.txt"; then
    echo "FAIL ldd-host" >&2
    cat "$TMP/ldd.txt" >&2
    fail=1
else
    echo "ok  ldd-host"
fi

exit "$fail"
