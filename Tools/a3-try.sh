#!/bin/sh
# Arm the GRUB trial slot from the running system.
#
#   a3-try              arm: the next boot tries /boot/new/Image exactly once
#   a3-try --clear      disarm
#   a3-try --status     read only: what does the ESP say right now
#   a3-try --dry-run    say what would be written, write nothing
#   a3-try --selftest   check that grep/dd/od work here, using a temp file
#
# GRUB reads a3trial from the ESP's grubenv at menu time and clears it *before*
# handing over to the kernel (Tools/mkesp.sh, menu entry A). A kernel that dies -
# even before its first userspace process - is therefore tried exactly once, and the
# boot after it goes back to /boot/Image.
#
# The flag is written as a single byte, in place:
#
#   a3trial=0        ^-- this byte
#
# There is no rewriting of the envblk, no temp file, no size arithmetic. GRUB's
# save_env is what rewrites the file later, and it refuses a file whose allocated
# size differs from its length:
#
#   grub-core/commands/loadenv.c  check_blocklists()
#     if (total_length != grub_file_size (file))
#       return grub_error (GRUB_ERR_BAD_FILE_TYPE, "sparse file not allowed");
#
# so this script only checks that the file is a whole number of clusters and leaves
# the layout alone. If the check fails it says to reflash the ESP instead of trying
# to repair it - a half-repaired envblk is worse than an unarmed one.
set -u

MNT=${A3_TRY_MNT:-/run/a3-try}
SIG='# GRUB Environment Block'
SIGLEN=24

ACTION=arm
DRY=0
# Arguments are parsed in a loop so --dry-run can be combined with an action:
#   a3-try --dry-run            preview arming
#   a3-try --clear --dry-run    preview disarming
for arg in "$@"; do
	case "$arg" in
		--clear)    ACTION=clear ;;
		--status)   ACTION=status ;;
		--dry-run)  DRY=1 ;;
		--selftest) ACTION=selftest ;;
		-h|--help)
			cat <<'USAGE'
a3-try - arm the GRUB trial slot

  a3-try                      arm: the next boot tries /boot/new/Image exactly once
  a3-try --clear              disarm
  a3-try --status             read only
  a3-try --dry-run            show what would be written, write nothing
  a3-try --clear --dry-run    preview disarming
  a3-try --selftest           check grep/dd/od on this machine using a temp file

Stage the kernel first, then arm and reboot:

  mkdir -p /boot/new
  cp Image  /boot/new/Image
  cp a3.dtb /boot/new/a3.dtb
  a3-try && reboot

If the new kernel does not come up, the boot after it returns to /boot/Image on its
own: GRUB clears the flag before handing over.
USAGE
			exit 0 ;;
		*) echo "usage: $0 [--clear|--status|--dry-run|--selftest]" >&2; exit 2 ;;
	esac
done

err() { echo "a3-try: $*" >&2; }

# ---------------------------------------------------------------------------
# The ESP is the board's "cache" partition. Try the partition label, then the A3ESP
# filesystem label (mkfs.vfat -n in Tools/mkesp.sh), then scan for the partition
# that actually carries boot/grub/grubenv.
# ---------------------------------------------------------------------------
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

# Bytes per cluster from the FAT boot sector (0x0b u16 bytes/sector, 0x0d u8
# sectors/cluster). FAT clusters are powers of two from 512 to 32768; anything else
# means this is not a FAT boot sector, so fall back to what mkfs.vfat picks for a
# 400 MB volume.
cluster_size() {
	bps=$(od -An -tu2 -j11 -N2 "$1" 2>/dev/null | tr -dc '0-9')
	spc=$(od -An -tu1 -j13 -N1 "$1" 2>/dev/null | tr -dc '0-9')
	if [ -n "$bps" ] && [ -n "$spc" ] && [ "$bps" -gt 0 ] && [ "$spc" -gt 0 ]; then
		case $((bps * spc)) in
			512|1024|2048|4096|8192|16384|32768) echo $((bps * spc)) ;;
			*) echo 4096 ;;
		esac
	else
		echo 4096
	fi
}

