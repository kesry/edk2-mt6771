#!/bin/sh
# Build an ESP image from the official Debian arm64 DVD-1 ISO.
#
# The ISO is discovered on cdimage.debian.org (current release) and verified
# against SHA256SUMS, then reused from the cache on later runs.
#
# From the ISO we take:
#   install.a64/vmlinuz        installer kernel
#   install.a64/initrd.gz      installer initrd
#   efi/boot/bootaa64.efi      Debian's own GRUB (version matched, no extra deps)
#
# They are packed into a FAT32 image together with our board DTB.
#
# NOTE: the OPPO A3 "cache" partition is 452,984,832 bytes (432 MiB), so the
# image must not exceed that or fastboot rejects it with
# "sparse image size span overflow". The default here is 400 MiB.
#
# Two independent images can be produced:
#
#   $OUT                  (default esp-dvd.img)  GRUB at /EFI/BOOT/BOOTAA64.EFI.
#                                               This is the image that has always
#                                               been flashed and it is byte-for-byte
#                                               what this script produced before.
#   esp-refind.img        (only with REFIND=1)  rEFInd at /EFI/BOOT/BOOTAA64.EFI,
#                                               the same GRUB moved to
#                                               /EFI/grub/grubaa64.efi plus a
#                                               refind.conf.  See
#                                               docs/boot-flow.md, section
#                                               "两个 ESP 产物".
#
# The rEFInd binary itself is NOT downloaded here (this script's job is the
# Debian ISO); run Tools/fetch-refind.sh first.
#
# Usage:
#   Tools/fetch-debian-dvd-esp.sh [-o esp-dvd.img] [-c iso-cache] [-s sizeMB]
#   REFIND=1 Tools/fetch-debian-dvd-esp.sh ...      # + esp-refind.img
#
# Environment:
#   A3KERNEL / A3DTB   released kernel + dtb to embed on the ESP (rollback)
#   REFIND=1           also build esp-refind.img
#   REFIND_OUT         where to put it (default: <dir of $OUT>/esp-refind.img)
#   REFIND_EFI         rEFInd binary (default Tools/prebuilt/refind/refind_aa64.efi)
#   REFIND_DRIVERS     dir of drivers_aa64 files (default the fetched ones)
#   A3_TOOLS_DIR       dir holding A3Reboot.efi, A3Shutdown.efi and
#                      A3EmmcInfo.efi.  The first two become rEFInd menu entries
#                      5/6 (required for REFIND=1); A3EmmcInfo.efi goes to the
#                      ESP root in *both* variants because startup.nsh runs it.
#                      Built by ./build.sh (a3.dsc [Components]), deliberately not
#                      files in the firmware volume (a3.fdf), so they have to be
#                      handed in.  Tools/mkesp.sh refuses to write a menu entry
#                      whose loader is missing.  See docs/refind.md 3.2.
#   REFIND_DEFAULT, REFIND_TIMEOUT   see Tools/mkesp.sh
set -eu

OUT=esp-dvd.img
CACHE=${ISO_CACHE:-./iso-cache}
SIZE_MB=400

while getopts "o:c:s:" opt; do
  case "$opt" in
    o) OUT="$OPTARG" ;;
    c) CACHE="$OPTARG" ;;
    s) SIZE_MB="$OPTARG" ;;
    *) echo "usage: $0 [-o esp.img] [-c cache-dir] [-s sizeMB]" >&2; exit 1 ;;
  esac
done

SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
# cdimage.debian.org answers with an error page often enough that a single
# source is not good enough; walk a list and use the first one that answers.
MIRRORS="
https://cdimage.debian.org/debian-cd/current/arm64/iso-dvd
https://mirrors.tuna.tsinghua.edu.cn/debian-cd/current/arm64/iso-dvd
https://mirrors.ustc.edu.cn/debian-cd/current/arm64/iso-dvd
https://ftp.fau.de/cdimage/debian-cd/current/arm64/iso-dvd
https://mirror.rackspace.com/debian-cd/current/arm64/iso-dvd
"
BASE=""
mkdir -p "$CACHE"

echo "== discovering current arm64 DVD-1 ISO =="
NAME=""
for m in $MIRRORS; do
  n=$(curl -fsSL --max-time 90 "$m/" 2>/dev/null | grep -oE 'debian-[0-9.]+-arm64-DVD-1\.iso' | head -1)
  if [ -n "$n" ]; then
    NAME="$n"; BASE="$m"
    echo "   $NAME (from $m)"
    break
  fi
  echo "   no answer from $m"
done
[ -n "$NAME" ] || { echo "cannot discover the ISO on any mirror" >&2; exit 1; }

ISO="$CACHE/$NAME"
if [ ! -f "$ISO" ]; then
  GOT_IT=0
  for m in $MIRRORS; do
    echo "== downloading $NAME from $m =="
    if curl -fL --retry 3 --retry-all-errors --max-time 7200 -o "$ISO.part" "$m/$NAME"; then
      mv "$ISO.part" "$ISO"
      BASE="$m"
      GOT_IT=1
      break
    fi
    rm -f "$ISO.part"
  done
  [ "$GOT_IT" = 1 ] || { echo "download failed on every mirror" >&2; exit 1; }
