#!/bin/sh
# Build a flashable fnOS rootfs that boots through this UEFI firmware.
#
# Pipeline (mirrors fnnas/build-rootfs-fnnas.sh from the mainline repo, then
# extends it):
#
#   1. run the mainline script, which unpacks trimfs.tgz from the project's
#      GitHub release, injects the USB gadget (RNDIS + ACM), the LD hooks and
#      the fnOS runtime fixes, and emits out/fnnas-rootfs.img
#   2. build (or reuse) our kernel bundle: Image + a3.dtb + a3-otg.dtb +
#      lib/modules/<ver>
#   3. REPLACE /boot in the unpacked tree with our kernel, install the modules,
#      and drop the fnOS kernel so the UEFI/GRUB path is the only one left
#   4. repack ext4 + Android sparse (simg), which is what fastboot wants
#
# Env:
#   MAINLINE_DIR  existing mainline-linux-mt6771 checkout (else cloned)
#   WORK          scratch dir            (default $PWD/work-rootfs)
#   OUT           output dir             (default $PWD/out-rootfs)
#   IMG_SIZE_G    image size in GiB       (default 8)
#   KERNEL_BUNDLE prebuilt a3-kernel-boot.tar.gz (else built here)
set -eu

SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=${WORK:-$PWD/work-rootfs}
OUT=${OUT:-$PWD/out-rootfs}
# Packing is shared with the debian/alpine builders now: the image has to be
# sized from its content, defragmented and de-sparsified, because rEFInd's ext4
# driver cannot open a boot/Image that mke2fs -d left sparse. See rfs_pack().
. "${SELF_ROOT:-$(cd "$(dirname "$0")/.." && pwd)}/Tools/rootfs-lib.sh"
IMG_SIZE_G=${IMG_SIZE_G:-8}
IMG_MAX_MB=${IMG_MAX_MB:-}
MAINLINE_DIR=${MAINLINE_DIR:-$WORK/mainline}
mkdir -p "$WORK" "$OUT"

# ---------------------------------------------------------------------------
# 1. kernel bundle
# ---------------------------------------------------------------------------
KERNEL_BUNDLE=${KERNEL_BUNDLE:-$PWD/out-kernel/a3-kernel-boot.tar.gz}
if [ ! -f "$KERNEL_BUNDLE" ]; then
  echo "== building the kernel bundle =="
  OUT="$PWD/out-kernel" sh "$SELF_ROOT/Tools/build-kernel.sh"
fi
[ -f "$KERNEL_BUNDLE" ] || { echo "kernel bundle not found: $KERNEL_BUNDLE" >&2; exit 1; }

KB=$WORK/kernel-boot
rm -rf "$KB"; mkdir -p "$KB"
tar -C "$KB" -xzf "$KERNEL_BUNDLE"
KVER=$(ls "$KB/lib/modules" | head -1)
echo "== kernel bundle: release $KVER =="

# ---------------------------------------------------------------------------
# 2. mainline fnOS rootfs script
# ---------------------------------------------------------------------------
if [ ! -d "$MAINLINE_DIR" ]; then
  echo "== cloning mainline repo =="
  git clone --depth 1 https://github.com/kesry/mainline-linux-mt6771.git "$MAINLINE_DIR"
fi

echo "== running mainline fnnas/build-rootfs-fnnas.sh =="
TRIM_ACL_KO=""
if [ -f "$KB/fnnas/trim_acl_shim.ko" ]; then
  TRIM_ACL_KO="$KB/fnnas/trim_acl_shim.ko"
  echo "== injecting fnOS ACL shim: $TRIM_ACL_KO =="
fi

# The gadget stays on its default RNDIS + ACM (serial) configuration. The RNDIS-to-ECM
# switch (a3-usbnet.service) existed because this port had no WiFi driver and the USB
# link was the only network path - it is not wanted any more now that wlan0 works, and
# neither is the gateway it installed. A3_USBNET_AUTO_ECM stays at its default of 0.
TRIM_ACL_KO="$TRIM_ACL_KO" WORK="$WORK/fnnas" OUT="$OUT" \
  sh "$MAINLINE_DIR/fnnas/build-rootfs-fnnas.sh" "" "" "$IMG_SIZE_G"

ROOT="$WORK/fnnas/rootfs"
[ -d "$ROOT" ] || { echo "rootfs tree missing: $ROOT" >&2; exit 1; }