# ---------------------------------------------------------------------------
# patch_envblk FILE VALUE CLUSTER DRYRUN
#
# Everything that can be checked is checked before the single write, and nothing is
# repaired: a failed check means "reflash the ESP".
# ---------------------------------------------------------------------------
patch_envblk() {
	f=$1
	v=$2
	cs=$3
	dry=$4

	[ -f "$f" ] || { err "no $f"; return 1; }

	sig=$(head -c "$SIGLEN" "$f" 2>/dev/null)
	[ "$sig" = "$SIG" ] || {
		err "$f does not start with '$SIG'"
		err "it is not a GRUB environment block - reflash the ESP"
		return 1
	}

	sz=$(wc -c < "$f" 2>/dev/null || echo 0)
	if [ "$sz" -le 0 ] || [ $((sz % cs)) -ne 0 ]; then
		err "$f is $sz bytes, which is not a whole number of ${cs}-byte clusters"
		err "GRUB's save_env would refuse it (\"sparse file not allowed\") -"
		err "reflash the ESP built by Tools/mkesp.sh instead of patching this one"
		return 1
	fi

	off=$(grep -abo 'a3trial=' "$f" 2>/dev/null | head -1 | cut -d: -f1)
	[ -n "${off:-}" ] || {
		err "$f has no a3trial= entry"
		err "reflash the ESP built by Tools/mkesp.sh"
		return 1
	}

	pos=$((off + 8))
	cur=$(dd if="$f" bs=1 skip="$pos" count=1 2>/dev/null)
	after=$(dd if="$f" bs=1 skip=$((pos + 1)) count=1 2>/dev/null | od -An -tu1 | tr -dc '0-9')

	case "$cur" in
		0|1) ;;
		*) err "a3trial value is '$cur', expected 0 or 1 - reflash the ESP"; return 1 ;;
	esac
	if [ "$after" != "10" ]; then
		err "a3trial value at byte $pos is not followed by a newline (got '$after')"
		err "the envblk layout is not what this script expects - reflash the ESP"
		return 1
	fi

	if [ "$cur" = "$v" ]; then
		echo "a3-try: a3trial is already $v (byte $pos), nothing to write"
		return 0
	fi

	if [ "$dry" = 1 ]; then
		echo "a3-try: dry run - would write byte $pos = '$v' (currently '$cur')"
		return 0
	fi

	if ! printf '%s' "$v" | dd of="$f" bs=1 seek="$pos" conv=notrunc 2>/dev/null; then
		err "dd could not write byte $pos of $f"
		return 1
	fi

	now=$(dd if="$f" bs=1 skip="$pos" count=1 2>/dev/null)
	if [ "$now" != "$v" ]; then
		err "wrote '$v' to byte $pos but read back '$now'"
		return 1
	fi

	echo "a3-try: a3trial $cur -> $v (byte $pos, written in place)"
	return 0
}

# ---------------------------------------------------------------------------
# --selftest: exercise the same grep/dd/od code on a throwaway file, so the tools
# can be proven to work on this machine without touching the ESP.
# ---------------------------------------------------------------------------
if [ "$ACTION" = selftest ]; then
	tf=${TMPDIR:-/tmp}/a3-try-selftest.$$
	trap 'rm -f "$tf"' EXIT INT TERM
	{
		printf '%s\n' "$SIG"
		printf 'a3trial=0\n'
		printf 'other=keepme\n'
	} > "$tf"
	while [ "$(wc -c < "$tf")" -lt 4096 ]; do printf '#' >> "$tf"; done
	before=$(wc -c < "$tf")
	echo "a3-try: selftest file $tf, $before bytes"
	patch_envblk "$tf" 1 4096 0 || exit 1
	patch_envblk "$tf" 0 4096 0 || exit 1
	patch_envblk "$tf" 0 4096 0 || exit 1
	after=$(wc -c < "$tf")
	[ "$before" = "$after" ] || { err "size changed $before -> $after"; exit 1; }
	grep -aq '^other=keepme$' "$tf" || { err "unrelated variable was lost"; exit 1; }
	echo "a3-try: selftest OK - grep, dd and od work here, size and other variables intact"
	exit 0
