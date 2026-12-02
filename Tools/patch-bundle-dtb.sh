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
# Prefer the DTB built by build-kernel.sh from our patched source: it carries
# the CONSYS reset/memory/supply wiring the cosmo WiFi stack needs. The stock
# blob is only a fallback for bundles produced by older scripts.
if [ -n "${2:-}" ] && [ -f "$2" ]; then
  SRC_DTB="$2"
else
  SRC_DTB=""
fi
LKDTB=$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb

[ -f "$TAR" ] || { echo "no bundle: $TAR" >&2; exit 1; }
[ -f "$LKDTB" ] || { echo "missing $LKDTB" >&2; exit 1; }

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
tar -C "$WORK" -xzf "$TAR"
BOOT=$WORK/boot
[ -d "$BOOT" ] || { echo "bundle has no boot/ dir" >&2; exit 1; }

# Always start from an unmerged tree. When no explicit SRC_DTB was given,
# use the bundle's own DTB (built from our source) rather than the stock blob.
if [ -z "$SRC_DTB" ]; then
  [ -f "$BOOT/a3.dtb" ] || { echo "bundle has no a3.dtb and no pristine DTB given" >&2; exit 1; }
  echo "using the bundle's own DTB as the pristine tree"
else
  cp "$SRC_DTB" "$BOOT/a3.dtb"
fi

# Binary FDT merge (no dtc): vendor reserved-memory + our own ramoops region.
# Done in node so the same code can be run and checked outside CI.
node "$SELF_ROOT/Tools/fdt_merge.js" "$BOOT/a3.dtb" "$LKDTB" "$BOOT/.merged.dtb"
mv "$BOOT/.merged.dtb" "$BOOT/a3.dtb"

# The experimental mt8183.dtsi-based tree needs the same LK carve-outs. Without
# them the kernel allocates into regions LK, ATF and the modem still own, which
# is exactly the early-boot reboot the flat tree avoids.
if [ -f "$BOOT/a3-mainline.dtb" ]; then
  node "$SELF_ROOT/Tools/fdt_merge.js" "$BOOT/a3-mainline.dtb" "$LKDTB" "$BOOT/.mainline-merged.dtb"
  mv "$BOOT/.mainline-merged.dtb" "$BOOT/a3-mainline.dtb"
  echo "   a3-mainline.dtb merged with the LK reserved-memory map"
fi


# A/B reference: the known-good tree the 6.12 kernel booted with (the vendor blob
# with the port patches applied) plus the same LK merge. Lets a boot failure be
# split into "device tree" vs "kernel" without rebuilding anything.
BLOB=$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb
if [ -f "$BLOB" ]; then
  cp "$BLOB" "$BOOT/.stock.dtb"
  node "$SELF_ROOT/Tools/fdt_merge.js" "$BOOT/.stock.dtb" "$LKDTB" "$BOOT/a3-stock.dtb"
  rm -f "$BOOT/.stock.dtb"
  echo "   a3-stock.dtb staged (known-good 6.12 tree + LK merge)"
fi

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
