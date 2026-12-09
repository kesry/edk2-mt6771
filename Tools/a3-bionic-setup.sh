#!/bin/sh
# Rebuild /opt/bionic from scratch and run the codec harness.
#
# The chroot is throw-away state: /proc, /dev and the device nodes it needs do
# not survive a reboot, and a re-extracted bionic32.tar.gz overwrites the stub
# that keeps the HIDL chain out. This script therefore always starts from an
# empty /opt/bionic and rebuilds every layer in the order that matters:
#
#   1. wipe and unmount the old chroot
#   2. unpack the runtime archive
#   3. fix permissions (the archive was assembled by node, so modes are not kept)
#   4. drop in our three artifacts (harness, ION shim, PowerHal stub)
#   5. mount proc/sys/dev  <- must happen BEFORE the device nodes are created,
#      otherwise the bind mount of /dev hides them
#   6. create /dev/ion and /dev/ashmem
#   7. run the harness and show the kernel log
#
# Usage: sudo Tools/a3-bionic-setup.sh [artifact-dir]   (default: $HOME)
set -eu

SRC=${1:-$HOME}
ROOT=/opt/bionic

[ "$(id -u)" -eq 0 ] || { echo "must run as root (sudo $0 $*)" >&2; exit 1; }

for f in bionic32.tar.gz a3vdec_val libionshim.so libpowerhalwrap_vendor.so ; do
	[ -f "$SRC/$f" ] || { echo "missing $SRC/$f" >&2; exit 1; }
done

echo "== 1/7 tear down $ROOT"
for m in tmp dev sys proc ; do
	umount "$ROOT/$m" 2>/dev/null || true
done
umount -R "$ROOT" 2>/dev/null || true
rm -rf "$ROOT"

echo "== 2/7 unpack $SRC/bionic32.tar.gz"
mkdir -p "$ROOT"
tar xzf "$SRC/bionic32.tar.gz" -C "$ROOT" --strip-components=1

echo "== 3/7 fix permissions"
chmod 755 "$ROOT/system/bin/linker"
find "$ROOT" -type f -name '*.so' -exec chmod 644 {} +
mkdir -p "$ROOT/vendor/bin" "$ROOT/vendor/lib"

echo "== 4/7 install harness, ION shim and PowerHal stub"
cp "$SRC/a3vdec_val"                 "$ROOT/vendor/bin/a3vdec_val"
cp "$SRC/libionshim.so"              "$ROOT/vendor/lib/libionshim.so"
cp "$SRC/libpowerhalwrap_vendor.so"  "$ROOT/vendor/lib/libpowerhalwrap_vendor.so"
chmod 755 "$ROOT/vendor/bin/a3vdec_val"
chmod 644 "$ROOT/vendor/lib/libionshim.so" "$ROOT/vendor/lib/libpowerhalwrap_vendor.so"

# sanity: the stub must be small; the vendor library is ~20 KB and pulls the
# whole HIDL chain in with it, which crashes the linker before main() runs.
stub_sz=$(wc -c < "$ROOT/vendor/lib/libpowerhalwrap_vendor.so")
[ "$stub_sz" -lt 10000 ] || {
	echo "PowerHal stub looks wrong ($stub_sz bytes, expected < 10000)" >&2
	exit 1
}

echo "== 5/7 mount proc/sys/dev"
mkdir -p "$ROOT/proc" "$ROOT/sys" "$ROOT/dev" "$ROOT/tmp"
mount -t proc  none "$ROOT/proc"
mount -t sysfs none "$ROOT/sys"
mount -o bind /dev "$ROOT/dev"
mount -t tmpfs none "$ROOT/tmp"

echo "== 6/7 device nodes"
mknod "$ROOT/dev/ion"    c 160 0 2>/dev/null || true
mknod "$ROOT/dev/ashmem" c 10 55 2>/dev/null || true
chmod 600 "$ROOT/dev/ion" "$ROOT/dev/ashmem" 2>/dev/null || true

echo "== 7/7 run the harness"
echo "--- userspace output ---"
dmesg -C 2>/dev/null || true
set +e
chroot "$ROOT" /system/bin/linker /vendor/bin/a3vdec_val
rc=$?
echo "--- kernel log (codec only) ---"
dmesg | grep -i vcodec | tail -30 || echo "   (no [VCODEC] lines - the vendor stack did not reach the driver)"
echo "--- harness exit: $rc ---"
