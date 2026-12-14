#!/bin/sh
# Apply the device tree work to an already-built kernel bundle.
#
# Kept out of build-kernel.sh so the kernel compile stays cached while DTB
# changes are applied in seconds on every run.
#
# Usage: patch-bundle-dtb.sh <a3-kernel-boot.tar.gz> [pristine a3.dtb]
#
# The bundle ends up with exactly one device tree, boot/a3.dtb:
#
#   vendor blob (a3-v186-tgpio.dtb)
#     + LK reserved-memory carve-outs (fdt_merge.js)
#     + the CONSYS supplies, eMMC timing and Wi-Fi NVRAM wiring (fdt_merge.js)
#
# a3-custom.dtb, a3-stock.dtb, a3-otg.dtb, a3-host.dtb and a3-mainline.dtb used to
# be staged alongside it for comparison and A/B work. They are gone: the booted
# tree was the only one that mattered, and having five files with similar names in
# /boot made it far too easy to test against the wrong one.
set -eu
SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
TAR=${1:?bundle tarball}
# The board tree is the vendor blob (Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb):
# it is the tree the 6.12 kernel boots with, carrying the 29 mainline compatibles
# and the rewritten clock/div properties that the decompiled
# mt6771-oppo-a3.dts lost. An explicit second argument still overrides it.
if [ -n "${2:-}" ] && [ -f "$2" ]; then
  SRC_DTB="$2"
else
  SRC_DTB=""
fi
LKDTB=$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb
BLOB=$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb

[ -f "$TAR" ] || { echo "no bundle: $TAR" >&2; exit 1; }
[ -f "$LKDTB" ] || { echo "missing $LKDTB" >&2; exit 1; }

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
tar -C "$WORK" -xzf "$TAR"
BOOT=$WORK/boot
[ -d "$BOOT" ] || { echo "bundle has no boot/ dir" >&2; exit 1; }

# Drop anything the kernel build staged that is not the booted tree, including
# variants left over from older bundles.
rm -f "$BOOT/a3-custom.dtb" "$BOOT/a3-stock.dtb" "$BOOT/a3-otg.dtb" \
      "$BOOT/a3-host.dtb" "$BOOT/a3-mainline.dtb"

# Which tree the merge starts from decides how hard the modem check below is:
# the vendor blob carries the modem nodes, a tree compiled from our own DTS does
# not, and that is a known limitation rather than a build break.
BASE_IS_VENDOR=0
if [ -n "$SRC_DTB" ]; then
  cp "$SRC_DTB" "$BOOT/a3.dtb"
  echo "   base tree: $SRC_DTB"
elif [ -f "$BLOB" ]; then
  cp "$BLOB" "$BOOT/a3.dtb"
  BASE_IS_VENDOR=1
  echo "   base tree: known-good vendor blob (a3-v186-tgpio.dtb)"
else
  [ -f "$BOOT/a3.dtb" ] || { echo "no base device tree available" >&2; exit 1; }
  echo "   WARNING: no vendor blob, keeping the tree compiled from our DTS"
fi

# Binary FDT merge (no dtc): LK reserved-memory carve-outs plus the CONSYS
# supplies, eMMC timing and Wi-Fi NVRAM wiring.
node "$SELF_ROOT/Tools/fdt_merge.js" "$BOOT/a3.dtb" "$LKDTB" "$BOOT/.merged.dtb"
mv "$BOOT/.merged.dtb" "$BOOT/a3.dtb"

# The merge carries /chosen/ccci,modem_info_v2 over from LK's tree, and without
# it the modem driver cannot find the memory layout LK published - ccci_mdinit
# then stops at "detect lk info fail, exit" with nothing else to go on. Assert it
# here rather than discovering it on the phone.
if node "$SELF_ROOT/Tools/check-dtb-modem.js" "$BOOT/a3.dtb"; then
    :
elif [ "$BASE_IS_VENDOR" = "1" ]; then
    echo "a3.dtb is missing what the modem needs (see docs/modem-port.md)" >&2
    exit 1
else
    # A tree compiled from our own DTS has no modem nodes to begin with; say so
    # and keep going instead of failing an unrelated experiment.
    echo "   NOTE: this base tree has no modem nodes; the modem will not work" >&2
fi

echo "   boot/ now contains:"
ls -l "$BOOT" | sed 's/^/     /'

tar -C "$WORK" --mtime=@0 --owner=0 --group=0 --numeric-owner --sort=name \
    -czf "$TAR.new" .
mv "$TAR.new" "$TAR"
echo "== bundle patched: $TAR =="
