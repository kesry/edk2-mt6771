#!/bin/sh
# ---------------------------------------------------------------------------
# A3 WiFi userspace installer (MT6771 + MT6631 / CONSYS)
#
# Installs the userspace half of the connectivity stack: a3wcn (the equivalent
# of Android's wmt_loader + wmt_launcher) and the a3-wifi systemd unit.
# Firmware is not part of this package - the kernel boot bundle installs it into
# /lib/firmware - so that bundle has to be installed first.
#
# Safe to run repeatedly: every step replaces or skips rather than appends, the
# service is stopped before the files it uses are replaced, and no user data is
# overwritten (see the NVRAM note below).
#
#   ./install.sh              install and start
#   ./install.sh --no-start   install only
#   ./install.sh --uninstall  remove everything this package installs
#   ./install.sh --check      report what would happen, change nothing
#
# Environment:
#   ROOT=/somewhere   install into a staging root instead of /
#   A3WCN_NO_DEPMOD=1 skip depmod (kernel modules are built in on this board)
# ---------------------------------------------------------------------------
set -eu

PACKAGE_VERSION='@VERSION@'

SELF_DIR=$(cd "$(dirname "$0")" && pwd)
# Always an absolute path with a trailing slash. Leaving it empty used to make every
# destination relative ($ROOT + "usr/sbin/a3wcn"), so running the installer from inside the
# unpacked package tried to copy the binary onto itself.
ROOT=${ROOT:-/}
case "$ROOT" in
  */) ;;
  *) ROOT="$ROOT/" ;;
esac
STAGING=0
[ "$ROOT" = "/" ] || STAGING=1

SERVICE=a3-wifi.service
BIN_DST="${ROOT}usr/sbin/a3wcn"
UNIT_DST="${ROOT}etc/systemd/system/$SERVICE"
# The unit is WantedBy=multi-user.target: a WiFi power-on takes tens of seconds, so it waits
# until the system is up instead of blocking sysinit, and NetworkManager simply sees wlan0
# appear a moment later.
WANTS_DIR="${ROOT}etc/systemd/system/multi-user.target.wants"
WANTS_LINK="$WANTS_DIR/$SERVICE"
# Earlier releases enabled the unit from sysinit.target.wants; that symlink has to go, or the
# old ordering keeps running on systems that upgrade in place.
LEGACY_WANTS_LINK="${ROOT}etc/systemd/system/sysinit.target.wants/$SERVICE"
FW_CHECK="${ROOT}lib/firmware/WMT_SOC.cfg"

START=1
ACTION=install
FORCE_FIRMWARE=0

for arg in "$@"; do
  case "$arg" in
    --no-start)   START=0 ;;
    --uninstall)  ACTION=uninstall ;;
    --check)      ACTION=check ;;
    --force-firmware) FORCE_FIRMWARE=1 ;;
    -h|--help)    sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) printf 'unknown argument: %s\n' "$arg" >&2; exit 2 ;;
  esac
done

say()  { printf '%s\n' "$*"; }
warn() { printf 'warning: %s\n' "$*" >&2; }
die()  { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

have_systemd() {
  [ "$STAGING" = 0 ] || return 1
  command -v systemctl >/dev/null 2>&1 || return 1
  [ -d /run/systemd/system ] || return 1
}

as_root() {
  [ "$STAGING" = 1 ] && return 0
  [ "$(id -u)" = 0 ] || die "must run as root (or set ROOT=<dir> to stage into a directory)"
}

# ---------------------------------------------------------------------------
# uninstall
# ---------------------------------------------------------------------------
if [ "$ACTION" = uninstall ]; then
  as_root
  if have_systemd; then
    systemctl stop "$SERVICE" 2>/dev/null || true
    systemctl disable "$SERVICE" 2>/dev/null || true
  fi
  rm -f "$WANTS_LINK" "$LEGACY_WANTS_LINK" "$UNIT_DST" "$BIN_DST"
  if have_systemd; then systemctl daemon-reload || true; fi
  say "removed $BIN_DST, $UNIT_DST and the enable symlink"
  say "firmware under /lib/firmware belongs to the kernel bundle and was left alone"
  exit 0
fi

# ---------------------------------------------------------------------------
# sanity checks
# ---------------------------------------------------------------------------
[ -f "$SELF_DIR/usr/sbin/a3wcn" ]              || die "package incomplete: usr/sbin/a3wcn is missing"
[ -f "$SELF_DIR/etc/systemd/system/$SERVICE" ] || die "package incomplete: the unit file is missing"

if [ -r /proc/device-tree/compatible ]; then
  compat=$(tr -d '\0' < /proc/device-tree/compatible 2>/dev/null || true)
  case "$compat" in
    *mt6771*|*MT6771*) ;;
    *) warn "this device does not look like an MT6771 ($compat)" ;;
  esac
