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
echo "   $(stat -c%s "$STAGE/usr/sbin/a3wcn") bytes, $(file -b "$STAGE/usr/sbin/a3wcn" 2>/dev/null || echo aarch64)"

echo "== unit and installer =="
install -D -m 0644 "$PW_DIR/a3-wifi.service" "$STAGE/etc/systemd/system/a3-wifi.service"
install -D -m 0755 "$PW_DIR/install.sh" "$STAGE/install.sh"
sed -i "s/@VERSION@/$VERSION/" "$STAGE/install.sh"

echo "== firmware =="
mkdir -p "$STAGE/lib/firmware"
for f in WMT_SOC.cfg \
         ROMv4_be_patch_1_0_hdr.bin \
         ROMv4_be_patch_1_1_hdr.bin \
         WIFI_RAM_CODE_6759; do
  if [ -f "$FW_SRC/$f" ]; then
    install -m 0644 "$FW_SRC/$f" "$STAGE/lib/firmware/$f"
    echo "   $f"
  else
    echo "   $f (not in $FW_SRC - skipped)" >&2
  fi
done
# NVRAM: the WLAN driver accepts exactly sizeof(WIFI_CFG_PARAM_STRUCT) bytes, which with
# CFG_SUPPORT_PCC=1 in this tree is 1026. The firmware directory also carries an older
# 1024-byte WIFI_NVRAM, which the driver would reject, so the size decides.
NVRAM_SIZE=1026
NVRAM_PICKED=
for cand in "$FW_SRC/APRDEB_WIFI" "$FW_SRC/WIFI_NVRAM" \
            "$SELF_ROOT/../android/extracted/APCFG/APRDEB/WIFI"; do
  [ -f "$cand" ] || continue
  size=$(stat -c%s "$cand")
  if [ "$size" = "$NVRAM_SIZE" ]; then
    NVRAM_PICKED=$cand
    break
  fi
  echo "   $(basename "$cand"): $size bytes, not $NVRAM_SIZE - skipped" >&2
done
if [ -n "$NVRAM_PICKED" ]; then
  install -m 0644 "$NVRAM_PICKED" "$STAGE/lib/firmware/APRDEB_WIFI"
  echo "   APRDEB_WIFI ($NVRAM_SIZE bytes, device calibration, from $(basename "$NVRAM_PICKED"))"
else
  echo "   no $NVRAM_SIZE-byte NVRAM image: the driver will use a default MAC." >&2
  echo "   To include one, dump the phone nvdata APRDEB/WIFI to" >&2
  echo "   Platform/OPPO/A3Pkg/Firmware/APRDEB_WIFI before packaging." >&2
fi

cat > "$STAGE/README.md" <<README
# A3 WiFi userspace $VERSION

Userspace half of the MT6771/MT6631 connectivity stack for the OPPO A3 running
the ported mainline kernel. It replaces Android's \`wmt_loader\` and
\`wmt_launcher\`: the kernel drivers create \`/dev/wmtdetect\` at boot, and only
\`DO_MODULE_INIT\` on it makes \`/dev/stpwmt\` and \`/dev/wmtWifi\` appear.

## Install

    tar -xf $PKG_NAME.tar.gz
    cd $PKG_NAME
    sudo ./install.sh

Then:

    ip link show wlan0
    journalctl -u a3-wifi -b --no-pager

\`install.sh --check\` reports what would be installed without touching the
system. \`install.sh --uninstall\` removes the binary, unit and enable symlink.

Reinstalling is safe: files are replaced, the enable symlink is only created when
missing, and an existing NVRAM calibration image is never overwritten.

## What gets installed

| path | purpose |
|---|---|
| /usr/sbin/a3wcn | loader + launcher + power switch (static aarch64) |
| /etc/systemd/system/a3-wifi.service | runs \`a3wcn bringup\` before sysinit |
| /lib/firmware/WMT_SOC.cfg | WMT configuration, read by the driver at power-on |
| /lib/firmware/ROMv4_be_patch_1_{0,1}_hdr.bin | CONSYS ROM patches |
| /lib/firmware/WIFI_RAM_CODE_6759 | WLAN firmware (MT6771 maps to the 6759 image) |
| /lib/firmware/APRDEB_WIFI | per-device calibration, optional, never overwritten |

## Requirements

* The ported 6.18 kernel with the connectivity stack built in
  (\`CONFIG_MTK_COMBO\`, \`CONFIG_MTK_BTIF\`, \`CONFIG_CFG80211=y\`).
* systemd (the installer falls back to a warning without it).
README

echo "== packaging =="
( cd "$OUT_DIR" && tar --mtime=@0 --owner=0 --group=0 --numeric-owner --sort=name \
    -czf "$PKG_NAME.tar.gz" "$PKG_NAME" )
echo
echo "package: $OUT_DIR/$PKG_NAME.tar.gz ($(stat -c%s "$OUT_DIR/$PKG_NAME.tar.gz") bytes)"
tar -tzf "$OUT_DIR/$PKG_NAME.tar.gz" | sed 's/^/  /'
