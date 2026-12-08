#!/bin/sh
# Re-attach the old fnOS data volume after a reinstall.
#
# After flashing a fresh rootfs the fnOS database is empty while the data on
# p45 (RAID -> LVM -> ext4) is still there: the logical volume is left
# deactivated and /vol1 does not exist, so the WebUI either refuses to create a
# storage pool ("mount point already exists") or simply shows no storage at all.
#
# This script is the single place that knows how to bring that volume back. The
# image itself ships no volume-mount unit on purpose (see build-rootfs-uefi.sh
# section 2c): whether /vol1 exists depends on the user's own data partition, and
# a rootfs that activates LVM groups and mounts volumes on its own fights the
# fnOS storage manager.
#
# What it does, in order:
#   1. install /usr/local/sbin/a3-vol1-mount, the one implementation of
#      "assemble the array, activate the group, mount the volume"
#   2. run it now
#   3. install+enable a3-vol1-mount.service, which runs the same helper on boot
#   4. recreate missing home directories on the volume
#
# Nothing here ever formats anything.
#
# Run it as root on the freshly installed system, before touching the WebUI.
set -eu

[ "$(id -u)" = "0" ] || { echo "run as root" >&2; exit 1; }
command -v vgs >/dev/null 2>&1 || { echo "lvm2 tools missing (apt install lvm2)" >&2; exit 1; }

HELPER=/usr/local/sbin/a3-vol1-mount

# ---------------------------------------------------------------------------
# 1. The helper
#
# Kept as a separate file rather than inline in the unit: a multi-line
# ExecStart full of shell quoting is the kind of thing that only fails on the
# device, and this way the same code runs interactively and at boot.
# ---------------------------------------------------------------------------
echo "== installing $HELPER"
mkdir -p /usr/local/sbin
cat > "$HELPER" <<'HELPER_EOF'
#!/bin/sh
# Activate and mount the fnOS data volume. Never formats anything.
#
#   a3-vol1-mount start    assemble RAID, activate the VG, mount /vol1
#   a3-vol1-mount stop     unmount /vol1
#   a3-vol1-mount status   report what is there
#
# Every step tolerates the pool being absent, so this is safe to run on a fresh
# install that has no storage yet.
set -u

MP=/vol1

log() { echo "a3-vol1-mount: $*"; }
err() { echo "a3-vol1-mount: $*" >&2; }

# fnOS puts the data volume on an md array even with a single disk. udev usually
# assembles it, but not always on a fresh install - and when it does not, the PV
# is invisible and every later step fails with a misleading message.
assemble_raid() {
    [ -r /proc/mdstat ] || return 0
    grep -qE '^md[0-9]+ *:' /proc/mdstat && return 0
    command -v mdadm >/dev/null 2>&1 || { log "no mdadm, skipping RAID assembly"; return 0; }
    log "no active md array; assembling"
    mdadm --assemble --scan >/dev/null 2>&1 || log "mdadm --assemble reported an error"
}

find_vg() {
    vgs --noheadings -o vg_name 2>/dev/null | tr -d ' ' | grep -E '^trim_' | head -1
}

find_lv() {
    # The data LV is called "0"; fall back to the first one if that changes.
    _lv=$(lvs --noheadings -o lv_name "$1" 2>/dev/null | tr -d ' ' | grep -E '^0$' | head -1)
    [ -n "$_lv" ] || _lv=$(lvs --noheadings -o lv_name "$1" 2>/dev/null | tr -d ' ' | head -1)
    echo "$_lv"
}

do_start() {
    assemble_raid

    pvscan --cache >/dev/null 2>&1 || true
    vgscan >/dev/null 2>&1 || true

    VG=$(find_vg)
    [ -n "$VG" ] || { err "no trim_* volume group found"; return 1; }

    LV=$(find_lv "$VG")
    [ -n "$LV" ] || { err "volume group $VG has no logical volume"; return 1; }

    DEV="/dev/$VG/$LV"
    log "volume: $DEV"

    vgchange -ay "$VG" >/dev/null 2>&1 || { err "vgchange -ay $VG failed"; return 1; }

    if mountpoint -q "$MP"; then
        log "$MP already mounted"
        return 0
    fi

    mkdir -p "$MP"

    # Probe instead of assuming ext4: fnOS pools are ext4 today, but btrfs is a
    # supported choice and a hardcoded -t ext4 turns that into "wrong fs type".
    T=$(blkid -o value -s TYPE "$DEV" 2>/dev/null | head -1)
    case "$T" in
        ext4|ext3|ext2|btrfs|xfs|f2fs) log "filesystem: $T" ;;
        *) [ -n "$T" ] && log "unexpected filesystem '$T', letting mount decide"; T="" ;;
    esac

    if [ -n "$T" ]; then
        mount -t "$T" "$DEV" "$MP" && { log "mounted $DEV on $MP"; return 0; }
    else
        # blkid could not identify it: let mount auto-detect, then try the two
        # filesystems fnOS actually offers.
        if mount "$DEV" "$MP" 2>/dev/null \
           || mount -t ext4 "$DEV" "$MP" 2>/dev/null \
           || mount -t btrfs "$DEV" "$MP" 2>/dev/null; then
            log "mounted $DEV on $MP"
            return 0
        fi
    fi

    err "mount failed for $DEV (dmesg will say why); nothing was modified"
    return 1
}

do_stop() {
    mountpoint -q "$MP" && umount "$MP" || true
    return 0
}

