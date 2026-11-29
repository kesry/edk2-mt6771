#!/bin/sh
# Apply the device tree work to an already-built kernel bundle.
#
# Keeping this out of build-kernel.sh means the 35 minute kernel compile stays
# cached while DTB changes (reserved-memory merge, ramoops, variants) are applied
# in seconds on every run.
#
# Usage: patch-bundle-dtb.sh <a3-kernel-boot.tar.gz> [a3.dtb source]
set -eu
SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
TAR=${1:?bundle tarball}
SRC_DTB=${2:-$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb}
LKDTB=$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb

[ -f "$TAR" ] || { echo "no bundle: $TAR" >&2; exit 1; }

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
tar -C "$WORK" -xzf "$TAR"
BOOT=$WORK/boot
[ -d "$BOOT" ] || { echo "bundle has no boot/ dir" >&2; exit 1; }

# always start from the pristine tree, never from a previously merged one
cp "$SRC_DTB" "$BOOT/a3.dtb"

if command -v dtc >/dev/null 2>&1 && [ -f "$LKDTB" ]; then
  python3 "$SELF_ROOT/Tools/mk-merge-dtb.py" "$BOOT/a3.dtb" "$LKDTB" "$BOOT/.m.dtb"
  mv "$BOOT/.m.dtb" "$BOOT/a3.dtb"
  python3 "$SELF_ROOT/Tools/mk-ramoops-dtb.py" "$BOOT/a3.dtb" "$BOOT/.r.dtb"
  mv "$BOOT/.r.dtb" "$BOOT/a3.dtb"
  echo "   a3.dtb: vendor reserved-memory + ramoops applied"
else
  echo "ERROR: dtc or lk-vendor.dtb missing" >&2
  exit 1
fi

# regenerate the variants from the merged tree
if python3 "$SELF_ROOT/Tools/mk-otg-dtb.py" "$BOOT/a3.dtb" "$BOOT/a3-otg.dtb" 2>/dev/null; then
  echo "   a3-otg.dtb built"
fi
if dtc -I dtb -O dts -o "$BOOT/.a.dts" "$BOOT/a3.dtb" 2>/dev/null; then
  sed -i 's/dr_mode = "peripheral"/dr_mode = "host"/' "$BOOT/.a.dts"
  dtc -I dts -O dtb -o "$BOOT/a3-host.dtb" "$BOOT/.a.dts" 2>/dev/null && echo "   a3-host.dtb built"
  rm -f "$BOOT/.a.dts"
fi

tar -C "$WORK" --mtime=@0 --owner=0 --group=0 --numeric-owner --sort=name \
    -czf "$TAR.new" .
mv "$TAR.new" "$TAR"
ls -l "$BOOT/a3.dtb" "$BOOT/a3-otg.dtb" "$BOOT/a3-host.dtb" 2>/dev/null || true
echo "== bundle patched: $TAR =="
