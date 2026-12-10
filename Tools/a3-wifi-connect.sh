#!/bin/sh
# a3-wifi-connect - join a WiFi network on the OPPO A3 (MT6771 + MT6631).
#
# Installed as /usr/local/sbin/a3-wifi-connect in both distribution images.
# It is a thin, predictable front end for nmcli: the reasons it exists at all
# are that (a) NetworkManager only knows about wlan0 after a3-wifi has powered
# CONSYS on, so a bare "nmcli device wifi connect" fails confusingly when that
# has not happened yet, and (b) when a connection fails the interesting facts
# are spread over three commands nobody remembers at the console.
#
#   a3-wifi-connect                      list the SSIDs wlan0 can see
#   a3-wifi-connect <SSID> <password>    join that network and print the address
#   a3-wifi-connect <SSID> ""            join an open network
#   a3-wifi-connect -h                   usage
#
# Output and diagnostics are plain text on purpose: this runs on ttyGS0, the
# USB ACM console, which is often the only console on the device.
#
# Written for busybox ash (Alpine) as well as dash/bash (Debian): no arrays, no
# [[ ]], no bash-only printf, no `local` beyond what both shells accept.
set -u

PROG=${0##*/}
# Overridable so the tool stays usable if the vendor driver ever names the
# interface differently (it registers wlan0 today).
IFACE=${A3_WIFI_IFACE:-wlan0}

say()  { printf '%s\n' "$*"; }
warn() { printf '%s\n' "$*" >&2; }
die()  { printf '%s: %s\n' "$PROG" "$*" >&2; exit 1; }

usage() {
    cat <<USAGE
usage: $PROG [<SSID> <password>]

  (no arguments)        list the WiFi networks $IFACE can see
  <SSID> <password>     join that network and print the address
                        ("" as the password joins an open network)
  -h, --help            this text

Networks joined this way are stored by NetworkManager and come back on the next
boot. Equivalent raw commands:
    nmcli device wifi list
    nmcli -g IP4.ADDRESS device show $IFACE
USAGE
}

# --- environment probes ----------------------------------------------------
# Which init system is running decides how much of this can be reported; the
# rest of the script only speaks nmcli, which is the same on both images.
init_kind() {
    if command -v rc-service >/dev/null 2>&1; then
        echo openrc
    elif command -v systemctl >/dev/null 2>&1; then
        echo systemd
    else
        echo none
    fi
}

have_nmcli() {
    command -v nmcli >/dev/null 2>&1
}

# nmcli talks to the daemon over D-Bus and returns a non-zero exit status with a
# one-line error when the daemon is not up, which is far less obvious than
# "NetworkManager is not running".
nm_running() {
    [ "$(nmcli -t -f RUNNING general 2>/dev/null)" = "running" ]
}

svc_state() {
    case "$(init_kind)" in
        openrc)  rc-service "$1" status 2>&1 | head -n 3 ;;
        systemd) systemctl --no-pager --lines=0 status "$1" 2>&1 | head -n 3 ;;
        *)       echo "(no init system detected)" ;;
    esac
}

# Why this exists twice: Alpine has no journal, NetworkManager logs through
# syslog there (busybox logread), Debian keeps the journal.
nm_log() {
    if command -v journalctl >/dev/null 2>&1; then
        journalctl -u NetworkManager -n 20 --no-pager 2>/dev/null
    elif command -v logread >/dev/null 2>&1; then
        logread 2>/dev/null | grep -i 'networkmanager\|wpa_supplicant' | tail -n 20
    elif [ -r /var/log/messages ]; then
        grep -i 'networkmanager\|wpa_supplicant' /var/log/messages 2>/dev/null | tail -n 20
    else
        echo "(no NetworkManager log found: neither journalctl nor /var/log/messages)"
    fi
}

