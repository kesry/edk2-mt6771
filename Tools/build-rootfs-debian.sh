#!/usr/bin/env bash
# Build a flashable Debian rootfs (ext4 .img + Android sparse .simg) for the
# OPPO A3 (MT6771) that boots through this UEFI firmware.
#
# The image is deliberately small: it exists to bring the phone up with a
# working shell, SSH, NTP, WiFi and the USB RNDIS/ACM gadget, not to be a
# desktop. Everything else is left for the user to install on the device.
#
# Pipeline:
#   1. take an arm64 Debian base rootfs (docker export of debian:<suite>,
#      falling back to debootstrap when there is no docker daemon)
#   2. install the package set through qemu-user-static - no binfmt_misc
#      registration needed, which is what makes this work on a stock runner
#   3. configure: fstab, hostname, root login, sshd, chrony, dhcpcd, console,
#      USB gadget
#   4. install the kernel bundle with --init=systemd
#   5. pack ext4 and convert to a sparse image
#
# Env:
#   SUITE        Debian suite            (default trixie)
#   WORK         scratch dir             (default $PWD/work-rootfs-debian)
#   OUT          output dir              (default $PWD/out-rootfs)
#   KERNEL_BUNDLE prebuilt a3-kernel-boot.tar.gz
#   IMG_MAX_MB   soft cap on image size  (default 800)
#   ROOT_PASSWORD root password          (default a3)
set -euo pipefail

SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$SELF_ROOT/Tools/rootfs-lib.sh"

SUITE=${SUITE:-trixie}
WORK=${WORK:-$PWD/work-rootfs-debian}
OUT=${OUT:-$PWD/out-rootfs}
KERNEL_BUNDLE=${KERNEL_BUNDLE:-$PWD/out-kernel/a3-kernel-boot.tar.gz}
IMG_MAX_MB=${IMG_MAX_MB:-800}
ROOT_PASSWORD=${ROOT_PASSWORD:-a3}

# Core packages: without any of these the image does not boot or cannot be
# reached, so a failure here must fail the build.
CORE_PKGS="systemd systemd-sysv udev kmod e2fsprogs util-linux iproute2 iputils-ping
  openssh-server dbus ca-certificates chrony wpasupplicant iw rfkill usbutils
  dhcpcd-base"

# Convenience packages. A mirror hiccup should not lose the whole image.
EXTRA_PKGS="curl wget sudo nano less strace lsof htop"

rfs_require_root
rfs_require_cmd tar gzip truncate mke2fs e2fsck qemu-aarch64-static

ROOT=$WORK/rootfs
rm -rf "$ROOT"
mkdir -p "$ROOT" "$OUT" "$WORK"

cleanup() { rfs_umount_pseudo "$ROOT" || true; }
trap cleanup EXIT

# ---------------------------------------------------------------------------
# 1. base rootfs
# ---------------------------------------------------------------------------
rfs_log "fetching the Debian $SUITE arm64 base rootfs"

if command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1; then
    rfs_log "using docker export of debian:$SUITE"
    # --platform only selects the image variant; the container is created and
    # exported, never run, so no emulation is involved at this step.
    docker pull --platform linux/arm64 "debian:$SUITE" >/dev/null
    cid=$(docker create --platform linux/arm64 "debian:$SUITE" true)
    docker export "$cid" | tar -C "$ROOT" -xpf -
    docker rm -f "$cid" >/dev/null
else
    rfs_warn "no usable docker daemon; falling back to debootstrap"
    rfs_require_cmd debootstrap
    debootstrap --arch=arm64 --variant=minbase --foreign "$SUITE" "$ROOT" \
        "http://deb.debian.org/debian" >/dev/null
    install -m 0755 /usr/bin/qemu-aarch64-static "$ROOT/usr/bin/qemu-aarch64-static"
    chroot "$ROOT" /usr/bin/qemu-aarch64-static /debootstrap/debootstrap --second-stage >/dev/null
fi

