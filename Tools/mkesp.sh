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
A3KERNEL=""
A3DTB=""
INITRD=""
GRUBEFI=""
HOSTDTB=""
OTGDTB=""
SLOWDTB=""
RAMOOPSDTB=""
DTB=""
SIZE_MB=400

usage() { echo "usage: $0 [-o esp.img] [-k Image] [-i initrd.gz] [-g grub.efi] [-H host.dtb] [-d dtb] [-A a3-Image] [-B a3.dtb] [-s sizeMB]" >&2; exit 1; }
while getopts "o:k:i:g:H:O:S:M:d:A:B:s:" opt; do
  case "$opt" in
    o) OUT="$OPTARG" ;;
    k) KERNEL="$OPTARG" ;;
    i) INITRD="$OPTARG" ;;
    g) GRUBEFI="$OPTARG" ;;
    H) HOSTDTB="$OPTARG" ;;
    O) OTGDTB="$OPTARG" ;;
    S) SLOWDTB="$OPTARG" ;;
    M) RAMOOPSDTB="$OPTARG" ;;
    d) DTB="$OPTARG" ;;
    A) A3KERNEL="$OPTARG" ;;
    B) A3DTB="$OPTARG" ;;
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
# A3TITLE_A / A3TITLE_F: default is matched against menu titles here, not indices.
set default="A3 auto boot (test kernel, ESP fallback after 2 failures)"

# Automatic fallback. A kernel that panics reboots (panic=2) and GRUB cannot
# see the panic itself, so the previous attempt leaves a marker in grubenv.
# If the marker is still set when the menu comes up, that attempt did not
# reach the ESP entry, which is the only one that clears it.
# Capture the device this config was loaded from: that is the ESP. Every menu
# entry below runs 'search --set=root', which repoints $root at the rootfs, and the
# rootfs has no /boot/grub at all (build-rootfs-uefi.sh replaces /boot wholesale),
# so a counter save after a search would target a path that does not exist.
set a3esp=$root

# load_env/save_env default to $prefix/grubenv (loadenv.c:56-73), and $prefix is
# Debian's /EFI/debian here, not where the counter lives. Pass -f explicitly and pin
set a3prev=$root
set root=$a3esp
if [ -f /boot/grub/grubenv ]; then load_env -f /boot/grub/grubenv; fi
set root=$a3prev

if [ -z "$a3_tries" ]; then set a3_tries=0; fi
# Two attempts on /boot/Image before falling back, so a kernel that fails once for
# an unrelated reason still gets a second chance.
if [ "$a3_tries" -ge 2 ]; then
    if [ -f /a3-Image ]; then
        set default="A3 auto boot (test kernel, ESP fallback after 2 failures)"
        # Consume the counter here: if the ESP entry cannot clear it (read-only ESP,
        # or a stale /EFI/debian/grubenv left behind by a sparse flash), the board
        # would otherwise boot the fallback forever.
        set a3_tries=0
        set a3prev=$root
        set root=$a3esp
        save_env -f /boot/grub/grubenv a3_tries
        set root=$a3prev
    fi
fi


# Text terminal works with the firmware GOP; Debian kernels also have
# CONFIG_FB_EFI=y and draw on the same framebuffer.


terminal_output console

# NOTE: do not hardcode hd numbers. This firmware also exposes a RAM disk
# (VirtualDisk at 0x55000000), so the eMMC enumerates as hd1, not hd0, and the
# mapping is not stable. Every entry locates what it needs with 'search'.
#
# Board facts:
#   rootfs  filesystem UUID 3edee4d4-eba3-4bfc-9e93-29bad7809196
#   rootfs  PARTUUID        6fce83a6-5273-4748-1145-c205ebb4b8ad

