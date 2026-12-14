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
#   3. configure: fstab, hostname, root login, sshd, chrony, NetworkManager
#      (dhcpcd/wpa_supplicant stay installed but disabled), console, USB gadget,
#      OpenRC runlevels
#   4. install the kernel bundle with --init=openrc
#   5. pack ext4 and convert to a sparse image
#
# Env:
#   ALPINE_VER    Alpine branch         (default 3.25)
#   ALPINE_REL    point release         (default: ask the mirror). The minirootfs
#                                       URL carries the full point release, so
#                                       leaving this empty and reading
#                                       latest-releases.yaml means a 3.25.x bump
#                                       does not need a commit here.
#   WORK          scratch dir           (default $PWD/work-rootfs-alpine)
#   OUT           output dir            (default $PWD/out-rootfs)
#   KERNEL_BUNDLE prebuilt a3-kernel-boot.tar.gz
#   IMG_MAX_MB    soft cap on image size (default 300; 400 is the size the
#                 NetworkManager package set justifies - see the package
#                 comment above and the note on this line)
#   ROOT_PASSWORD root password         (default a3)
set -euo pipefail

SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$SELF_ROOT/Tools/rootfs-lib.sh"

ALPINE_VER=${ALPINE_VER:-3.25}
ALPINE_REL=${ALPINE_REL:-}
WORK=${WORK:-$PWD/work-rootfs-alpine}
OUT=${OUT:-$PWD/out-rootfs}
KERNEL_BUNDLE=${KERNEL_BUNDLE:-$PWD/out-kernel/a3-kernel-boot.tar.gz}
# Deliberately left at 300: rfs_pack() below treats the cap as soft (it warns and
# sizes the image to fit anyway), and the CI matrix in .github/workflows/build.yml
# passes IMG_MAX_MB explicitly, so changing the default here would not change the
# build. The NetworkManager step adds ~18 MiB of payload, which moves the
# content*1.2+64 formula from "comfortably under" to "within a few tens of MiB"
# of 300. 400 is the value that matches this package set; see docs/wifi.md
# section 11 for the arithmetic.
IMG_MAX_MB=${IMG_MAX_MB:-}
ROOT_PASSWORD=${ROOT_PASSWORD:-a3}

