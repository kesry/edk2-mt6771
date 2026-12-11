#!/bin/sh
# Build a FAT32 ESP image for booting an arm64 kernel through this firmware.
#
# Layout produced:
#   /EFI/BOOT/BOOTAA64.EFI   GRUB arm64 standalone
#   /boot/grub/grub.cfg      embedded, also copied as a file for easy edits
#   /a3.dtb                  our board device tree (merged vendor blob + LK map)
#   /Image                   kernel, if provided via $KERNEL (optional)
#
# With -r/REFIND_EFI this script instead produces the rEFInd *variant* of the
# image (used for esp-refind.img, NOT for esp-dvd.img):
#   /EFI/BOOT/BOOTAA64.EFI       rEFInd (aarch64)  <- the firmware launches this
#   /EFI/grub/grubaa64.efi       the same GRUB binary, now chainloaded from rEFInd
#   /EFI/BOOT/refind.conf        rEFInd config rEFInd actually reads (its own dir)
#   /EFI/refind/refind.conf      identical copy, for people who expect it there
#   /EFI/{BOOT,refind}/drivers_aa64/*.efi   optional filesystem drivers
# Everything else (grub.cfg in its three places, a3.dtb, a3-Image, a3-menu.cfg)
# is byte-for-byte what the default mode writes: the GRUB menu is unchanged,
# rEFInd is only a new menu in front of it.  See docs/boot-flow.md.
#
# Default mode (no -r) is untouched: no directory and no file is added, and
# every rEFInd statement below sits inside "if [ -n "$REFIND" ]".
#
# The mainline-ized tree (a3-padt00.dtb) is NOT copied here: it is installed by
# the kernel bundle's install.sh into the root filesystem /boot, and menu entry
# A1 loads it from there, exactly like entry A loads /boot/a3.dtb.
#
# Usage: Tools/mkesp.sh [-o esp.img] [-k /path/to/Image] [-d a3.dtb]
#        Tools/mkesp.sh -r refind_aa64.efi [-R drivers_aa64_dir] ...  (rEFInd variant)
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
# rEFInd variant (opt-in). Empty = classic GRUB-in-EFI/BOOT image, unchanged.
REFIND=""
REFIND_DRIVERS=""
REFIND_TIMEOUT=${REFIND_TIMEOUT:-10}
REFIND_TIMEOUT=${REFIND_TIMEOUT:-10}
REFIND_DEFAULT=${REFIND_DEFAULT:-A3 fnOS}
# Optional: the root= value for the microSD entry, i.e. which partition the
# kernel should mount. Empty means the entry is emitted only as a commented
# template. /dev/mmcblk1p1 is stable here (the eMMC controller always
# enumerates first as mmcblk0, the microSD one as mmcblk1); a PARTUUID would be
# more durable but this card is partitioned msdos, so it has none worth using.
REFIND_TF_VOLUME=${REFIND_TF_VOLUME:-}

usage() { echo "usage: $0 [-o esp.img] [-k Image] [-i initrd.gz] [-g grub.efi] [-H host.dtb] [-d dtb] [-A a3-Image] [-B a3.dtb] [-s sizeMB] [-r refind_aa64.efi [-R drivers_aa64_dir]]" >&2; exit 1; }
while getopts "o:k:i:g:H:O:S:M:d:A:B:s:r:R:" opt; do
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
    r) REFIND="$OPTARG" ;;
    R) REFIND_DRIVERS="$OPTARG" ;;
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

