#!/bin/sh
# Arm the GRUB trial slot from the running system.
#
#   a3-try            arm: the next boot tries /boot/new/Image exactly once
#   a3-try --clear    disarm
#   a3-try --status   show what the ESP currently says
#
# The flag is a3trial in the ESP's grubenv. GRUB reads it at menu time and clears it
# *before* handing over to the kernel (Tools/mkesp.sh, menu entry A), so a kernel that
# dies - even before the first userspace process - is tried exactly once and the boot
# after it goes back to /boot/Image.
#
# Why a FAT file and not a raw partition: GRUB has no command that writes raw sectors.
# save_env is its only write path, and save_env refuses a file whose allocated size
# does not equal its length:
#
#   grub-core/commands/loadenv.c  check_blocklists()
#     if (total_length != grub_file_size (file))
#       return grub_error (GRUB_ERR_BAD_FILE_TYPE, "sparse file not allowed");
#
# On FAT the allocated size is a whole number of clusters, so the envblk has to be
# padded to a cluster multiple. This script reads the cluster size out of the boot
# sector and does that, which also repairs an ESP built before that rule existed
# (those carry a 1024-byte grubenv, which is why the old a3_counter never moved).
set -u

MNT=${A3_TRY_MNT:-/run/a3-try}
ACTION=arm
case "${1:-}" in
	--clear)  ACTION=clear ;;
	--status) ACTION=status ;;
	-h|--help)
		# the whole header comment, i.e. everything above 'set -u'
		sed -n '2,/^set -u$/{/^set -u$/d;s/^# \{0,1\}//;p}' "$0"
		exit 0 ;;
	"")       ;;
	*) echo "usage: $0 [--clear|--status]" >&2; exit 2 ;;
esac

# The ESP is the board's "cache" partition. /dev/disk/by-partlabel and the A3ESP
# filesystem label (set by mkfs.vfat -n in Tools/mkesp.sh) are both tried, then a
# scan for the partition that actually carries boot/grub/grubenv.
esp_of() {
	for cand in /dev/disk/by-partlabel/cache /dev/disk/by-label/A3ESP; do
		[ -e "$cand" ] || continue
		dev=$(readlink -f "$cand" 2>/dev/null) || continue
		[ -b "$dev" ] && { echo "$dev"; return 0; }
	done
	dev=$(blkid -L A3ESP 2>/dev/null) || dev=""
	if [ -n "$dev" ] && [ -b "$dev" ]; then
		echo "$dev"
		return 0
	fi
	for cand in /dev/mmcblk0p* /dev/sd*[0-9]; do
		[ -b "$cand" ] || continue
		mkdir -p "$MNT"
		mount -o ro "$cand" "$MNT" 2>/dev/null || continue
		if [ -f "$MNT/boot/grub/grubenv" ]; then
			umount "$MNT"
			echo "$cand"
			return 0
		fi
		umount "$MNT"
	done
	return 1
}

# Bytes per cluster, straight out of the FAT boot sector:
#   0x0b  u16  bytes per sector
#   0x0d  u8   sectors per cluster
# Falls back to 4096 (what mkfs.vfat picks for a 400 MB volume) if the read fails.
cluster_size() {
	bps=$(od -An -tu2 -j11 -N2 "$1" 2>/dev/null | tr -dc '0-9')
	spc=$(od -An -tu1 -j13 -N1 "$1" 2>/dev/null | tr -dc '0-9')
	if [ -n "$bps" ] && [ -n "$spc" ] && [ "$bps" -gt 0 ] && [ "$spc" -gt 0 ]; then
		cs=$((bps * spc))
		# FAT clusters are powers of two from 512 to 32768. Anything else means the
		# boot sector was not what we expected (wrong device, or a regular file), so
		# fall back rather than pad the envblk to a nonsense size.
		case "$cs" in
			512|1024|2048|4096|8192|16384|32768) echo "$cs" ;;
			*) echo 4096 ;;
		esac
	else
		echo 4096
	fi
}

ESP=$(esp_of || true)
[ -n "$ESP" ] || { echo "a3-try: cannot find the ESP" >&2; exit 1; }

