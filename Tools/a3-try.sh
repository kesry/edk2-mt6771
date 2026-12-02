#!/bin/sh
# Arm the GRUB trial slot from the running system.
#
#   a3-try            # arm: the next boot tries /boot/new/Image exactly once
#   a3-try --clear    # disarm
#   a3-try --status   # show what the ESP says
#
# The flag is a3trial in the ESP's grubenv. GRUB reads it at menu time and clears
# it before handing over (Tools/mkesp.sh), so a kernel that hangs - even before the
# first userspace process - is never tried twice: the boot after it goes back to
# /boot/Image.
#
# Why a FAT file and not a raw partition: GRUB has no command that writes raw
# sectors. save_env is its only write path and it requires the envblk file's
# blocklist to cover exactly the file size, which is why mkesp.sh formats the ESP
# with 4096-byte clusters and writes a 4096-byte grubenv.
set -u

MNT=/run/a3-try
ACTION=arm
case "${1:-}" in
	--clear)  ACTION=clear ;;
	--status) ACTION=status ;;
	"")       ;;
	*) echo "usage: $0 [--clear|--status]" >&2; exit 2 ;;
esac

esp_of() {
	for cand in /dev/disk/by-partlabel/cache /dev/disk/by-label/A3ESP; do
		[ -e "$cand" ] && readlink -f "$cand" && return 0
	done
	blkid -L A3ESP 2>/dev/null && return 0
	for cand in /dev/mmcblk0p* /dev/sd*[0-9]; do
		[ -b "$cand" ] || continue
		mkdir -p "$MNT"
		if mount -o ro "$cand" "$MNT" 2>/dev/null; then
			if [ -f "$MNT/boot/grub/grubenv" ]; then
				umount "$MNT"
				echo "$cand"
				return 0
			fi
			umount "$MNT"
		fi
	done
	return 1
}

ESP=$(esp_of || true)
[ -n "$ESP" ] || { echo "a3-try: cannot find the ESP" >&2; exit 1; }

mkdir -p "$MNT"
if [ "$ACTION" = status ]; then
	mount -o ro "$ESP" "$MNT" 2>/dev/null || { echo "a3-try: cannot mount $ESP" >&2; exit 1; }
	if [ -f "$MNT/boot/grub/grubenv" ]; then
		grep -ao 'a3trial=[0-9]*' "$MNT/boot/grub/grubenv" || echo "a3trial=(absent)"
	else
		echo "a3-try: no grubenv on the ESP"
	fi
	[ -f "$MNT/a3-try-new" ] && echo "note: legacy marker /a3-try-new still present"
	umount "$MNT"
	exit 0
fi

mount -o rw "$ESP" "$MNT" 2>/dev/null || { echo "a3-try: cannot mount $ESP read-write" >&2; exit 1; }
ENVF="$MNT/boot/grub/grubenv"
if [ ! -f "$ENVF" ]; then
	echo "a3-try: no grubenv on the ESP - flash an ESP built by Tools/mkesp.sh" >&2
	umount "$MNT"
	exit 1
fi

if [ "$ACTION" = arm ]; then
	VALUE=1
else
	VALUE=0
fi

TMP="$ENVF.new"
{
	printf '# GRUB Environment Block\n'
	# keep every other variable, replace a3trial
	grep -av '^#' "$ENVF" | grep -av '^[[:space:]]*$' | grep -av '^a3trial=' || true
	printf 'a3trial=%s\n' "$VALUE"
} > "$TMP"
# pad to the original size with '#', the format GRUB writes. One shot, not a
# byte-at-a-time loop: this runs on the phone over a FAT partition.
WANT=$(wc -c < "$ENVF")
PAD=$((WANT - $(wc -c < "$TMP")))
if [ "$PAD" -gt 0 ]; then
	printf '%*s' "$PAD" '' | tr ' ' '#' >> "$TMP"
fi
GOT=$(wc -c < "$TMP")
if [ "$GOT" -ne "$WANT" ]; then
	echo "a3-try: refusing to write a $GOT byte envblk (expected $WANT) -" >&2
	echo "        GRUB's save_env needs the file to occupy exactly one cluster." >&2
	rm -f "$TMP"
	umount "$MNT" 2>/dev/null
	exit 1
fi
mv "$TMP" "$ENVF"
sync
umount "$MNT"

if [ "$ACTION" = arm ]; then
	echo "a3-try: armed. The next boot runs /boot/new/Image once;"
	echo "        if it does not come up, the boot after that returns to /boot/Image."
	# the legacy marker would keep entry A on the ESP kernel; remove it
	mount -o rw "$ESP" "$MNT" 2>/dev/null && rm -f "$MNT/a3-try-new" && umount "$MNT"
else
	echo "a3-try: disarmed, the next boot uses /boot/Image"
fi
