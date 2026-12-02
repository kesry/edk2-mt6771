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

# The entry A title, spelled out three times on purpose: 'default' and 'fallback'
# are matched against the menuentry title as a literal string, so a rename in one
# place silently breaks the other two. Keep these three identical:
#   set default= / set fallback= / menuentry "..."
# (GRUB does expand variables in menuentry titles, but relying on that would make a
# typo in the title boot nothing at all, which is worse than repeating it.)
set default="A) A3 kernel (trial slot when armed)"

# If entry A returns an error - 'linux' cannot open or load the file - GRUB re-runs
# the entries named here in the SAME boot (grub-core/normal/menu.c:416-448) and then
# clears the variable, so it retries exactly once. Entry A takes its ESP branch on
# the retry, which is what turns a broken /boot/Image into a bootable system without
# touching the disk.
set fallback="A) A3 kernel (trial slot when armed)"

# Device this config was loaded from, i.e. the ESP. Captured before any 'search',
# because 'search --set=root' repoints $root at the rootfs. Paths that must land on
# the ESP use the ($a3esp)/... form.
set a3esp=$root
set a3fb=0

# ---------------------------------------------------------------------------
# A) Normal boot.
#
# Three ways the ESP kernel can end up being booted instead, and the reason each one
# exists:
#   - the trial flag is 0                 -> /boot/Image is the one we trust
#   - /boot/new/Image is missing          -> nothing to try, stay on /boot/Image
#   - 'linux' fails to load /boot/Image   -> GRUB's fallback re-runs this entry with
#                                            a3fb=1, which takes the ESP branch
#
# A kernel that loads and then hangs is covered by the trial flag instead: it is
# cleared *before* the handover, so such a kernel is never tried twice.
# ---------------------------------------------------------------------------
menuentry "A) A3 kernel (trial slot when armed)" {
    insmod part_gpt
    insmod ext2
    insmod fat
    insmod search

    # Trial slot, one shot, no keyboard needed.
    #
    # Arming: from the running system write a3trial=1 into the ESP grubenv
    # (Tools/a3-try.sh does it) and put the kernel under test in /boot/new/.
    # GRUB clears the flag *before* handing over, so a kernel that dies anywhere -
    # even before the first userspace process - is tried exactly once and the next
    # boot lands on /boot/Image.
    #
    # The flag lives in a FAT file rather than a raw partition because GRUB has no
    # command that writes raw sectors; save_env is its only write path, and it only
    # works when the envblk file's blocklist covers exactly its size - i.e. the file
    # must be one whole cluster (Tools/mkesp.sh formats with -s 8 and writes a 4096
    # byte grubenv). A 1024-byte grubenv in 4K clusters is what made the old
    # a3_counter fail: check_blocklists returns "sparse file not allowed".
    set a3trial=0
    if [ -f ($a3esp)/boot/grub/grubenv ]; then
        # -f names the file explicitly. There is no "envfile" variable: loadenv.c
        # open_envblk_file() takes state[0].arg, else $prefix/grubenv - and $prefix
        # is whatever the firmware started GRUB from, which is not something this
        # config should depend on.
        load_env -f ($a3esp)/boot/grub/grubenv a3trial
    fi
    if [ "$a3trial" = "" ]; then
        set a3trial=0
    fi

    if search --no-floppy --file --set=root /boot/Image; then
        set a3slot=/boot/Image
        set a3dtb=/boot/a3.dtb
        set a3mark=prod
        if [ "$a3trial" = "1" ]; then
            # Clear first, boot second, and only boot if clearing worked.
            #
            # save_env returns an error when the envblk cannot be written back
            # (check_blocklists -> "sparse file not allowed"). Ignoring that would
            # be the one failure mode that matters: the flag would survive and the
            # trial kernel would be retried forever, which is exactly what this
            # whole mechanism exists to prevent. Failing the save therefore keeps
            # the known-good kernel instead of gambling.
            set a3trial=0
            if save_env -f ($a3esp)/boot/grub/grubenv a3trial; then
                if [ -f /boot/new/Image ]; then
                    set a3slot=/boot/new/Image
                    set a3dtb=/boot/new/a3.dtb
                    # the kernel under test
                    set a3mark=test
                    echo "A3: trial armed, booting /boot/new/Image once"
                else
                    echo "A3: trial armed but /boot/new/Image is missing, using /boot/Image"
                fi
            else
                echo "A3: cannot clear the trial flag - refusing to boot the trial kernel"
            fi
        fi
        # Device tree for whichever slot was picked. /boot/new/a3.dtb belongs to
        # the kernel under test; if it is missing, /boot/a3.dtb (the rootfs one)
        # is still a far better match than the ESP dtb, which is paired with the
        # released 6.12 kernel on the ESP.
        if [ -f "$a3dtb" ]; then
            devicetree "$a3dtb"
        elif [ -f /boot/a3.dtb ]; then
            devicetree /boot/a3.dtb
        else
            devicetree ($a3esp)/a3.dtb
        fi
        linux "$a3slot" a3_kernel=$a3mark root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=7 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off
    else
        echo "A3: /boot/Image not found, booting the ESP kernel"
        devicetree ($a3esp)/a3.dtb
        linux ($a3esp)/a3-Image a3_kernel=rollback root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=7 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off
    fi
}