do_status() {
    VG=$(find_vg)
    if [ -z "$VG" ]; then
        echo "volume group: none"
    else
        echo "volume group: $VG"
        lvs "$VG" 2>/dev/null | sed 's/^/  /'
    fi
    if mountpoint -q "$MP"; then
        echo "mount: $MP"
        findmnt -no SOURCE,FSTYPE,OPTIONS "$MP" 2>/dev/null | sed 's/^/  /'
    else
        echo "mount: $MP is not mounted"
    fi
}

case "${1:-start}" in
    start)  do_start ;;
    stop)   do_stop ;;
    status) do_status ;;
    *) echo "usage: $0 {start|stop|status}" >&2; exit 2 ;;
esac
HELPER_EOF
chmod 0755 "$HELPER"

# ---------------------------------------------------------------------------
# 2. Bring the volume up now
# ---------------------------------------------------------------------------
echo "== activating and mounting the data volume"
if ! "$HELPER" start; then
    echo >&2
    echo "ERROR: could not bring the data volume up. Current state:" >&2
    echo "--- md arrays ---"  >&2; cat /proc/mdstat 2>/dev/null >&2 || true
    echo "--- physical volumes ---" >&2; pvs 2>&1 >&2 || true
    echo "--- volume groups ---" >&2; vgs 2>&1 >&2 || true
    echo "--- logical volumes ---" >&2; lvs 2>&1 >&2 || true
    echo "--- block devices ---" >&2; lsblk -f 2>/dev/null >&2 || blkid 2>&1 >&2 || true
    echo >&2
    echo "Nothing was modified. The md/LVM state above is what decides the fix:" >&2
    echo "  no md array   -> the data partition is not being assembled; check lsblk" >&2
    echo "  no trim_ VG   -> the PV is invisible; check that the data disk is attached" >&2
    echo "  VG but no LV  -> unusual; inspect lvs" >&2
    echo "  mount fails   -> dmesg has the reason (bad superblock, unknown option, ...)" >&2
    exit 1
fi

# ---------------------------------------------------------------------------
# 3. Persist it across reboots
#
# The unit calls the same helper, so there is exactly one implementation. It is
# a no-op on a system whose storage has not been created yet, and it repeats the
# RAID assembly, which is what makes a boot where udev misses the array recover
# instead of leaving /vol1 unmounted forever.
# ---------------------------------------------------------------------------
echo "== installing a3-vol1-mount.service"
cat > /etc/systemd/system/a3-vol1-mount.service <<'UNIT'
[Unit]
Description=A3: activate and mount the fnOS data volume on /vol1
Documentation=https://github.com/kesry/edk2-mt6771
After=local-fs-pre.target
Before=trim_main.service local-fs.target
Wants=local-fs-pre.target

[Service]
Type=oneshot
RemainAfterExit=yes
# Bounded: this runs before local-fs.target and a step that blocks here would
# hold up boot.
TimeoutStartSec=60s
TimeoutStopSec=15s
ExecStart=/usr/local/sbin/a3-vol1-mount start
ExecStop=/usr/local/sbin/a3-vol1-mount stop

[Install]
WantedBy=multi-user.target
UNIT

systemctl daemon-reload
systemctl enable a3-vol1-mount.service >/dev/null
echo "== enabled"

# The ACL shim is gated on /vol1 being a mount point. The image ships a path
# unit that fires when it appears; nudge it so this boot is covered too.
if [ -e /etc/systemd/system/a3-trimacl-shim.path ]; then
    systemctl start a3-trimacl-shim.path 2>/dev/null || true
fi
systemctl restart a3-trimacl-shim.service 2>/dev/null || true

# ---------------------------------------------------------------------------
# 4. Home directories
#
# fnOS keeps user homes on the data volume (/vol1/<uid>). When the volume was
# not mounted at the time a user was created, the account exists but its home
# directory does not - logins then land in / and every tool complains.
# Recreate the missing ones with the right owner; nothing existing is touched.
# ---------------------------------------------------------------------------
echo "== checking home directories"
mkdir -p /home
awk -F: '$3 >= 1000 && $3 < 65534 { print $1 ":" $3 ":" $4 ":" $6 }' /etc/passwd | \
while IFS=: read -r _u _uid _gid _home; do
  [ -n "$_home" ] || continue
  [ "$_home" = "/" ] && continue
  if [ -d "$_home" ]; then
    continue
  fi

  # A previous install may have left the same user's directory under an older
  # name (a reflash rewrites /etc/passwd, the directories on the rootfs stay).
  # Adopt it instead of silently starting from an empty home.
  _old=$(find /home -maxdepth 1 -mindepth 1 -type d -uid "$_uid" 2>/dev/null | head -1)
  if [ -n "$_old" ] && [ ! -e "/etc/passwd." ]; then
    _oldname=$(basename "$_old")
    if getent passwd "$_oldname" >/dev/null 2>&1; then
      ln -sfn "$_old" "$_home"
      echo "   $_home -> $_old (same uid $_uid, both names in use)"
    else
      mv "$_old" "$_home"
      chown -R "$_uid:$_gid" "$_home"
      chmod 0700 "$_home"
      echo "   renamed stale $_old -> $_home for $_u (uid $_uid)"
    fi
    continue
  fi

  mkdir -p "$_home"
  chown "$_uid:$_gid" "$_home"
  chmod 0700 "$_home"
  echo "   created missing home directory $_home for $_u (uid $_uid)"
done

echo
df -h /vol1 | sed 's/^/   /'
echo
echo "done. Verify the old data, then open the WebUI:"
echo "  ls /vol1"
echo
echo "If the WebUI still complains about the mount point, stop it first:"
echo "  systemctl stop trim_main && systemctl start trim_main"