# ---------------------------------------------------------------------------
# ---------------------------------------------------------------------------
# 2a. no USB network switch
#
# a3-usbnet.service (and the a3-gadget-ecm helper behind it) is gone: it was the
# fallback network path from before the WiFi driver worked. The gadget keeps the
# default RNDIS + ACM configuration, so this only makes sure a leftover copy - from
# an older build or from the mainline installer - cannot come back and flip the
# gadget to CDC-ECM behind our back.
# ---------------------------------------------------------------------------
rm -f "$ROOT/etc/systemd/system/multi-user.target.wants/a3-usbnet.service"
rm -f "$ROOT/etc/systemd/system/a3-usbnet.service"
rm -f "$ROOT/usr/local/sbin/a3-gadget-ecm" "$ROOT/usr/local/sbin/a3-usbnet-window"
echo "== no USB network switch installed (RNDIS + ACM stays the default)"

# ---------------------------------------------------------------------------
# 2b. do not block the boot on a network that may not exist
#
# usb0 only has carrier when a PC is plugged into the gadget. With the default
# RequiredForOnline=yes, network-online.target never becomes ready without one,
# which leaves trim_open_gateway, trim_connect and everything ordered after
# them (sshd, the fnOS UI) waiting forever. The interface is configured anyway
# and the phone comes up normally; it just is not declared "online".
# ---------------------------------------------------------------------------
NETCONF="$ROOT/etc/systemd/network/10-usb0.network"
if [ -f "$NETCONF" ]; then
  if ! grep -q '^RequiredForOnline=' "$NETCONF"; then
    printf '\n[Link]\nRequiredForOnline=no\n\n[Network]\nConfigureWithoutCarrier=yes\n' >> "$NETCONF"
    echo "== usb0 no longer blocks network-online.target =="
  fi
fi

# apt-daily-upgrade holds a start job for a long time at first boot and delays
# multi-user.target; the phone does not need it.
rm -f "$ROOT/etc/systemd/system/timers.target.wants/apt-daily-upgrade.timer" 2>/dev/null || true

# ---------------------------------------------------------------------------
# 2c. trim_acl_shim: apply it when /vol1 appears, never restart-loop
#
# The shim patches the superblock of the volume it is told to serve. On a
# fresh install that path (/vol1) does not exist yet, the module fails with
# 'kern_path(/vol1) failed: -2' and insmod returns an error, so the unit
# restarted every 5 seconds - the journal showed the counter past 15 while the
# system was already struggling.
#
# The image deliberately ships NO volume-mount unit. Whether /vol1 exists
# depends on the user's own data partition, and a rootfs that activates LVM
# groups and mounts volumes on its own fights the fnOS storage manager (which
# then reports "mount point already exists" and refuses to adopt the pool).
# Bringing an existing pool back after a reinstall is Tools/a3-fix-vol1.sh's
# job, and it installs its own unit when it does so.
#
# What the image does ship is a path unit, so the shim is applied whenever
# /vol1 appears - at boot, after the WebUI creates a pool, or after the repair
# script mounts an existing one. That ordering is what makes the ACL layer work
# in all three cases instead of only the one the old boot-time unit covered.
# ---------------------------------------------------------------------------
SHIMUNIT="$ROOT/etc/systemd/system/a3-trimacl-shim.service"
if [ ! -f "$SHIMUNIT" ] && [ -f "$ROOT/opt/fnnas/trim_acl_shim.ko" ]; then
  cat > "$SHIMUNIT" <<'SHIMUNIT_EOF'
[Unit]
Description=A3 trim_acl_shim (fnOS mainline kernel TrimACL shim)
After=local-fs.target

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/sbin/insmod /opt/fnnas/trim_acl_shim.ko mounts=/vol1
ExecStop=/sbin/rmmod trim_acl_shim
Restart=no

[Install]
WantedBy=multi-user.target
SHIMUNIT_EOF
fi

if [ -f "$SHIMUNIT" ]; then
  sed -i 's/^Restart=.*/Restart=no/' "$SHIMUNIT"
  grep -q 'ConditionPathIsMountPoint' "$SHIMUNIT" || \
    sed -i '/^\[Unit\]/a ConditionPathIsMountPoint=/vol1' "$SHIMUNIT"

  cat > "$ROOT/etc/systemd/system/a3-trimacl-shim.path" <<'SHIMPATH'