fi
ls -lh "$ISO"

echo "== verifying checksum =="
for m in $BASE $MIRRORS; do
  curl -fsSL --max-time 120 "$m/SHA256SUMS" -o "$CACHE/SHA256SUMS" && break
done
WANT=$(grep " $NAME\$" "$CACHE/SHA256SUMS" | awk '{print $1}')
if [ -n "$WANT" ]; then
  GOT=$(sha256sum "$ISO" | awk '{print $1}')
  if [ "$WANT" != "$GOT" ]; then
    echo "checksum mismatch: want $WANT got $GOT" >&2
    rm -f "$ISO"
    exit 1
  fi
  echo "   ok $GOT"
else
  echo "   WARNING: $NAME not in SHA256SUMS, skipping verification"
fi

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

if command -v 7z >/dev/null 2>&1; then
  list()    { 7z l "$ISO" | awk '{print $NF}'; }
  extract() { 7z e -y -o"$WORK" "$ISO" "$1" >/dev/null; }
elif command -v bsdtar >/dev/null 2>&1; then
  list()    { bsdtar -tf "$ISO"; }
  extract() { bsdtar -xf "$ISO" -C "$WORK" "$1"; }
else
  echo "need p7zip-full or libarchive-tools to read the ISO" >&2
  exit 1
fi

echo "== locating files inside the ISO =="
# Print everything under efi/ so the real layout shows up in the build log.
list | grep -iE '^efi/' | head -40

# Prefer the real GRUB binary. Debian's efi/boot/bootaa64.efi is the signed
# shim, which then tries to load grubaa64.efi from the same directory; shipping
# only the shim makes the firmware print
#   Failed to open \\EFI\\BOOT\\grubaa64.efi - Not Found
#   start_image() returned Not Found, falling back to default loader
# Using grubaa64.efi directly as BOOTAA64.EFI avoids the shim entirely.
GRUB_PATH=$(list | grep -iE '^efi/boot/grubaa64\.efi$' | head -1)
SHIM_PATH=$(list | grep -iE '^efi/boot/bootaa64\.efi$' | head -1)
[ -n "$GRUB_PATH" ] || GRUB_PATH="$SHIM_PATH"
KERN_PATH=$(list | grep -E '^install\.[a-z0-9]+/vmlinuz$' | head -1)
INIT_PATH=$(list | grep -E '^install\.[a-z0-9]+/initrd\.gz$' | head -1)
[ -n "$KERN_PATH" ] || { echo "installer vmlinuz not found in ISO" >&2; exit 1; }
[ -n "$INIT_PATH" ] || { echo "installer initrd.gz not found in ISO" >&2; exit 1; }
echo "   kernel : $KERN_PATH"
echo "   initrd : $INIT_PATH"
if [ -n "$GRUB_PATH" ]; then
  echo "   grub   : $GRUB_PATH"
else
  echo "   grub   : NOT FOUND (will fall back to grub-mkstandalone)"
fi

extract "$KERN_PATH"
extract "$INIT_PATH"
[ -n "$GRUB_PATH" ] && extract "$GRUB_PATH"

VMLINUZ="$WORK/$(basename "$KERN_PATH")"
INITRD="$WORK/$(basename "$INIT_PATH")"
GRUBEFI=""
[ -n "$GRUB_PATH" ] && GRUBEFI="$WORK/$(basename "$GRUB_PATH")"

[ -f "$VMLINUZ" ] || { echo "kernel extraction failed" >&2; exit 1; }
[ -f "$INITRD" ]  || { echo "initrd extraction failed" >&2; exit 1; }
ls -lh "$VMLINUZ" "$INITRD"

DTB_SRC="$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb"
HOSTDTB=""
if command -v dtc >/dev/null 2>&1; then
  if dtc -I dtb -O dts -o "$WORK/a3.dts" "$DTB_SRC" 2>/dev/null; then
    sed -i 's/dr_mode = "peripheral"/dr_mode = "host"/' "$WORK/a3.dts"
    if dtc -I dts -O dtb -o "$WORK/a3-host.dtb" "$WORK/a3.dts" 2>/dev/null; then
      HOSTDTB="$WORK/a3-host.dtb"
      echo "   generated host-mode dtb (dr_mode=\"host\")"
    fi
  fi
else
  echo "   dtc missing, no host-mode dtb generated"
fi
OTGDTB=""
if command -v dtc >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
  if python3 "$SELF_ROOT/Tools/mk-otg-dtb.py" "$DTB_SRC" "$WORK/a3-otg.dtb"; then
    OTGDTB="$WORK/a3-otg.dtb"
  else
    echo "   OTG dtb generation failed, using the plain tree"
  fi
else
  echo "   dtc/python3 missing, no OTG dtb generated"