# ---------------------------------------------------------------------------
# A) Our A3 mainline kernel, loaded from the root filesystem /boot.
#    The kernel has MMC_MTK / COMMON_CLK_MT6779 / EXT4 built in, so it mounts
#    the root filesystem without an initrd.
# ---------------------------------------------------------------------------
# The parameter set below mirrors what the board defconfig had built in.
# clk_ignore_unused / pd_ignore_unused / fw_devlink=off are REQUIRED on this
# SoC: without them the kernel disables clocks and power domains it thinks are
# unused, and eMMC/display die part way through boot. panic=0 keeps a panic on
# screen instead of resetting, so the message can be read.
menuentry "A) A3 kernel from rootfs /boot (no initrd)" {
    insmod part_gpt
    insmod ext2
    insmod search
    set espdev=$root
    if search --no-floppy --file --set=root /boot/Image; then
        # The kernel and its device tree both live in the root filesystem /boot,
        # so that is what we boot with. The ESP copies are only a fallback for
        # when /boot is missing something.
        if [ -f /boot/a3.dtb ]; then
            devicetree /boot/a3.dtb
        elif [ -f $espdev/a3.dtb ]; then
            devicetree $espdev/a3.dtb
        elif [ -f /boot/a3-otg.dtb ]; then
            devicetree /boot/a3-otg.dtb
        else
            devicetree $espdev/a3-otg.dtb
        fi
        if [ "$a3_tries" = "1" ]; then set a3_tries=2; else set a3_tries=1; fi
        set a3prev=$root
        set root=$a3esp
        save_env -f /boot/grub/grubenv a3_tries
        set root=$a3prev
        linux /boot/Image a3_kernel=test root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=7 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off
    else
        echo "No /boot/Image found, using the ESP kernel"
        # Never leave the board without something to boot.
        if [ -f /a3-Image ]; then
            devicetree /a3.dtb
            linux /a3-Image a3_kernel=rollback root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=7 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off
        else
            echo "no /a3-Image either; returning to the menu"
            sleep 8
        fi
    fi
}

# ---------------------------------------------------------------------------
# A2) Same kernel, but keep the simple framebuffer console when the DRM driver
#     fails to bring the panel up, so the boot log stays readable.
# ---------------------------------------------------------------------------
menuentry "A2) A3 kernel, keep framebuffer console (nomodeset)" {
    insmod part_gpt
    insmod ext2
    insmod search
    set espdev=$root
    if search --no-floppy --file --set=root /boot/Image; then
        if [ -f /boot/a3.dtb ]; then
            devicetree /boot/a3.dtb
        else
            devicetree $espdev/a3.dtb
        fi
        linux /boot/Image root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 ignore_loglevel loglevel=8 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off nomodeset
    else
        echo "No /boot/Image found."
        sleep 8
    fi
}

# ---------------------------------------------------------------------------
# B) Installer shipped on the ESP: kernel and initrd sit next to GRUB, so only
#    FAT is needed. Requires install media (ISO or network).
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
# C) Full install from a Debian DVD ISO stored anywhere on the eMMC.
# ---------------------------------------------------------------------------
menuentry "C) Install from a Debian DVD ISO on the eMMC" {
    insmod part_gpt
    insmod fat
    insmod ext2
    insmod search
    set espdev=$root
    if search --no-floppy --file --set=root /debian-arm64-DVD-1.iso; then
        loopback loop /debian-arm64-DVD-1.iso
        devicetree $espdev/a3.dtb
        linux (loop)/install.a64/vmlinuz console=tty0 loglevel=7 --- quiet
        initrd (loop)/install.a64/initrd.gz
    else
        echo ""; echo ""; echo ""; echo ""; echo ""; echo ""
        echo "debian-arm64-DVD-1.iso not found on any partition."
        sleep 8
    fi
}

# ---------------------------------------------------------------------------
# E) Rescue entry: same kernel, but the device tree says dr_mode = "host", so
#    Linux drives the port as a USB host. Plug an OTG adapter plus a keyboard
#    to log in on the phone itself when the gadget is misbehaving.
# ---------------------------------------------------------------------------
menuentry "E) Boot with USB host mode (OTG adapter + keyboard)" {
    insmod part_gpt
    insmod ext2
    insmod search
    set espdev=$root
    if search --no-floppy --file --set=root /boot/Image; then
        if [ -f /boot/a3-host.dtb ]; then
            devicetree /boot/a3-host.dtb
        else
            devicetree $espdev/a3-host.dtb
        fi
        linux /boot/Image root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait panic=0 loglevel=7 console=tty0 clk_ignore_unused pd_ignore_unused fw_devlink=off
    else
        echo "No /boot/Image found."
        sleep 8
    fi
}
menuentry "D) UEFI Shell" {
    exit
}


