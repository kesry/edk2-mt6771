#!/bin/sh
# Mark the boot good in GRUB's environment block once userspace is up.
#
# GRUB boots the kernel in /boot only while the ESP carries the marker file
# a3-try-new (Tools/mkesp.sh). The first userspace process, a3-arm-init.sh, deletes
# that marker before systemd starts, so a kernel that dies anywhere after that point
# leaves it gone and the next boot falls back to the released kernel on the ESP.
# This script is the other half: once the system is fully up, put the marker back so
# the next boot tries the same kernel again.
#
# Only the kernel on trial may re-arm. If /proc/cmdline says a3_kernel=rollback or
# a3_kernel=esp, the ESP kernel booted - we already fell back - and re-arming would
# walk straight back into the broken kernel.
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

MARKER="$MNT/a3-try-new"
: > "$MARKER" || {
	echo "a3-boot-ok: cannot create $MARKER" >&2
	umount "$MNT" 2>/dev/null
	exit 1
}
sync
echo "a3-boot-ok: trial marker re-armed ($MARKER)"
umount "$MNT" 2>/dev/null
exit 0

TMP="$MNT/boot/grub/grubenv.new"
{
	printf '# GRUB Environment Block\n'
	# Keep every other variable, drop the two this script owns, then write the
	# success marker. Fedora/RHEL grub2 semantics (greenboot-grub2-set-success):
	# a boot that reached userspace sets boot_success=1 and drops the trial
	# counter, which is what stops GRUB counting down to a fallback.
	grep -v '^#' "$ENVF" | grep -v '^[[:space:]]*$' \
		| grep -v '^a3_counter=' | grep -v '^boot_success=' || true
	printf 'boot_success=1\n'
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
