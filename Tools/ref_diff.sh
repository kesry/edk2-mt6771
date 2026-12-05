#!/bin/sh
# Compare this port against the android10 reference (the branch the shipping device is built from).
#
#   Tools/ref_diff.sh                # inventory + per-file normalized diffstat, all subtrees
#   Tools/ref_diff.sh wmt_drv        # one subtree
#   Tools/ref_diff.sh --ids btif     # identifier-level diff: real API/register differences only
#
# Reference at $REF (default /workspace/test/ref-a10), pinned in docs/wifi-a10-recheck.md.
set -u
REF=${REF:-/workspace/test/ref-a10}
OURS=$(cd "$(dirname "$0")/.." && pwd)/kernel/6.18/connectivity
A10=$REF/drivers/misc/mediatek
TMP=$(mktemp -d) || exit 1
trap 'rm -rf "$TMP"' EXIT

pair_for() {
	case $1 in
	wmt_drv)       echo "$OURS/wmt_drv|$A10/connectivity/wmt_drv" ;;
	wlan_drv_gen3) echo "$OURS/wlan_drv_gen3|$A10/connectivity/wlan_drv_gen3" ;;
	common)        echo "$OURS/common|$A10/connectivity/common" ;;
	btif)          echo "$OURS/btif|$A10/btif/common" ;;
	clkbuf)        echo "-|$A10/base/power/clkbuf_v1/mt6771" ;;
	*)             echo "|" ;;
	esac
}

files_of() { ( cd "$1" && find . -type f \( -name '*.c' -o -name '*.h' -o -name Makefile -o -name Kbuild \) | sort ); }

scan() {
	pair=$(pair_for "$1"); o=${pair%%|*}; r=${pair##*|}
	echo "===== $1"
	[ -d "$r" ] || { echo "  (reference missing)"; return; }
	if [ "$o" = "-" ]; then
		echo "  ref-only subtree, $(find "$r" -type f | wc -l) files"
		return
	fi
	[ -d "$o" ] || { echo "  (ours missing)"; return; }
	files_of "$o" > "$TMP/o.lst"; files_of "$r" > "$TMP/r.lst"
	echo "  files: ours=$(wc -l < "$TMP/o.lst") ref=$(wc -l < "$TMP/r.lst")"
	echo "  --- only in ours:";  while read -r f; do [ -e "$r/$f" ] || echo "      $f"; done < "$TMP/o.lst"
	echo "  --- only in ref:";   while read -r f; do [ -e "$o/$f" ] || echo "      $f"; done < "$TMP/r.lst"
	echo "  --- differing (normalized lines):"
	while read -r f; do
		[ -e "$r/$f" ] || continue
		n=$(diff -u -w -B "$r/$f" "$o/$f" 2>/dev/null | grep -E '^[-+][^-+]' | grep -vcE '^[-+][[:space:]]*$')
		[ "$n" -gt 0 ] && echo "      $n  $f"
	done < "$TMP/o.lst" | sort -rn | head -40
}

ids() {
	pair=$(pair_for "$1"); o=${pair%%|*}; r=${pair##*|}
	echo "===== $1 identifier diff (only-in-reference symbols)"
	[ -d "$o" ] && [ -d "$r" ] || { echo "  (missing side)"; return; }
	files_of "$r" | while read -r f; do
		[ -e "$o/$f" ] || continue
		grep -oE '\b[a-z_][a-z0-9_]{4,}\b' "$r/$f" | sort -u > "$TMP/a"
		grep -oE '\b[a-z_][a-z0-9_]{4,}\b' "$o/$f" | sort -u > "$TMP/b"
		only=$(comm -23 "$TMP/a" "$TMP/b" | grep -vE '^(mtk|btif)' | head -10 | tr '\n' ' ')
		[ -n "$only" ] && echo "  $f: $only"
	done | head -30
}

case ${1:-} in
"--ids") ids "${2:?subtree}" ;;
"")      for s in wmt_drv wlan_drv_gen3 common btif clkbuf; do scan "$s"; done ;;
*)       scan "$1" ;;
esac
