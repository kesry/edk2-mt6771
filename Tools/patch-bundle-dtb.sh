#!/bin/sh
# Apply the device tree work to an already-built kernel bundle.
#
# Kept out of build-kernel.sh so the 35 minute kernel compile stays cached while
# DTB changes are applied in seconds on every run.
#
# Usage: patch-bundle-dtb.sh <a3-kernel-boot.tar.gz> [pristine a3.dtb]
set -eu
SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
TAR=${1:?bundle tarball}
SRC_DTB=${2:-$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb}
LKDTB=$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb

[ -f "$TAR" ] || { echo "no bundle: $TAR" >&2; exit 1; }
[ -f "$LKDTB" ] || { echo "missing $LKDTB" >&2; exit 1; }

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
tar -C "$WORK" -xzf "$TAR"
BOOT=$WORK/boot
[ -d "$BOOT" ] || { echo "bundle has no boot/ dir" >&2; exit 1; }

# always start from the pristine tree, never from a previously merged one
cp "$SRC_DTB" "$BOOT/a3.dtb"

# Binary FDT merge (no dtc): vendor reserved-memory + our own ramoops region.
# Done in node so the same code can be run and checked outside CI.
node "$SELF_ROOT/Tools/fdt_merge.js" "$BOOT/a3.dtb" "$LKDTB" "$BOOT/.merged.dtb"
mv "$BOOT/.merged.dtb" "$BOOT/a3.dtb"

# Variants are derived from the merged tree with dtc (simple textual edits).
if command -v dtc >/dev/null 2>&1; then
  if python3 "$SELF_ROOT/Tools/mk-otg-dtb.py" "$BOOT/a3.dtb" "$BOOT/a3-otg.dtb" >/dev/null 2>&1; then
    echo "   a3-otg.dtb built"
  fi
  if dtc -I dtb -O dts -o "$BOOT/.a.dts" "$BOOT/a3.dtb" 2>/dev/null; then
    sed -i 's/dr_mode = "peripheral"/dr_mode = "host"/' "$BOOT/.a.dts"
    dtc -I dts -O dtb -o "$BOOT/a3-host.dtb" "$BOOT/.a.dts" 2>/dev/null && echo "   a3-host.dtb built"
    rm -f "$BOOT/.a.dts"
  fi
else
  echo "   WARNING: dtc missing, variants not rebuilt"
fi

tar -C "$WORK" --mtime=@0 --owner=0 --group=0 --numeric-owner --sort=name \
    -czf "$TAR.new" .
mv "$TAR.new" "$TAR"
echo "== bundle patched: $TAR =="