# kmod rather than busybox modprobe: the bundle ships a full modules.dep and
# busybox's modprobe does not honour all of it.
#
# Three Alpine-specific traps, all found by reading the v3.25 APKINDEX rather
# than by guessing:
#   - there is no `rfkill` package; the command comes from util-linux
#   - busybox does not provide chpasswd; that is in `shadow`
#   - OpenRC init scripts live in separate *-openrc subpackages, and the main
#     packages do NOT depend on them. Without the four below the image boots
#     with sshd, chronyd, dhcpcd and wpa_supplicant installed but never started.
#   - networkmanager-wifi is a separate package on Alpine and it is the whole
#     of the WiFi support: NetworkManager loads its device types as shared
#     objects (nm-device-factory.c: PLUGIN_PREFIX "libnm-device-plugin-",
#     g_module_open()), and without libnm-device-plugin-wifi.so it says
#         manager: (wlan0): 'wifi' plugin not available; creating generic device
#     and then never starts wpa_supplicant, never scans, and never creates
#     /run/wpa_supplicant - nmcli and nmtui simply list no networks. Debian ships
#     the plugin inside the network-manager package, which is why this only ever
#     showed up on alpine.
#   - eudev is not optional here. NetworkManager enumerates interfaces through
#     libudev, and without udevd running it sees no devices at all: wlan0 sits
#     there with state DOWN and qdisc noop, nmcli/nmtui list nothing, and the
#     driver looks broken while it is fine. A stock Alpine install gets udev
#     from alpine-base; this image is assembled from packages, so it has to ask
#     for it explicitly.
#   - the WiFi front end is three packages, not one:
#       networkmanager          the daemon (v3.25: community)
#       networkmanager-cli      `nmcli` - the daemon package does not ship it
#       networkmanager-tui      `nmtui` - likewise its own package (Alpine
#                               splits it; Debian's network-manager ships it).
#                               Pulls newt + slang + popt (~0.5 MiB installed).
#       networkmanager-openrc   /etc/init.d/networkmanager; also an install_if
#                               package, listed so the intent is explicit
#     and D-Bus is a hard requirement: NetworkManager connects to the system bus
#     at startup. `dbus` ships the daemon only, so dbus-openrc is required as
#     well, and dbus has to be in the default runlevel (see step 5).
#
# Size, measured on the v3.20 APKINDEX for aarch64 (main + community) - `apk add
# --simulate` needs a live mirror and a working qemu, the index answers the same
# question offline. The v3.25 packages are close but not identical; S = download,
# I = installed bytes:
#   networkmanager          S=1221207 I=2904064
#   networkmanager-common   S= 234871 I=1286144   (pulled in by the above)
#   libnm                   S= 468153 I=1392640   (pulled in by the above)
#   networkmanager-cli      S= 287365 I= 983040
#   networkmanager-openrc   S=   1984 I=  20480
#   dbus                    S= 124079 I= 790528
#   dbus-openrc             S=   2260 I=  24576
# Resolving the full dependency closure of the set below gives 15 new packages,
# +6.1 MiB download and +18.2 MiB installed (87 -> 102 packages, 55.9 -> 74.1
# MiB of package payload); the extra visitors are glib, nss, nspr, readline,
# libmount, libndp and friends. IMG_MAX_MB is discussed at the Env block.
# Resizing the card needs three things and Alpine splits all three:
#   parted          grows the partition (nothing else can do it online)
#   e2fsprogs-extra resize2fs, tune2fs, dumpe2fs, filefrag - the plain e2fsprogs
#                   package only ships e2fsck, mke2fs and mkfs.*, so resize2fs
#                   was missing even though e2fsprogs was installed
#   util-linux      resizepart, sfdisk, lsblk
CORE_PKGS="openrc busybox kmod shadow e2fsprogs e2fsprogs-extra parted util-linux iproute2 openssh chrony
  wpa_supplicant iw usbutils ca-certificates alpine-baselayout alpine-conf
  openssh-server-common-openrc chrony-openrc dhcpcd-openrc wpa_supplicant-openrc
  dhcpcd dbus dbus-openrc networkmanager networkmanager-cli networkmanager-tui
  networkmanager-openrc networkmanager-wifi eudev eudev-openrc"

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
if [ -z "$ALPINE_REL" ]; then
    # The filename carries the full point release (3.25.0, 3.25.1, ...), so read it
    # from the mirror instead of pinning a number that goes stale.
    _yaml=$(mktemp)
    curl -fsSL --retry 3 --retry-all-errors -o "$_yaml" \
        "https://dl-cdn.alpinelinux.org/alpine/v$ALPINE_VER/releases/aarch64/latest-releases.yaml" \
        || rfs_die "cannot read latest-releases.yaml for v$ALPINE_VER"
    ALPINE_REL=$(sed -n 's/.*alpine-minirootfs-\([0-9][0-9.]*\)-aarch64\.tar\.gz.*/\1/p' "$_yaml" | head -1)
    rm -f "$_yaml"
    [ -n "$ALPINE_REL" ] || rfs_die "no aarch64 minirootfs listed for v$ALPINE_VER"
    rfs_log "Alpine v$ALPINE_VER: current point release is $ALPINE_REL"
fi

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

# apk wants the repos it was built against; the minirootfs ships v3.25 already,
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

# apk keeps every .apk it fetched in /var/cache/apk, and that directory ships in
# the image: it is dead weight (12.6 MiB of download for the set above, 6.1 MiB
# of it NetworkManager) on a device with no mirror to serve it from.
rm -rf "$ROOT/var/cache/apk"
mkdir -p "$ROOT/var/cache/apk"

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

