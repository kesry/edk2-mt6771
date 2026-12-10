#!/bin/sh
# Build a FAT32 ESP image for booting an arm64 kernel through this firmware.
#
# Layout produced:
#   /EFI/BOOT/BOOTAA64.EFI   GRUB arm64 standalone
#   /boot/grub/grub.cfg      embedded, also copied as a file for easy edits
#   /a3.dtb                  our board device tree (merged vendor blob + LK map)
#   /Image                   kernel, if provided via $KERNEL (optional)
#
# The mainline-ized tree (a3-padt00.dtb) is NOT copied here: it is installed by
# the kernel bundle's install.sh into the root filesystem /boot, and menu entry
# A1 loads it from there, exactly like entry A loads /boot/a3.dtb.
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
set default="A) A3 kernel from rootfs /boot (falls back to the ESP kernel)"

# If entry A returns an error - 'linux /boot/Image' cannot open or load the file -
# GRUB re-runs the entries named in 'fallback' in the SAME boot
# (grub-core/normal/menu.c:416-448). It is the same entry on purpose: A uses the flag
# below to take its ESP branch on the retry, so no fourth entry is needed.
# The fallback value is consumed on first use, so this retries exactly once.
set fallback="A) A3 kernel from rootfs /boot (falls back to the ESP kernel)"

# Device this config was loaded from, i.e. the ESP. Captured before any 'search',
# because 'search --set=root' repoints $root at the rootfs. Paths that must land on
# the ESP use the ($a3esp)/... form.
set a3esp=$root
set a3fb=0

# ---------------------------------------------------------------------------
# A) Normal boot: the kernel in the root filesystem /boot.
#
# Two ways to end up on the ESP kernel instead, both without writing anything to
# disk, so every power-on starts here again:
#   - /boot/Image is missing            -> the else branch below boots it directly
#   - /boot/Image exists but won't load -> 'linux' errors, GRUB's fallback re-runs
#                                          this entry with a3fb=1
#
# A kernel that loads and then panics is NOT covered: 'linux' already succeeded, so
# GRUB never sees the panic. That case needs a persistent success marker.
# ---------------------------------------------------------------------------
menuentry "A) A3 kernel from rootfs /boot (falls back to the ESP kernel)" {
    insmod part_gpt
    insmod ext2
    insmod fat
    insmod search
    if [ "$a3fb" = "0" ]; then
        if search --no-floppy --file --set=root /boot/Image; then
            if [ -f /boot/a3.dtb ]; then
                devicetree /boot/a3.dtb
            else
                devicetree ($a3esp)/a3.dtb
            fi
            set a3fb=1
            linux /boot/Image a3_kernel=prod root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused
        else
            echo "A3: /boot/Image not found, booting the ESP kernel"
            devicetree ($a3esp)/a3.dtb
            linux ($a3esp)/a3-Image a3_kernel=rollback root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused
        fi
    else
        echo "A3: /boot/Image did not load, booting the ESP kernel"
        devicetree ($a3esp)/a3.dtb
        linux ($a3esp)/a3-Image a3_kernel=rollback root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused
    fi
}

# ---------------------------------------------------------------------------
# A1) Same rootfs kernel, but the PURE MAINLINE device tree.
#
# A boots /boot/a3.dtb: the vendor blob with LK's map merged in by
# Tools/fdt_merge.js (reserved-memory carve-outs, chosen/atag,*, the PMIC model
# fix, the SD clock/regulator wiring, DSI off). A1 boots
# /boot/a3-padt00.dtb instead: exactly what `make ARCH=arm64 dtbs` produced from
# arch/arm64/boot/dts/mediatek/mt6771-oppo-a3-padt00.dts, with none of that
# merging. That is the tree an upstream submission would carry, so booting it is
# how the mainline description gets tested on the metal.
#
# It is deliberately a *diagnostic* entry: A stays the default, so a mainline
# tree that does not bring something up costs one menu selection, not the
# machine. What it does not have (documented at the top of the board DTS):
# chosen/atag,* - no kernel code reads them, but vendor userspace video decode
# (libvcodecdrv) opens /proc/device-tree/chosen/atag,devinfo and gives up
# without it, so hardware decode is expected to be unavailable here - and LK's
# reserved-memory carve-outs, which are harmless above the /memory window but
# are why this entry is not meant for production/mission-critical use.
#
# No if/fallback machinery on purpose, unlike A: a diagnostic entry should say
# loudly that /boot/Image is missing instead of silently booting the ESP copy.
# The command line is a verbatim copy of A's (same a3_kernel=prod marker, so a
# parameter change must be made in both places). Which tree actually booted can
# be read back at runtime from /proc/device-tree/compatible - the mainline tree
# says "oppo,a3-padt00", the merged one "mediatek,mt6771".
# ---------------------------------------------------------------------------
menuentry "A1) A3 kernel + mainline device tree (a3-padt00.dtb)" {
    insmod part_gpt
    insmod ext2
    insmod fat
    insmod search
    search --no-floppy --file --set=root /boot/Image
    devicetree /boot/a3-padt00.dtb
    linux /boot/Image a3_kernel=prod root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused
}