# ---- rEFInd variant: validate the inputs up front -------------------------
# Everything here is skipped in the default (GRUB-only) mode.
if [ -n "$REFIND" ]; then
  [ -f "$REFIND" ] || { echo "refind efi not found: $REFIND (run Tools/fetch-refind.sh)" >&2; exit 1; }
  case "$REFIND_TIMEOUT" in
    ''|*[!0-9]*) echo "REFIND_TIMEOUT must be a number of seconds, got '$REFIND_TIMEOUT'" >&2; exit 1 ;;
  esac
  # The value goes into refind.conf between quotes, so a stray quote or
  # backslash would silently produce a config rEFInd cannot parse.
  case "$REFIND_DEFAULT" in
    *[\"\\]*) echo "REFIND_DEFAULT must not contain quotes or backslashes: '$REFIND_DEFAULT'" >&2; exit 1 ;;
  esac
  # root= goes into refind.conf inside quotes, so it must not contain any of its
  # own or the line would end early.
  if [ -n "$REFIND_TF_VOLUME" ]; then
    case "$REFIND_TF_VOLUME" in
      *[\"\\]*|*" "*) echo "REFIND_TF_VOLUME must be one token without quotes, backslashes or spaces: '$REFIND_TF_VOLUME'" >&2; exit 1 ;;
    esac
  fi
  if [ -n "$REFIND_DRIVERS" ]; then
    [ -d "$REFIND_DRIVERS" ] || { echo "refind driver dir not found: $REFIND_DRIVERS" >&2; exit 1; }
  fi
fi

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

# ===========================================================================
# rEFInd variant (opt-in via -r).  Adds rEFInd as the firmware's loader and
# moves GRUB one directory down; nothing above changed.
#
# Why GRUB moves: the firmware looks for exactly one path,
# \EFI\BOOT\BOOTAA64.EFI (PlatformBm.c: PlatformTryEspLoader), so whatever
# boots automatically must live there.  rEFInd takes that slot and gets the
# GRUB binary next to it as the guaranteed entry.
#
# rEFInd's own directory is the one holding its binary, i.e. EFI/BOOT here.
# Documentation (rEFInd's configfile.html, drivers.html) says the config file
# and the drivers/drivers_arch subdirectories are looked up in the directory
# rEFInd was launched from; the same config is also written to EFI/refind
# because that is where people expect it.  Keep the two copies identical.
# ===========================================================================
if [ -n "$REFIND" ]; then
  echo "== rEFInd variant =="
  case "$(basename "$REFIND")" in
    *aa64*.efi|*aarch64*.efi) : ;;
    *) echo "   warning: '$REFIND' does not look like an aarch64 binary" >&2 ;;
  esac

  mmd -i "$OUT" ::/EFI/grub ::/EFI/refind
  # GRUB keeps its binary and its three grub.cfg copies; only its location
  # changes, so every menuentry still resolves the same paths.
  mcopy -o -i "$OUT" "$WORK/BOOTAA64.EFI" ::/EFI/grub/grubaa64.efi \
    || { echo "mcopy grubaa64.efi failed" >&2; exit 1; }
  mcopy -o -i "$OUT" "$REFIND" ::/EFI/BOOT/BOOTAA64.EFI \
    || { echo "mcopy refind BOOTAA64.EFI failed" >&2; exit 1; }
  echo "   /EFI/BOOT/BOOTAA64.EFI = rEFInd ($(wc -c <"$REFIND" | tr -d ' ') bytes)"
  echo "   /EFI/grub/grubaa64.efi = the original GRUB (chainloaded from rEFInd)"

  # -------------------------------------------------------------------------
  # refind.conf.
  #
  # Two entries boot our kernel without GRUB in between.  The device tree is
  # not passed by rEFInd (0.14.2 has no dtb token at all - neither refind.conf
  # nor the documentation mention one); it is read by the *kernel's own EFI
  # stub* from the "dtb=" command line option, which this kernel enables via
  # CONFIG_EFI_ARMSTUB_DTB_LOADER=y (kernel/6.18/config.fragment).
  #
  # "dtb=" is resolved by drivers/firmware/efi/libstub/file.c: leading slashes
  # are stripped and the path is opened on THE VOLUME THE KERNEL CAME FROM
  # (efi_open_volume(image)), with a device-path attempt first.  Hence:
  #   - rootfs kernel  -> "dtb=boot/a3.dtb"  = /boot/a3.dtb on the rootfs
  #   - ESP kernel     -> "dtb=a3.dtb"       = /a3.dtb on the ESP
  # Writing "dtb=/a3.dtb" for the rootfs kernel would look for /a3.dtb *on the
  # rootfs* and fail: the ESP path cannot be reached from there.  The kernel
  # also ignores "dtb=" entirely when UEFI Secure Boot is on (fdt.c:249) - it
  # is off on this board (no SecureBoot variables in the firmware at all).
  #
  # The kernel command lines below are verbatim copies of the ones in the
  # grub.cfg above (A) and of its ESP fallback branch; a parameter change has
  # to be made in both places, exactly like A and A1 already do.
  # -------------------------------------------------------------------------
  cat > "$WORK/refind.conf.in" <<'REFINDCONF'
#
# rEFInd configuration for the OPPO A3 (MT6771) -- generated by
# Tools/mkesp.sh -r, do not edit on the ESP: rebuild esp-refind.img instead.
#
# This file only exists in the rEFInd image (esp-refind.img).  The plain
# esp-dvd.img has GRUB at /EFI/BOOT/BOOTAA64.EFI and no rEFInd at all.
#
# GRUB's own menu is unchanged and reachable as the last entry below:
# A / A1 / B / C / D / E / F / G, default = fallback = A.
#

