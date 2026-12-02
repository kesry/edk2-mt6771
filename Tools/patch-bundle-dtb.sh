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
# The default board tree is the vendor blob (Platform/OPPO/A3Pkg/Blob/
# a3-v186-tgpio.dtb): it is the tree the 6.12 kernel boots with, carrying the
# 29 mainline compatibles and the rewritten clock/div properties that the
# decompiled mt6771-oppo-a3.dts lost. We add the CONSYS supplies to it here.
# The DTB compiled from our own DTS is shipped as a3-custom.dtb for comparison.
# An explicit second argument still overrides the base tree.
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

# Keep the DTB compiled from our own DTS as a3-custom.dtb, then build a3.dtb
# from the known-good base tree.
BLOB=$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb
if [ -f "$BOOT/a3.dtb" ]; then
  mv "$BOOT/a3.dtb" "$BOOT/a3-custom.dtb"
  echo "   compiled DTS kept as a3-custom.dtb"
fi
if [ -n "$SRC_DTB" ]; then
  cp "$SRC_DTB" "$BOOT/a3.dtb"
  echo "   base tree: $SRC_DTB"
elif [ -f "$BLOB" ]; then
  cp "$BLOB" "$BOOT/a3.dtb"
  echo "   base tree: known-good vendor blob (a3-v186-tgpio.dtb)"
elif [ -f "$BOOT/a3-custom.dtb" ]; then
  cp "$BOOT/a3-custom.dtb" "$BOOT/a3.dtb"
  echo "   WARNING: no vendor blob, falling back to the compiled tree"
else
  echo "no base device tree available" >&2; exit 1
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
if [ -f "$BLOB" ]; then
  cp "$BLOB" "$BOOT/.stock.dtb"
  # NO_CONSYS_WIRING / NO_MMC_TIMING keep this tree exactly what 6.12 boots with,
  # so an A/B against a3.dtb isolates the supply and eMMC-timing injections.
  NO_CONSYS_WIRING=1 NO_MMC_TIMING=1 node "$SELF_ROOT/Tools/fdt_merge.js" "$BOOT/.stock.dtb" "$LKDTB" "$BOOT/a3-stock.dtb"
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
