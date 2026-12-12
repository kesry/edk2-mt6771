#!/bin/sh
#
# Verify a packed rootfs image before it ships.
#
#   Tools/check-rootfs-img.sh <image.img>
#
# Everything here has failed at least once in a real build, and each failure was
# invisible until the image reached a phone:
#
#   * a dirty superblock (needs_recovery) that no driver could mount;
#   * boot/Image missing or truncated, so rEFInd found nothing to boot;
#   * boot/Image fragmented into dozens of extents - rEFInd's ext4 driver cannot
#     open such a file, IsValidLoader() fails, and launch_efi.c reports
#     "Not found while loading Image" while the directory listing still works.
#
# The extent check is the important one: it is the only assertion here that
# cannot be made from the host filesystem, because it describes how the file is
# laid out inside the image.
#
# Exit status: 0 when every check passed, 1 otherwise.
#
set -u

IMG=${1:?usage: $0 <image.img>}
MAX_EXTENTS=${MAX_EXTENTS:-8}

OK=0
BAD=0
ok() { echo "  OK   $*"; OK=$((OK + 1)); }
bad() { echo "  FAIL $*"; BAD=$((BAD + 1)); }

[ -f "$IMG" ] || { echo "FAIL: $IMG does not exist"; exit 1; }
echo "checking $(basename "$IMG") ($(du -h "$IMG" | cut -f1))"

#
# 1. Filesystem integrity, read-only. -n never writes, so this is safe to run on
#    the artifact after the fact as well.
#
if e2fsck -fn "$IMG" >/tmp/a3-rfsck.$$ 2>&1; then
    ok "e2fsck -fn: clean"
else
    bad "e2fsck -fn reported errors (see /tmp/a3-rfsck.$$)"
fi

#
# 2. No pending journal replay. A dirty unmount leaves needs_recovery set and
#    rEFInd's read-only drivers refuse to touch such a volume.
#
if dumpe2fs -h "$IMG" 2>/dev/null | grep -qi "needs_recovery"; then
    bad "superblock has needs_recovery set (not cleanly unmounted before packing)"
else
    ok "no needs_recovery"
fi

#
# 3. The files rEFInd needs, and how the kernel is laid out.
#
MNT=$(mktemp -d)
if ! mount -o loop,ro "$IMG" "$MNT" 2>/dev/null; then
    bad "cannot loop-mount the image (needs root and loop support)"
else
    for f in boot/Image boot/a3.dtb boot/refind_linux.conf; do
        if [ -f "$MNT/$f" ]; then
            ok "/$f present ($(stat -c %s "$MNT/$f") bytes)"
        else
            bad "/$f missing"
        fi
    done

    if [ -f "$MNT/boot/Image" ]; then
        # Sparse is a layout problem, not a content problem: mke2fs -d punches
        # holes for zero runs, the file still reads back correctly, but a driver
        # without sparse support fails on it. Catch it before the image ships.
        _size=$(stat -c %s "$MNT/boot/Image")
        _alloc=$(stat -c %b "$MNT/boot/Image")
        if [ $((_alloc * 512)) -lt "$_size" ]; then
            bad "/boot/Image is sparse ($((_alloc * 512)) of $_size bytes allocated) - a driver without sparse support cannot read it"
        else
            ok "/boot/Image is dense (all $_size bytes allocated)"
        fi

        exts=$(filefrag -v "$MNT/boot/Image" 2>/dev/null | sed -n 's/^.*: \([0-9][0-9]*\) extents\? found.*$/\1/p' | head -1)
        if [ -z "$exts" ]; then
            bad "cannot count the extents of /boot/Image"
        elif [ "$exts" -le "$MAX_EXTENTS" ]; then
            ok "/boot/Image is contiguous enough ($exts extents, limit $MAX_EXTENTS)"
        else
            bad "/boot/Image has $exts extents - rEFInd's ext4 driver cannot open it (limit $MAX_EXTENTS); the image was not defragmented"
        fi
    fi

    umount "$MNT" || bad "could not unmount $MNT"
fi
rmdir "$MNT" 2>/dev/null || true

echo "----"
if [ "$BAD" -eq 0 ]; then
    echo "$(basename "$IMG"): OK ($OK checks)"
    exit 0
fi
echo "$(basename "$IMG"): $BAD problem(s), $OK checks passed"
exit 1