# ---------------------------------------------------------------------------
# B) Whatever the ESP partition says.
#
# The ESP is the one device this menu cannot be rebuilt without, and it is also where the kernel and
# device tree already live. This entry loads a config file from it, so extra entries can be dropped in
# by copying a file onto the ESP - no image rebuild, no reflash. The first of these that exists wins:
#
#   /a3-menu.cfg      /grub/a3-menu.cfg      /EFI/BOOT/a3-menu.cfg
#
# $root is still the ESP here: entry A is the one that runs 'search', and it runs later.
# ---------------------------------------------------------------------------
menuentry "B) Boot what the ESP partition has: its a3-Image, or entries in a3-menu.cfg" {
    insmod part_gpt
    insmod fat
    insmod configfile
    set a3sub=$root
    #
    # Extra entries first, if somebody put them there. configfile does not return when the
    # file provides a menu, so this only falls through when no such file exists.
    #
    for a3cfg in /a3-menu.cfg /grub/a3-menu.cfg /EFI/BOOT/a3-menu.cfg ; do
        if [ -f ($a3sub)$a3cfg ]; then
            echo "A3: loading $a3cfg from the ESP"
            configfile ($a3sub)$a3cfg
        fi
    done
    #
    # Otherwise boot the kernel that lives on the ESP, exactly the way entry A's fallback
    # branch does: same kernel, same device tree, same command line.
    #
    if [ -f ($a3sub)/a3-Image ]; then
        echo "A3: booting the ESP kernel ($a3sub)/a3-Image"
        devicetree ($a3sub)/a3.dtb
        linux ($a3sub)/a3-Image a3_kernel=rollback root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused
    else
        echo "A3: no /a3-Image on the ESP and no a3-menu.cfg - nothing to boot from here"
        sleep 5
    fi
}


# ---------------------------------------------------------------------------
# C) Boot an installer ISO that sits on an eMMC partition: no USB media needed.
#
#    The ISO is found by name, so replacing it is a matter of copying a new file
#    onto that partition.
# ---------------------------------------------------------------------------
menuentry "C) Boot an ISO stored on an eMMC partition" {
    insmod part_gpt
    insmod fat
    insmod ext2
    insmod search
    set espdev=$root
    if search --no-floppy --file --set=root /debian-arm64-DVD-1.iso; then
        loopback loop /debian-arm64-DVD-1.iso
        devicetree $espdev/a3.dtb
        linux (loop)/install.a64/vmlinuz console=tty0 loglevel=4 --- quiet
        initrd (loop)/install.a64/initrd.gz
    else
        echo ""
        echo "debian-arm64-DVD-1.iso not found on any partition."
        sleep 8
    fi
}

# ---------------------------------------------------------------------------
# D) Boot a root filesystem that lives on the microSD card.
#
# Kernel and device tree are the same ones A uses - both still come from /boot on
# the eMMC - and only root= points at the card, so nothing has to be duplicated
# onto the SD card except its root filesystem. rootwait is what makes this work:
# mtk-sd probes during kernel init and the card shows up as mmcblk1 shortly after,
# and rootwait holds the mount until it does.
#
# /dev/mmcblk1p1 is stable here: the eMMC controller always enumerates first as
# mmcblk0, the microSD one as mmcblk1. To pin it to the filesystem instead, swap
# it for root=PARTUUID=<uuid> from 'blkid /dev/mmcblk1p1'.
#
# Deliberately no fallback: if the card is missing the boot stops at the
# 'Waiting for root device' line, and a power cycle brings this menu back.
# ---------------------------------------------------------------------------
menuentry "D) Boot a root filesystem on the microSD card (mmcblk1p1)" {
    insmod part_gpt
    insmod ext2
    insmod fat
    insmod search
    search --no-floppy --file --set=root /boot/Image
    devicetree /boot/a3.dtb
    linux /boot/Image a3_kernel=prod root=/dev/mmcblk1p1 rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused
}
# ---------------------------------------------------------------------------
# D) UEFI Shell. 'exit' returns to the firmware's own menu / boot manager.
# ---------------------------------------------------------------------------
menuentry "E) UEFI Shell" {
    exit
}

