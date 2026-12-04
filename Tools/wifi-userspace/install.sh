#!/bin/sh
# ---------------------------------------------------------------------------
# A3 WiFi userspace installer (MT6771 + MT6631 / CONSYS)
#
# Installs the userspace half of the connectivity stack: a3wcn (the equivalent
# of Android's wmt_loader + wmt_launcher), the a3-wifi systemd unit and the
# firmware the driver asks for. The kernel side must already be the ported
# 6.18 image; this package does not touch the kernel.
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
ROOT=${ROOT:-}
case "$ROOT" in
  */) ;;
  "") ;;
  *) ROOT="$ROOT/" ;;
esac

SERVICE=a3-wifi.service
BIN_DST="${ROOT}usr/sbin/a3wcn"
UNIT_DST="${ROOT}etc/systemd/system/$SERVICE"
WANTS_DIR="${ROOT}etc/systemd/system/sysinit.target.wants"
WANTS_LINK="$WANTS_DIR/$SERVICE"
FW_DIR="${ROOT}lib/firmware"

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
  [ -z "$ROOT" ] || return 1
  command -v systemctl >/dev/null 2>&1 || return 1
  [ -d /run/systemd/system ] || return 1
}

as_root() {
  if [ -z "$ROOT" ]; then
    [ "$(id -u)" = 0 ] || die "must run as root (or set ROOT= to stage into a directory)"
  fi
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
  rm -f "$WANTS_LINK" "$UNIT_DST" "$BIN_DST"
  if have_systemd; then systemctl daemon-reload || true; fi
  say "removed $BIN_DST, $UNIT_DST and the enable symlink"
  say "firmware under $FW_DIR was left in place; delete it by hand if you want it gone"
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
  for f in "$SELF_DIR"/lib/firmware/*; do
    [ -f "$f" ] || continue
    say "                  $FW_DIR/$(basename "$f")"
  done
  if [ -e "$BIN_DST" ]; then say "already present : yes (would be replaced)"; else say "already present : no"; fi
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

if [ -d "$SELF_DIR/lib/firmware" ]; then
  for f in "$SELF_DIR"/lib/firmware/*; do
    [ -f "$f" ] || continue
    base=$(basename "$f")
    case "$base" in
      APRDEB_WIFI)
        # Per-device calibration image (MAC, country code, TX power table). It is
        # dumped from this phone's own nvdata, so an image that is already on the
        # system always wins - reinstalling or installing a package built for
        # another device must never replace it.
        if [ -e "$FW_DIR/$base" ] && [ "$FORCE_FIRMWARE" != 1 ]; then
          say "kept existing $FW_DIR/$base (device calibration)"
          continue
        fi
        ;;
    esac
    install -D -m 0644 "$f" "$FW_DIR/$base"
    say "installed $FW_DIR/$base"
  done
fi

# ---------------------------------------------------------------------------
# systemd wiring: enable is idempotent, the symlink is recreated only if wrong
# ---------------------------------------------------------------------------
if have_systemd; then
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
