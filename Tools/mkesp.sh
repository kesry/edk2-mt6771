#!/bin/sh
# Build a FAT32 ESP image for booting an arm64 kernel through this firmware.
#
# Layout produced:
#   /EFI/BOOT/BOOTAA64.EFI   GRUB arm64 standalone
#   /boot/grub/grub.cfg      embedded, also copied as a file for easy edits
#   /a3.dtb                  our board device tree
#   /Image                   kernel, if provided via $KERNEL (optional)
#
# Usage: Tools/mkesp.sh [-o esp.img] [-k /path/to/Image] [-d a3.dtb]
set -eu

OUT=esp.img
KERNEL=""
INITRD=""
GRUBEFI=""
DTB=""
SIZE_MB=400

usage() { echo "usage: $0 [-o esp.img] [-k Image] [-i initrd.gz] [-g grub.efi] [-d dtb] [-s sizeMB]" >&2; exit 1; }
while getopts "o:k:i:g:d:s:" opt; do
  case "$opt" in
    o) OUT="$OPTARG" ;;
    k) KERNEL="$OPTARG" ;;
    i) INITRD="$OPTARG" ;;
    g) GRUBEFI="$OPTARG" ;;
    d) DTB="$OPTARG" ;;
    s) SIZE_MB="$OPTARG" ;;
    *) usage ;;
  esac
done

if [ -z "$GRUBEFI" ]; then
  command -v grub-mkstandalone >/dev/null 2>&1 || { echo "need -g grub.efi or grub-mkstandalone" >&2; exit 1; }
fi
command -v mcopy >/dev/null 2>&1            || { echo "mtools missing (apt install mtools)" >&2; exit 1; }
command -v mkfs.vfat >/dev/null 2>&1        || { echo "dosfstools missing" >&2; exit 1; }

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

[ -n "$DTB" ] || DTB=Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb
[ -f "$DTB" ] || { echo "dtb not found: $DTB" >&2; exit 1; }

cat > "$WORK/grub.cfg" <<'GRUBCFG'
set timeout=5
set default=0

# Text terminal works with the firmware GOP; the Debian kernel also has
# CONFIG_FB_EFI=y so it draws its own console on the same framebuffer.
terminal_output console

# ---------------------------------------------------------------------------
# 1) Installer / initrd boot: no root= on the command line, the initrd decides.
#    Used for debian-installer netboot images and for any distro live media.
# ---------------------------------------------------------------------------
menuentry "1) Installer: /Image + /initrd.gz (needs ISO or network)" {
    devicetree /a3.dtb
    if [ -f /initrd.gz ]; then
        linux /Image console=tty0 loglevel=7 --- quiet
        initrd /initrd.gz
    else
        linux /Image console=tty0 loglevel=7
    fi
}

# ---------------------------------------------------------------------------
# 2) Installed system.
#
#    The installed kernel MUST come with its own initrd: on Debian/arm64 the
#    MediaTek clock and eMMC drivers are modules (CONFIG_COMMON_CLK_MT6779=m,
#    CONFIG_MMC_MTK=m), so a kernel booted without them cannot see the eMMC at
#    all. Copy the two files out of the installed root filesystem:
#
#      cp /boot/vmlinuz-<ver>   /mnt/esp/vmlinuz-inst
#      cp /boot/initrd.img-<ver> /mnt/esp/initrd-inst.img
#
#    root= uses the PARTUUID of the root partition (NOT the filesystem UUID).
#    On this phone p44 "userdata" is the fnOS/Debian rootfs:
#      PARTUUID = 6fce83a6-5273-4748-1145-c205ebb4b8ad
# ---------------------------------------------------------------------------
menuentry "2) Installed system on p44" {
    devicetree /a3.dtb
    # The installer kernel and the installed kernel are the same Debian build,
    # so fall back to /Image when no separate copy is on the ESP. The initrd is
    # what differs: it must be the one from the installed root filesystem,
    # because on Debian MMC_MTK / COMMON_CLK_MT6779 are modules that live there.
    set kimg=/Image
    if [ -f /vmlinuz-inst ]; then set kimg=/vmlinuz-inst; fi
    if [ -f /initrd-inst.img ]; then
        linux $kimg root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw console=tty0 loglevel=7
        initrd /initrd-inst.img
    else
        # No initrd: still try, a kernel with builtin clock/mmc drivers boots
        # the root filesystem without one. Messages are pushed down a few
        # lines so the phone notch does not cover them.
        echo ""; echo ""; echo ""; echo ""; echo ""; echo ""
        echo "No /initrd-inst.img on the ESP."
        echo "Trying to boot p44 without an initrd (works if the kernel has"
        echo "MMC_MTK and COMMON_CLK_MT6779 built in)."
        echo ""
        sleep 4
        linux $kimg root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw console=tty0 loglevel=7
    fi
}