mkdir -p "$MNT"
if [ "$ACTION" = status ]; then
	mount -o ro "$ESP" "$MNT" 2>/dev/null || { echo "a3-try: cannot mount $ESP" >&2; exit 1; }
	if [ -f "$MNT/boot/grub/grubenv" ]; then
		grep -ao 'a3trial=[0-9]*' "$MNT/boot/grub/grubenv" || echo "a3trial=(absent)"
		echo "grubenv size: $(wc -c < "$MNT/boot/grub/grubenv") bytes, cluster: $(cluster_size "$ESP") bytes"
	else
		echo "a3-try: no grubenv on the ESP"
	fi
	if [ -f "$MNT/boot/new/Image" ]; then
		echo "trial slot: /boot/new/Image present"
	else
		echo "trial slot: /boot/new/Image missing"
	fi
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

# Leave the file alone when it already says the right thing and is already a whole
# number of clusters. Rewriting an ESP that is working is the only way this script can
# break one.
CLUSTER=$(cluster_size "$ESP")
OLD=$(wc -c < "$ENVF" 2>/dev/null || echo 0)
CUR=$(grep -ao 'a3trial=[0-9]*' "$ENVF" 2>/dev/null | head -1 | cut -d= -f2)

if [ "${CUR:-none}" = "$VALUE" ] && [ "$OLD" -gt 0 ] && [ $((OLD % CLUSTER)) -eq 0 ]; then
	echo "a3-try: grubenv already says a3trial=$VALUE and is $OLD bytes (one cluster), leaving it alone"
else
	TMP="$ENVF.new"
	if ! {
		printf '# GRUB Environment Block\n'
		# Keep every other variable, replace a3trial. The '#' padding always starts
		# on its own line (that is how grub_envblk_set and Tools/mkesp.sh write it),
		# so dropping '^#' drops the padding and nothing else.
		grep -av '^#' "$ENVF" | grep -av '^[[:space:]]*$' | grep -av '^a3trial=' || true
		printf 'a3trial=%s\n' "$VALUE"
	} > "$TMP"; then
		echo "a3-try: cannot write $TMP (ESP full or read-only?)" >&2
		rm -f "$TMP"
		umount "$MNT"
		exit 1
	fi

	# Pad to a whole number of clusters, not to the old length: a 1024-byte envblk
	# on a 4096-byte-cluster volume is exactly what makes save_env fail.
	BODY=$(wc -c < "$TMP" 2>/dev/null || echo 0)
	if [ "$BODY" -le 0 ]; then
		echo "a3-try: $TMP is empty, aborting" >&2
		rm -f "$TMP"
		umount "$MNT"
		exit 1
	fi
	TARGET=$(( ((BODY + CLUSTER - 1) / CLUSTER) * CLUSTER ))
	PAD=$((TARGET - BODY))
	if [ "$PAD" -gt 0 ]; then
		printf '%*s' "$PAD" '' | tr ' ' '#' >> "$TMP"
	fi
	GOT=$(wc -c < "$TMP" 2>/dev/null || echo 0)
	if [ "$GOT" -ne "$TARGET" ]; then
		echo "a3-try: refusing to write a $GOT byte envblk (expected $TARGET)" >&2
		rm -f "$TMP"
		umount "$MNT"
		exit 1
	fi
	if [ "$OLD" -ne "$TARGET" ]; then
		echo "a3-try: grubenv was $OLD bytes, rewriting it as $TARGET (whole cluster)"
	fi
	if ! mv "$TMP" "$ENVF"; then
		echo "a3-try: cannot replace $ENVF" >&2
		rm -f "$TMP"
		umount "$MNT"
		exit 1
	fi
	sync
fi

# Read it back before claiming success, and while the ESP is still mounted: the
# whole point is that GRUB must see this value.
AFTER=$(grep -ao 'a3trial=[0-9]*' "$ENVF" 2>/dev/null | head -1 | cut -d= -f2)
if [ "${AFTER:-none}" != "$VALUE" ]; then
	echo "a3-try: expected a3trial=$VALUE but read back '${AFTER:-nothing}' - not armed" >&2
	umount "$MNT"
	exit 1
fi
umount "$MNT"

if [ "$ACTION" = arm ]; then
	if [ ! -f /boot/new/Image ]; then
		echo "a3-try: WARNING - /boot/new/Image does not exist, so the flag will be"
		echo "        cleared and /boot/Image booted anyway. Copy the kernel first:"
		echo "          mkdir -p /boot/new && cp Image /boot/new/Image && cp a3.dtb /boot/new/a3.dtb"
	fi
	echo "a3-try: armed. The next boot runs /boot/new/Image once;"
	echo "        if it does not come up, the boot after that returns to /boot/Image."
else
	echo "a3-try: disarmed, the next boot uses /boot/Image"
fi
