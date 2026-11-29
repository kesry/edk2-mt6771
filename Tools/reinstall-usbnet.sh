#!/bin/sh
# One-shot reinstall of the A3 USB network stack (RNDIS <-> ECM).
#
#   curl -fsSL https://gh-proxy.com/https://raw.githubusercontent.com/kesry/edk2-mt6771/main/Tools/reinstall-usbnet.sh | sh
#
# Stops and disables the switch service first, installs fresh workers from
# scratch, rewrites the network profile and the unit, then enables it again.
# Safe to run repeatedly.
set -eu
[ "$(id -u)" = "0" ] || { echo "run as root" >&2; exit 1; }

BASE=${BASE:-https://gh-proxy.com/https://raw.githubusercontent.com/kesry/mainline-linux-mt6771/main/script}
SELF_BASE=${SELF_BASE:-https://gh-proxy.com/https://raw.githubusercontent.com/kesry/edk2-mt6771/main/Tools}

fetch() {
  if command -v curl >/dev/null 2>&1; then curl -fsSL -o "$2" "$1"
  else wget -qO "$2" "$1"; fi
}

echo "== 1/6 stop and disable the switch service"
systemctl stop a3-usbnet 2>/dev/null || true
systemctl disable a3-usbnet 2>/dev/null || true

echo "== 2/6 install worker scripts"
fetch "$SELF_BASE/a3-gadget-ecm.sh" /usr/local/sbin/a3-gadget-ecm
fetch "$BASE/a3-usbnet-window.sh"   /usr/local/sbin/a3-usbnet-window
chmod 0755 /usr/local/sbin/a3-gadget-ecm /usr/local/sbin/a3-usbnet-window
# fnOS names its base gadget a3-gadget, upstream says a3-usb-gadget
sed -i 's/a3-usb-gadget/a3-gadget/g' /usr/local/sbin/a3-gadget-ecm /usr/local/sbin/a3-usbnet-window
for f in /usr/local/sbin/a3-gadget-ecm /usr/local/sbin/a3-usbnet-window; do
  sh -n "$f" || { echo "syntax error in $f" >&2; exit 1; }
done
echo "   a3-gadget-ecm: $(grep -c 'IP_GW' /usr/local/sbin/a3-gadget-ecm) gateway references"

echo "== 3/6 network profile (matched by MAC, not interface name)"
mkdir -p /etc/systemd/network
cat > /etc/systemd/network/20-a3-usb-net.network <<'NET'
[Match]
MACAddress=02:00:a3:00:00:02 02:00:a3:00:01:02

[Network]
Address=10.42.1.2/24
Gateway=10.42.1.1

[Link]
RequiredForOnline=no
ConfigureWithoutCarrier=yes
NET
mkdir -p /etc/NetworkManager/conf.d
cat > /etc/NetworkManager/conf.d/99-a3-usb-unmanaged.conf <<'NM'
[keyfile]
unmanaged-devices=mac:02:00:a3:00:00:02;mac:02:00:a3:00:01:02
NM

echo "== 4/6 systemd unit"
cat > /etc/systemd/system/a3-usbnet.service <<'UNIT'
[Unit]
Description=A3 USB network mode (RNDIS window then ECM)
After=a3-gadget.service a3-usb-gadget.service
Wants=a3-gadget.service a3-usb-gadget.service

[Service]
Type=simple
ExecStart=/usr/local/sbin/a3-usbnet-window window
Restart=no

[Install]
WantedBy=multi-user.target
UNIT

echo "== 5/6 configuration"
if [ ! -f /etc/a3-usbnet.conf ]; then
  cat > /etc/a3-usbnet.conf <<'CONF'
# a3-usbnet: boot RNDIS window
#   KEEP=rndis   stay on RNDIS
#   KEEP=ecm     switch to ECM immediately
#   no KEEP line = switch to ECM 180 s after boot
CONF
fi

echo "== 6/6 reload and enable"
systemctl daemon-reload
systemctl enable a3-usbnet >/dev/null
systemctl restart systemd-networkd
systemctl reload NetworkManager 2>/dev/null || systemctl restart NetworkManager 2>/dev/null || true

echo
echo "installed. current state:"
ip -br -4 addr | sed 's/^/   /'
echo
echo "switch to ECM now:   a3-gadget-ecm start"
echo "back to RNDIS:       a3-gadget-ecm stop"
echo "immediate ECM at boot: echo KEEP=ecm >> /etc/a3-usbnet.conf"