start_hint() {
    case "$(init_kind)" in
        openrc)  echo "  rc-service dbus start; rc-service networkmanager start" ;;
        systemd) echo "  systemctl start NetworkManager" ;;
        *)       echo "  start the NetworkManager daemon for your init system" ;;
    esac
}

# wlan0 only appears once a3wcn has powered CONSYS on and wlan_drv_gen3 has
# registered the netdev (docs/wifi.md section 6). Report the state of that
# service instead of leaving the user with "nmcli: no such device".
wifi_bringup_state() {
    say "a3-wifi:"
    case "$(init_kind)" in
        openrc)  svc_state a3-wifi ;;
        systemd) svc_state a3-wifi.service ;;
    esac
    if command -v dmesg >/dev/null 2>&1; then
        say "recent wlan lines from the kernel log:"
        dmesg 2>/dev/null | grep -i 'wlan\|wifi\|WMT\|CONSYS' | tail -n 10
    fi
}

need_daemon() {
    have_nmcli || die "nmcli is not installed. Alpine: apk add networkmanager networkmanager-cli networkmanager-openrc dbus dbus-openrc. Debian: apt-get install network-manager"
    if ! nm_running; then
        warn "NetworkManager is not running on the D-Bus system bus."
        say "state:"
        case "$(init_kind)" in
            openrc)  svc_state networkmanager ;;
            systemd) svc_state NetworkManager.service ;;
        esac
        say "start it with:"
        start_hint
        exit 1
    fi
}

# The device is listed as soon as the driver registered it, but it can also be
# present and unmanaged (see /etc/NetworkManager/conf.d/90-a3.conf: usb0 is
# deliberately unmanaged, wlan0 is not).
have_iface() {
    nmcli -t -f DEVICE device status 2>/dev/null | cut -d: -f1 | grep -qx "$IFACE"
}

need_wlan() {
    have_iface && return 0
    warn "NetworkManager does not see $IFACE."
    say "devices it does see:"
    nmcli -f DEVICE,TYPE,STATE device status 2>/dev/null || true
    say ""
    say "Usual cause: the WiFi power-on (a3-wifi) has not run yet, or it failed."
    wifi_bringup_state
    say ""
    say "Try: start a3-wifi, wait for the 'wlan0 is up' line in the kernel log,"
    say "then run this command again."
    exit 1
}

root_hint() {
    [ "$(id -u)" = "0" ] && return 0
    # nmcli is authorised through polkit, which the images do not install unless
    # asked for: as root there is no polkit round trip at all. A non-root user
    # needs either doas/sudo or [main] auth-polkit=false in the NM config.
    warn "not running as root: nmcli will probably be refused by policy"
}

# --- the two things this tool does ----------------------------------------
list_networks() {
    say "scanning on $IFACE (a few seconds)..."
    # An explicit rescan first: the driver's scan results can be empty right
    # after association, and "no networks" is the least useful answer here.
    nmcli device wifi rescan ifname "$IFACE" >/dev/null 2>&1 || true
    sleep 2
    out=$(nmcli -f SSID,SIGNAL,SECURITY,CHAN device wifi list ifname "$IFACE" 2>&1)
    say "$out"
    case "$out" in
        *"No networks"*|*"No Wi-Fi"*|"")
            say ""
            say "No SSID came back. The radio may still be powering on, or the"
            say "scan was rejected by the driver. Check:"
            say "  nmcli device status"
            say "  iw dev $IFACE scan | grep SSID | head"
            say "  dmesg | grep -i wlan | tail"
            ;;
    esac
}