# ---------------------------------------------------------------------------
# 3) Full install from the Debian DVD ISO stored on a partition.
#    Adjust the partition (hd0,gpt45) and the file name to your layout, and put
#    debian-*-arm64-DVD-1.iso there.
# ---------------------------------------------------------------------------
menuentry "3) Install from DVD ISO placed on p45" {
    set isofile=/debian-arm64-DVD-1.iso
    loopback loop (hd0,gpt45)$isofile
    devicetree /a3.dtb
    linux (loop)/install.a64/vmlinuz console=tty0 loglevel=7 --- quiet
    initrd (loop)/install.a64/initrd.gz
}

menuentry "4) UEFI Shell" {
    exit
}
GRUBCFG


if [ -n "$GRUBEFI" ]; then
  [ -f "$GRUBEFI" ] || { echo "grub efi not found: $GRUBEFI" >&2; exit 1; }
  echo "== using provided GRUB: $GRUBEFI =="
  cp "$GRUBEFI" "$WORK/BOOTAA64.EFI"
else
  echo "== building GRUB arm64 standalone =="
  MODOPT=""
  if [ -n "${GRUB_MODULE_DIR:-}" ]; then
    MODOPT="--directory=$GRUB_MODULE_DIR"
    echo "   modules from: $GRUB_MODULE_DIR"
  fi
  # shellcheck disable=SC2086
  grub-mkstandalone \
    -O arm64-efi \
    -o "$WORK/BOOTAA64.EFI" \
    $MODOPT \
    --modules="normal linux devicetree part_gpt part_msdos fat ext2 search search_label configfile echo test" \
    --locales="" --themes="" --fonts="" \
    "boot/grub/grub.cfg=$WORK/grub.cfg"
fi

echo "== creating ${SIZE_MB}MB FAT32 image: $OUT =="
rm -f "$OUT"
dd if=/dev/zero of="$OUT" bs=1M count="$SIZE_MB" status=none
mkfs.vfat -F32 -n A3ESP "$OUT" >/dev/null

mmd -i "$OUT" ::/EFI ::/EFI/BOOT ::/EFI/debian ::/boot ::/boot/grub
mcopy -i "$OUT" "$WORK/BOOTAA64.EFI" ::/EFI/BOOT/BOOTAA64.EFI
# Debian builds GRUB with a prefix of /EFI/debian, so put the config where it
# will be found regardless of which prefix the binary was built with.
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/boot/grub/grub.cfg
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/EFI/debian/grub.cfg
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/grub.cfg
mcopy -i "$OUT" "$DTB"               ::/a3.dtb

if [ -n "$KERNEL" ]; then
  [ -f "$KERNEL" ] || { echo "kernel not found: $KERNEL" >&2; exit 1; }
  mcopy -i "$OUT" "$KERNEL" ::/Image
  echo "   added kernel: $KERNEL"
else
  echo "   NOTE: no kernel added; copy your Image to /Image on the ESP"
fi

if [ -n "$INITRD" ]; then
  [ -f "$INITRD" ] || { echo "initrd not found: $INITRD" >&2; exit 1; }
  mcopy -i "$OUT" "$INITRD" ::/initrd.gz
  echo "   added initrd: $INITRD"
fi

echo "== done: $OUT =="
mdir -i "$OUT" ::/ ::/EFI/BOOT ::/boot/grub
