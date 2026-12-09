#!/bin/sh
# Extract the 32-bit vendor codec stack and its *minimal* runtime into a tree
# that can be unpacked at /opt/bionic and run through /system/bin/linker.
#
# What changed from the first version of this script: it used to resolve the
# DT_NEEDED graph blindly, which dragged in the whole MediaTek HIDL power chain
# (libpowerhalwrap_vendor -> android.hardware.power@1.x -> libhidlbase ->
# libhwbinder -> libvndksupport -> ... -> libunwindstack -> liblzma) plus the OMX
# and gralloc stacks. Libraries from five different partitions with different
# VNDK/APEX provenance in one chroot is exactly the situation that ends in a
# SIGSEGV inside the bionic linker itself.
#
# The chain is cut at its only real root cause: libpowerhalwrap_vendor.so is a
# PowerHAL PMQoS hint wrapper, and the codec only calls five PowerHal_Wrap_scn*
# symbols on it. Tools/a3-vcodec-32/powerhalwrap-stub.c provides those five as
# no-ops, so the *real* .so - and with it every HIDL library - is not extracted
# at all. Nothing else in the codec graph needs HIDL.
#
# The result is verified, not assumed: after extraction this runs
# Tools/a3-verify-bionic32.js, which re-derives the graph from the extracted
# ELF32 files and fails if any DT_NEEDED or undefined symbol has no provider.
#
# Usage:
#   Tools/a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir> [tar.gz]
#
#   The optional 4th argument packs <outdir> into that tarball (the layout used
#   by Tools/prebuilt/bionic32.tar.gz: a single top-level directory).
#
# Needs only node: a3-ext4ls lists the images, a3-ext4-copy pulls a byte range,
# and Tools/a3-elf32-dyn.js reads DT_NEEDED / .dynsym out of each extracted ELF.
set -eu

VENDOR_IMG=${1:?usage: a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir> [tar.gz]}
SYSTEM_IMG=${2:?usage: a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir> [tar.gz]}
OUT=${3:?usage: a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir> [tar.gz]}
TARBALL=${4:-}

HERE=$(cd "$(dirname "$0")" && pwd)
LS="$HERE/a3-ext4ls.js"
CP="$HERE/a3-ext4-copy.js"
ELF="$HERE/a3-elf32-dyn.js"
VERIFY="$HERE/a3-verify-bionic32.js"
for f in "$LS" "$CP" "$ELF" "$VERIFY"; do
	[ -f "$f" ] || { echo "missing helper $f" >&2; exit 1; }
done

mkdir -p "$OUT/system/lib" "$OUT/system/bin" "$OUT/vendor/lib" "$OUT/vendor/etc"
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
node "$LS" "$VENDOR_IMG" > "$TMP/vendor.lst" 2>/dev/null
node "$LS" "$SYSTEM_IMG" > "$TMP/system.lst" 2>/dev/null

# ---------------------------------------------------------------------------
# Never extract these, even if something in the graph asks for them.
#
#   libpowerhalwrap_vendor.so        replaced by our no-op stub (see above), and
#                                    the only DT_NEEDED edge into the HIDL chain
#   libhidlbase/libhidltransport/    the chain itself: they need a live hwbinder
#   libhwbinder/libbinderthreadstate  service, a /dev/hwbinder node and an
#   android.hardware.power@1.x       ld.config.txt namespace that a chroot does
#   vendor.mediatek.hardware.*       not provide
#   libbinder, libui, libhardware,   only reachable through the above (or through
#   libprotobuf-cpp-lite, ...        the OMX stack below)
#   libMtkOmx*, libdpframework,      OMX + gralloc integration. Needs the HIDL
#   libged, libgralloc_extra,        graphics stack and a real gralloc to do
#   libmhalImageCodec                anything; the DRV-level harness never loads
#                                    them. Verified by the closure check below.
DENY="
libpowerhalwrap_vendor.so
libhidlbase.so libhidltransport.so libhwbinder.so libbinderthreadstate.so libbinder.so
android.hardware.power@1.0.so android.hardware.power@1.1.so android.hardware.power@1.2.so
vendor.mediatek.hardware.power@2.0.so vendor.mediatek.hardware.power@2.1.so
vendor.mediatek.hardware.mtkpower@1.0.so
libprotobuf-cpp-lite.so libstagefright_omx.so libmedia_omx.so
libMtkOmxCore.so libMtkOmxVdecEx.so libdpframework.so libged.so
libgralloc_extra.so libmhalImageCodec.so
libui.so libhardware.so libnativewindow.so
"

is_denied() {
	case " $(echo $DENY) " in
	*" $1 "*) return 0 ;;
	esac
	return 1
}

