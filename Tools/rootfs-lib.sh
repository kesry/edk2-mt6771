#!/bin/sh
# Shared helpers for the A3 rootfs builders.
#
# Sourced by all three rootfs builders - Tools/build-rootfs-debian.sh,
# Tools/build-rootfs-alpine.sh and Tools/build-rootfs-uefi.sh - so they cannot
# drift apart on the parts that must stay identical: how the kernel bundle is
# installed, how the console is wired up, and how the ext4/sparse image is packed.
#
# The packing in particular is not optional: rfs_pack is what keeps boot/Image
# dense and contiguous, and rEFInd's ext4 driver cannot open the sparse file that
# mke2fs -d produces on its own. build-rootfs-uefi.sh used to truncate a fixed
# 8 GiB image and skip all of it.
#
# Every function takes explicit arguments and writes only under the paths it is
# given, so the callers stay readable.

# --- logging ---------------------------------------------------------------
rfs_log()  { printf '== %s\n' "$*"; }
rfs_warn() { printf 'WARNING: %s\n' "$*" >&2; }
rfs_die()  { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

# --- preconditions ---------------------------------------------------------
# mke2fs -d and the chroot-based package installs both need real root: without
# it the image ends up with every file owned by the build user, which breaks
# sshd (host keys), dbus and every setuid helper.
rfs_require_root() {
    [ "$(id -u)" = "0" ] || rfs_die "must run as root (try: sudo -E env PATH=\"\$PATH\" $0)"
}

rfs_require_cmd() {
    for c in "$@"; do
        command -v "$c" >/dev/null 2>&1 || rfs_die "missing command: $c"
    done
}

# Collapse a package list into a single line.
#
# The lists are written across several lines so they stay readable, but a raw
# newline interpolated into a `sh -c` string is a command separator: the first
# CI run of the Debian image ended with `/bin/sh: 2: openssh-server: not found`
# because apt got the first line and the shell tried to *run* the second.
#
#   PKGS=$(rfs_pkgs "$CORE_PKGS")
rfs_pkgs() { printf '%s\n' "$*" | tr '\n\t' '  ' | tr -s ' ' | sed 's/^ //; s/ $//'; }

# --- chroot through qemu ---------------------------------------------------
# The rootfs is aarch64 and the runner is x86_64. qemu-aarch64-static re-execs
# itself for every guest binary, so apt/apk and their maintainer scripts work
# without registering binfmt_misc (which needs a privileged container on some
# runners and is not always available).
#
#   rfs_chroot <root> /bin/sh -c 'apt-get update'
rfs_chroot() {
    root=$1
    shift
    [ -x /usr/bin/qemu-aarch64-static ] || rfs_die "qemu-aarch64-static missing (apt-get install qemu-user-static)"
    install -m 0755 /usr/bin/qemu-aarch64-static "$root/usr/bin/qemu-aarch64-static"
    chroot "$root" /usr/bin/qemu-aarch64-static "$@"
}

# Mount the pseudo filesystems a package manager expects, and take them down
# again on exit. dpkg maintainer scripts read /proc and /dev; apk mostly does
# not, but Alpine's post-install scripts do.
rfs_mount_pseudo() {
    root=$1
    mkdir -p "$root/proc" "$root/sys" "$root/dev" "$root/run"
    mountpoint -q "$root/proc" || mount -t proc  proc  "$root/proc"
    mountpoint -q "$root/sys"  || mount --bind /sys  "$root/sys"
    mountpoint -q "$root/dev"  || mount --bind /dev  "$root/dev"
    # Network access for apt/apk: the host resolver is the only one that works
    # before the image has its own.
    if [ -f /etc/resolv.conf ]; then
        cp -L /etc/resolv.conf "$root/etc/resolv.conf" 2>/dev/null || true
    fi
}

rfs_umount_pseudo() {
    root=$1
    for m in dev sys proc; do
        mountpoint -q "$root/$m" 2>/dev/null && umount "$root/$m" 2>/dev/null || true
    done
    return 0
}

# --- kernel bundle ---------------------------------------------------------
# Unpack a3-kernel-boot.tar.gz into a scratch dir and install it into the rootfs
# using the bundle's own install.sh, which is the single source of truth for
# where the kernel, DTB, modules and firmware go.
#
#   rfs_install_kernel <root> <bundle.tar.gz> <systemd|openrc>
rfs_install_kernel() {
    root=$1
    bundle=$2
    init=$3
    [ -f "$bundle" ] || rfs_die "kernel bundle not found: $bundle"

    kb=$(mktemp -d)
    tar -C "$kb" -xzf "$bundle"
    rfs_log "installing the kernel bundle into the rootfs (init: $init)"
    # install.sh is sh, and runs on the host - no qemu needed.
    ( cd "$kb" && sh ./install.sh --init="$init" "$root" )
    rm -rf "$kb"
}

# --- console ---------------------------------------------------------------
# ttyGS0 is the USB CDC-ACM gadget, which is the only console available on this
# device: the physical UART is not wired. tty1 gets the same treatment so a USB
# keyboard on the OTG port is enough to log in.
rfs_console_systemd() {
    root=$1
    mkdir -p "$root/etc/systemd/system/getty@tty1.service.d"
    cat > "$root/etc/systemd/system/getty@tty1.service.d/zz-autologin.conf" <<'EOF'
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --noclear %I $TERM
EOF
    mkdir -p "$root/etc/systemd/system/getty.target.wants"
    # serial-getty@ttyGS0 only exists once the ACM gadget has bound; the unit is
    # enabled anyway and systemd starts it when the tty appears.
    ln -sf /lib/systemd/system/serial-getty@.service \
        "$root/etc/systemd/system/getty.target.wants/serial-getty@ttyGS0.service"
    rfs_log "console: systemd getty on tty1 and ttyGS0"
}

rfs_console_openrc() {
    root=$1
    # Alpine ships a plain inittab. All three consoles get an autologin shell:
    #   tty1    the framebuffer console (needs a physically attached keyboard)
    #   ttyGS0  the USB ACM gadget serial port
    #   ttyS0   the hardware UART at 921600, which GRUB already passes as
    #           console=ttyS0,921600n8 - without a getty here the kernel log
    #           comes out but there is no shell to type into
    # This is a headless bring-up board; a password on the serial port helps
    # nobody when the whole point of the cable is to get a shell on a machine
    # that has no other console. 'getty -n -l /bin/sh' is the busybox/agetty
    # spelling of "--autologin root".
    ib="$root/etc/inittab"
    [ -f "$ib" ] || : > "$ib"
    # Replace, do not skip: Alpine's stock inittab already has
    #   tty1::respawn:/sbin/getty 38400 tty1
    # so a "grep -q '^tty1::' ||" guard would never fire and the console would keep
    # asking for a password. Drop every existing line for that console first, then
    # add ours - idempotent either way.
    _a3_tty() {
        _t=$1; _b=$2
        sed -i "/^${_t}::/d" "$ib" 2>/dev/null || true
        printf '%s::respawn:/sbin/getty -L -n -l /bin/sh %s %s vt100\n' "$_t" "$_t" "$_b" >> "$ib"
    }
    _a3_tty tty1   115200
    _a3_tty ttyGS0 115200
    _a3_tty ttyS0  921600
    rfs_log "console: openrc getty autologin on tty1, ttyGS0 and ttyS0 (921600)"
}

# --- systemd enablement ----------------------------------------------------
# Enable units without booting anything.
#
# The Debian image is assembled with policy-rc.d returning 101 so that dpkg
# maintainer scripts do not try to start daemons in the chroot - which also
# means they never enable them. Without this, sshd, chrony and dhcpcd are
# installed but dead on the first boot.
#
# Preference order:
#   1. the rootfs's own systemctl under qemu - exact version match with the
#      unit files it is reading, which is what makes this reliable
#   2. the host's `systemctl --root`, which manipulates the same symlinks
# Both only create symlinks, so neither needs a running init.
rfs_systemd_enable() {
    root=$1
    shift
    # systemctl wants /proc to be there even for `enable`; the callers run this
    # after the package step has unmounted the pseudo filesystems.
    rfs_mount_pseudo "$root"
    for u in "$@"; do
        if [ -x "$root/usr/bin/systemctl" ] || [ -x "$root/bin/systemctl" ]; then
            rfs_chroot "$root" /bin/systemctl enable "$u" >/dev/null 2>&1 \
                && { rfs_log "enabled $u"; continue; }
        fi
        if command -v systemctl >/dev/null 2>&1 \
           && systemctl --root="$root" enable "$u" >/dev/null 2>&1; then
            rfs_log "enabled $u (host systemctl --root)"
            continue
        fi
        rfs_warn "could not enable $u - enable it on first boot"
    done
    rfs_umount_pseudo "$root"
}

# --- systemd disablement ---------------------------------------------------
# The inverse of rfs_systemd_enable, needed because NetworkManager takes over
# the interfaces these images used to hand to dhcpcd and wpa_supplicant. Both
# packages stay installed - NetworkManager uses wpasupplicant as its backend -
# but their units must not start on boot.
#
# "The maintainer script did not start it" is not the same as "it is disabled":
# dpkg enables units through deb-systemd-helper, which policy-rc.d does not
# block (policy-rc.d only stops the *start*). So the enablement has to be undone
# explicitly.
#
#   rfs_systemd_disable <root> <unit>...
rfs_systemd_disable() {
    root=$1
    shift
    rfs_mount_pseudo "$root"
    for u in "$@"; do
        # Callers pass "dhcpcd", not "dhcpcd.service", and so the symlinks this
        # sweeps for are named <unit>.service: match both spellings or the sweep
        # silently matches nothing and the verification below lies.
        case "$u" in
            *.service) unit=$u; stem=${u%.service} ;;
            *)         unit=$u.service; stem=$u ;;
        esac

        # Ask the image's own systemctl first (exact version match with the unit
        # files), the host's second.
        if [ -x "$root/usr/bin/systemctl" ] || [ -x "$root/bin/systemctl" ]; then
            rfs_chroot "$root" /bin/systemctl disable "$stem" >/dev/null 2>&1 || true
        fi
        if command -v systemctl >/dev/null 2>&1; then
            systemctl --root="$root" disable "$stem" >/dev/null 2>&1 || true
        fi

        # Then verify instead of trusting the exit status: a systemctl in a
        # chroot with no bus reports success in some versions and does nothing.
        # Enablement is nothing but a symlink under
        # /etc/systemd/system/<target>.wants, so it can be removed directly.
        for d in "$root"/etc/systemd/system/*.wants "$root"/etc/systemd/system/*.requires; do
            [ -d "$d" ] || continue
            for l in "$d"/*; do
                [ -L "$l" ] || continue
                case "${l##*/}" in
                    "$stem"|"$unit") rm -f "$l" ;;
                esac
            done
        done

        left=0
        for d in "$root"/etc/systemd/system/*.wants "$root"/etc/systemd/system/*.requires; do
            [ -d "$d" ] || continue
            if [ -L "$d/$unit" ] || [ -L "$d/$stem" ]; then left=$((left + 1)); fi
        done
        if [ "$left" = "0" ]; then
            rfs_log "disabled $unit"
        else
            rfs_warn "could not disable $unit: $left enable symlink(s) still present"
        fi
    done
    rfs_umount_pseudo "$root"
}

# --- NetworkManager --------------------------------------------------------
# Both distribution images ship NetworkManager so that joining a network is
# `nmcli device wifi connect` instead of hand-editing wpa_supplicant.conf and
# restarting two services. The packages differ per distribution; the policy and
# the a3-wifi ordering must not, so they live here.
#
#   rfs_nm_config <root> <systemd|openrc>
rfs_nm_config() {
    root=$1
    init=$2

    # --- policy ------------------------------------------------------------
    mkdir -p "$root/etc/NetworkManager/conf.d"
    cat > "$root/etc/NetworkManager/conf.d/90-a3.conf" <<'NMCONF'
# A3 (MT6771 + MT6631 / CONSYS) NetworkManager policy.
# Written by Tools/rootfs-lib.sh:rfs_nm_config - edits are lost on rebuild.

[main]
# keyfile only. Neither image installs ifupdown, so the ifupdown plugin would
# have nothing to read while still being able to claim interfaces from a second
# source of truth (/etc/network/interfaces). Alpine's own package default is
# the same list minus ifupdown.
plugins=keyfile
# resolv.conf: neither image has resolvconf or systemd-resolved. Left on "auto",
# rc-manager would fall through to the symlink strategy and replace
# /etc/resolv.conf with a link into /run, which dangles after a reboot.
dns=default
rc-manager=file

[device]
# NetworkManager's default; stated so it is clear the interfaces below are the
# only exceptions.
managed=true
# MT6631 vendor driver (wlan_drv_gen3, not upstream mac80211): the firmware owns
# the MAC table and there is no reason to expect it accepts the probe-request
# source MAC being randomised per scan. With this left on, a scan that the driver
# rejects comes back empty - `nmcli device wifi list` shows nothing while wlan0
# is perfectly up, which is the least diagnosable failure mode here. Disabling it
# costs nothing when the driver would have coped.
wifi.scan-rand-mac-address=no
# The vendor stack is a full-mac driver on top of wpa_supplicant; iwd (the other
# backend NetworkManager knows) has no nl80211 support here.
wifi.backend=wpa_supplicant
# (the usb0/veth/docker exceptions live in [keyfile] below - unmanaged-devices
# is a keyfile-plugin option, not a [device] one: NetworkManager.conf(5) lists it
# under "keyfile section". Written under [device] it is silently ignored, which
# is exactly what happened: NM managed usb0, created "Wired connection 1" for it
# and started DHCP on the very link the device is reached over.)
NMCONF

    cat >> "$root/etc/NetworkManager/conf.d/90-a3.conf" <<'NMKEYFILE'

[keyfile]
# usb0/usb1 is the RNDIS gadget netdev, owned by Tools/a3-usb-gadget.sh: that
# script gives the link the fixed MAC 02:00:a3:00:00:02 and puts 10.42.1.2/24 on
# it itself. If NetworkManager takes it, its auto-created "Wired connection 1"
# runs DHCP on it and flushes that address - the link ssh comes in over.
#
# The MAC is matched as well as the name because the netdev is not always called
# usb0 (the gadget script finds it by MAC for the same reason). The veth/docker/
# virbr/tun/tap entries are for containers and VMs that do not exist yet; they
# match nothing today and cost nothing.
#
# Separator is ';', see "Device List Format" in NetworkManager.conf(5).
unmanaged-devices=interface-name:usb0;interface-name:usb1;interface-name:usb2;interface-name:usb3;mac:02:00:a3:00:00:02;interface-name:veth*;interface-name:docker*;interface-name:virbr*;interface-name:br-*;interface-name:tun*;interface-name:tap*
NMKEYFILE

    # --- ordering: NetworkManager must not start before a3-wifi -------------
    # wlan0 does not exist until a3wcn has powered CONSYS on and wlan_drv_gen3
    # has registered the netdev (docs/wifi.md section 6). NetworkManager would
    # still notice the interface when it appears - the kernel emits a udev add
    # event for it - but its first activation attempt then races the power-on.
    # The services are ordered instead, which costs nothing when the WiFi comes
    # up quickly.
    case "$init" in
    systemd)
        mkdir -p "$root/etc/systemd/system/NetworkManager.service.d"
        cat > "$root/etc/systemd/system/NetworkManager.service.d/10-a3-wifi.conf" <<'NMDROPIN'
# Start after the WiFi power-on: wlan0 is registered by a3-wifi, not by the
# kernel at boot (docs/wifi.md section 6). Wants= rather than Requires=: a
# failed power-on (missing NVRAM, no firmware) must still leave usb0 and a
# functional NetworkManager, not a box with no network at all.
[Unit]
Wants=a3-wifi.service
After=a3-wifi.service
NMDROPIN
        rfs_log "NetworkManager: After/Wants a3-wifi.service (systemd drop-in)"
        ;;
    openrc)
        # Editing /etc/init.d/networkmanager would be overwritten by the next
        # `apk upgrade`. openrc-run(8) documents the supported alternative: the
        # /etc/conf.d/${RC_SVCNAME} file may add dependency edges with an rc_
        # prefix, so rc_after/rc_want work exactly like an `after`/`want` line
        # in depend(). rc_after is ordering only - a failed a3-wifi does not
        # stop NetworkManager, it only delays it by however long the power-on
        # attempt takes.
        mkdir -p "$root/etc/conf.d"
        cat > "$root/etc/conf.d/networkmanager" <<'NMCONFD'
# Keep this file in step with Tools/rootfs-lib.sh:rfs_nm_config.
# The packaged /etc/init.d/networkmanager only has depend() { need dbus;
# provide net; } and knows nothing about the vendor WiFi stack, so the ordering
# against a3-wifi is added here (openrc-run(8): configuration files under
# /etc/conf.d may add dependency edges through rc_-prefixed variables).
rc_after="a3-wifi"
rc_want="a3-wifi"
NMCONFD
        rfs_log "NetworkManager: after/want a3-wifi (OpenRC /etc/conf.d)"
        ;;
    *)
        rfs_die "rfs_nm_config: unknown init system '$init'"
        ;;
    esac
}

# Install the user-facing front end. Takes the source path explicitly instead of
# guessing from $0: this library is sourced by scripts that live next to it, but
# guessing which script that was is exactly the kind of cleverness that breaks
# when a caller moves.
#
#   rfs_wifi_connect_install <root> <path-to-a3-wifi-connect.sh>
rfs_wifi_connect_install() {
    root=$1
    src=$2
    [ -f "$src" ] || rfs_die "a3-wifi-connect.sh not found: $src"
    install -D -m 0755 "$src" "$root/usr/local/sbin/a3-wifi-connect"
    rfs_log "installed /usr/local/sbin/a3-wifi-connect"
}

# --- clock -----------------------------------------------------------------
# This phone has no battery-backed RTC, so every boot starts at 1970 and only NTP
# can correct it. Until the clock is right every HTTPS request fails with
#
#   error:0A000086:SSL routines:tls_post_process_server_certificate:
#   certificate verify failed
#
# chrony will not step a clock that far off unless the config allows it, so this
# makes sure the line is there.
#
# CORRECTION: an earlier version of this comment claimed Alpine does not ship it.
# It does - chrony-common 4.9-r0 (Alpine 3.25) has "makestep 1.0 3" at line 40 of
# /etc/chrony/chrony.conf - so on the current Alpine image this function only ever
# logs "already configured". It is kept because the requirement should be stated
# rather than assumed, and because a tree that ships a config without the line
# would otherwise regress silently.
#
# That also means a clock stuck at 1970 is NOT explained by a missing makestep:
# check that chronyd can reach a source first ("chronyc sources"), which in turn
# needs working DNS. Both the apk and the chrony failure on such a boot are the
# same DNS problem, not two.
rfs_chrony_stepping() {
    root=$1
    conf="$root/etc/chrony/chrony.conf"
    [ -f "$conf" ] || return 0
    if grep -qE '^[[:space:]]*makestep' "$conf"; then
        rfs_log "chrony: makestep already configured"
        return 0
    fi
    printf '\n# Step the clock while it is still wrong: the RTC reads 1970 on this phone\n# and TLS fails until the clock is right. Added by the A3 image build.\nmakestep 1.0 3\n' >> "$conf"
    rfs_log "chrony: makestep 1.0 3 added (steps the clock once the network is up)"
}

# --- packing ---------------------------------------------------------------
# Build an ext4 image sized from the actual content, convert to an Android
# sparse image, and (optionally) keep the raw .img alongside.
#
#   rfs_pack <root> <outdir> <basename> <volume-label> <cap-MiB> <keep-img:0|1>
#
# The cap is soft: if the tree genuinely needs more, the image is sized to fit
# and a loud warning is printed, because a too-small image fails at mke2fs and
# a silently truncated rootfs is worse than a big one.
rfs_pack() {
    root=$1; out=$2; name=$3; label=$4; cap_mb=$5; keep_img=$6
    mkdir -p "$out"

    # qemu-aarch64-static is an x86_64 binary that rfs_chroot drops into the
    # tree so the package managers can run. It must not ship: it is dead weight
    # in an aarch64 image and it would confuse anyone inspecting /usr/bin.
    rm -f "$root/usr/bin/qemu-aarch64-static"

    #
    # Size the image from what is actually in the tree, every build: the three
    # flavours differ by a factor of ten (alpine ~200 MiB, debian ~900 MiB) and a
    # hardcoded number is either waste or a truncated rootfs. 20% headroom covers
    # ext4 metadata and first-boot growth, +64 MiB is the floor for a fresh
    # package manager run, and the result is rounded up to a 4 MiB boundary so the
    # number is stable in logs and reproducible.
    #
    # cap_mb is a warning threshold, not a limit: an image that does not fit would
    # fail at mke2fs or drop files, which is worse than a big image. An empty cap
    # (no threshold, what CI passes for fnnas) must not turn into a shell error -
    # `[ 200 -gt "" ]` aborts with "integer expression expected".
    #
    used_kb=$(du -sk "$root" | cut -f1)
    used_mb=$(( used_kb / 1024 ))
    size_mb=$(( used_kb * 120 / 100 / 1024 + 64 ))
    size_mb=$(( (size_mb + 3) / 4 * 4 ))
    case "${cap_mb:-}" in
        ''|*[!0-9]*|0)
            : ;;                                   # no threshold
        *)
            if [ "$size_mb" -gt "$cap_mb" ]; then
                rfs_warn "content is ${used_mb} MiB, image is ${size_mb} MiB (expected up to ${cap_mb} MiB) - sized to fit, not truncated"
            fi
            ;;
    esac

    img="$out/$name.img"
    simg="$out/$name.simg"

    rm -f "$img" "$simg"

    rfs_log "packing ${size_mb} MiB ext4 (content ${used_mb} MiB, label $label)"
    truncate -s "${size_mb}M" "$img"
    mke2fs -q -t ext4 -F -d "$root" -L "$label" "$img"
    e2fsck -fy "$img" >/dev/null 2>&1 || true

    #
    # Defragment while the image is still here.
    #
    # mke2fs -d writes the tree file by file, so a 45 MB kernel ends up in dozens
    # of extents (measured: 45+ on alpine against 6 on an eMMC install of the
    # same file). rEFInd's ext4 driver cannot open such a file - Open() fails and
    # launch_efi.c turns that into "Not found while loading Image" - which is a
    # nasty way to fail, because the directory listing still works and every layer
    # above reports success until the kernel is selected.
    #
    # Defragmenting needs a loop mount, i.e. root; CI runs these scripts as root
    # and a plain local run simply skips the step. e2fsck afterwards clears the
    # "needs recovery" flag a dirty unmount would leave behind.
    #
    if [ "$(id -u)" = "0" ] && [ "$(uname -s)" = "Linux" ]; then
        _mnt=$(mktemp -d)
        if mount -o loop "$img" "$_mnt" 2>/dev/null; then
            #
            # mke2fs -d punches holes for runs of zero blocks (e2fsprogs 1.47),
            # whether or not the source file was sparse. A 45 MB kernel contains
            # a few such runs, so it lands in the image as several extents with
            # gaps in between - and the content is still correct (verified by
            # dumping the file back out of the image and comparing md5), but a
            # filesystem driver that does not implement sparse files trips over
            # it. Rewriting the file with --sparse=never writes the zeros as real
            # blocks again, which also removes the gaps.
            #
            for _f in "$_mnt/boot/Image" "$_mnt/boot/a3.dtb" "$_mnt/boot/a3-padt00.dtb"; do
                [ -f "$_f" ] || continue
                _alloc=$(stat -c %b "$_f")
                _size=$(stat -c %s "$_f")
                if [ $((_alloc * 512)) -lt "$_size" ]; then
                    if cp --sparse=never -f "$_f" "$_f.dense" 2>/dev/null; then
                        mv -f "$_f.dense" "$_f" && \
                            rfs_log "wrote $(basename "$_f") densely (mke2fs -d had punched holes)"
                    else
                        rm -f "$_f.dense"
                        rfs_warn "could not de-sparsify $(basename "$_f")"
                    fi
                fi
            done

            if ! e4defrag "$_mnt" >/dev/null 2>&1; then
                rfs_warn "e4defrag reported failures inside the image; large files may stay fragmented"
            fi
            sync
            umount "$_mnt" || rfs_warn "could not unmount $_mnt"
        else
            rfs_warn "loop mount failed; image left undefragmented"
        fi
        rmdir "$_mnt" 2>/dev/null || true
        e2fsck -fy "$img" >/dev/null 2>&1 || true

        #
        # Shrink to what the content actually needs. The image is built with
        # generous headroom precisely so that e4defrag has a contiguous run to
        # move the big files into; once that is done the slack is dead weight in
        # every download. resize2fs -M keeps the minimum, so alpine (138 MiB of
        # content) ships around 140-150 MiB instead of the build-time 230 MiB.
        #
        # A device that dd's this image into a bigger partition grows it back with
        # its own resize2fs; that is the normal step either way.
        #
        if resize2fs -M "$img" >/dev/null 2>&1; then
            rfs_log "shrunk the image to its minimum size"
        else
            rfs_warn "resize2fs -M failed; keeping the build-time size"
        fi
        e2fsck -fy "$img" >/dev/null 2>&1 || true

        #
        # Shrinking relocates blocks towards the front, and that can cut a
        # contiguous 45 MB kernel into a dozen pieces again - measured on the
        # debian image: dense and contiguous before resize2fs -M, 11 extents
        # after, because a 384 MiB tree in a 370 MiB filesystem leaves no room to
        # move anything. When that happens, give the filesystem enough room for
        # one more defragmentation pass and redo just the kernel. The image ends
        # up 64 MiB larger than the theoretical minimum, which is the price of a
        # kernel rEFInd can open.
        #
        _img_extents() {
            _em=$(mktemp -d)
            if mount -o loop,ro "$1" "$_em" 2>/dev/null; then
                filefrag "$_em/boot/Image" 2>/dev/null |
                    sed -n 's/^.*: \([0-9][0-9]*\) extents\{0,1\} found.*$/\1/p' | head -1
                umount "$_em" || true
            fi
            rmdir "$_em" 2>/dev/null || true
        }
        _exts=$(_img_extents "$img")
        if [ -n "$_exts" ] && [ "$_exts" -gt 8 ]; then
            _mb=$(( $(stat -c %s "$img") / 1024 / 1024 + 64 ))
            rfs_log "shrink left /boot/Image in $_exts extents; growing to ${_mb} MiB and defragmenting it"
            if resize2fs "$img" "${_mb}M" >/dev/null 2>&1; then
                _em=$(mktemp -d)
                if mount -o loop "$img" "$_em" 2>/dev/null; then
                    e4defrag "$_em/boot/Image" >/dev/null 2>&1 ||
                        rfs_warn "e4defrag of /boot/Image failed"
                    sync
                    umount "$_em" || rfs_warn "could not unmount $_em"
                else
                    rfs_warn "could not mount the image to defragment /boot/Image"
                fi
                rmdir "$_em" 2>/dev/null || true
            else
                rfs_warn "resize2fs to ${_mb}M failed; leaving the image as it is"
            fi
            e2fsck -fy "$img" >/dev/null 2>&1 || true
        fi
    fi

    #
    # Verify before converting and before anything is published: a broken image
    # that only fails on a phone costs a flash cycle and an evening.
    #
    _tools=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
    if [ -f "$_tools/check-rootfs-img.sh" ]; then
        sh "$_tools/check-rootfs-img.sh" "$img" || rfs_die "the packed image failed verification - not publishing it"
    else
        rfs_warn "check-rootfs-img.sh not found in $_tools; packing unverified"
    fi

    if command -v img2simg >/dev/null 2>&1; then
        rfs_log "converting to Android sparse (simg)"
        img2simg "$img" "$simg"
        ls -lh "$simg"
        [ "$keep_img" = "1" ] || rm -f "$img"
    else
        rfs_warn "img2simg missing; only the raw image was produced"
        ls -lh "$img"
    fi

    [ "$keep_img" = "1" ] && ls -lh "$img" || true
}

# --- usb gadget service ----------------------------------------------------
# The RNDIS + ACM gadget is what gives the device a network link and a serial
# console over the OTG port. Both new images get it as a service that runs
# Tools/a3-usb-gadget.sh, which is shipped into the image by the caller.
rfs_gadget_systemd() {
    root=$1
    cat > "$root/etc/systemd/system/a3-usb-gadget.service" <<'EOF'
[Unit]
Description=A3: USB gadget (RNDIS network + ACM serial console)
After=local-fs.target
ConditionPathExists=/usr/local/sbin/a3-usb-gadget

[Service]
Type=oneshot
RemainAfterExit=yes
# Every step is bounded: a blocking write to the UDC can otherwise hold this
# unit - and with it boot - forever.
TimeoutStartSec=30s
ExecStart=/usr/local/sbin/a3-usb-gadget start
ExecStop=/usr/local/sbin/a3-usb-gadget stop

[Install]
WantedBy=multi-user.target
EOF
    mkdir -p "$root/etc/systemd/system/multi-user.target.wants"
    ln -sf /etc/systemd/system/a3-usb-gadget.service \
        "$root/etc/systemd/system/multi-user.target.wants/a3-usb-gadget.service"
    rfs_log "usb gadget: systemd unit installed"
}

rfs_gadget_openrc() {
    root=$1
    cat > "$root/etc/init.d/a3-usb-gadget" <<'EOF'
#!/sbin/openrc-run
description="A3: USB gadget (RNDIS network + ACM serial console)"

depend() {
    need localmount
    after bootmisc
}

start() {
    ebegin "Starting the A3 USB gadget"
    /usr/local/sbin/a3-usb-gadget start
    eend $?
}

stop() {
    ebegin "Stopping the A3 USB gadget"
    /usr/local/sbin/a3-usb-gadget stop
    eend $?
}
EOF
    chmod 0755 "$root/etc/init.d/a3-usb-gadget"
    mkdir -p "$root/etc/runlevels/default"
    ln -sf /etc/init.d/a3-usb-gadget "$root/etc/runlevels/default/a3-usb-gadget"
    rfs_log "usb gadget: openrc service installed"
}

# --- sanity ----------------------------------------------------------------
# A rootfs without these does not boot, and the failure shows up as a silent
# hang on the phone rather than a build error.
rfs_verify() {
    root=$1
    shift                       # optional: commands that must be installed
    bad=0
    for p in boot/Image boot/a3.dtb lib/modules sbin/init; do
        if [ ! -e "$root/$p" ]; then
            rfs_warn "missing in the image: /$p"
            bad=1
        fi
    done
    # An empty modules tree means depmod never ran or the copy silently failed.
    if [ -d "$root/lib/modules" ]; then
        n=$(find "$root/lib/modules" -name '*.ko' 2>/dev/null | wc -l)
        [ "$n" -gt 0 ] || { rfs_warn "no .ko files under /lib/modules"; bad=1; }
        rfs_log "modules in image: $n .ko"
    fi
    #
    # Tools the image is expected to ship. A package that silently dropped out of
    # the set (renamed, split, moved between main and community) is invisible
    # until someone types the command on the device - alpine's networkmanager-cli
    # does not carry nmtui, it lives in networkmanager-tui, and that was only
    # noticed by hand.
    #
    for p in "$@"; do
        if [ -x "$root/usr/bin/$p" ] || [ -x "$root/usr/sbin/$p" ] || \
           [ -x "$root/sbin/$p" ] || [ -x "$root/lib/udev/$p" ]; then
            rfs_log "present: $p"
        else
            rfs_warn "missing in the image: $p"; bad=1
        fi
    done
    [ "$bad" = "0" ] || rfs_die "rootfs verification failed"
    rfs_log "rootfs verification passed"
}