# ---------------------------------------------------------------------------
# A3 auto boot. Kept last on purpose: if GRUB cannot resolve default it falls back
# to the last menu entry, so both a successful title match and a failed one land
# here, and the branch below decides which kernel to start. Entry A) stays for
# manual selection of the rootfs kernel.
# ---------------------------------------------------------------------------
menuentry "A3 auto boot (test kernel, ESP fallback after 2 failures)" {
    insmod part_gpt
    insmod ext2
    insmod fat
    insmod search
    set espdev=$root
    # GRUB's script grammar has no and-and operator (parser.y declares the token
    # but never uses it), so the two conditions become a flag instead.
    set a3rollback=0
    if [ "$a3_tries" -ge 2 ]; then
        if [ -f /a3-Image ]; then
            set a3rollback=1
        fi
    fi
    if [ "$a3rollback" = "1" ]; then
        set a3_tries=0
        set a3prev=$root
        set root=$a3esp
        save_env -f /boot/grub/grubenv a3_tries
        set root=$a3prev
        echo "A3: two attempts failed, booting the ESP kernel"
        devicetree /a3.dtb
        linux /a3-Image a3_kernel=rollback root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=7 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off
    else
        if [ "$a3_tries" = "1" ]; then set a3_tries=2; else set a3_tries=1; fi
        set a3prev=$root
        set root=$a3esp
        save_env -f /boot/grub/grubenv a3_tries
        set root=$a3prev
        if search --no-floppy --file --set=root /boot/Image; then
            if [ -f /boot/a3.dtb ]; then
                devicetree /boot/a3.dtb
            else
                devicetree $espdev/a3.dtb
            fi
            linux /boot/Image a3_kernel=test root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=7 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off
        else
            echo "A3: /boot/Image missing, booting the ESP kernel"
            devicetree /a3.dtb
            linux /a3-Image a3_kernel=rollback root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=7 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off
        fi
    fi
}
GRUBCFG

# The ESP only carries its own kernel when -A was given; without it the menu
# starts with entry A and boots /boot/Image from the root filesystem.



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
# A3_BOOT_MARKER_SEED: grubenv must exist before save_env can write to it.
ENVWORK="$WORK/grubenv"
{
  printf '# GRUB Environment Block\n'
  printf 'a3_tries=0\n'
} > "$ENVWORK"
envsize=$(wc -c < "$ENVWORK")
while [ "$envsize" -lt 1024 ]; do printf '#' >> "$ENVWORK"; envsize=$((envsize + 1)); done
mcopy -o -i "$OUT" "$ENVWORK" ::/boot/grub/grubenv
# A second copy where Debian's grubaa64.efi has its prefix (/EFI/debian). GRUB does
# not read grubenv on its own, so this is never consulted unless something falls back
# to a prefix-relative path; save_env cannot create a missing file, so seeding it
# costs 1 KB and removes that failure mode.
mcopy -o -i "$OUT" "$ENVWORK" ::/EFI/debian/grubenv
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/boot/grub/grub.cfg
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/EFI/debian/grub.cfg
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/grub.cfg
mcopy -i "$OUT" "$DTB"               ::/a3.dtb
if [ -n "$RAMOOPSDTB" ] && [ -f "$RAMOOPSDTB" ]; then
  mcopy -i "$OUT" "$RAMOOPSDTB"      ::/a3-rmem.dtb
  echo "   added merged dtb: $RAMOOPSDTB"
fi
if [ -n "$SLOWDTB" ] && [ -f "$SLOWDTB" ]; then
  mcopy -i "$OUT" "$SLOWDTB"         ::/a3-slow.dtb
  echo "   added slow-eMMC dtb: $SLOWDTB"
fi
if [ -n "$OTGDTB" ] && [ -f "$OTGDTB" ]; then
  mcopy -i "$OUT" "$OTGDTB"          ::/a3-otg.dtb
  echo "   added OTG dtb: $OTGDTB"
fi
if [ -n "$HOSTDTB" ] && [ -f "$HOSTDTB" ]; then
  mcopy -i "$OUT" "$HOSTDTB"         ::/a3-host.dtb
  echo "   added host-mode dtb: $HOSTDTB"
fi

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

# -o overwrites: mcopy refuses to replace an existing file in a
# non-interactive shell and dies with no message, which is how the ESP job kept
# failing right after the kernel was copied.
if [ -n "$A3KERNEL" ] && [ -f "$A3KERNEL" ]; then
  mcopy -o -i "$OUT" "$A3KERNEL" ::/a3-Image || { echo "mcopy a3-Image failed" >&2; exit 1; }
  echo "   ESP carries the A3 kernel: $(basename "$A3KERNEL")"
fi
if [ -n "$A3DTB" ] && [ -f "$A3DTB" ]; then
  mcopy -o -i "$OUT" "$A3DTB" ::/a3.dtb || { echo "mcopy a3.dtb failed" >&2; exit 1; }
  echo "   ESP carries the A3 device tree: $(basename "$A3DTB")"
fi

echo "== done: $OUT =="
mdir -i "$OUT" ::/ ::/EFI/BOOT ::/boot/grub