# ---------------------------------------------------------------------------
# A2) The kernel that was in /boot before the last install.
#
# Installing a kernel never deletes the previous one: install.sh moves it to
# /boot/Image.prev (and /boot/a3.dtb.prev). Picking this entry boots that one, so a
# kernel that loads and then panics - the case GRUB cannot detect, because "linux"
# already succeeded - costs one reboot instead of a reflash.
# ---------------------------------------------------------------------------
menuentry "A2) Previous kernel from rootfs /boot/Image.prev" {
    insmod part_gpt
    insmod ext2
    insmod fat
    insmod search
    if search --no-floppy --file --set=root /boot/Image.prev; then
        if [ -f /boot/a3.dtb.prev ]; then
            devicetree /boot/a3.dtb.prev
        elif [ -f /boot/a3.dtb ]; then
            devicetree /boot/a3.dtb
        else
            devicetree ($a3esp)/a3.dtb
        fi
        linux /boot/Image.prev a3_kernel=prev root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=7 console=tty0 console=ttyS0,921600n8 clk_ignore_unused pd_ignore_unused fw_devlink=off
    else
        echo ""
        echo "A3: no /boot/Image.prev - nothing to fall back to."
        sleep 8
    fi
}

# ---------------------------------------------------------------------------
# B) Debian installer straight off the eMMC: the DVD ISO sits on a partition of the
#    internal storage, so no USB media is needed.
# ---------------------------------------------------------------------------
menuentry "B) Install from a Debian DVD ISO on the eMMC" {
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
        echo ""
        echo "debian-arm64-DVD-1.iso not found on any partition."
        sleep 8
    fi
}

# ---------------------------------------------------------------------------
# C) UEFI Shell. 'exit' returns to the firmware's own menu / boot manager.
# ---------------------------------------------------------------------------
menuentry "C) UEFI Shell" {
    exit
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
    --modules="normal linux devicetree part_gpt part_msdos fat ext2 iso9660 loopback search search_label configfile echo test" \
    --locales="" --themes="" --fonts="" \
    "boot/grub/grub.cfg=$WORK/grub.cfg"
fi

echo "== creating ${SIZE_MB}MB FAT32 image: $OUT =="
rm -f "$OUT"
dd if=/dev/zero of="$OUT" bs=1M count="$SIZE_MB" status=none
# -s 8 = 4096-byte clusters on purpose: GRUB's save_env only works when the
# grubenv file's blocklist covers exactly its size (grub-core/commands/loadenv.c
# check_blocklists -> "sparse file not allowed" otherwise), so the file below is
# written as one whole cluster.
mkfs.vfat -F32 -s 8 -n A3ESP "$OUT" >/dev/null

mmd -i "$OUT" ::/EFI ::/EFI/BOOT ::/EFI/debian ::/boot ::/boot/grub
mcopy -i "$OUT" "$WORK/BOOTAA64.EFI" ::/EFI/BOOT/BOOTAA64.EFI

# Debian builds GRUB with a prefix of /EFI/debian, so put the config where it
# will be found regardless of which prefix the binary was built with.
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/boot/grub/grub.cfg
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/EFI/debian/grub.cfg
mcopy -i "$OUT" "$WORK/grub.cfg"     ::/grub.cfg

# grubenv: one whole 4096-byte cluster, so save_env's blocklist covers the file
# exactly (grub-core/commands/loadenv.c check_blocklists wants total_length ==
# file size; anything smaller is reported as "sparse file not allowed").
# Seeded with a3trial=0; Tools/a3-try.sh sets it to 1 to arm the trial and GRUB
# clears it again before handing over to the kernel.
# Created here, before the mcopy below that puts it on the ESP.
ENV_SIZE=4096
printf '# GRUB Environment Block\n' > "$WORK/grubenv"
printf 'a3trial=0\n' >> "$WORK/grubenv"
PAD=$((ENV_SIZE - $(wc -c < "$WORK/grubenv")))
if [ "$PAD" -gt 0 ]; then
  printf '%*s' "$PAD" '' | tr ' ' '#' >> "$WORK/grubenv"
fi
[ "$(wc -c < "$WORK/grubenv")" -eq "$ENV_SIZE" ] || {
  echo "grubenv is $(wc -c < "$WORK/grubenv") bytes, expected $ENV_SIZE" >&2
  exit 1
}
mcopy -o -i "$OUT" "$WORK/grubenv"   ::/boot/grub/grubenv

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