# Seconds before the default entry is booted.  Set 0 to stop and wait forever,
# or a small number to make unattended boots reach the default faster.
timeout @REFIND_TIMEOUT@

# Which entry is preselected/hit on timeout: any unique substring of its title.
# Change to "GRUB" to make the original GRUB menu the default instead, which
# is the only entry that cannot fail to load (it needs nothing but the ESP).
default_selection "@REFIND_DEFAULT@"

# Never write rEFInd's own variables (PreviousBoot, HiddenTags, ...) to NVRAM.
# This board has a plain variable store and nothing to gain from the writes;
# rEFInd treats a failed NVRAM write as an error worth reporting.
use_nvram false

# Text only.  rEFInd's graphics code path is explicitly untested on real
# ARM64 hardware upstream (NEWS for the ARM64 port: "the graphics features are
# untested"), and text mode goes through the same firmware console GRUB
# already drives.  Delete this line for icons/banners; no icon or theme files
# are shipped, so rEFInd would fall back to text mode anyway.
textonly

# manual = the stanzas below, internal = EFI programs on this ESP,
# external = USB sticks, optical = CD/DVD.  No "firmware" on purpose: the
# firmware's own Boot#### list is not useful here, and scanning it can put
# duplicate entries in the menu.
scanfor manual,internal,external,optical

# Only scan files ending in .efi for kernels.  Our ESP also carries the
# Debian installer kernel as /Image; without this it shows up as a boot
# option that cannot work (no root=, no dtb=).
scan_all_linux_kernels false

# GRUB is listed by the explicit stanza below; do not let the ESP scan add a
# second, option-less copy of the same binary.
dont_scan_files + grubaa64.efi

# ---------------------------------------------------------------------------
# 1) Default: the kernel installed in the root filesystem /boot, i.e. exactly
#    what GRUB entry A boots.  Needs a filesystem driver for the rootfs
#    (ext4_aa64.efi), otherwise rEFInd cannot open the volume and this entry
#    reports an error - pick entry 2 or 3 in that case.
#
#    volume = the GPT partition GUID of p44 (rootfs), the same value the
#    kernel command line uses as root=PARTUUID=.  It is stable across rootfs
#    rebuilds because the partition table is fixed by docs/porting.md.
# ---------------------------------------------------------------------------
menuentry "A3 fnOS: kernel from the rootfs /boot (same as GRUB entry A)" {
    volume 6FCE83A6-5273-4748-1145-C205EBB4B8AD
    loader \boot\Image
    options "a3_kernel=prod dtb=boot/a3.dtb root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
}

# ---------------------------------------------------------------------------
# 2) Rollback: the released kernel that the ESP itself carries (/a3-Image +
#    /a3.dtb, present when the image was built with ESP_EMBED_KERNEL=1).
#    Same pair, same command line as GRUB entry B and as A's fallback branch.
#    Reads only the ESP, so it works even if no filesystem driver loads.
#    Note: /lib/modules inside the rootfs belongs to the rootfs kernel, so
#    this entry is for getting a broken rootfs kernel out of the way.
# ---------------------------------------------------------------------------
menuentry "A3 ESP kernel: released rollback image (/a3-Image + /a3.dtb)" {
    loader \a3-Image
    options "a3_kernel=rollback dtb=a3.dtb root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
}

# ---------------------------------------------------------------------------
# 3) The original boot flow, unchanged: GRUB reads the embedded grub.cfg
#    (also at /boot/grub/grub.cfg, /EFI/debian/grub.cfg, /grub.cfg) and shows
#    A / A1 / B / C / D / E / F / G with default = fallback = A.
#    "exit" inside GRUB returns here, to the rEFInd menu.
# ---------------------------------------------------------------------------
menuentry "GRUB: original menu (A/A1/B/C/D/E/F/G)" {
    loader \EFI\grub\grubaa64.efi
}

# ---------------------------------------------------------------------------
@REFIND_TF_ENTRY@
REFINDCONF

  # The two values are validated above; substitute them without touching the
  # backslashes and quotes of the stanzas.
  # The microSD entry is only real when REFIND_TF_VOLUME was supplied; otherwise
  # @REFIND_TF_ENTRY@ expands to a commented template the user can fill in on the
  # ESP without rebuilding. Written to a file and spliced with sed's r/d because
  # the entry is several lines and a s||| replacement would have to escape them.
  if [ -n "$REFIND_TF_VOLUME" ]; then
    cat > "$WORK/tf_entry.txt" <<TFENTRY
