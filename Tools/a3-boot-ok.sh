#!/bin/sh
# Clear the GRUB boot-attempt marker after the rootfs kernel reached userspace.
#
# Entry A sets a3_tries=1 in the ESP's grubenv before booting /boot/Image, and the
# menu picks the ESP fallback kernel when that marker is still set. Without this
# script the marker would stay set forever and every boot would land on the
# fallback, so a successful boot has to clear it.
set -u

# The ESP is the board's "cache" partition; try the partition label first, then
# the filesystem label, then a scan for the grubenv file.
ESP=""
for cand in /dev/disk/by-partlabel/cache /dev/disk/by-label/A3ESP; do
	[ -e "$cand" ] && ESP=$(readlink -f "$cand") && break
done
if [ -z "$ESP" ]; then
	ESP=$(blkid -L A3ESP 2>/dev/null || true)
fi
if [ -z "$ESP" ]; then
	for cand in /dev/mmcblk0p* /dev/sd*[0-9]; do
		[ -b "$cand" ] || continue
		mkdir -p /run/a3-probe
		mount -o ro "$cand" /run/a3-probe 2>/dev/null || continue
		if [ -f /run/a3-probe/boot/grub/grubenv ]; then
			ESP="$cand"
			umount /run/a3-probe
			break
		fi
		umount /run/a3-probe
	done
fi
[ -n "$ESP" ] || { echo "a3-boot-ok: cannot find the ESP"; exit 0; }
echo "a3-boot-ok: ESP is $ESP"

MNT=/run/a3-esp
mkdir -p "$MNT"
mountpoint -q "$MNT" || mount -o rw "$ESP" "$MNT" 2>/dev/null || { echo "a3-boot-ok: cannot mount $ESP"; exit 0; }

ENVF="$MNT/boot/grub/grubenv"
if [ ! -f "$ENVF" ]; then
	echo "a3-boot-ok: no grubenv on the ESP"
	umount "$MNT" 2>/dev/null
	exit 0
fi

TMP="$MNT/boot/grub/grubenv.new"
{
	printf '# GRUB Environment Block\n'
	grep -v '^#' "$ENVF" | grep -v '^[[:space:]]*$' | grep -v '^a3_tries=' || true
	printf 'a3_tries=0\n'
} > "$TMP"

# grubenv is a fixed 1024-byte block padded with '#'
size=$(wc -c < "$TMP")
while [ "$size" -lt 1024 ]; do
	printf '#' >> "$TMP"
	size=$((size + 1))
done

mv "$TMP" "$ENVF"
sync
umount "$MNT" 2>/dev/null
echo "a3-boot-ok: boot marker cleared"
