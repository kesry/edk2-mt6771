#!/bin/sh
# Read-only WiFi bring-up check for OPPO A3 (MT6771 + MT6631).
#
# Run as root on the device and paste the whole output back. Nothing here changes
# state except the last section, which brings wlan0 up to trigger the firmware
# download, and even that is skipped when wlan0 does not exist.
#
#   sh a3-wifi-test.sh
#
set -u

hr() { echo; echo "=== $* ==="; }

hr "1. kernel and command line"
uname -r
cat /proc/cmdline 2>/dev/null | tr ' ' '\n' | grep -E 'a3_|console|panic' || true

hr "2. A3 / WMT / WLAN init chain"
# The interesting part of the log is the first ~30 s; everything later is noise.
dmesg | grep -iE 'A3:|WMT-MOD-INIT|WLAN-MOD-INIT|WMT-CONSYS|WMT-CONF|HIF-|wmt_lib_init|wmt_core_init|do_common_drv_init|do_wlan_drv_init' \
  | head -80

hr "3. host interface actually compiled in"
# SDIO here means the wrong HIF was built: MT6771 drives the chip over AXI/AHB.
dmesg | grep -iE 'glRegisterBus|MediaTek SDIO WLAN driver|HifAhb|mt-wifi|ahb' | head -20

hr "4. does the platform driver bind to wifi@180f0000"
ls -l /sys/bus/platform/drivers/mt-wifi/ 2>/dev/null || echo "no mt-wifi driver directory"
echo "--- device tree node ---"
for d in /proc/device-tree/soc/wifi@180f0000 /proc/device-tree/wifi@180f0000; do
    [ -d "$d" ] || continue
    echo "found $d"
    tr -d '\0' < "$d/compatible" 2>/dev/null; echo
done
echo "--- platform devices mentioning wifi ---"
ls /sys/bus/platform/devices/ 2>/dev/null | grep -iE 'wifi|180f0000' || echo "none"

hr "5. CONSYS register state"
cat /proc/a3consys 2>/dev/null || echo "/proc/a3consys unreadable"

hr "6. firmware files"
ls -l /lib/firmware/ 2>/dev/null | grep -iE 'WMT|WIFI|SOC' || echo "no MTK firmware files in /lib/firmware"
echo "--- WMT_SOC.cfg ---"
head -20 /lib/firmware/WMT_SOC.cfg 2>/dev/null || echo "missing"

hr "7. network interfaces"
ls /sys/class/net/
echo "--- wireless class ---"
ls -l /sys/class/ieee80211/ 2>/dev/null || echo "no /sys/class/ieee80211 (no wiphy registered)"

hr "8. loaded modules"
lsmod 2>/dev/null | grep -iE 'wlan|wmt|conn|combo' || echo "none loaded (driver is built-in)"

hr "9. anything that looks like an error"
dmesg | grep -iE 'error|fail|timeout|cannot|unable|denied' \
  | grep -viE 'ACPI|pcie|usb|dwc|typec|thermal|regulator|docker|veth' | head -40

hr "10. bring wlan0 up (triggers the firmware download)"
if ip link show wlan0 >/dev/null 2>&1; then
    echo "wlan0 exists, bringing it up"
    ip link set wlan0 up
    sleep 5
    echo "--- dmesg since ---"
    dmesg | tail -60
    echo "--- state ---"
    ip link show wlan0
    cat /proc/net/wireless 2>/dev/null || true
else
    echo "no wlan0, skipping"
fi

hr "done"