fi

if [ "$ACTION" = check ]; then
  say "package version : $PACKAGE_VERSION"
  say "would install   : $BIN_DST"
  say "                  $UNIT_DST"
  if [ -e "$BIN_DST" ]; then say "already present : yes (would be replaced)"; else say "already present : no"; fi
  if [ -e "$FW_CHECK" ]; then say "kernel firmware  : present ($FW_CHECK)"; else say "kernel firmware  : MISSING - install the kernel boot bundle first"; fi
  exit 0
fi

as_root
say "A3 WiFi userspace $PACKAGE_VERSION"

# ---------------------------------------------------------------------------
# stop whatever is running so the device nodes are free; ignore "not loaded"
# ---------------------------------------------------------------------------
if have_systemd; then
  systemctl stop "$SERVICE" 2>/dev/null || true
fi

# ---------------------------------------------------------------------------
# files
# ---------------------------------------------------------------------------
install -D -m 0755 "$SELF_DIR/usr/sbin/a3wcn" "$BIN_DST"
say "installed $BIN_DST"

install -D -m 0644 "$SELF_DIR/etc/systemd/system/$SERVICE" "$UNIT_DST"
say "installed $UNIT_DST"

# ---------------------------------------------------------------------------
# precondition: the kernel boot bundle owns /lib/firmware
# ---------------------------------------------------------------------------
# This package deliberately ships no firmware. Without WMT_SOC.cfg the driver
# reads no configuration, and the ROM patch it expects at power-on is missing,
# so fail early with an actionable message instead of a confusing bring-up.
if [ ! -f "$FW_CHECK" ]; then
  warn "$FW_CHECK is missing - install the kernel boot bundle first"
  warn "the userspace files below are still installed, but WiFi will not come up"
fi

# ---------------------------------------------------------------------------
# systemd wiring: enable is idempotent, the symlink is recreated only if wrong
# ---------------------------------------------------------------------------
if have_systemd; then
  rm -f "$LEGACY_WANTS_LINK"
  mkdir -p "$WANTS_DIR"
  if [ -L "$WANTS_LINK" ]; then
    current=$(readlink "$WANTS_LINK" || true)
    if [ "$current" != "../$SERVICE" ]; then
      ln -sfn "../$SERVICE" "$WANTS_LINK"
      say "refresh enable symlink (was: $current)"
    fi
  elif [ -e "$WANTS_LINK" ]; then
    warn "$WANTS_LINK exists and is not a symlink; leaving it alone"
  else
    ln -sfn "../$SERVICE" "$WANTS_LINK"
    say "enabled $SERVICE"
  fi

  systemctl daemon-reload || warn "daemon-reload failed"

  if [ "$START" = 1 ]; then
    say "starting $SERVICE (this powers CONSYS on and loads the WLAN firmware)"
    if systemctl restart "$SERVICE"; then
      say "service started"
    else
      warn "service failed to start; inspect with: journalctl -u $SERVICE -b --no-pager"
      exit 1
    fi
  else
    say "installed without starting (run: systemctl start $SERVICE)"
  fi
else
  warn "systemd not detected; files installed but the service was not enabled or started"
  warn "run manually: /usr/sbin/a3wcn bringup -f /lib/firmware"
fi

say "done"
