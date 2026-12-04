#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Build a self-contained userspace WiFi installer for the OPPO A3 (MT6771 +
# MT6631 CONSYS).
#
# The tarball unpacks to a directory whose install.sh installs, enables and
# starts the WiFi bring-up on the running system, and is safe to run again.
#
#   Tools/mk-wifi-userspace.sh [--out DIR]
#
# Layout of the produced package:
#
#   a3-wifi-userspace-<version>/
#     install.sh                       idempotent installer / uninstaller
#     README.md
#     usr/sbin/a3wcn                   static aarch64 binary, no cgo
#     etc/systemd/system/a3-wifi.service
#     lib/firmware/...                 WMT_SOC.cfg, ROM patch bundles, optional NVRAM
#
# The NVRAM image (APRDEB_WIFI, 1026 bytes) is a dump of the phone's own nvdata
# partition and carries the device MAC, so it is only included when it has been
# placed in Platform/OPPO/A3Pkg/Firmware/APRDEB_WIFI locally. Without it the
# driver connects with a default MAC and power table.
# ---------------------------------------------------------------------------
set -euo pipefail

SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
PW_DIR="$SELF_ROOT/Tools/wifi-userspace"
FW_SRC="$SELF_ROOT/Platform/OPPO/A3Pkg/Firmware"

OUT_DIR=""
while [ $# -gt 0 ]; do
  case "$1" in
    --out) OUT_DIR=$2; shift 2 ;;
    -h|--help) sed -n '2,26p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

VERSION=$(git -C "$SELF_ROOT" describe --tags --always --dirty 2>/dev/null || echo dev)
OUT_DIR=${OUT_DIR:-$SELF_ROOT/out}
# Make it absolute now: the a3wcn build runs in a subshell that changes directory,
# and a relative -o path would then resolve somewhere else entirely.
OUT_DIR=$(mkdir -p "$OUT_DIR" && cd "$OUT_DIR" && pwd)
PKG_NAME="a3-wifi-userspace-$VERSION"
STAGE="$OUT_DIR/$PKG_NAME"

GO=${GO:-$(command -v go || echo /workspace/.tools/go/bin/go)}

echo "== a3wcn =="
mkdir -p "$STAGE/usr/sbin"
# Static, no cgo: the package has to run on the device without any extra libs.
if [ -x "$GO" ] && ( cd "$SELF_ROOT/Tools/a3wcn" && \
    CGO_ENABLED=0 GOOS=linux GOARCH=arm64 \
    "$GO" build -trimpath -ldflags '-s -w' -o "$STAGE/usr/sbin/a3wcn" . ); then
  echo "   built from source"
elif [ -f "$SELF_ROOT/Tools/a3wcn/prebuilt/a3wcn" ]; then
  install -m 0755 "$SELF_ROOT/Tools/a3wcn/prebuilt/a3wcn" "$STAGE/usr/sbin/a3wcn"
  echo "   used the prebuilt binary (no usable Go toolchain)"
else
  echo "ERROR: no Go toolchain and no prebuilt binary" >&2
  exit 1
fi
chmod 0755 "$STAGE/usr/sbin/a3wcn"
a3wcn_size=$(stat -c%s "$STAGE/usr/sbin/a3wcn")
a3wcn_arch=$(file -b "$STAGE/usr/sbin/a3wcn" 2>/dev/null || echo "aarch64 (file(1) unavailable)")
echo "   $a3wcn_size bytes, $a3wcn_arch"

echo "== unit and installer =="
install -D -m 0644 "$PW_DIR/a3-wifi.service" "$STAGE/etc/systemd/system/a3-wifi.service"
install -D -m 0755 "$PW_DIR/install.sh" "$STAGE/install.sh"
sed -i "s/@VERSION@/$VERSION/" "$STAGE/install.sh"

# No firmware in this package on purpose: the kernel boot bundle already installs
# WMT_SOC.cfg, the ROM patch bundles, WIFI_RAM_CODE_6759 and the per-device
# calibration into /lib/firmware. Duplicating them here would let the two packages
# drift apart, and would ship the device MAC in two places.
echo "== firmware: shipped by the kernel bundle, not duplicated here =="

cat > "$STAGE/README.md" <<'README'
# A3 WiFi userspace @VERSION@

The userspace half of the MT6771/MT6631 connectivity stack for the OPPO A3. It replaces Android's
`wmt_loader` and `wmt_launcher`, which the kernel package does not provide. Firmware is **not**
included: the kernel boot bundle already installs it into /lib/firmware.

## Why this is needed

The kernel drivers create `/dev/wmtdetect` at boot. `/dev/stpwmt` and `/dev/wmtWifi` only appear
after `COMBO_IOCTL_DO_MODULE_INIT` runs on `/dev/wmtdetect`, and the WiFi power-on (the blocking
write of "1" to `/dev/wmtWifi`) waits at its start for someone to answer the driver's `srh_patch`
command. Without this package neither node exists, so that write never happens.

## Install

    tar -xf @PKG@.tar.gz
    cd @PKG@
    sudo ./install.sh

Then:

    ip link show wlan0
    journalctl -u a3-wifi -b --no-pager

`install.sh --check` reports what would be installed without touching the system.
`install.sh --uninstall` removes the binary, unit and enable symlink.

Reinstalling is safe: files are replaced, the enable symlink is only created when missing, and the
service is stopped before the files it uses are replaced.

## What gets installed

| path | purpose |
|---|---|
| /usr/sbin/a3wcn | loader + launcher + power switch (static aarch64, no cgo) |
| /etc/systemd/system/a3-wifi.service | runs `a3wcn bringup` before sysinit |

## Requirements

* The ported 6.18 kernel with the connectivity stack built in
  (`CONFIG_MTK_COMBO`, `CONFIG_MTK_BTIF`, `CONFIG_CFG80211=y`).
* Its boot bundle installed - that is what puts WMT_SOC.cfg, the ROM patches,
  WIFI_RAM_CODE_6759 and the device calibration into /lib/firmware.
* systemd (the installer warns and skips activation without it).
README

# The heredoc above is quoted so its backticks and $ stay literal; the two
# placeholders are filled in here.
sed -i "s|@VERSION@|$VERSION|g; s|@PKG@|$PKG_NAME|g" "$STAGE/README.md"

echo "== packaging =="
( cd "$OUT_DIR" && tar --mtime=@0 --owner=0 --group=0 --numeric-owner --sort=name \
    -czf "$PKG_NAME.tar.gz" "$PKG_NAME" )
echo
echo "package: $OUT_DIR/$PKG_NAME.tar.gz ($(stat -c%s "$OUT_DIR/$PKG_NAME.tar.gz") bytes)"
tar -tzf "$OUT_DIR/$PKG_NAME.tar.gz" | sed 's/^/  /'
