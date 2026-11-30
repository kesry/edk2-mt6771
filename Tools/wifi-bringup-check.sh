#!/bin/sh
# WiFi bring-up check for the MT6771 gen4m port.
#
# Run on the device after flashing a kernel that includes the vendor connectivity
# stack. It only reads state and prints a verdict; nothing is modified except the
# optional module loads at the end.
#
#   sh wifi-bringup-check.sh
set -u

say() { printf '\n== %s\n' "$*"; }
ok()   { printf '   [ OK ] %s\n' "$*"; }
bad()  { printf '   [FAIL] %s\n' "$*"; }
info() { printf '   %s\n' "$*"; }

say "kernel"
info "$(uname -r)"
if grep -qE 'CONFIG_MTK_COMBO=y|CONFIG_MTK_COMBO=m' "/boot/config-$(uname -r)" 2>/dev/null; then
	ok "CONFIG_MTK_COMBO present"
else
	bad "CONFIG_MTK_COMBO missing from /boot/config-$(uname -r)"
fi
grep -E 'CONFIG_MTK_COMBO_CHIP=|CONFIG_WLAN_DRV_BUILD_IN|CONFIG_MTK_BTIF' \
	"/boot/config-$(uname -r)" 2>/dev/null | sed 's/^/   /'

say "built-in drivers"
for sym in wmt_drv wmt_chrdev_wifi wlan_drv_gen4m; do
	if grep -q "$sym" /proc/kallsyms 2>/dev/null; then
		ok "$sym symbols present"
	else
		info "$sym not in kallsyms (module not loaded, or not built)"
	fi
done

say "firmware"
for f in WIFI_RAM_CODE_6759 WMT_SOC.cfg; do
	if [ -f "/lib/firmware/$f" ]; then
		ok "/lib/firmware/$f"
	elif [ -f "/vendor/firmware/$f" ]; then
		ok "/vendor/firmware/$f"
	else
		bad "$f missing from /lib/firmware and /vendor/firmware"
	fi
done

say "consys / wmt messages"
dmesg 2>/dev/null | grep -iE 'consys|wmt|connsys|wlan' | tail -20 | sed 's/^/   /'

say "predicted-failure signatures"
# These are the specific lines the code paths we had to work around would print.
if dmesg 2>/dev/null | grep -q 'gWifiRsvMemPhyBase\[0000000000000000\]'; then
	info "wifi reserved memory is zero (expected: no mediatek,wifi-reserve-memory node)"
	info "  it is only used for paging/MCU buffers, not for the firmware download"
fi
dmesg 2>/dev/null | grep -iE 'request_firmware|Direct firmware load for' | tail -5 | sed 's/^/   /'
dmesg 2>/dev/null | grep -iE 'apwmt|mt6771-consys' | tail -5 | sed 's/^/   /'
if dmesg 2>/dev/null | grep -qE 'mtk_wcn_consys_hw_pwr_on|CONN_PWR'; then
	ok "CONNSYS power-on ran"
else
	info "no CONNSYS power-on message yet"
fi

say "interfaces"
ip -br link 2>/dev/null | sed 's/^/   /'
if ip link show wlan0 >/dev/null 2>&1; then
	ok "wlan0 exists"
else
	bad "no wlan0"
fi

say "modules on disk"
find /lib/modules/"$(uname -r)" -name 'wlan_drv*' -o -name 'wmt*' 2>/dev/null | sed 's/^/   /'

say "try loading (only if not built in)"
for m in wmt_drv wmt_chrdev_wifi wlan_drv_gen4m; do
	if [ -f "/lib/modules/$(uname -r)/extra/$m.ko" ] && ! grep -q "$m" /proc/modules 2>/dev/null; then
		insmod "/lib/modules/$(uname -r)/extra/$m.ko" 2>&1 | sed "s/^/   $m: /"
	fi
done
ip -br link 2>/dev/null | grep -E 'wlan|wlan0' | sed 's/^/   /'

say "verdict"
if ip link show wlan0 >/dev/null 2>&1; then
	echo "   wlan0 is up. Next: iw dev wlan0 scan | head"
else
	echo "   no wlan0 yet - check the dmesg section above for the first failure"
fi