[Unit]
Description=A3: apply trim_acl_shim as soon as /vol1 is mounted

[Path]
# Fires whenever the mount point appears, which covers every way the data
# volume can come up: at boot, created later from the WebUI, or mounted by
# Tools/a3-fix-vol1.sh after a reinstall.
PathIsMountPoint=/vol1

[Install]
WantedBy=multi-user.target
SHIMPATH
  ln -sf /etc/systemd/system/a3-trimacl-shim.path \
    "$ROOT/etc/systemd/system/multi-user.target.wants/a3-trimacl-shim.path"
  echo "== a3-trimacl-shim: applied when /vol1 appears, no restart loop =="
fi

# TrimACL -> POSIX ACL 桥与公共父目录权限同步（与 fnnas/kmod/install-trim-acl.sh 一致）：
# 模块只在写入 system.trim_acl 时转换新 ACL；存量 ACL 与 appcenter-downloads(0755)、
# @appshare(0711) 由开机同步脚本每次模块加载后补齐。
if [ -f "$SELF_ROOT/fnnas/kmod/sync-trimacl-posix.sh" ]; then
  install -m 0755 "$SELF_ROOT/fnnas/kmod/sync-trimacl-posix.sh" \
    "$ROOT/usr/local/sbin/a3-trimacl-posix-sync"
  mkdir -p "$ROOT/etc/systemd/system/a3-trimacl-shim.service.d"
  cat > "$ROOT/etc/systemd/system/a3-trimacl-shim.service.d/posix-acl-bridge.conf" <<'SHIMACL'
[Service]
ExecStartPost=-/usr/local/sbin/a3-trimacl-posix-sync
SHIMACL
  echo "== a3-trimacl-shim: TrimACL->POSIX ACL sync hook and parent-dir ACL rules installed =="
fi

# ---------------------------------------------------------------------------
# 2c2. libnperm / libtrimacl 私有伪 dirfd 兼容 hook（出厂预置）
#
# 飞牛 libnperm 用 faccessat(-21586, struct_ptr, ...) 做用户权限判定。
# 主线内核不识别该伪 dirfd，未注入 hook 的应用（如百度网盘）会得到 EBADF，
# 导致下载/上传目录权限检查一律报“没有写权限”；而按目标 uid 切换凭据的新版
# hook 让用户态权限判定与官方内核一致。出厂镜像直接编译安装到 /opt/fnnas，
# 并通过 /etc/ld.so.preload 对所有动态链接服务与应用进程生效。
# ---------------------------------------------------------------------------
HOOK_SRC="$SELF_ROOT/fnnas/hook/fnacl_faccessat_hook.c"
if [ -f "$HOOK_SRC" ]; then
  mkdir -p "$ROOT/opt/fnnas"
  aarch64-linux-gnu-gcc -shared -fPIC -O2 -Wall \
    -o "$ROOT/opt/fnnas/fnacl_faccessat_hook.so" \
    "$HOOK_SRC" -ldl -lpthread
  chmod 0755 "$ROOT/opt/fnnas/fnacl_faccessat_hook.so"
  chown 0:0 "$ROOT/opt/fnnas/fnacl_faccessat_hook.so"
  readelf -h "$ROOT/opt/fnnas/fnacl_faccessat_hook.so" | grep -q AArch64

  # 写入 /etc/ld.so.preload（保留已有条目，避免重复追加）
  touch "$ROOT/etc/ld.so.preload"
  if ! grep -qxF "/opt/fnnas/fnacl_faccessat_hook.so" "$ROOT/etc/ld.so.preload"; then
    printf '/opt/fnnas/fnacl_faccessat_hook.so\n' >> "$ROOT/etc/ld.so.preload"
  fi
  chmod 0644 "$ROOT/etc/ld.so.preload"
  chown 0:0 "$ROOT/etc/ld.so.preload"
  echo "== fnacl_faccessat_hook.so built into image and registered in /etc/ld.so.preload =="
  cat "$ROOT/etc/ld.so.preload"
fi