fi
SLOWDTB=""
if command -v dtc >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
  if python3 "$SELF_ROOT/Tools/mk-slow-mmc-dtb.py" "$DTB_SRC" "$WORK/a3-slow.dtb"; then
    SLOWDTB="$WORK/a3-slow.dtb"
  fi
fi
RAMOOPSDTB=""
# The merged tree ships inside the kernel bundle (/boot/a3.dtb); the ESP carries
# no DTB copy of its own.
SLOWDTB=""
if command -v dtc >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
  if python3 "$SELF_ROOT/Tools/mk-slow-mmc-dtb.py" "$DTB_SRC" "$WORK/a3-slow.dtb"; then
    SLOWDTB="$WORK/a3-slow.dtb"
  fi
fi
RAMOOPSDTB=""
LKDTB="$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb"
if command -v dtc >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1 && [ -f "$LKDTB" ]; then
  # Take the vendor reserved-memory map (ATF, TEE, CCCI, SCP, VPU, framebuffer,
  # ...) into our tree: without it Linux hands that RAM to userspace and the
  # hardware trashes it, which looks like random SIGSEGV/oops/EIO.
  if python3 "$SELF_ROOT/Tools/mk-merge-dtb.py" "$DTB_SRC" "$LKDTB" "$WORK/a3-merged.dtb"; then
    if python3 "$SELF_ROOT/Tools/mk-ramoops-dtb.py" "$WORK/a3-merged.dtb" "$WORK/a3-rmem.dtb"; then
      RAMOOPSDTB="$WORK/a3-rmem.dtb"
    fi
  fi
fi
echo "== building ESP =="
MKESP="$(dirname "$0")/mkesp.sh"

# build_esp <output> <grub|refind>
#
# One function so that the rEFInd variant reuses the exact same payload and
# option set as the normal image instead of growing a second copy of this call
# that could drift.  The option list per branch is the one this script has
# always used (including the fact that -M is only passed together with -H);
# "refind" merely appends -r/-R for Tools/mkesp.sh.
build_esp() {
  _esp_out=$1
  _esp_mode=$2
  set -- -o "$_esp_out"
  if [ -n "$GRUBEFI" ] && [ -f "$GRUBEFI" ]; then
    if [ -n "$HOSTDTB" ]; then
      set -- "$@" -g "$GRUBEFI" -H "$HOSTDTB" -O "$OTGDTB" -S "$SLOWDTB" -M "$RAMOOPSDTB" -k "$VMLINUZ" -i "$INITRD" -s "$SIZE_MB"
    else
      set -- "$@" -g "$GRUBEFI" -O "$OTGDTB" -S "$SLOWDTB" -k "$VMLINUZ" -i "$INITRD" -s "$SIZE_MB"
    fi
  else
    set -- "$@" -k "$VMLINUZ" -i "$INITRD" -s "$SIZE_MB"
  fi
  if [ -n "$GRUBEFI" ] && [ -f "$GRUBEFI" ]; then
    if [ -n "${A3KERNEL:-}" ]; then set -- "$@" -A "$A3KERNEL"; fi
    if [ -n "${A3DTB:-}" ]; then set -- "$@" -B "$A3DTB"; fi
  fi
  if [ "$_esp_mode" = "refind" ]; then
    set -- "$@" -r "$REFIND_EFI"
    if [ -n "${REFIND_DRIVERS:-}" ]; then set -- "$@" -R "$REFIND_DRIVERS"; fi
  fi
  sh "$MKESP" "$@"
}

build_esp "$OUT" grub

# ---------------------------------------------------------------------------
# The rEFInd variant.  Opt-in: nothing below runs unless REFIND=1, so the
# esp-dvd.img this script has always produced is built by exactly the same
# call as before and nothing is added to it.
# ---------------------------------------------------------------------------
if [ "${REFIND:-0}" = "1" ]; then
  REFIND_EFI=${REFIND_EFI:-$SELF_ROOT/Tools/prebuilt/refind/refind_aa64.efi}
  if [ ! -f "$REFIND_EFI" ]; then
    echo "rEFInd binary not found: $REFIND_EFI" >&2
    echo "run (REFIND_FETCH_DRIVERS=1) Tools/fetch-refind.sh first" >&2
    exit 1
  fi
  if [ -z "${REFIND_DRIVERS:-}" ] && [ -d "$SELF_ROOT/Tools/prebuilt/refind/drivers_aa64" ]; then
    REFIND_DRIVERS=$SELF_ROOT/Tools/prebuilt/refind/drivers_aa64
  fi
  REFIND_OUT=${REFIND_OUT:-$(dirname "$OUT")/esp-refind.img}
  echo
  echo "== building the rEFInd variant: $REFIND_OUT =="
  build_esp "$REFIND_OUT" refind
  echo "   rEFInd image: $REFIND_OUT"
  echo "   GRUB image is untouched: $OUT"
fi

echo
echo "done: $OUT"
echo "ISO cached at: $ISO"
echo "For a full install, copy that ISO to a partition and use the loopback"
echo "menu entry in the ESP's /boot/grub/grub.cfg."
