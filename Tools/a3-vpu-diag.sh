#!/bin/sh
# Collect one round of VPU / codec evidence on the device.
#
# Everything here is read-only except the two tool invocations at the end, and the
# tools only touch hardware through /dev/Vcodec (never at boot). Run it after
# flashing a kernel bundle and paste the whole output back.
#
# Usage:  sudo sh Tools/a3-vpu-diag.sh  > diag.txt 2>&1
set -u

say() { printf '\n===== %s =====\n' "$1"; }

say "kernel"
uname -v
uname -r

say "modules"
lsmod 2>/dev/null | grep -E "a3_|vcodec" || echo "(none loaded)"

say "module parameters"
for m in a3_scpsys a3_gcon a3_smi a3_videocodec a3_apmixed; do
	for p in /sys/module/$m/parameters/*; do
		[ -e "$p" ] || continue
		printf '%-24s %s\n' "$(basename "$p")" "$(cat "$p" 2>/dev/null)"
	done
done

say "device nodes"
ls -l /dev/Vcodec* 2>/dev/null || echo "(no /dev/Vcodec)"

say "device tree wiring actually present"
for f in clock-names interrupts power-domains; do
	p="/proc/device-tree/vdec_gcon@16000000/$f"
	if [ -e "$p" ]; then
		printf '%-16s present: ' "$f"
		tr '\0' '|' < "$p"; echo
	else
		printf '%-16s MISSING\n' "$f"
	fi
done

say "power domains"
grep -H . /sys/kernel/debug/pm_genpd/*/name 2>/dev/null | head -10 || echo "(debugfs not mounted or no genpds)"

say "codec driver log since boot"
journalctl -k -b0 --no-pager 2>/dev/null \
	| grep -E "\[VCODEC\]|a3-scpsys|a3-gcon|a3-smi" | tail -40 \
	|| dmesg 2>/dev/null | grep -E "\[VCODEC\]|a3-scpsys" | tail -40

say "boot timing"
systemd-analyze 2>/dev/null | head -3
systemd-analyze blame 2>/dev/null | head -10

say "framebuffer / DRM state"
cat /proc/fb 2>/dev/null
for c in /sys/class/drm/card*/card0-DSI-1; do
	[ -e "$c" ] || continue
	for f in status enabled dpms modes; do
		[ -e "$c/$f" ] || continue
		printf '%-10s %s\n' "$f" "$(head -1 "$c/$f" 2>/dev/null)"
	done
done

say "codec tools"
for t in ./a3-vdec-lockhw /usr/local/bin/a3-vdec-lockhw ./a3vdec32; do
	[ -x "$t" ] || continue
	echo "--- $t"
	"$t" 2>&1
done

say "codec log after tools"
journalctl -k -b0 --no-pager 2>/dev/null | grep -E "\[VCODEC\]" | tail -20

say "done"
