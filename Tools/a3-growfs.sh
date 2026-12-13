#!/bin/sh
#
# a3-growfs - grow the root partition and its filesystem to fill the card.
#
#   a3-growfs          grow the partition holding / and then the filesystem
#   a3-growfs -n       say what would be done, change nothing
#
# The card images this project ships are sized to their content: a3-alpine is
# about 182 MiB, a3-debian about 434 MiB. Written to a 16 GB card, that leaves
# almost all of it unused until the partition is grown. Doing it by hand is two
# commands that are easy to get wrong (the wrong partition number resizes
# something else), so both images ship this instead.
#
# Safe to run on a mounted root: growing the *last* partition is the one case the
# kernel accepts through BLKPG while the device is in use, and ext4 grows online.
#
set -eu

DRY_RUN=0
[ "${1:-}" = "-n" ] && DRY_RUN=1

root=$(findmnt -no SOURCE /)
[ -n "$root" ] || { echo "a3-growfs: cannot find the device holding /" >&2; exit 1; }

disk=$(lsblk -no PKNAME "$root" 2>/dev/null || true)
num=$(lsblk -no PARTN "$root" 2>/dev/null || true)
if [ -z "$disk" ] || [ -z "$num" ]; then
    echo "a3-growfs: $root does not look like a partition (no parent disk / number)" >&2
    exit 1
fi
disk=/dev/$disk

echo "root filesystem : $root"
echo "partition       : $num on $disk"
echo "current size    : $(lsblk -no SIZE "$root") on a $(lsblk -no SIZE "$disk") disk"
df -h / | tail -1

if [ "$DRY_RUN" = "1" ]; then
    echo ""
    echo "would run: parted -s $disk resizepart $num 100%"
    echo "           resize2fs $root"
    exit 0
fi

echo ""
echo "== growing partition $num to the end of $disk"
parted -s "$disk" resizepart "$num" 100%

echo "== growing the filesystem"
resize2fs "$root"

echo ""
echo "done:"
df -h / | tail -1