connect_network() {
    ssid=$1
    psk=$2
    say "joining \"$ssid\" on $IFACE..."

    if [ -n "$psk" ]; then
        out=$(nmcli device wifi connect "$ssid" password "$psk" ifname "$IFACE" 2>&1)
    else
        out=$(nmcli device wifi connect "$ssid" ifname "$IFACE" 2>&1)
    fi
    rc=$?

    # A hidden SSID is not in the scan list, so the first attempt reports
    # "No network with SSID ... found" even though the credentials are fine.
    if [ "$rc" -ne 0 ]; then
        case "$out" in
            *"No network with SSID"*)
                say "hidden network, retrying with hidden yes"
                if [ -n "$psk" ]; then
                    out=$(nmcli device wifi connect "$ssid" password "$psk" hidden yes ifname "$IFACE" 2>&1)
                else
                    out=$(nmcli device wifi connect "$ssid" hidden yes ifname "$IFACE" 2>&1)
                fi
                rc=$?
                ;;
        esac
    fi

    [ -n "$out" ] && say "$out"

    if [ "$rc" -ne 0 ]; then
        warn "connection to \"$ssid\" failed"
        diagnose
        exit 1
    fi

    # Association and DHCP are two steps: nmcli returns as soon as the profile
    # is activated, which can be before the lease. Poll for the address rather
    # than printing an empty line the first time.
    n=0
    addr=
    while [ "$n" -lt 30 ]; do
        addr=$(nmcli -g IP4.ADDRESS device show "$IFACE" 2>/dev/null | head -n 1)
        [ -n "$addr" ] && break
        n=$((n + 1))
        sleep 1
    done

    if [ -z "$addr" ]; then
        warn "associated, but no IPv4 address after 30 s"
        say "  profile: $(nmcli -g GENERAL.CONNECTION device show "$IFACE" 2>/dev/null)"
        say "  state:   $(nmcli -g GENERAL.STATE device show "$IFACE" 2>/dev/null)"
        say "This is usually DHCP (no server on that SSID) or a wrong PSK that"
        say "still associated once. Check: nmcli device show $IFACE"
        exit 1
    fi

    say "connected: $(nmcli -g GENERAL.CONNECTION device show "$IFACE" 2>/dev/null)"
    say "address:   $addr"
    gw=$(nmcli -g IP4.GATEWAY device show "$IFACE" 2>/dev/null | head -n 1)
    [ -n "$gw" ] && say "gateway:   $gw"
    dns=$(nmcli -g IP4.DNS device show "$IFACE" 2>/dev/null | tr '\n' ' ')
    [ -n "$dns" ] && say "dns:       $dns"
    say ""
    say "The profile is stored, so this network is rejoined on the next boot."
}

# Everything that is worth knowing when the connect failed, in the order a
# person would ask for it.
diagnose() {
    say ""
    say "================ diagnostics ================"
    say "--- nmcli device status ---"
    nmcli device status 2>&1 || true
    say ""
    say "--- visible networks ---"
    nmcli -f SSID,SIGNAL,SECURITY device wifi list ifname "$IFACE" 2>&1 | head -n 12 || true
    say ""
    say "--- NetworkManager (last 20 lines) ---"
    nm_log
    say ""
    say "--- a3-wifi (WiFi power-on) ---"
    case "$(init_kind)" in
        openrc)  svc_state a3-wifi ;;
        systemd) svc_state a3-wifi.service ;;
    esac
    say ""
    say "--- kernel wlan lines ---"
    if command -v dmesg >/dev/null 2>&1; then
        dmesg 2>/dev/null | grep -i 'wlan\|wifi\|WMT\|CONSYS' | tail -n 15
    else
        say "(dmesg not available)"
    fi
    say "============================================="
}

# --- argument handling -----------------------------------------------------
case "${1:-}" in
    -h|--help|help)
        usage
        exit 0
        ;;
esac

case "$#" in
    0)
        need_daemon
        need_wlan
        list_networks
        ;;
    1)
        usage >&2
        die "missing password (use \"\" for an open network)"
        ;;
    2)
        root_hint
        need_daemon
        need_wlan
        connect_network "$1" "$2"
        ;;
    *)
        usage >&2
        die "unexpected extra arguments (quote the SSID if it contains spaces)"
        ;;
esac
