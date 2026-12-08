#!/usr/bin/env bash
# Build a flashable Alpine Linux rootfs (ext4 .img + Android sparse .simg) for
# the OPPO A3 (MT6771) that boots through this UEFI firmware.
#
# Alpine is the smallest of the three images and uses OpenRC instead of systemd.
# That difference is not cosmetic: the WiFi bring-up has to be registered as an
# OpenRC service, and the console is wired up through /etc/inittab rather than a
# systemd drop-in. Both are handled here and in the kernel bundle's install.sh
# (--init=openrc).
#
# Pipeline:
#   1. fetch alpine-minirootfs-<ver>-aarch64.tar.gz
#   2. apk add the package set through qemu-user-static
#   3. configure: fstab, hostname, root login, sshd, chrony, dhcpcd, console,
#      USB gadget, OpenRC runlevels
#   4. install the kernel bundle with --init=openrc
#   5. pack ext4 and convert to a sparse image
#
# Env:
#   ALPINE_VER    Alpine version        (default 3.20)
#   ALPINE_REL    point release         (default 3.20.10; bump it when a new
#                                       3.20.x is out, the URL below is versioned)
#   WORK          scratch dir           (default $PWD/work-rootfs-alpine)
#   OUT           output dir            (default $PWD/out-rootfs)
#   KERNEL_BUNDLE prebuilt a3-kernel-boot.tar.gz
#   IMG_MAX_MB    soft cap on image size (default 300)
#   ROOT_PASSWORD root password         (default a3)
set -euo pipefail

SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$SELF_ROOT/Tools/rootfs-lib.sh"

ALPINE_VER=${ALPINE_VER:-3.20}
ALPINE_REL=${ALPINE_REL:-3.20.10}
WORK=${WORK:-$PWD/work-rootfs-alpine}
OUT=${OUT:-$PWD/out-rootfs}
KERNEL_BUNDLE=${KERNEL_BUNDLE:-$PWD/out-kernel/a3-kernel-boot.tar.gz}
IMG_MAX_MB=${IMG_MAX_MB:-300}
ROOT_PASSWORD=${ROOT_PASSWORD:-a3}

# kmod rather than busybox modprobe: the bundle ships a full modules.dep and
# busybox's modprobe does not honour all of it.
CORE_PKGS="openrc busybox kmod e2fsprogs util-linux iproute2 openssh chrony
  wpa_supplicant iw rfkill usbutils ca-certificates alpine-baselayout alpine-conf"

EXTRA_PKGS="curl wget dhcpcd doas nano less strace lsof htop"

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
TARBALL=$WORK/alpine-minirootfs-$ALPINE_REL-aarch64.tar.gz
if [ ! -f "$TARBALL" ]; then
    URL="https://dl-cdn.alpinelinux.org/alpine/v$ALPINE_VER/releases/aarch64/alpine-minirootfs-$ALPINE_REL-aarch64.tar.gz"
    rfs_log "fetching $URL"
    curl -fL --retry 3 --retry-all-errors -o "$TARBALL.part" "$URL"
    mv "$TARBALL.part" "$TARBALL"
fi

rfs_log "extracting the Alpine minirootfs"
tar -C "$ROOT" -xpf "$TARBALL"
[ -x "$ROOT/sbin/apk" ] || rfs_die "the base rootfs has no apk - extraction failed"

# ---------------------------------------------------------------------------
# 2. packages
# ---------------------------------------------------------------------------
rfs_mount_pseudo "$ROOT"

# apk wants the repos it was built against; the minirootfs ships v3.20 already,
# but pin it so a cached tarball from another release cannot silently mix.
mkdir -p "$ROOT/etc/apk"
cat > "$ROOT/etc/apk/repositories" <<EOF
https://dl-cdn.alpinelinux.org/alpine/v$ALPINE_VER/main
https://dl-cdn.alpinelinux.org/alpine/v$ALPINE_VER/community
EOF

rfs_log "apk update"
rfs_chroot "$ROOT" /sbin/apk update --no-progress

rfs_log "installing the core package set"
# shellcheck disable=SC2086
rfs_chroot "$ROOT" /sbin/apk add --no-progress $CORE_PKGS

rfs_log "installing the convenience package set"
# shellcheck disable=SC2086
rfs_chroot "$ROOT" /sbin/apk add --no-progress $EXTRA_PKGS \
    || rfs_warn "some convenience packages failed to install; the image is still usable"

rfs_umount_pseudo "$ROOT"

# ---------------------------------------------------------------------------
# 3. configuration
# ---------------------------------------------------------------------------
rfs_log "configuring the base system"

echo "a3-alpine" > "$ROOT/etc/hostname"
cat > "$ROOT/etc/hosts" <<'EOF'
127.0.0.1   localhost
127.0.1.1   a3-alpine
::1         localhost ip6-localhost
EOF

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

echo "root:$ROOT_PASSWORD" | chroot "$ROOT" /usr/bin/qemu-aarch64-static /usr/sbin/chpasswd

mkdir -p "$ROOT/etc/ssh/sshd_config.d"
cat > "$ROOT/etc/ssh/sshd_config.d/10-a3.conf" <<'EOF'
PermitRootLogin yes
PasswordAuthentication yes
EOF

cat > "$ROOT/etc/dhcpcd.conf" <<'EOF'
interface usb0
static ip_address=10.42.1.2/24
nogateway
nohook wpa_supplicant
EOF

rfs_console_openrc "$ROOT"

install -D -m 0755 "$SELF_ROOT/Tools/a3-usb-gadget.sh" "$ROOT/usr/local/sbin/a3-usb-gadget"
rfs_gadget_openrc "$ROOT"

# ---------------------------------------------------------------------------
# 4. kernel
# ---------------------------------------------------------------------------
# --init=openrc is what puts a3-wifi into /etc/runlevels/default instead of
# dropping a systemd unit that Alpine would ignore.
rfs_install_kernel "$ROOT" "$KERNEL_BUNDLE" openrc

# ---------------------------------------------------------------------------
# 5. runlevels
# ---------------------------------------------------------------------------
# Written directly rather than by running rc-update under qemu: the runlevel
# directory is the whole of rc-update's state, and this keeps the step readable.
rfs_log "enabling services in the default runlevel"
for svc in sshd chronyd dhcpcd a3-usb-gadget a3-wifi; do
    [ -e "$ROOT/etc/init.d/$svc" ] || { rfs_warn "no init script for $svc; skipped"; continue; }
    mkdir -p "$ROOT/etc/runlevels/default"
    ln -sf "/etc/init.d/$svc" "$ROOT/etc/runlevels/default/$svc"
done

# ---------------------------------------------------------------------------
# 6. pack
# ---------------------------------------------------------------------------
rfs_verify "$ROOT"
rfs_pack "$ROOT" "$OUT" "a3-rootfs-alpine" "a3-alpine" "$IMG_MAX_MB" 1

rfs_log "done: $OUT/a3-rootfs-alpine.img and .simg"
