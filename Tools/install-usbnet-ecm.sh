#!/bin/sh
# One-click installer for the RNDIS -> ECM auto switch on a running system.
#
#   curl -fsSL https://gh-proxy.com/https://raw.githubusercontent.com/kesry/edk2-mt6771/main/Tools/install-usbnet-ecm.sh | sh
#
# Installs:
#   /usr/local/sbin/a3-gadget-ecm       switch between RNDIS and CDC-ECM
#   /usr/local/sbin/a3-usbnet-window    180 s RNDIS window at boot, then ECM
#   /etc/systemd/system/a3-usbnet.service
#   /etc/a3-usbnet.conf                 no KEEP line = switch to ECM after 180 s
#
# The two worker scripts come from kesry/mainline-linux-mt6771 and are rewritten
# for the fnOS gadget name (a3-gadget instead of a3-usb-gadget).
set -eu

BASE=${BASE:-https://gh-proxy.com/https://raw.githubusercontent.com/kesry/mainline-linux-mt6771/main/script}
# a3-gadget-ecm comes from this repository: it clears the old RNDIS addresses and
# sets the gateway, which the upstream copy does not do.
SELF_BASE=${SELF_BASE:-https://gh-proxy.com/https://raw.githubusercontent.com/kesry/edk2-mt6771/main/Tools}
[ "$(id -u)" = "0" ] || { echo "run as root" >&2; exit 1; }

fetch() {
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL "$1" -o "$2"
  elif command -v wget >/dev/null 2>&1; then
    wget -qO "$2" "$1"
  else
    echo "need curl or wget" >&2; exit 1
  fi
}

echo "== fetching worker scripts =="
fetch "$SELF_BASE/a3-gadget-ecm.sh" /usr/local/sbin/a3-gadget-ecm
fetch "$BASE/a3-usbnet-window.sh"   /usr/local/sbin/a3-usbnet-window
chmod 0755 /usr/local/sbin/a3-gadget-ecm /usr/local/sbin/a3-usbnet-window

# fnOS calls its base gadget "a3-gadget", the upstream scripts say "a3-usb-gadget"
sed -i 's/a3-usb-gadget/a3-gadget/g' \
  /usr/local/sbin/a3-gadget-ecm /usr/local/sbin/a3-usbnet-window

echo "== installing network profile (matched by MAC, not ifname) =="
mkdir -p /etc/systemd/network
cat > /etc/systemd/network/20-a3-usb-net.network <<'NET'
# Matched by MAC so both the RNDIS (usb0) and ECM (usb1) gadgets get the
# same fixed address, whatever the kernel names them.
[Match]
MACAddress=02:00:a3:00:00:02 02:00:a3:00:01:02

[Network]
Address=10.42.1.2/24
Gateway=10.42.1.1

[Link]
RequiredForOnline=no
ConfigureWithoutCarrier=yes
NET

# NetworkManager must not fight systemd-networkd over the gadget interfaces.
# They are matched by MAC so the RNDIS and ECM gadgets are both covered.
mkdir -p /etc/NetworkManager/conf.d
cat > /etc/NetworkManager/conf.d/99-a3-usb-unmanaged.conf <<'NM'
[keyfile]
unmanaged-devices=mac:02:00:a3:00:00:02;mac:02:00:a3:00:01:02
NM

echo "== installing systemd unit =="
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

cat > /etc/a3-usbnet.conf <<'CONF'
# a3-usbnet: boot RNDIS window
#   KEEP=rndis   stay on RNDIS (never switch to ECM)
#   KEEP=ecm     switch to ECM immediately
#   no KEEP line = switch to ECM 180 s after boot
CONF

systemctl daemon-reload
systemctl enable a3-usbnet.service
echo
echo "installed. start it now with:"
echo "  systemctl start a3-usbnet       # 180 s RNDIS window, then ECM"
echo "  a3-gadget-ecm start             # switch to ECM right now"
echo "  a3-gadget-ecm stop              # back to RNDIS"
echo "  a3-gadget-ecm status            # current state"
