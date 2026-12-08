#!/bin/sh
# Create the A3 USB gadget: an RNDIS network interface plus an ACM serial port.
#
# This is the configuration the stock Android image exposes and the one the fnOS
# image keeps: RNDIS gives Windows and Linux hosts a network link over the OTG
# cable, ACM gives ttyGS0 - the only console on this device, since the physical
# UART is not wired.
#
#   a3-usb-gadget start    build the gadget and bind it
#   a3-usb-gadget stop     unbind and tear it down
#   a3-usb-gadget status   report what is there
#
# The MAC addresses match the ones the fnOS image has always used, so the host
# keeps the same address across a reflash and any dhcpd lease it holds stays
# valid:
#   device side  02:00:a3:00:00:02
#   host   side  02:00:a3:00:00:01
#
# Deliberately not a daemon: configfs state lives in the kernel, so "start"
# is idempotent and a reboot clears it.
set -eu

GADGET_NAME=a3
G=/sys/kernel/config/usb_gadget/$GADGET_NAME
DEV_MAC=02:00:a3:00:00:02
HOST_MAC=02:00:a3:00:00:01
IP_DEV=10.42.1.2/24

log() { echo "a3-usb-gadget: $*"; }
die() { echo "a3-usb-gadget: $*" >&2; exit 1; }

find_udc() {
    for u in /sys/class/udc/*; do
        [ -e "$u" ] || continue
        basename "$u"
        return 0
    done
    return 1
}

# The RNDIS interface name is not fixed (usb0, usb1, ...), so find it by the
# device MAC the gadget was given rather than by guessing.
find_iface() {
    for i in /sys/class/net/*; do
        [ -e "$i" ] || continue
        [ "$(cat "$i/address" 2>/dev/null)" = "$DEV_MAC" ] && { basename "$i"; return 0; }
    done
    return 1
}

teardown() {
    if [ -d "$G" ]; then
        # Unbind first: writing "" to UDC disconnects the gadget, which is what
        # lets the configfs tree be removed. Skipping it leaves EBUSY behind.
        if [ -e "$G/UDC" ] && [ -s "$G/UDC" ]; then
            echo "" > "$G/UDC" 2>/dev/null || true
        fi
        for l in "$G"/configs/c.1/rndis.usb0 "$G"/configs/c.1/acm.usb0; do
            [ -L "$l" ] && rm -f "$l"
        done
        rmdir "$G"/configs/c.1/strings/0x409 2>/dev/null || true
        rmdir "$G"/configs/c.1 2>/dev/null || true
        rmdir "$G"/functions/rndis.usb0 2>/dev/null || true
        rmdir "$G"/functions/acm.usb0 2>/dev/null || true
        rmdir "$G"/strings/0x409 2>/dev/null || true
        rmdir "$G" 2>/dev/null || true
    fi
}

start() {
    [ -d /sys/kernel/config ] || die "configfs is not mounted (mount -t configfs none /sys/kernel/config)"
    [ -d /sys/kernel/config/usb_gadget ] || die "no usb_gadget in configfs - CONFIG_USB_CONFIGFS missing from the kernel"

    udc=$(find_udc) || die "no UDC in /sys/class/udc - the USB device controller did not probe"

    # Rebuild from scratch: a half-built gadget from a failed boot is worse than
    # none, and this is cheap.
    teardown

    mkdir -p "$G"
    echo 0x1d6b > "$G/idVendor"     # Linux Foundation
    echo 0x0104 > "$G/idProduct"    # Multifunction Composite Gadget
    echo 0x0100 > "$G/bcdDevice"
    echo 0x0200 > "$G/bcdUSB"
    echo 0xEF   > "$G/bDeviceClass" # misc / interface association
    echo 0x02   > "$G/bDeviceSubClass"
    echo 0x01   > "$G/bDeviceProtocol"

    mkdir -p "$G/strings/0x409"
    echo "OPPO"          > "$G/strings/0x409/manufacturer"
    echo "A3 (MT6771)"   > "$G/strings/0x409/product"
    echo "a3-0001"       > "$G/strings/0x409/serialnumber"

    mkdir -p "$G/configs/c.1/strings/0x409"
    echo "RNDIS + ACM"   > "$G/configs/c.1/strings/0x409/configuration"
    echo 500             > "$G/configs/c.1/MaxPower"

    mkdir -p "$G/functions/rndis.usb0"
    echo "$DEV_MAC"  > "$G/functions/rndis.usb0/dev_addr"
    echo "$HOST_MAC" > "$G/functions/rndis.usb0/host_addr"
    # The Microsoft OS descriptors are what make Windows bind its own RNDIS
    # driver instead of showing an unknown device.
    echo 1 > "$G/os_desc/use" 2>/dev/null || true
    echo 0xcd > "$G/os_desc/b_vendor_code" 2>/dev/null || true
    echo "MSFT100" > "$G/os_desc/qw_sign" 2>/dev/null || true
    ln -sf "$G/functions/rndis.usb0" "$G/configs/c.1/rndis.usb0"

    mkdir -p "$G/functions/acm.usb0"
    ln -sf "$G/functions/acm.usb0" "$G/configs/c.1/acm.usb0"

    echo "$udc" > "$G/UDC"
    log "bound to UDC $udc"

    # Wait for the netdev the RNDIS function creates, then address it. The
    # interface only appears once the host side has enumerated in some kernel
    # versions, so this must not be fatal.
    n=0
    while [ "$n" -lt 20 ]; do
        if ifc=$(find_iface); then
            ip link set "$ifc" up 2>/dev/null || true
            ip addr replace "$IP_DEV" dev "$ifc" 2>/dev/null || true
            log "network: $ifc is up at $IP_DEV"
            break
        fi
        n=$((n + 1))
        sleep 0.5
    done
    [ "$n" -ge 20 ] && log "note: no RNDIS netdev appeared yet (it shows up when a host enumerates)"

    log "ACM console is /dev/ttyGS0"
    return 0
}

status() {
    if [ -d "$G" ] && [ -s "$G/UDC" ]; then
        echo "gadget: bound to $(cat "$G/UDC")"
        ifc=$(find_iface) && echo "network: $ifc $(ip -4 -o addr show "$ifc" 2>/dev/null | awk '{print $4}')" || echo "network: no RNDIS interface"
        [ -c /dev/ttyGS0 ] && echo "console: /dev/ttyGS0 present" || echo "console: /dev/ttyGS0 missing"
    else
        echo "gadget: not bound"
    fi
}

case "${1:-}" in
    start)  start  ;;
    stop)   teardown; log "torn down" ;;
    restart) teardown; start ;;
    status) status ;;
    *) echo "usage: $0 {start|stop|restart|status}" >&2; exit 2 ;;
esac
