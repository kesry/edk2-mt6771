#!/bin/sh
# Extract the 32-bit vendor codec stack and its full runtime dependency set.
#
# The decoder libraries in vendor.img are ELF32 ARM, and everything they need from
# the Android runtime lives in system.img - bionic, the HIDL power chain that
# libpowerhalwrap_vendor pulls in, and the cgroup/unwind helpers those pull in
# turn. Missing one shows up as "library X not found" from the bionic linker, so
# this script resolves the graph instead of shipping a hand-written list.
#
# Usage:
#   Tools/a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir>
#
# Needs only node: a3-ext4ls lists the images, a3-ext4-copy pulls a byte range,
# and a small inline parser reads DT_NEEDED out of each extracted ELF.
set -eu

VENDOR_IMG=${1:?usage: a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir>}
SYSTEM_IMG=${2:?usage: a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir>}
OUT=${3:?usage: a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir>}

HERE=$(cd "$(dirname "$0")" && pwd)
LS="$HERE/a3-ext4ls.js"
CP="$HERE/a3-ext4-copy.js"
[ -f "$LS" ] && [ -f "$CP" ] || { echo "missing ext4 helpers in $HERE" >&2; exit 1; }

mkdir -p "$OUT/system/lib" "$OUT/system/bin" "$OUT/vendor/lib" "$OUT/vendor/etc"
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
node "$LS" "$VENDOR_IMG" > "$TMP/vendor.lst" 2>/dev/null
node "$LS" "$SYSTEM_IMG" > "$TMP/system.lst" 2>/dev/null

# copy_exact <outdir> <path in image>: copy one specific path.
copy_exact() {
	dir=$1; want=$2
	for pair in "$TMP/vendor.lst:$VENDOR_IMG" "$TMP/system.lst:$SYSTEM_IMG"; do
		lst=${pair%%:*}; img=${pair##*:}
		line=$(awk -v p="$want" '$NF == p { print $3 "\t" $4; exit }' "$lst")
		[ -z "$line" ] && continue
		size=$(echo "$line" | cut -f1); off=$(echo "$line" | cut -f2 | sed 's/^off=//')
		node "$CP" "$img" "$size" "$off" "$dir/$(basename "$want")" >/dev/null
		return 0
	done
	echo "   MISSING $want" >&2
	return 1
}

# pull <outdir> <name>: find a real /lib/<name> (skipping 0-byte symlinks).
pull() {
	dir=$1; name=$2
	for pair in "$TMP/vendor.lst:$VENDOR_IMG" "$TMP/system.lst:$SYSTEM_IMG"; do
		lst=${pair%%:*}; img=${pair##*:}
		line=$(awk -v n="$name" '$NF ~ ("/lib/" n "$") && $3 > 0 { print $3 "\t" $4; exit }' "$lst")
		[ -z "$line" ] && continue
		size=$(echo "$line" | cut -f1); off=$(echo "$line" | cut -f2 | sed 's/^off=//')
		node "$CP" "$img" "$size" "$off" "$dir/$name" >/dev/null
		return 0
	done
	echo "   MISSING $name" >&2
	return 1
}

# The codec stack, the OMX glue, and the vendor helpers they import.
for n in libvcodecdrv.so libvcodec_utility.so libvcodec_oal.so \
         libMtkOmxCore.so libMtkOmxVdecEx.so libh264dec_sa.ca7.so \
         libh264dec_customize.so libHEVCdec_sa.ca7.android.so \
         libmp4enc_sa.ca7.so libvp8dec_sa.ca7.so libvc1dec_sa.ca7.so \
         libion_mtk.so libion_ulit.so libmtk_drvb.so libbwc.so libged.so \
         libdpframework.so libgralloc_extra.so libpowerhalwrap_vendor.so \
         libthha.so libmhalImageCodec.so libladder.so ; do
	pull "$OUT/vendor/lib" "$n" || true
done
copy_exact "$OUT/vendor/etc" /etc/mtk_omx_core.cfg || true

# bionic core. /system/lib/libc.so and friends are symlinks, so take the real
# files out of the flattened APEX directory instead of name-searching.
APEX=/system/apex/com.android.runtime.release
for f in "$APEX/lib/bionic/libc.so" "$APEX/lib/bionic/libm.so" \
         "$APEX/lib/bionic/libdl.so" "$APEX/lib/libbase.so" \
         /system/lib/ld-android.so "$APEX/bin/linker" ; do
	copy_exact "$OUT/system/lib" "$f" || true
done
# the linker must live in system/bin, not system/lib
[ -f "$OUT/system/lib/linker" ] && mv "$OUT/system/lib/linker" "$OUT/system/bin/linker"

for n in libc++.so liblog.so libcutils.so libutils.so libui.so libhardware.so libion.so ; do
	pull "$OUT/system/lib" "$n" || true
done

# Resolve DT_NEEDED transitively until nothing is missing.
cat > "$TMP/needed.js" <<'JSEOF'
const fs = require("fs");
const b = fs.readFileSync(process.argv[2]);
if (b[4] !== 1) process.exit(0);
const phoff = b.readUInt32LE(0x1c), phsz = b.readUInt16LE(0x2a), phnum = b.readUInt16LE(0x2c);
let dyn = 0, dynsz = 0;
for (let i = 0; i < phnum; i++) {
  const o = phoff + i * phsz;
  if (b.readUInt32LE(o) === 2) { dyn = b.readUInt32LE(o + 4); dynsz = b.readUInt32LE(o + 16); }
}
let st = 0; const ents = [];
for (let o = dyn; o < dyn + dynsz; o += 8) {
  const t = b.readUInt32LE(o), v = b.readUInt32LE(o + 4);
  if (t === 0) break; ents.push([t, v]); if (t === 5) st = v;
}
for (const [t, v] of ents) {
  if (t !== 1) continue;
  let e = st + v, x = e;
  while (b[x] !== 0) x++;
  console.log(b.slice(e, x).toString("latin1"));
}
JSEOF

for round in 1 2 3 4 5 6 7 8; do
	missing=0
	for f in "$OUT"/system/lib/*.so "$OUT"/vendor/lib/*.so ; do
		[ -e "$f" ] || continue
		for dep in $(node "$TMP/needed.js" "$f") ; do
			if [ -e "$OUT/system/lib/$dep" ] || [ -e "$OUT/vendor/lib/$dep" ] ; then
				continue
			fi
			if pull "$OUT/system/lib" "$dep" 2>/dev/null ; then
				missing=1
			elif pull "$OUT/vendor/lib" "$dep" 2>/dev/null ; then
				missing=1
			fi
		done
	done
	[ "$missing" -eq 0 ] && { echo "== dependency graph complete after $round round(s)"; break; }
done

echo "== extracted $(find "$OUT" -name '*.so' | wc -l) libraries"
echo "Verify with: file $OUT/vendor/lib/libvcodecdrv.so"
