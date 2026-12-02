#!/bin/sh
# First userspace process for a kernel that is on trial.
#
# GRUB decides which kernel to boot by testing whether a marker file exists on the
# ESP (Tools/mkesp.sh). GRUB cannot create or delete files reliably on this ESP -
# save_env has to rewrite the envblk through the file's blocklist and silently fails
# here, which is why the earlier a3_counter never moved - so the *removal* has to
# happen from the kernel side, as early as possible.
#
# This runs as init, i.e. before systemd and before any driver that could hang.
# It removes the marker and hands over to the real init. The marker is only put
# back once the system is fully up (a3-boot-ok.service), so a kernel that dies
# anywhere after this point leaves it removed and the next boot falls back to the
# released kernel on the ESP.
set -u

MARKER=a3-try-new

esp_of() {
	# Same discovery order as a3-boot-ok.sh: partition label, filesystem label,
	# then a scan for the marker itself.
	for cand in /dev/disk/by-partlabel/cache /dev/disk/by-label/A3ESP; do
		[ -e "$cand" ] && readlink -f "$cand" && return 0
	done
	blkid -L A3ESP 2>/dev/null && return 0
	for cand in /dev/mmcblk0p* /dev/sd*[0-9]; do
		[ -b "$cand" ] || continue
		mkdir -p /run/a3-probe
		if mount -o ro "$cand" /run/a3-probe 2>/dev/null; then
			if [ -f "/run/a3-probe/$MARKER" ] || [ -f /run/a3-probe/boot/grub/grub.cfg ]; then
				umount /run/a3-probe
				echo "$cand"
				return 0
			fi
			umount /run/a3-probe
		fi
	done
	return 1
}

# Only the kernel on trial may disarm itself; the ESP kernel must not.
KERNEL=$(sed -n 's/.*a3_kernel=\([a-z]*\).*/\1/p' /proc/cmdline 2>/dev/null | head -1)
if [ "$KERNEL" != "new" ]; then
	echo "a3-arm-init: not the kernel on trial ($KERNEL), leaving the marker alone"
	exec /sbin/init "$@"
fi

ESP=$(esp_of || true)
if [ -n "$ESP" ]; then
	mkdir -p /run/a3-esp
	if mount -o rw "$ESP" /run/a3-esp 2>/dev/null; then
		if rm -f "/run/a3-esp/$MARKER"; then
			echo "a3-arm-init: trial marker cleared, a hang from here falls back to the ESP kernel"
		fi
		sync
		umount /run/a3-esp
	else
		echo "a3-arm-init: cannot mount the ESP read-write, marker left in place" >&2
	fi
else
	echo "a3-arm-init: no ESP found, marker left in place" >&2
fi

exec /sbin/init "$@"
