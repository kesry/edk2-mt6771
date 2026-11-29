#!/bin/sh
# Re-attach the old fnOS data volume after a reinstall.
#
# After flashing a fresh rootfs the fnOS database is empty while the data on
# p45 (RAID -> LVM -> ext4) is still there: the logical volume is left
# deactivated and /vol1 does not exist, so the WebUI refuses to create a storage
# pool with "mount point already exists".
#
# This script:
#   1. activates the trim_* volume group
#   2. mounts its first logical volume on /vol1 (never formats anything)
#   3. installs+enables a3-vol1-mount.service so it happens before trim_main on
#      every boot
#
# Run it as root on the freshly installed system, before touching the WebUI.
set -eu

[ "$(id -u)" = "0" ] || { echo "run as root" >&2; exit 1; }
command -v vgs >/dev/null 2>&1 || { echo "lvm2 tools missing" >&2; exit 1; }

VG=$(vgs --noheadings -o vg_name 2>/dev/null | tr -d ' ' | grep -E '^trim_' | head -1 || true)
[ -n "$VG" ] || { echo "no trim_* volume group found; is the data disk attached?" >&2; exit 1; }

LV=$(lvs --noheadings -o lv_name "$VG" 2>/dev/null | tr -d ' ' | grep -E '^0$' | head -1 || true)
[ -n "$LV" ] || LV=$(lvs --noheadings -o lv_name "$VG" 2>/dev/null | tr -d ' ' | head -1 || true)
[ -n "$LV" ] || { echo "no logical volume in $VG" >&2; exit 1; }

DEV="/dev/$VG/$LV"
echo "== volume: $DEV"

echo "== activating $VG"
vgchange -ay "$VG"

mkdir -p /vol1
if mountpoint -q /vol1; then
  echo "== /vol1 already mounted:"
else
  echo "== mounting $DEV on /vol1"
  mount -t ext4 "$DEV" /vol1 || {
    echo "mount failed; check dmesg. Nothing was modified." >&2
    exit 1
  }
fi

# ---------------------------------------------------------------------------
# Home directories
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

echo "== installing a3-vol1-mount.service"
cat > /etc/systemd/system/a3-vol1-mount.service <<UNIT
[Unit]
Description=A3: activate $VG and mount /vol1 (fnOS data volume)
Documentation=https://github.com/kesry/edk2-mt6771
After=local-fs-pre.target
Before=trim_main.service local-fs.target
Wants=local-fs-pre.target

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/bin/sh -c 'vgchange -ay $VG; mkdir -p /vol1; mountpoint -q /vol1 || mount -t ext4 $DEV /vol1'
ExecStop=/bin/sh -c 'mountpoint -q /vol1 && umount /vol1 || true'

[Install]
WantedBy=multi-user.target
UNIT

systemctl daemon-reload
systemctl enable a3-vol1-mount.service >/dev/null
echo "== enabled"

echo
df -h /vol1 | sed 's/^/   /'
echo
echo "done. Verify the old data, then open the WebUI:"
echo "  ls /vol1"
echo
echo "If the WebUI still complains about the mount point, stop it first:"
echo "  systemctl stop trim_main && systemctl start trim_main"