# copy_exact <outdir> <path in image>: copy one specific path.
# Only regular files are considered: an ext4 symlink shows up in the listing as
# "link <mode> <len> off=0x0" with the target as the size, so a naive copy would
# write sizeof(target) bytes of nothing into a .so and the linker would then die
# on it. That bug is why this filters on the first column.
copy_exact() {
	dir=$1; want=$2
	for pair in "$TMP/vendor.lst:$VENDOR_IMG" "$TMP/system.lst:$SYSTEM_IMG"; do
		lst=${pair%%:*}; img=${pair##*:}
		line=$(awk -v p="$want" '$1 == "file" && $NF == p { print $3 "\t" $4; exit }' "$lst")
		[ -z "$line" ] && continue
		size=$(echo "$line" | cut -f1); off=$(echo "$line" | cut -f2 | sed 's/^off=//')
		node "$CP" "$img" "$size" "$off" "$dir/$(basename "$want")" >/dev/null
		return 0
	done
	echo "   MISSING $want" >&2
	return 1
}

# pull <outdir> <name>: find a real /lib/<name> (skipping symlinks) in vendor.img,
# then system.img. Refuses anything on the deny list.
#
# The basename is compared as a literal string, never as an ERE: names like
# libc++.so contain "+", and an unescaped regex silently matched nothing, which
# is how an earlier tarball ended up without libc++.so (and the linker then had
# 400 unresolved std:: symbols to chew on).
pull() {
	dir=$1; name=$2
	if is_denied "$name"; then
		return 1
	fi
	for pair in "$TMP/vendor.lst:$VENDOR_IMG" "$TMP/system.lst:$SYSTEM_IMG"; do
		lst=${pair%%:*}; img=${pair##*:}
		line=$(awk -v n="$name" '$1 == "file" && $3 > 0 {
			m = $NF; sub(/^.*\//, "", m);
			d = $NF; sub(/\/[^\/]*$/, "", d);
			# 32-bit only: the last path component must be a plain ".../lib".
			# /system/lib64/... is the 64-bit copy of the same name, and
			# /system/lib/vndk-29|vndk-sp-29/... are separately built VNDK
			# copies - mixing either into the chroot is how the linker ends
			# up with two ABI-incompatible halves of the same library.
			if (m == n && (d == "lib" || d ~ /\/lib$/)) { print $3 "\t" $4; exit }
		}' "$lst")
		[ -z "$line" ] && continue
		size=$(echo "$line" | cut -f1); off=$(echo "$line" | cut -f2 | sed 's/^off=//')
		node "$CP" "$img" "$size" "$off" "$dir/$name" >/dev/null
		return 0
	done
	echo "   MISSING $name" >&2
	return 1
}

# ---------------------------------------------------------------------------
# 1. The codec side. Only libvcodecdrv's own closure is reachable from the
#    harness; the rest are the decoder libraries it dlopen()s by absolute path
#    (/vendor/lib/libh264dec_sa.ca7.so and friends appear verbatim in its
#    .rodata), so they must exist as files even though nothing DT_NEEDEDs them.
#    Every lib in this list is checked afterwards: if one of them pulled the
#    HIDL chain or any other library this tarball refuses to carry, the closure
#    check at the end fails and names it.
#    Not shipped: the encoders (libh264enc/vp8enc/mp4enc_xa/hevce), the OMX
#    stack and the stagefright software codecs - nothing in the DRV path uses
#    them, and they need libui/libhardware/HIDL to do anything.
for n in libvcodecdrv.so libvcodec_utility.so libvcodec_oal.so \
         libmtk_drvb.so libbwc.so libion_mtk.so libion_ulit.so libladder.so \
         libmp4enc_sa.ca7.so libvp8dec_sa.ca7.so libvc1dec_sa.ca7.so \
         libh264dec_sa.ca7.so libh264dec_sd.ca7.so libh264dec_se.ca7.so \
         libh264dec_customize.so libHEVCdec_sa.ca7.android.so \
         libvp9dec_sa.ca7.so libthha.so ; do
	pull "$OUT/vendor/lib" "$n" || true
done
copy_exact "$OUT/vendor/etc" /etc/mtk_omx_core.cfg || true

# 2. bionic core. /system/lib/libc.so and friends are symlinks into the runtime
#    APEX, so take the real files out of the flattened APEX directory instead of
#    name-searching; ld-android.so is a real file next to the flattened libs and
#    must come from the same build as linker, so both are taken from the image
#    (linker from the APEX bin/, where /system/bin/linker points).
APEX=/system/apex/com.android.runtime.release
for f in "$APEX/lib/bionic/libc.so" "$APEX/lib/bionic/libm.so" \
         "$APEX/lib/bionic/libdl.so" "$APEX/lib/libbase.so" \
         /system/lib/ld-android.so "$APEX/bin/linker" ; do
	copy_exact "$OUT/system/lib" "$f" || true
done
# the linker must live in system/bin, not system/lib
[ -f "$OUT/system/lib/linker" ] && mv "$OUT/system/lib/linker" "$OUT/system/bin/linker"

for n in libc++.so liblog.so libcutils.so libutils.so libion.so ; do
	pull "$OUT/system/lib" "$n" || true
done

# 3. One shell, so the chroot can be entered without a 32-bit binary:
#    toybox is aarch64, which the aarch64 kernel runs fine even though everything
#    else in this tree is 32-bit.
#
#    Deliberately NOT shipped any more: the 32-bit canary (vtservice_hidl). It was
#    useful to prove the 32-bit linker starts, but it DT_NEEDEDs libhidlbase,
#    libhwbinder and a vendor HIDL service library - exactly the chain this script
#    removes - so in the reduced tree it can only fail. The CI harness
#    (out-tools/a3vdec_val) is the canary now.
copy_exact "$OUT/system/bin" /system/bin/toybox || true

# ---------------------------------------------------------------------------
# 4. Resolve DT_NEEDED transitively until nothing new arrives. Denied names are
#    expected to be requested (libvcodecdrv -> libpowerhalwrap_vendor) and are
#    skipped; the stub covers them.
echo "== resolving DT_NEEDED"
skipped=""
for round in 1 2 3 4 5 6 7 8; do
	progress=0
	for f in "$OUT"/system/lib/*.so "$OUT"/vendor/lib/*.so ; do
		[ -e "$f" ] || continue
		for dep in $(node "$ELF" needed "$f") ; do
			if [ -e "$OUT/system/lib/$dep" ] || [ -e "$OUT/vendor/lib/$dep" ] ; then
				continue
			fi
			if is_denied "$dep"; then
				case " $skipped " in
				*" $dep "*) ;;
				*) skipped="$skipped $dep"; echo "   stubbed/skipped $dep (needed by $(basename "$f"))" ;;
				esac
				continue
			fi
			if pull "$OUT/system/lib" "$dep"; then
				progress=1
			elif pull "$OUT/vendor/lib" "$dep"; then
				progress=1
			else
				echo "   UNRESOLVED $dep (needed by $(basename "$f"))" >&2
			fi
		done
	done
	if [ "$progress" -eq 0 ]; then
		echo "== dependency graph settled after $round round(s)"
		break
	fi
done

# ---------------------------------------------------------------------------
# 5. Nothing that is not an ELF32 ARM object may end up in the tree: a truncated
#    or symlink-derived file is a linker SIGSEGV waiting to happen.
node - "$OUT" <<'JSEOF'
const fs = require("fs"), path = require("path");
const out = process.argv[2];
let bad = 0, n = 0;
for (const d of ["system/lib", "vendor/lib", "system/bin"]) {
  const p = path.join(out, d);
  if (!fs.existsSync(p)) continue;
  for (const f of fs.readdirSync(p)) {
    const fp = path.join(p, f);
    if (!fs.statSync(fp).isFile()) continue;
    if (d === "system/bin" && (f === "toybox" || f === "linker")) continue;
    const b = fs.readFileSync(fp);
    n++;
    if (b.length < 52 || b[0] !== 0x7f || b[1] !== 0x45 || b[2] !== 0x4c || b[3] !== 0x46) {
      console.log("   NOT ELF: " + d + "/" + f + " (" + b.length + " bytes)"); bad++;
    } else if (b[4] !== 1) {
      console.log("   NOT ELF32: " + d + "/" + f); bad++;
    } else if (b.readUInt16LE(0x12) !== 0x28) {
      console.log("   NOT ARM: " + d + "/" + f); bad++;
    }
  }
}
console.log("== " + n + " object(s) checked, " + bad + " bad");
process.exit(bad ? 1 : 0);
JSEOF

# ---------------------------------------------------------------------------
# 6. Prove it: the extracted tree must be a closed symbol graph, with no HIDL
#    library left in it and the five PowerHal stubs accounted for.
node "$VERIFY" --dir "$OUT"

if [ -n "$TARBALL" ]; then
	parent=$(cd "$(dirname "$OUT")" && pwd)
	base=$(basename "$OUT")
	echo "== packing $TARBALL ($base/)"
	tar -C "$parent" --numeric-owner --owner=0 --group=0 --sort=name \
	    --mtime='2020-01-01 00:00:00 UTC' -czf "$TARBALL" "$base"
fi

echo "== extracted $(find "$OUT" -name '*.so' | wc -l) libraries into $OUT"
echo "Verify with: node $VERIFY --dir $OUT"