# ---------------------------------------------------------------------------
# 2d. make sure every login user actually has a home directory
#
# trimfs.tgz carries /etc/passwd entries such as kesry (uid 1000, home
# /home/kesry) but not the directory: fnOS creates it from its own first-boot
# flow, which a hand-assembled image never runs. The account then logs in with ~
# pointing at a path that does not exist.
# ---------------------------------------------------------------------------
echo "== ensuring home directories"
mkdir -p "$ROOT/home"
awk -F: '$3 >= 1000 && $3 < 65534 { print $1 ":" $3 ":" $4 ":" $6 }' "$ROOT/etc/passwd" 2>/dev/null | \
while IFS=: read -r _u _uid _gid _home; do
  [ -n "$_home" ] || continue
  [ "$_home" = "/" ] && continue
  mkdir -p "$ROOT$_home"
  chown "$_uid:$_gid" "$ROOT$_home"
  chmod 0700 "$ROOT$_home"
  echo "   $_home for $_u (uid $_uid)"
done

# ---------------------------------------------------------------------------
# 2e. patch mediasrv.service in place
#
# The fnOS script writes an override whose ExecStart= does not clear the vendor
# one, so systemd refuses the unit ("more than one ExecStart=") and mediasrv -
# the music/film streaming service - never starts. Patch the unit itself and
# drop the broken drop-in.
# ---------------------------------------------------------------------------
MSVC=$(find "$ROOT/usr/lib/systemd/system" "$ROOT/lib/systemd/system" \
            -maxdepth 1 -name 'mediasrv.service' 2>/dev/null | head -1 || true)
if [ -n "$MSVC" ]; then
  sh "$SELF_ROOT/Tools/patch-mediasrv.sh" "$MSVC"
  rm -rf "$ROOT/etc/systemd/system/mediasrv.service.d"
  echo "== mediasrv.service patched in place (no drop-in)"
else
  echo "   note: no mediasrv.service in this image"
fi

# ---------------------------------------------------------------------------
# 2f. fixed address for both USB gadget network interfaces
#
# 10-usb0.network matches by name, so the ECM gadget (which appears as usb1)
# never got an address. Match the device MACs instead.
# ---------------------------------------------------------------------------
mkdir -p "$ROOT/etc/systemd/network"
cat > "$ROOT/etc/systemd/network/20-a3-usb-net.network" <<'NET'
[Match]
MACAddress=02:00:a3:00:00:02 02:00:a3:00:01:02

[Network]
# Address only: the host side of the USB link gets 10.42.1.2 on its own interface,
# but it must not install a default route. While WiFi had no driver this gateway was
# the only way out; now it would compete with wlan0 and send traffic down a link that
# may not even be plugged in.
Address=10.42.1.2/24

[Link]
RequiredForOnline=no
ConfigureWithoutCarrier=yes
NET
echo "== 20-a3-usb-net.network: fixed IP for RNDIS and ECM"

# Keep NetworkManager away from the gadget interfaces so the networkd profile
# above is what actually applies.
mkdir -p "$ROOT/etc/NetworkManager/conf.d"
cat > "$ROOT/etc/NetworkManager/conf.d/99-a3-usb-unmanaged.conf" <<'NM'
[keyfile]
unmanaged-devices=mac:02:00:a3:00:00:02;mac:02:00:a3:00:01:02
NM

# ---------------------------------------------------------------------------
# 2g. persistent journal
#
# The device rebooted on its own after build 645 and neither pstore nor the
# previous boot survived: journald kept everything in /run, so the evidence of
# the last minutes before the reset was gone. With /var/log/journal present
# systemd-journald writes to disk and "journalctl -b -1 -k" answers what
# happened before the reset. The image is small; the journal is capped below.
# ---------------------------------------------------------------------------
mkdir -p "$ROOT/var/log/journal"
mkdir -p "$ROOT/etc/systemd/journald.conf.d"
cat > "$ROOT/etc/systemd/journald.conf.d/99-a3-persistent.conf" <<JCONF
[Journal]
Storage=persistent
SystemMaxUse=64M
RuntimeMaxUse=16M
RateLimitIntervalSec=0
RateLimitBurst=0
JCONF
echo "== persistent journal: /var/log/journal + Storage=persistent"

# ---------------------------------------------------------------------------
# 3. replace /boot and inject modules
# ---------------------------------------------------------------------------
echo "== replacing fnOS /boot with our kernel =="
# Keep whatever fnOS shipped as /boot/Image.prev. The GRUB menu no longer has an
# entry for it, but the file stays available for an entry in /a3-menu.cfg on the
# ESP, which is how a kernel that loads and then panics is recovered from (GRUB
# cannot detect that case - "linux" already returned success). Copy before the rm.
PREV_IMG=""
PREV_DTB=""
[ -f "$ROOT/boot/Image" ] && PREV_IMG=$(mktemp)
[ -f "$ROOT/boot/a3.dtb" ] && PREV_DTB=$(mktemp)
[ -n "$PREV_IMG" ] && cp "$ROOT/boot/Image" "$PREV_IMG"
[ -n "$PREV_DTB" ] && cp "$ROOT/boot/a3.dtb" "$PREV_DTB"