# dhcpcd and wpa_supplicant are installed but not enabled (see step 5):
# NetworkManager owns wlan0 now - it launches wpa_supplicant itself and does the
# DHCP - so leaving both enabled would put two DHCP clients on one interface.
# The file stays on disk as the manual fallback.
#
# `nohook wpa_supplicant` is gone: it existed to stop dhcpcd from starting the
# supplicant, which is NetworkManager's job now, and it no longer describes
# anything true in this image.
cat > "$ROOT/etc/dhcpcd.conf" <<'EOF'
# dhcpcd is NOT enabled at boot; NetworkManager manages the interfaces.
# Manual fallback: fill in your network below (or in wpa_supplicant.conf), then
#   rc-service wpa_supplicant start && rc-service dhcpcd start
# The RNDIS gadget interface is not always called usb0 - a3-usb-gadget finds it
# by MAC (02:00:a3:00:00:02) for that reason.
interface usb0
static ip_address=10.42.1.2/24
nogateway
EOF

rfs_console_openrc "$ROOT"
rfs_chrony_stepping "$ROOT"

install -D -m 0755 "$SELF_ROOT/Tools/a3-usb-gadget.sh" "$ROOT/usr/local/sbin/a3-usb-gadget"

# ---------------------------------------------------------------------------
# 3c. modem bring-up daemon
# ---------------------------------------------------------------------------
# Cross-compiled here rather than inside the chroot: the Alpine tree has no
# compiler, and the host toolchain is already a dependency of this script.
#
# The binary is called ccci_mdinit on purpose - the kernel only accepts
# CCCI_IOC_DO_START_MD from a process with that comm (ccci_fsm_ioctl.c:422).
#
# Static, so the image needs nothing beyond the kernel to run it. The daemon
# exits 0 when the kernel has no CCCI driver, which is the current state; the
# service is not in the default runlevel for that reason.
if [ -f "$SELF_ROOT/Tools/a3-ccci-mdinit/a3-ccci-mdinit.c" ]; then
    rfs_require_cmd aarch64-linux-gnu-gcc
    rfs_log "building ccci_mdinit (static aarch64)"
    aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror \
        -D_GNU_SOURCE \
        -o "$WORK/ccci_mdinit" \
        "$SELF_ROOT/Tools/a3-ccci-mdinit/a3-ccci-mdinit.c" \
        || rfs_die "ccci_mdinit did not compile"
    install -D -m 0755 "$WORK/ccci_mdinit" "$ROOT/usr/sbin/ccci_mdinit"
    install -D -m 0755 "$SELF_ROOT/Tools/a3-ccci-mdinit/ccci-mdinit.openrc" \
        "$ROOT/etc/init.d/ccci-mdinit"
    rfs_log "ccci_mdinit installed ($(stat -c %s "$ROOT/usr/sbin/ccci_mdinit") bytes)"
fi
rfs_gadget_openrc "$ROOT"

# NetworkManager policy (keyfile only, no scan MAC randomisation, usb0 left to
# the gadget) plus the ordering against a3-wifi: both live in rootfs-lib.sh so
# the Alpine and Debian images cannot drift apart on them.
rfs_nm_config "$ROOT" openrc
rfs_wifi_connect_install "$ROOT" "$SELF_ROOT/Tools/a3-wifi-connect.sh"

