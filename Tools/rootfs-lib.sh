#!/bin/sh
# Shared helpers for the A3 rootfs builders.
#
# Sourced by Tools/build-rootfs-debian.sh and Tools/build-rootfs-alpine.sh so the
# two distributions cannot drift apart on the parts that must stay identical:
# how the kernel bundle is installed, how the console is wired up, and how the
# ext4/sparse image is packed.
#
# Not used by Tools/build-rootfs-uefi.sh: that one delegates to the mainline
# fnOS script, which does its own packing.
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
    # Alpine ships a plain inittab; append the two getty lines if absent.
    ib="$root/etc/inittab"
    [ -f "$ib" ] || : > "$ib"
    grep -q '^tty1::' "$ib" 2>/dev/null || \
        printf 'tty1::respawn:/sbin/getty -L tty1 115200 vt100\n' >> "$ib"
    grep -q '^ttyGS0::' "$ib" 2>/dev/null || \
        printf 'ttyGS0::respawn:/sbin/getty -L ttyGS0 115200 vt100\n' >> "$ib"
    # Autologin as root on the USB serial console: this image is a bring-up
    # target, not a multi-user system.
    sed -i 's|^ttyGS0::respawn:/sbin/getty -L ttyGS0 115200 vt100|ttyGS0::respawn:/sbin/getty -L -n -l /bin/sh ttyGS0 115200 vt100|' "$ib"
    rfs_log "console: openrc getty on tty1 and ttyGS0"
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

    used_kb=$(du -sk "$root" | cut -f1)
    used_mb=$(( used_kb / 1024 ))
    # 20% headroom for ext4 metadata and first-boot growth, minimum 64 MiB.
    size_mb=$(( used_kb / 1024 * 120 / 100 + 64 ))
    if [ "$size_mb" -gt "$cap_mb" ]; then
        rfs_warn "content is ${used_mb} MiB, image would be ${size_mb} MiB (cap ${cap_mb} MiB) - keeping ${size_mb} MiB so the image stays valid"
    fi

    img="$out/$name.img"
    simg="$out/$name.simg"
    rm -f "$img" "$simg"

    rfs_log "packing ${size_mb} MiB ext4 (content ${used_mb} MiB, label $label)"
    truncate -s "${size_mb}M" "$img"
    mke2fs -q -t ext4 -F -d "$root" -L "$label" "$img"
    e2fsck -fy "$img" >/dev/null 2>&1 || true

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
    [ "$bad" = "0" ] || rfs_die "rootfs verification failed"
    rfs_log "rootfs verification passed"
}
