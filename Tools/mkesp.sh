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
set timeout=8
set default=0

# Text terminal works with the firmware GOP; Debian kernels also have
# CONFIG_FB_EFI=y and draw on the same framebuffer.
terminal_output console

# Board facts used below (OPPO A3 / MT6771):
#   p43 = cache  -> this ESP (FAT32), holds BOOTAA64.EFI, a3.dtb and /Image
#   p44 = userdata -> the root filesystem (ext4), kernels live in /boot
#   rootfs filesystem UUID = 3edee4d4-eba3-4bfc-9e93-29bad7809196
#   rootfs PARTUUID        = 6fce83a6-5273-4748-1145-c205ebb4b8ad

# ---------------------------------------------------------------------------
# A1) Preferred: let the root filesystem describe its own boot.
#     The distro owns /boot/grub/grub.cfg, so a kernel upgrade there is picked
#     up automatically and its own cmdline (root=, initrd, options) is used.
# ---------------------------------------------------------------------------
menuentry "A1) Boot rootfs menu (/boot/grub/grub.cfg on p44)" {
    insmod part_gpt
    insmod ext2
    insmod search
    devicetree (hd0,gpt43)/a3.dtb
    if search --no-floppy --fs-uuid --set=root 3edee4d4-eba3-4bfc-9e93-29bad7809196; then
        if [ -f /boot/grub/grub.cfg ]; then
            configfile /boot/grub/grub.cfg
        else
            echo "No /boot/grub/grub.cfg on the rootfs; try A2."
            sleep 5
        fi
    else
        echo "rootfs (UUID 3edee4d4...) not found; try A2."
        sleep 5
    fi
}

# ---------------------------------------------------------------------------
# A2) Load the newest kernel/initrd straight from the rootfs /boot.
#     Fallback for when the rootfs has no grub.cfg. Our device tree is taken
#     from the ESP explicitly, because GRUB root is pointed at the rootfs here.
# ---------------------------------------------------------------------------
menuentry "A2) Boot newest kernel from p44 /boot" {
    insmod part_gpt
    insmod ext2
    devicetree (hd0,gpt43)/a3.dtb
    set root=(hd0,gpt44)
    set kern=
    set init=
    for k in /boot/vmlinuz-*; do set kern=$k; done
    for i in /boot/initrd.img-*; do set init=$i; done
    if [ -z "$kern" ]; then
        echo "No /boot/vmlinuz-* found on p44."
        sleep 5
    else
        echo "kernel: $kern"
        echo "initrd: $init"
        linux $kern root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw console=tty0 loglevel=7
        if [ -n "$init" ]; then initrd $init; fi
    fi
}

# ---------------------------------------------------------------------------
# B) Installer shipped on the ESP: kernel and initrd live next to GRUB, so no
#    filesystem other than FAT is needed. Needs install media (ISO or network).
# ---------------------------------------------------------------------------
menuentry "B) Installer: /Image + /initrd.gz on ESP (needs ISO or network)" {
    devicetree /a3.dtb
    if [ -f /initrd.gz ]; then
        linux /Image console=tty0 loglevel=7 --- quiet
        initrd /initrd.gz
    else
        linux /Image console=tty0 loglevel=7
    fi
}

# ---------------------------------------------------------------------------
# C) Full install from the Debian DVD ISO placed on p45.
# ---------------------------------------------------------------------------
menuentry "C) Install from DVD ISO placed on p45" {
    set isofile=/debian-arm64-DVD-1.iso
    loopback loop (hd0,gpt45)$isofile
    devicetree /a3.dtb
    linux (loop)/install.a64/vmlinuz console=tty0 loglevel=7 --- quiet
    initrd (loop)/install.a64/initrd.gz
}

menuentry "D) UEFI Shell" {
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