menuentry "Alpine (microSD, root on TF)" {
    volume $REFIND_TF_VOLUME
    loader /boot/Image
    options "a3_kernel=prod dtb=boot/a3.dtb root=/dev/mmcblk1p1 rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
}
TFENTRY
    echo "   microSD entry: enabled, root=$REFIND_TF_VOLUME"
  else
    cat > "$WORK/tf_entry.txt" <<'TFENTRY'
# Template only, disabled: boot the root filesystem on the microSD card, the
# equivalent of GRUB entry D. rEFInd identifies a volume by filesystem label,
# partition name or partition GUID, and the card is formatted by the user, so it
# cannot be baked in here. To enable it either rebuild with
#   REFIND_TF_VOLUME=/dev/mmcblk1p1 Tools/mkesp-refind.sh
# or edit refind.conf on the ESP: get the label with
#   blkid -s LABEL -o value /dev/mmcblk1p1
# put it on a volume line and delete the leading "#".
# rEFInd matches a volume by partition label, partition name, partition GUID
# or filesystem UUID. This card used to be partitioned msdos, so it had no GPT
# name or GUID, and rEFInd's ext4 driver does not report the filesystem's label,
# so the label never resolved and rEFInd fell back to the default volume, found
# no /boot/Image there and said "Invalid loader file". Converting the card to
# GPT (sgdisk --mbrtogpt, partition start unchanged, filesystem untouched) gives
# it a partition GUID, which is what REFIND_TF_VOLUME now carries.
# Note that with a volume line, "dtb=" resolves on THAT volume, so
# dtb=boot/a3.dtb assumes the card's rootfs carries /boot/a3.dtb too.
#
# menuentry "Alpine (microSD, root on TF)" {
#     volume a3-alpine
#     loader /boot/Image
#     options "dtb=boot/a3.dtb root=/dev/mmcblk1p1 rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
# }
TFENTRY
    echo "   microSD entry: template only (set REFIND_TF_VOLUME to enable)"
  fi

  sed -e "/@REFIND_TF_ENTRY@/r $WORK/tf_entry.txt" \
      -e "/@REFIND_TF_ENTRY@/d" \
      -e "s/@REFIND_TIMEOUT@/$REFIND_TIMEOUT/" \
      -e "s|@REFIND_DEFAULT@|$REFIND_DEFAULT|" \
      "$WORK/refind.conf.in" > "$WORK/refind.conf"

  mcopy -o -i "$OUT" "$WORK/refind.conf" ::/EFI/BOOT/refind.conf \
    || { echo "mcopy refind.conf failed" >&2; exit 1; }
  mcopy -o -i "$OUT" "$WORK/refind.conf" ::/EFI/refind/refind.conf \
    || { echo "mcopy refind.conf (EFI/refind) failed" >&2; exit 1; }

  if [ -n "$REFIND_DRIVERS" ]; then
    mmd -i "$OUT" ::/EFI/BOOT/drivers_aa64 ::/EFI/refind/drivers_aa64
    REFIND_NDRV=0
    for d in "$REFIND_DRIVERS"/*.efi ; do
      [ -f "$d" ] || continue
      mcopy -o -i "$OUT" "$d" "::/EFI/BOOT/drivers_aa64/$(basename "$d")" \
        || { echo "mcopy $(basename "$d") failed" >&2; exit 1; }
      mcopy -o -i "$OUT" "$d" "::/EFI/refind/drivers_aa64/$(basename "$d")" \
        || { echo "mcopy $(basename "$d") failed" >&2; exit 1; }
      REFIND_NDRV=$((REFIND_NDRV + 1))
    done
    echo "   filesystem drivers: $REFIND_NDRV file(s) from $REFIND_DRIVERS"
    if [ "$REFIND_NDRV" = 0 ]; then
      echo "   warning: no *.efi in $REFIND_DRIVERS - rEFInd will only read FAT" >&2
      echo "   warning: entry 1 (rootfs /boot/Image) will fail without ext4_aa64.efi" >&2
    fi
  else
    echo "   warning: no -R drivers dir, rEFInd will only read the ESP (FAT)" >&2
    echo "   warning: entry 1 (rootfs /boot/Image) needs ext4_aa64.efi" >&2
  fi
  echo "   default_selection: \"$REFIND_DEFAULT\", timeout ${REFIND_TIMEOUT}s"
fi

echo "== done: $OUT =="
if [ -n "$REFIND" ]; then
  mdir -i "$OUT" ::/ ::/EFI/BOOT ::/EFI/grub ::/EFI/refind ::/boot/grub
else
  mdir -i "$OUT" ::/ ::/EFI/BOOT ::/boot/grub
fi