rm -rf "$ROOT/boot"
mkdir -p "$ROOT/boot"
if [ -n "$PREV_IMG" ]; then
  cp "$PREV_IMG" "$ROOT/boot/Image.prev"
  [ -n "$PREV_DTB" ] && cp "$PREV_DTB" "$ROOT/boot/a3.dtb.prev"
  rm -f "$PREV_IMG" "$PREV_DTB"
  echo "== kept the fnOS kernel as /boot/Image.prev"
fi
cp "$KB/boot/Image" "$ROOT/boot/Image"
cp "$KB/boot/a3.dtb" "$ROOT/boot/a3.dtb"
# rEFInd reads a discovered kernel's command line from the file next to it
# (config.c:1221). Without it the kernel is still found - the entry appears in the
# menu - but boots with "ro root=..." and no dtb=, which panics on this board.
# The debian and alpine builders get this from the bundle's install.sh; this
# script copies the files by hand, so it has to do it explicitly.
[ -f "$KB/boot/refind_linux.conf" ] && cp "$KB/boot/refind_linux.conf" "$ROOT/boot/refind_linux.conf"
[ -f "$KB/boot/a3-otg.dtb" ]  && cp "$KB/boot/a3-otg.dtb"  "$ROOT/boot/a3-otg.dtb"
[ -f "$KB/boot/a3-host.dtb" ] && cp "$KB/boot/a3-host.dtb" "$ROOT/boot/a3-host.dtb"
cp "$KB/boot/config-$KVER" "$ROOT/boot/" 2>/dev/null || true

# debug helper for reading physical addresses (VPU firmware probing)
# No boot marker is maintained anywhere. GRUB cannot write to the eMMC in this
# firmware (A3BlkWriteBlocks returns EFI_WRITE_PROTECTED), so there is no counter to
# keep and nothing for userspace to clear. See docs/boot-flow.md.

# ---------------------------------------------------------------------------
# 2f. load the cosmo CONSYS connectivity stack at boot
#
# With the 6.18 kernel the MT6631 stack is built as modules (CONFIG_MTK_WCN_*=m),
# so something has to load them once the root filesystem is up. This is what
# cosmo-linux618's cosmo-wifi.service does on the same SoC:
#
#   btif -> wmt_drv -> wmt_chrdev_wifi -> wlan_drv_gen3
#
# wmt_drv contains the in-kernel wcn_launcher (replaces Android's wmt_loader), so
# once it loads, the ROM patch search is answered from /lib/firmware; no
# /dev/stpwmt daemon is needed. Firmware is already installed by the kernel
# bundle above.
#
# NVRAM (WIFI/WIFI_CUSTOM) and the MAC address are device-unique on the nvdata
# partition; we do not bake them into the image. If the driver needs them it will
# report a missing file, which is a separate step from getting wlan0 to appear.
cat > "$ROOT/etc/systemd/system/a3-wifi.service" <<'WIFIUNIT'
[Unit]
Description=A3: load MT6631 CONSYS (BT/WLAN) connectivity stack, early
DefaultDependencies=no
After=systemd-modules-load.service
Before=sysinit.target shutdown.target
ConditionPathExists=/lib/firmware/WMT_SOC.cfg

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStartPre=/bin/sh -c 'for d in /lib/modules/*; do [ -d "$d/kernel" ] && /sbin/depmod -a "$(basename "$d")"; done'
# MTK keeps the per-device WiFi/BT calibration data (MAC, country code, tx power,
# EfuseMapping) in the nvdata partition; the WLAN driver opens
# /mnt/vendor/nvdata/APCFG/APRDEB/WIFI by path (os/linux/platform.c:55) and silently
# falls back to defaults when it is missing ("Nvram not available"). Mount the real
# partition read-only so each device keeps its own values instead of a baked-in file.
# a3wcn is the userspace half of the stock Android stack (wmt_loader + wmt_launcher).
# The connectivity drivers are built in, so /dev/wmtdetect exists at boot; /dev/stpwmt
# and /dev/wmtWifi only appear once COMBO_IOCTL_DO_MODULE_INIT runs, which is what
# a3wcn load does. Waiting for /dev/wmtWifi to appear on its own never works. The
# srh_patch answerer has to be running before the blocking power-on write, because the
# driver requests the patch list synchronously from inside it.
ExecStart=/usr/bin/timeout 180 /usr/sbin/a3wcn bringup -f /lib/firmware -t 150
ExecStop=-/usr/sbin/a3wcn off

