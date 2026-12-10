#!/bin/sh
# Self-test for the device tree merge, runnable without a kernel build.
#
# The merge step has silently failed twice: once because its output never reached
# serialisation (the wiring calls sat after fs.writeFileSync), and once because the
# build cache did not hash the script. Both times the bundle shipped a device tree
# without the properties and nothing complained. This test fails loudly instead.
#
# Usage: Tools/test-fdt-merge.sh   (expects the vendor blobs to be present)
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
OURS="$ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb"
LKD="$ROOT/Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb"
OUT=$(mktemp /tmp/a3-merge-XXXXXX.dtb)
trap 'rm -f "$OUT"' EXIT

[ -f "$OURS" ] || { echo "FAIL: missing $OURS" >&2; exit 1; }
[ -f "$LKD" ] || { echo "FAIL: missing $LKD" >&2; exit 1; }

# Exercise the opt-in wirings too: the checks below assert all of them.
LOG=$(A3_WIRE_VCODEC_PD=1 A3_WIRE_VCODEC_IRQ=1 node "$HERE/fdt_merge.js" "$OURS" "$LKD" "$OUT" 2>&1)
echo "$LOG" | tail -4

fail=0
check() {
	if echo "$LOG" | grep -q -F -- "$1"; then
		echo "ok    $1"
	else
		echo "FAIL  $1 (missing from merge output)" >&2
		fail=1
	fi
}

check "vdec_gcon -> power-domain 1 (VDE)"
check "venc_gcon -> power-domain 2 (VEN)"
check "vdec_gcon -> SPI 250"
check "venc_gcon -> SPI 247"
check "merged 22 region(s)"
check "reg[1]=0x11e10000"
check "dsi0@14014000"
check "devinfo"
check "broken-cd"
check "no-mmc,no-sdio"

# A merged tree that did not grow at all means the merge wrote nothing useful.
size=$(wc -c < "$OUT")
if [ "$size" -lt 100000 ]; then
	echo "FAIL  merged device tree is only $size bytes" >&2
	fail=1
else
	echo "ok    merged device tree is $size bytes"
fi

[ "$fail" -eq 0 ] && echo "== device tree merge self-test passed"
exit "$fail"