# WiFi credentials are per-user, so ship a template instead of a config.
# NetworkManager keeps its own profiles under /etc/NetworkManager/system-connections
# and never reads this file, which is what keeps the manual path usable.
mkdir -p "$ROOT/etc/wpa_supplicant"
cat > "$ROOT/etc/wpa_supplicant/wpa_supplicant.conf" <<'EOF'
# A3 WiFi configuration - the MANUAL fallback, not what boots the network.
#
# The normal way is NetworkManager:
#   a3-wifi-connect                       # list networks
#   a3-wifi-connect "<SSID>" "<password>"  # join, prints the address
#
# This file is only read by a wpa_supplicant you start by hand, and only after
# NetworkManager has let go of wlan0:
#   rc-service networkmanager stop
#   rc-service wpa_supplicant start && rc-service dhcpcd start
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
#
# dhcpcd and wpa_supplicant are deliberately NOT in this list any more.
# NetworkManager replaces both: it launches wpa_supplicant as its backend (the
# package is still installed for that) and runs DHCP itself. Leaving them
# enabled means two processes writing the same interface at boot.
#
# dbus comes before networkmanager in the list only for readability - the order
# of the loop does not matter, because the packaged init script already carries
# `depend() { need dbus; ... }` and that edge is what actually orders them.
# Enabling dbus is still required: `need` starts a dependency, but the runlevel
# entry is what makes the system bus part of the default runlevel.
rfs_log "enabling services in the default runlevel"
# udev and udev-trigger first: NetworkManager enumerates interfaces through
# libudev, and a device that appears before udevd is running is one NM never
# learns about. udev-settle waits for the coldplug to finish, which is what makes
# the ordering meaningful rather than nominal.
for svc in udev udev-trigger udev-settle sshd chronyd dbus networkmanager a3-usb-gadget a3-wifi; do
    [ -e "$ROOT/etc/init.d/$svc" ] || { rfs_warn "no init script for $svc; skipped"; continue; }
    mkdir -p "$ROOT/etc/runlevels/default"
    ln -sf "/etc/init.d/$svc" "$ROOT/etc/runlevels/default/$svc"
done

# Defence in depth: none of the *-openrc packages carry a post-install hook that
# would enable themselves (checked against the v3.25 packages), but an image
# built by an older tree, or by a hand-installed package, must not keep the old
# pair around to fight NetworkManager.
for svc in dhcpcd wpa_supplicant; do
    rm -f "$ROOT/etc/runlevels/default/$svc"
done

# ---------------------------------------------------------------------------
# 6. pack
# ---------------------------------------------------------------------------
# wpa_supplicant is what NetworkManager drives here (the vendor driver is a
# full-mac stack with no nl80211), so its absence breaks scanning rather than
# just the manual fallback.
rfs_verify "$ROOT" nmcli nmtui chronyc wpa_supplicant udevd udevadm parted resize2fs

# ccci_mdinit must be present and must be an aarch64 ELF: a cross-compile that
# silently produced an x86_64 binary would be found only on the phone.
if [ -x "$ROOT/usr/sbin/ccci_mdinit" ]; then
    _mach=$(od -An -tx1 -j18 -N2 "$ROOT/usr/sbin/ccci_mdinit" | tr -d ' \n')
    if [ "$_mach" = "b700" ]; then
        rfs_log "present: /usr/sbin/ccci_mdinit (aarch64 ELF)"
    else
        rfs_die "/usr/sbin/ccci_mdinit is not an aarch64 ELF (e_machine bytes: $_mach)"
    fi
else
    rfs_die "/usr/sbin/ccci_mdinit missing"
fi

# The wifi device plugin is what makes NetworkManager treat wlan0 as a WiFi
# device at all; a package split that drops it is invisible until someone opens
# nmtui and finds an empty list.
# Where the plugin lives under libdir differs between distributions and NM
# versions, so search instead of guessing - and print the answer either way: a
# silent "not found" here once cost a build cycle. find -print -quit keeps this
# out of a pipe, so there is no SIGPIPE and no set -e surprise.
_nmplug=""
for _d in usr/lib lib usr/lib64 lib64; do
    if [ -d "$ROOT/$_d" ]; then
        _hit=$(find "$ROOT/$_d" -name 'libnm-device-plugin-wifi.so' -print -quit 2>/dev/null || true)
        if [ -n "$_hit" ]; then
            _nmplug=$_hit
            break
        fi
    fi
done
if [ -n "$_nmplug" ]; then
    rfs_log "present: ${_nmplug#"$ROOT"}"
else
    rfs_die "NetworkManager has no wifi device plugin (install networkmanager-wifi)"
fi
rfs_pack "$ROOT" "$OUT" "a3-rootfs-alpine" "a3-alpine" "$IMG_MAX_MB" 1

rfs_log "done: $OUT/a3-rootfs-alpine.img and .simg"
