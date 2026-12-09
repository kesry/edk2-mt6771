#!/bin/sh
# Extract the 32-bit vendor codec stack from the Android images.
#
# The decoder libraries in vendor.img are ELF32 ARM, and the bionic runtime they
# need lives in system.img, so both images are required. Nothing is built here:
# the files are copied out of the ext4 images by path.
#
# Usage:
#   Tools/a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir>
#
# Two plain node helpers do the work, so no root, mount or debugfs is needed:
#   Tools/a3-ext4ls.js    - walk the image and report size + first data offset
#   Tools/a3-ext4-copy.js - copy a byte range out of the image
set -eu

VENDOR_IMG=${1:?usage: a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir>}
SYSTEM_IMG=${2:?usage: a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir>}
OUT=${3:?usage: a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir>}

HERE=$(cd "$(dirname "$0")" && pwd)
LS="$HERE/a3-ext4ls.js"
CP="$HERE/a3-ext4-copy.js"
[ -f "$LS" ] && [ -f "$CP" ] || { echo "missing ext4 helpers in $HERE" >&2; exit 1; }

# One manifest per image, so the per-file lookup is a grep and not a rescan.
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
node "$LS" "$VENDOR_IMG" > "$TMP/vendor.lst"
node "$LS" "$SYSTEM_IMG" > "$TMP/system.lst"

pull() {
  # $1 = manifest, $2 = image, $3 = path on device, $4 = destination dir
  line=$(awk -v p="$3" '$NF == p { print; exit }' "$1")
  if [ -z "$line" ]; then
    echo "   MISSING $3" >&2
    return 0
  fi
  size=$(echo "$line" | awk '{ print $3 }')
  off=$(echo "$line" | awk '{ print $4 }' | sed 's/^off=//')
  mkdir -p "$4"
  node "$CP" "$2" "$size" "$off" "$4/$(basename "$3")"
}

echo "== codec stack (vendor.img)"
for f in \
  /lib/libvcodecdrv.so \
  /lib/libvcodec_utility.so \
  /lib/libvcodec_oal.so \
  /lib/libh264dec_sa.ca7.so \
  /lib/libh264dec_customize.so \
  /lib/libHEVCdec_sa.ca7.android.so \
  /lib/libion_mtk.so \
  /lib/libmtk_drvb.so \
  /lib/libbwc.so \
  /lib/libmp4enc_sa.ca7.so \
  /lib/libvp8dec_sa.ca7.so \
  /lib/libvc1dec_sa.ca7.so ; do
  pull "$TMP/vendor.lst" "$VENDOR_IMG" "$f" "$OUT/vendor/lib"
done

echo "== 32-bit bionic runtime (system.img)"
for f in \
  /system/apex/com.android.runtime.release/lib/bionic/libc.so \
  /system/apex/com.android.runtime.release/lib/bionic/libm.so \
  /system/apex/com.android.runtime.release/lib/bionic/libdl.so \
  /system/apex/com.android.runtime.release/bin/linker \
  /system/lib/liblog.so \
  /system/lib/libcutils.so \
  /system/lib/libutils.so \
  /system/lib/libion.so \
  /system/lib/libhardware.so \
  /system/lib/libui.so ; do
  pull "$TMP/system.lst" "$SYSTEM_IMG" "$f" "$OUT/system/lib"
done

echo
echo "== result"
find "$OUT" -type f -printf '%10s  %p\n' 2>/dev/null | sort -k2 || ls -lR "$OUT"
echo
echo "All of these are 32-bit ARM; verify with:  file $OUT/vendor/lib/libvcodecdrv.so"