[Install]
WantedBy=sysinit.target
WIFIUNIT
# Enable it here rather than relying on a preset. The symlink used to be created
# without checking the result, so a missing directory turned into a service that
# exists but never runs - which is exactly how the first 6.18 boot ended up with no
# CONSYS at all. Fail the build instead.
WANTS="$ROOT/etc/systemd/system/sysinit.target.wants"
mkdir -p "$WANTS"
ln -sf /etc/systemd/system/a3-wifi.service "$WANTS/a3-wifi.service"
[ -L "$WANTS/a3-wifi.service" ] || {
  echo "a3-wifi.service was not enabled in multi-user.target.wants" >&2
  exit 1
}
echo "== a3-wifi.service installed and enabled (cosmo CONSYS module order) =="

# WiFi firmware for the gen4m driver
if [ -d "$KB/firmware" ]; then
  mkdir -p "$ROOT/lib/firmware"
  # The distribution image carries /lib/firmware/regulatory.db as a symlink into
  # /etc/alternatives, which is not configured inside the image - so it dangles, and cp refuses to
  # write through it ("not writing through dangling symlink") and fails the whole job. Anything we
  # ship replaces the entry outright, so drop the existing link or file first.
  for f in "$KB"/firmware/*; do
    [ -e "$f" ] || continue
    b=$(basename "$f")
    if [ -L "$ROOT/lib/firmware/$b" ] || [ -f "$ROOT/lib/firmware/$b" ]; then
      rm -f "$ROOT/lib/firmware/$b"
    fi
  done
  cp -a "$KB/firmware/." "$ROOT/lib/firmware/"
  # The vendor partition names the WiFi firmware WIFI_RAM_CODE_6759, while the
  # Only the vendor names. The two soc1_0 copies existed for a gen4m experiment; the
  # gen3 driver asks for WIFI_RAM_CODE_6759 and nothing else.
  echo "   installed WiFi firmware: $(ls "$ROOT/lib/firmware" | tr '\n' ' ')"
fi

if [ -f "$KB/tools/a3_peek.ko" ]; then
  mkdir -p "$ROOT/lib/modules/$KVER/extra"
  cp "$KB/tools/a3_peek.ko" "$ROOT/lib/modules/$KVER/extra/a3_peek.ko"
  echo "   installed a3_peek.ko"
fi

# MSDC1 pad muxing: installed but never loaded by anything at boot.
if [ -f "$KB/pinctrl/a3-pinctrl-msdc1.ko" ]; then
  mkdir -p "$ROOT/lib/modules/$KVER/extra"
  cp "$KB/pinctrl/a3-pinctrl-msdc1.ko" "$ROOT/lib/modules/$KVER/extra/a3-pinctrl-msdc1.ko"
  echo "   installed a3-pinctrl-msdc1.ko (manual insmod only)"
fi
cp "$KB/boot/System.map-$KVER" "$ROOT/boot/" 2>/dev/null || true

echo "== injecting modules $KVER =="
mkdir -p "$ROOT/lib/modules"
rm -rf "$ROOT/lib/modules/$KVER"
cp -a "$KB/lib/modules/$KVER" "$ROOT/lib/modules/"

# fnOS ships its own kernel and initrds; with the UEFI/GRUB path they are dead
# weight and confusing, so keep only ours.
find "$ROOT/boot" -maxdepth 1 -type f \( -name 'vmlinuz-*' -o -name 'initrd.img-*' \) -print -delete || true

ls -l "$ROOT/boot"

# ---------------------------------------------------------------------------
# 3b. passwordless root on the USB serial console (ttyGS0)
# ---------------------------------------------------------------------------
# The ACM gadget provides ttyGS0, which is the only console available when the
# network side is not up yet. agetty is told to log root in directly, so the
# phone can always be reached over USB serial without a password.
DROPIN="$ROOT/etc/systemd/system/serial-getty@ttyGS0.service.d"
mkdir -p "$DROPIN"
cat > "$DROPIN/zz-autologin.conf" <<'AUTOLOGIN'
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --keep-baud 115200,57600,38400,9600 %I $TERM
AUTOLOGIN

mkdir -p "$ROOT/etc/systemd/system/getty.target.wants"
ln -sf /lib/systemd/system/serial-getty@.service \
  "$ROOT/etc/systemd/system/getty.target.wants/serial-getty@ttyGS0.service" 2>/dev/null || true

# The hardware UART gets the same treatment. GRUB already passes
# console=ttyS0,921600n8, so kernel messages appear there, but without a getty
# there was no shell to type into - the port was a one-way log sink.
DROPIN_S0="$ROOT/etc/systemd/system/serial-getty@ttyS0.service.d"
mkdir -p "$DROPIN_S0"
cat > "$DROPIN_S0/zz-autologin.conf" <<'AUTOLOGIN'
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --keep-baud 921600,115200,57600,38400,9600 %I $TERM
AUTOLOGIN
ln -sf /lib/systemd/system/serial-getty@.service \
  "$ROOT/etc/systemd/system/getty.target.wants/serial-getty@ttyS0.service" 2>/dev/null || true

# Same for the framebuffer console, so a keyboard on the OTG port is enough.
DROPIN_TTY1="$ROOT/etc/systemd/system/getty@tty1.service.d"
mkdir -p "$DROPIN_TTY1"
cat > "$DROPIN_TTY1/zz-autologin.conf" <<'AUTOLOGIN'
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --noclear %I $TERM
AUTOLOGIN

# ---------------------------------------------------------------------------
# 4. repack: ext4 + sparse
# ---------------------------------------------------------------------------
# ---------------------------------------------------------------------------
# 3c. ownership sanity check
#
# The image must keep the ownership recorded in trimfs.tgz: most paths root:root,
# but plenty belong to service users (postgres, unbound, exim, systemd-network,
# ...). Unpacking as root preserves that, and nothing here may flatten it - an
# earlier blanket 'chown -R 0:0' broke exactly those services:
#   postgresql: Data directory /var/lib/postgresql/15/main must not be owned by root
#   unbound:    cp: cannot create /var/lib/unbound/root.key.tmp: Permission denied
#   exim4:      Cannot open main log file: Permission denied
#
# So only VERIFY, and repair just the cases that matter if they are wrong.
# ---------------------------------------------------------------------------
if [ "$(id -u)" = "0" ]; then
  # setuid bits the login path depends on; harmless if already set
  for f in usr/bin/su usr/bin/passwd usr/bin/chsh usr/bin/chfn usr/bin/newgrp \
           usr/bin/gpasswd usr/bin/mount usr/bin/umount usr/bin/fusermount3; do
    [ -f "$ROOT/$f" ] && chmod u+s "$ROOT/$f"
  done
  # /etc/shadow is root:shadow 0640 on Debian/fnOS
  if [ -f "$ROOT/etc/shadow" ]; then
    chown 0:shadow "$ROOT/etc/shadow" 2>/dev/null || chown 0:0 "$ROOT/etc/shadow"
    chmod 0640 "$ROOT/etc/shadow"
  fi
  # report anything still owned by a non-root, non-system uid so a regression
  # shows up in the build log instead of in a broken boot
  BAD=$(find "$ROOT" -xdev ! -user root -printf "%u\n" 2>/dev/null | sort -u | head -10)
  [ -n "$BAD" ] && echo "NOTE: non-root owners present (expected for service users): $BAD"
else
  echo "WARNING: not running as root; the image will have wrong ownership" >&2
fi

#
# One code path for all three rootfs images (see rfs_pack in Tools/rootfs-lib.sh):
# size from content, mke2fs -d, rewrite boot/* densely, e4defrag, shrink to the
# minimum, verify, then convert to sparse. This script used to truncate a fixed
# `IMG_SIZE_G` GiB file, which shipped mostly empty space and skipped the
# defragmentation that rEFInd needs.
#
# keep_img=1: the raw image is needed for the Rufus-writable disk image, and the
# rule is that every flavour ships img + simg + img.gz.
# Label a3-fnos: it matches the GPT partition name in the card image, so the
# filesystem and the partition are identified by the same string.
rfs_pack "$ROOT" "$OUT" "a3-rootfs-uefi" "a3-fnos" "$IMG_MAX_MB" 1
echo "done"