[ -x "$ROOT/usr/bin/apt-get" ] || rfs_die "the base rootfs has no apt-get - extraction failed"

# ---------------------------------------------------------------------------
# 2. packages
# ---------------------------------------------------------------------------
rfs_mount_pseudo "$ROOT"

# Keep maintainer scripts from trying to start daemons: there is no init
# running in the chroot, and a hung systemd unit turns into a hung CI job.
printf '#!/bin/sh\nexit 101\n' > "$ROOT/usr/sbin/policy-rc.d"
chmod 0755 "$ROOT/usr/sbin/policy-rc.d"

rfs_log "apt-get update"
rfs_chroot "$ROOT" /bin/sh -c 'export DEBIAN_FRONTEND=noninteractive; apt-get update -qq'

# One line each: a newline inside the sh -c string below would start a second
# command (see rfs_pkgs in rootfs-lib.sh).
CORE=$(rfs_pkgs "$CORE_PKGS")
EXTRA=$(rfs_pkgs "$EXTRA_PKGS")

rfs_log "installing the core package set"
rfs_chroot "$ROOT" /bin/sh -c \
    "export DEBIAN_FRONTEND=noninteractive; exec apt-get install -y --no-install-recommends $CORE"

# One at a time on purpose: these are optional, and a single unavailable name
# must not cost the image every other convenience tool. apt is already warm at
# this point, so the extra invocations are cheap.
rfs_log "installing the convenience package set"
for p in $EXTRA; do
    rfs_chroot "$ROOT" /bin/sh -c \
        "export DEBIAN_FRONTEND=noninteractive; exec apt-get install -y --no-install-recommends $p" \
        || rfs_warn "convenience package '$p' not installed; the image is still usable"
done

rm -f "$ROOT/usr/sbin/policy-rc.d"
rfs_umount_pseudo "$ROOT"

# ---------------------------------------------------------------------------
# 3. configuration
# ---------------------------------------------------------------------------
rfs_log "configuring the base system"

echo "a3-debian" > "$ROOT/etc/hostname"
cat > "$ROOT/etc/hosts" <<'EOF'
127.0.0.1   localhost
127.0.1.1   a3-debian
::1         localhost ip6-localhost
EOF

# configfs carries the USB gadget; the kernel does not mount it by itself.
# The root line is a placeholder: GRUB passes root=PARTUUID=... on the kernel
# command line, and the kernel has already mounted / by the time fstab is read.
# /dev/root resolves to that mount; it must NOT be replaced with a device path,
# which would tie the image to one partition layout.
cat > "$ROOT/etc/fstab" <<'EOF'
# <file system> <mount point>   <type>  <options>       <dump>  <pass>
/dev/root       /               ext4    defaults,noatime 0       1
proc            /proc           proc    defaults        0       0
sysfs           /sys            sysfs   defaults        0       0
devpts          /dev/pts        devpts  gid=5,mode=620  0       0
tmpfs           /tmp            tmpfs   defaults        0       0
tmpfs           /run            tmpfs   mode=755,noatime 0      0
configfs        /sys/kernel/config configfs defaults     0       0
EOF

# Root login. This image is a bring-up target reached over USB or WiFi, so a
# password is set and SSH root login allowed; change it on first use.
# rfs_chroot rather than a bare chroot: it guarantees qemu-aarch64-static is
# in place, which is also what makes /usr/sbin/chpasswd resolvable.
echo "root:$ROOT_PASSWORD" | rfs_chroot "$ROOT" /usr/sbin/chpasswd

mkdir -p "$ROOT/etc/ssh/sshd_config.d"
cat > "$ROOT/etc/ssh/sshd_config.d/10-a3.conf" <<'EOF'
PermitRootLogin yes
PasswordAuthentication yes
EOF

# dhcpcd brings up wlan0 once wpa_supplicant associates, and usb0 when the
# gadget has carrier. Static address for the gadget link matches the fnOS image
# so the host side keeps the same address across a reflash.
cat > "$ROOT/etc/dhcpcd.conf" <<'EOF'
# wlan0 is handled by wpa_supplicant + dhcpcd.
interface usb0
static ip_address=10.42.1.2/24
nogateway
nohook wpa_supplicant
EOF

