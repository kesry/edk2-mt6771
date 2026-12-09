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
#
# Three Alpine-specific traps, all found by reading the v3.20 APKINDEX rather
# than by guessing:
#   - there is no `rfkill` package; the command comes from util-linux
#   - busybox does not provide chpasswd; that is in `shadow`
#   - OpenRC init scripts live in separate *-openrc subpackages, and the main
#     packages do NOT depend on them. Without the four below the image boots
#     with sshd, chronyd, dhcpcd and wpa_supplicant installed but never started.
CORE_PKGS="openrc busybox kmod shadow e2fsprogs util-linux iproute2 openssh chrony
  wpa_supplicant iw usbutils ca-certificates alpine-baselayout alpine-conf
  openssh-server-common-openrc chrony-openrc dhcpcd-openrc wpa_supplicant-openrc
  dhcpcd"

EXTRA_PKGS="curl wget doas nano less strace lsof htop"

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

# One line each, so the argument list is unambiguous (see rfs_pkgs).
CORE=$(rfs_pkgs "$CORE_PKGS")
EXTRA=$(rfs_pkgs "$EXTRA_PKGS")

rfs_log "installing the core package set"
rfs_chroot "$ROOT" /sbin/apk add --no-progress $CORE

# One at a time: apk refuses the entire transaction when a single name is
# unknown, and an optional tool must not cost the image all the others.
rfs_log "installing the convenience package set"
for p in $EXTRA; do
    rfs_chroot "$ROOT" /sbin/apk add --no-progress "$p" \
        || rfs_warn "convenience package '$p' not installed; the image is still usable"
done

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

# rfs_chroot rather than a bare chroot: it guarantees qemu-aarch64-static is
# in place, which is also what makes /usr/sbin/chpasswd resolvable.
echo "root:$ROOT_PASSWORD" | rfs_chroot "$ROOT" /usr/sbin/chpasswd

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

# WiFi credentials are per-user, so ship a template instead of a config.
mkdir -p "$ROOT/etc/wpa_supplicant"
cat > "$ROOT/etc/wpa_supplicant/wpa_supplicant.conf" <<'EOF'
# A3 WiFi configuration. Fill in the network block, then:
#   rc-service wpa_supplicant restart && rc-service dhcpcd restart
ctrl_interface=/run/wpa_supplicant
update_config=1
country=CN

#network={
#    ssid="your-ssid"
#    psk="your-password"
#}
EOF

# doas without a config file refuses every request, which looks like a broken
# tool rather than an unconfigured one. Ship the template the user edits.
cat > "$ROOT/etc/doas.conf" <<'EOF'
# Allow the wheel group to run anything as root once you create a user:
#   adduser -D -G wheel yourname && passwd yourname
#permit persist :wheel
EOF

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
for svc in sshd chronyd dhcpcd wpa_supplicant a3-usb-gadget a3-wifi; do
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