# ---------------------------------------------------------------------------
# F) Reboot, G) Power off.
#
# Both go through the firmware's runtime services: GRUB's 'reboot' calls
# ResetSystem(EfiResetCold) and 'halt' calls ResetSystem(EfiResetShutdown) on
# EFI, so whether F really removes power depends on this board's UEFI
# implementation. If the machine only stops instead of powering down, the
# screen goes dark and a long power-button press finishes the job - the entry
# still does something useful, so it is worth having.
# ---------------------------------------------------------------------------
menuentry "F) Reboot" {
    reboot
}

menuentry "G) Power off" {
    halt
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
  # reboot and halt back menu entries E and F. They are ordinary GRUB modules,
  # but a GRUB build without them would fail here rather than at runtime, so
  # fall back to the base list and say so instead of aborting the ESP build.
  MODS_BASE="normal linux devicetree part_gpt part_msdos fat ext2 iso9660 loopback search search_label configfile echo test"
  MODS_POWER="$MODS_BASE reboot halt"
  build_grub() {
    # shellcheck disable=SC2086
    grub-mkstandalone \
      -O arm64-efi \
      -o "$WORK/BOOTAA64.EFI" \
      $MODOPT \
      --modules="$1" \
      --locales="" --themes="" --fonts="" \
      "boot/grub/grub.cfg=$WORK/grub.cfg"
  }
  if ! build_grub "$MODS_POWER"; then
    echo "   warning: GRUB build without reboot/halt failed, retrying without them" >&2
    echo "   warning: entries E (reboot) and F (power off) will not work" >&2
    build_grub "$MODS_BASE"
  fi
fi

echo "== creating ${SIZE_MB}MB FAT32 image: $OUT =="
rm -f "$OUT"
dd if=/dev/zero of="$OUT" bs=1M count="$SIZE_MB" status=none
mkfs.vfat -F32 -n A3ESP "$OUT" >/dev/null

mmd -i "$OUT" ::/EFI ::/EFI/BOOT ::/EFI/debian ::/boot ::/boot/grub
mcopy -i "$OUT" "$WORK/BOOTAA64.EFI" ::/EFI/BOOT/BOOTAA64.EFI
# Debian builds GRUB with a prefix of /EFI/debian, so put the config where it
# will be found regardless of which prefix the binary was built with.
#
# Template for menu entry B) "Entries stored on the ESP partition". It is shipped under a
# name the entry does not look for, so it never shadows anything:
#
#   mcopy -o -i esp.img a3-menu.cfg ::/a3-menu.cfg      (or just copy it onto the ESP)
#
# Anything a grub.cfg can hold works there - extra kernels, ISO images, a chainloaded
# bootloader - and it can be changed without rebuilding or reflashing this image.
#
cat > "$WORK/a3-menu.cfg.example" <<'A3MENU'
# Entries for this ESP. Copy this file to /a3-menu.cfg on the ESP to activate menu entry B.
#
# Example: boot another kernel that is also stored on the ESP.
#
# menuentry "Some other kernel on the ESP" {
#     insmod fat
#     devicetree ($root)/a3.dtb
#     linux ($root)/Image.other a3_kernel=prod root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait loglevel=4 console=tty0
# }
#
# Example: chainload another EFI application.
#
# menuentry "Chainload something" {
#     insmod chain
#     chainloader ($root)/EFI/other/bootaa64.efi
# }
A3MENU
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/boot/grub/grub.cfg
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/EFI/debian/grub.cfg
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/grub.cfg
mcopy -i "$OUT" "$WORK/a3-menu.cfg.example" ::/a3-menu.cfg.example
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