fi

# ---------------------------------------------------------------------------
# A mount left behind by an interrupted run would make the scan inside esp_of skip
# the real ESP, because there a failed mount means "not this partition".
# ---------------------------------------------------------------------------
if grep -qs " $MNT " /proc/mounts; then
	umount "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null || true
fi

ESP=$(esp_of || true)
[ -n "$ESP" ] || { err "cannot find the ESP"; exit 1; }
CS=$(cluster_size "$ESP")

mkdir -p "$MNT"
if [ "$ACTION" = status ]; then
	mount -o ro "$ESP" "$MNT" 2>/dev/null || { err "cannot mount $ESP"; exit 1; }
	ENVF="$MNT/boot/grub/grubenv"
	if [ -f "$ENVF" ]; then
		echo "esp          $ESP"
		echo "grubenv      $(wc -c < "$ENVF") bytes, cluster $CS bytes"
		echo "signature    $(head -c "$SIGLEN" "$ENVF")"
		off=$(grep -abo 'a3trial=' "$ENVF" 2>/dev/null | head -1 | cut -d: -f1)
		if [ -n "${off:-}" ]; then
			echo "a3trial      $(dd if="$ENVF" bs=1 skip=$((off + 8)) count=1 2>/dev/null) (byte $((off + 8)))"
		else
			echo "a3trial      (no a3trial= entry)"
		fi
	else
		echo "a3-try: no grubenv on the ESP"
	fi
	# Both files matter: GRUB boots /boot/new/Image and prefers /boot/new/a3.dtb,
	# falling back to /boot/a3.dtb when the slot has no dtb of its own.
	if [ -f /boot/new/Image ]; then
		echo "trial kernel /boot/new/Image present"
	else
		echo "trial kernel /boot/new/Image MISSING - arming would boot /boot/Image"
	fi
	if [ -f /boot/new/a3.dtb ]; then
		echo "trial dtb    /boot/new/a3.dtb present"
	elif [ -f /boot/a3.dtb ]; then
		echo "trial dtb    /boot/new/a3.dtb missing, GRUB will use /boot/a3.dtb"
	else
		echo "trial dtb    neither /boot/new/a3.dtb nor /boot/a3.dtb - GRUB would"
		echo "             fall back to the ESP dtb, which is paired with 6.12"
	fi
	umount "$MNT"
	exit 0
fi

if [ "$DRY" = 1 ]; then
	mount -o ro "$ESP" "$MNT" 2>/dev/null || { err "cannot mount $ESP"; exit 1; }
else
	mount -o rw "$ESP" "$MNT" 2>/dev/null || { err "cannot mount $ESP read-write"; exit 1; }
fi
ENVF="$MNT/boot/grub/grubenv"

if [ "$ACTION" = arm ]; then VALUE=1; else VALUE=0; fi
patch_envblk "$ENVF" "$VALUE" "$CS" "$DRY"
rc=$?

if [ "$DRY" = 0 ]; then
	sync
fi
umount "$MNT"
[ "$rc" -eq 0 ] || exit 1

if [ "$DRY" = 1 ]; then
	exit 0
fi

if [ "$ACTION" = arm ]; then
	if [ ! -f /boot/new/Image ]; then
		err "WARNING: /boot/new/Image does not exist, so the flag will be cleared"
		err "         and /boot/Image booted anyway. Copy the kernel first:"
		err "         mkdir -p /boot/new && cp Image /boot/new/Image && cp a3.dtb /boot/new/a3.dtb"
	fi
	echo "a3-try: armed. The next boot runs /boot/new/Image once;"
	echo "        if it does not come up, the boot after that returns to /boot/Image."
else
	echo "a3-try: disarmed, the next boot uses /boot/Image"
fi