rfs_console_systemd "$ROOT"

install -D -m 0755 "$SELF_ROOT/Tools/a3-usb-gadget.sh" "$ROOT/usr/local/sbin/a3-usb-gadget"
rfs_gadget_systemd "$ROOT"

# WiFi credentials are per-user, so ship a template instead of a config: the
# image comes up with the radio powered and wlan0 present, and connecting is a
# matter of filling this in and restarting wpa_supplicant.
mkdir -p "$ROOT/etc/wpa_supplicant"
if [ ! -f "$ROOT/etc/wpa_supplicant/wpa_supplicant.conf" ]; then
    cat > "$ROOT/etc/wpa_supplicant/wpa_supplicant.conf" <<'EOF'
# A3 WiFi configuration. Fill in the network block, then:
#   systemctl restart wpa_supplicant && systemctl restart dhcpcd
ctrl_interface=DIR=/run/wpa_supplicant GROUP=netdev
update_config=1
country=CN

#network={
#    ssid="your-ssid"
#    psk="your-password"
#}
EOF
fi

# Keep the image from trying to fsck itself into a prompt on every boot.
mkdir -p "$ROOT/etc/systemd/system"
ln -sf /dev/null "$ROOT/etc/systemd/system/systemd-fsck-root.service" 2>/dev/null || true

# ---------------------------------------------------------------------------
# 4. kernel
# ---------------------------------------------------------------------------
rfs_install_kernel "$ROOT" "$KERNEL_BUNDLE" systemd

# ---------------------------------------------------------------------------
# 4b. enable the units
#
# policy-rc.d above stopped dpkg from enabling anything, so this has to be
# explicit. a3-wifi and a3-usb-gadget are enabled by the kernel bundle's
# install.sh and by rfs_gadget_systemd, so they are not repeated here.
# ---------------------------------------------------------------------------
rfs_systemd_enable "$ROOT" ssh chrony dhcpcd wpa_supplicant getty@tty1

# ---------------------------------------------------------------------------
# 4c. passwordless root on every console
#
# The board is headless: the two ways in are the USB ACM gadget (ttyGS0) and the
# hardware UART at 921600 (ttyS0, which GRUB already puts on the kernel command
# line). Neither had a getty before - the UART produced kernel logs and then
# nothing to type into - and tty1 only prompted. fnOS already autologins on
# ttyGS0; do the same here so all three images behave alike.
#
# A password on a serial port buys little on a device whose whole purpose is to
# give you a shell over that cable, and it does not protect the network side,
# which is where sshd's own authentication applies.
# ---------------------------------------------------------------------------
_tty_autologin() {
    _tty=$1
    _baud=$2
    _d="$ROOT/etc/systemd/system/serial-getty@${_tty}.service.d"
    mkdir -p "$_d"
    cat > "$_d/zz-autologin.conf" <<AUTOLOGIN
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --keep-baud ${_baud} %I \$TERM
AUTOLOGIN
}
_tty_autologin ttyGS0 115200,57600,38400,9600
_tty_autologin ttyS0  921600,115200,57600,38400,9600

mkdir -p "$ROOT/etc/systemd/system/getty@tty1.service.d"
cat > "$ROOT/etc/systemd/system/getty@tty1.service.d/zz-autologin.conf" <<AUTOLOGIN
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --noclear %I \$TERM
AUTOLOGIN

rfs_systemd_enable "$ROOT" serial-getty@ttyGS0 serial-getty@ttyS0

# ---------------------------------------------------------------------------
# 5. pack
# ---------------------------------------------------------------------------
rfs_verify "$ROOT"
rfs_pack "$ROOT" "$OUT" "a3-rootfs-debian" "a3-debian" "$IMG_MAX_MB" 1

rfs_log "done: $OUT/a3-rootfs-debian.img and .simg"
