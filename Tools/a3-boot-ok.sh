#!/bin/sh
# Mark the boot good in GRUB's environment block once userspace is up.
#
# GRUB bumps a3trial before every attempt at /boot/Image and boots the ESP kernel
# once two attempts in a row go unconfirmed (Tools/mkesp.sh). This script is the
# other half of that contract: a boot that reaches userspace clears the counter.
#
# Only the kernel we are actually testing may clear it. If /proc/cmdline says
# a3_kernel=esp or a3_kernel=rollback, the ESP kernel booted - i.e. we already fell
# back - and clearing the counter would send the next boot straight back into the
# broken kernel.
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
# Which kernel is running? a3_kernel=new is the one on trial.
KERNEL=$(sed -n 's/.*a3_kernel=\([a-z]*\).*/\1/p' /proc/cmdline 2>/dev/null | head -1)
[ -n "$KERNEL" ] || KERNEL=unknown
echo "a3-boot-ok: ESP is $ESP (booted kernel: $KERNEL)"
if [ "$KERNEL" != "new" ]; then
	echo "a3-boot-ok: not the kernel on trial, leaving the trial counter alone"
	exit 0
fi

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
	# Keep every other variable, drop the two this script owns, then write the
	# success marker. Fedora/RHEL grub2 semantics (greenboot-grub2-set-success):
	# a boot that reached userspace sets boot_success=1 and drops the trial
	# counter, which is what stops GRUB counting down to a fallback.
	grep -v '^#' "$ENVF" | grep -v '^[[:space:]]*$' \
		| grep -v '^a3_counter=' | grep -v '^boot_success=' | grep -v '^a3trial=' || true
	printf 'boot_success=1\n'
	printf 'a3trial=0\n'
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
