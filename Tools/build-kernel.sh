#!/bin/sh
# Build the A3 mainline kernel and package everything that belongs in /boot
# (plus matching modules) as a tarball, so a root filesystem can be switched
# over to a UEFI/GRUB boot without repacking boot.img.
#
# Inputs (env):
#   KVER      upstream version to build against        (default 6.12.115)
#   REPO      mainline patch repository                (default kesry/mainline-linux-mt6771)
#   OUT       output directory                          (default ./out-kernel)
#   JOBS      make parallelism                          (default nproc)
#
# Output:
#   $OUT/a3-kernel-boot.tar.gz
#     boot/Image  boot/a3.dtb  boot/System.map-<ver>  boot/config-<ver>
#     lib/modules/<ver>/...
#     install.sh
#
# This is a *hardware bring-up* kernel: it carries every MTK driver this board
# needs, built in, so a root filesystem can be mounted without an initrd.
set -eu

SELF_ROOT=$(cd "$(dirname "$0")/.." && pwd)
KVER=${KVER:-6.12.115}
REPO=${REPO:-kesry/mainline-linux-mt6771}
OUT=${OUT:-$PWD/out-kernel}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}

SRC=$PWD/work/linux-$KVER
PKG=$PWD/work/patches
mkdir -p "$OUT" "$PWD/work"

# ---------------------------------------------------------------------------
# 1. Upstream source
# ---------------------------------------------------------------------------
if [ ! -d "$SRC" ]; then
  echo "== fetching linux-$KVER =="
  TARBALL="$PWD/work/linux-$KVER.tar.xz"
  [ -f "$TARBALL" ] || curl -fL --retry 3 -o "$TARBALL" \
      "https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$KVER.tar.xz"
  mkdir -p "$PWD/work"
  tar -C "$PWD/work" -xf "$TARBALL"
fi

# ---------------------------------------------------------------------------
# 2. Board patches from the mainline repository
# ---------------------------------------------------------------------------
if [ ! -d "$PKG" ]; then
  echo "== fetching $REPO patches =="
  git clone --depth 1 "https://github.com/$REPO.git" "$PKG"
fi

for p in "$PKG"/patch/*.patch; do
  [ -f "$p" ] || continue
  if patch -d "$SRC" -p1 -N -s --dry-run < "$p" >/dev/null 2>&1; then
    patch -d "$SRC" -p1 -N -s < "$p"
    echo "   applied $(basename "$p")"
  else
    echo "   skipped $(basename "$p") (already applied or not applicable)"
  fi
done

# ---------------------------------------------------------------------------
# 3. Our kernel-side adjustments for a bootloader-driven boot
#
#    The board defconfig ships
#        CONFIG_CMDLINE="... root=PARTUUID=... ..."
#        CONFIG_CMDLINE_FORCE=y
#    which makes the kernel ignore anything the bootloader passes. That is fine
#    when LK packs the cmdline into boot.img, but under GRUB it pins root= to a
#    hardcoded value and hides the menu's parameters. Drop both so the command
#    line GRUB passes (root=PARTUUID=..., console=...) is what the kernel uses.
#
#    CONFIG_ZFS is also disabled: OpenZFS is out of tree, so a defconfig that
#    references it cannot be built from the upstream tarball alone.
# ---------------------------------------------------------------------------
DEFCFG="$SRC/arch/arm64/configs/a3_defconfig"
if [ -f "$DEFCFG" ]; then
  sed -i 's|^CONFIG_CMDLINE_FORCE=y|# CONFIG_CMDLINE_FORCE is not set|' "$DEFCFG"
  sed -i 's|^CONFIG_CMDLINE=".*"|CONFIG_CMDLINE=""|'                       "$DEFCFG"
  sed -i 's|^CONFIG_ZFS=y|# CONFIG_ZFS is not set|'                       "$DEFCFG"
  #
  # Deliberately NO extra options here.
  #
  # The reference kernel for this board is the vendored 6.12.115 build, which
  # runs stably. Ours crashed with oops in random places, and the only kernel
  # difference left is the set of options that used to be appended here (XFS,
  # EROFS, AppArmor, FB_EFI, PSTORE, ...). Until the crash is understood, stay
  # exactly on the reference configuration instead of guessing which one broke.
  #
  #
  # The one addition we keep: pstore/ramoops, because it is the only way to
  # capture an oops on this board (the console is a USB gadget that dies with
  # the kernel). It is self-contained and does not touch the block layer.
  #
  {
    echo "CONFIG_PSTORE=y"
    echo "CONFIG_PSTORE_RAM=y"
  } >> "$DEFCFG"

  echo "== defconfig adjusted: no CMDLINE_FORCE, no out-of-tree ZFS =="
  grep -E '^CONFIG_CMDLINE|CONFIG_ZFS' "$DEFCFG" || true
else
  echo "ERROR: a3_defconfig missing after patching" >&2
  exit 1
fi

# ---------------------------------------------------------------------------
# 4. Build
# ---------------------------------------------------------------------------
cd "$SRC"
make ARCH=arm64 CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-} a3_defconfig
make ARCH=arm64 CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-} -j"$JOBS" Image modules


# ---------------------------------------------------------------------------
# 4b. fnOS trim_acl_shim module
#
# fnOS userland depends on its private system.trim_acl xattr and on
# /dev/trim-trashbin, both provided by an out-of-tree module. It has to be
# built against the exact kernel it will load on, so build it here and ship it
# with the bundle; otherwise trim_main and friends come up degraded.
# ---------------------------------------------------------------------------
FNOS_KO=""
if [ -d "$PKG/fnnas/kmod" ]; then
  echo "== building the fnOS trim_acl_shim module =="
  if make -C "$SRC" ARCH=arm64 CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-} \
          M="$PKG/fnnas/kmod" modules >/dev/null 2>&1; then
    FNOS_KO=$(find "$PKG/fnnas/kmod" -name 'trim_acl_shim.ko' 2>/dev/null | head -1)
    if [ -n "$FNOS_KO" ]; then
      echo "   built $FNOS_KO"
    else
      echo "   WARNING: trim_acl_shim.ko not produced"
    fi
  else
    echo "   WARNING: trim_acl_shim build failed; fnOS ACL shim will be missing"
  fi
else
  echo "   note: $PKG/fnnas/kmod missing, skipping the fnOS shim"
fi
RELEASE=$(make -s ARCH=arm64 CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-} kernelrelease)
echo "== built kernel $RELEASE =="

# ---------------------------------------------------------------------------
# 5. Package
# ---------------------------------------------------------------------------
STAGE=$PWD/../stage
rm -rf "$STAGE"
mkdir -p "$STAGE/boot"
cp arch/arm64/boot/Image            "$STAGE/boot/Image"
cp .config                          "$STAGE/boot/config-$RELEASE"
cp System.map                       "$STAGE/boot/System.map-$RELEASE"
# vendor/ in the mainline repo is gitignored, so a fresh clone may not carry
# the DTB. Fall back to the copy kept in this repository.
if [ -f "$PKG/vendor/a3-v186-tgpio.dtb" ]; then
  cp "$PKG/vendor/a3-v186-tgpio.dtb" "$STAGE/boot/a3.dtb"
else
  cp "$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb" "$STAGE/boot/a3.dtb"
fi
ls -l "$STAGE/boot/a3.dtb"

# ---------------------------------------------------------------------------
# Merge the vendor reserved-memory map straight into the shipped device tree.
#
# The kernel and its DT live in the root filesystem /boot, so this is the copy
# that actually boots. Without the 24 vendor reservations (ATF, TEE, CCCI, SCP,
# VPU firmware, framebuffer, dramc keep-out, ...) Linux hands that RAM out and
# the hardware trashes it - random SIGSEGV/SIGILL, oops, EIO.
# ---------------------------------------------------------------------------
LKDTB="$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb"
if command -v dtc >/dev/null 2>&1 && [ -f "$LKDTB" ]; then
  if python3 "$SELF_ROOT/Tools/mk-merge-dtb.py" "$STAGE/boot/a3.dtb" "$LKDTB" "$STAGE/boot/.a3-merged.dtb"; then
    mv "$STAGE/boot/.a3-merged.dtb" "$STAGE/boot/a3.dtb"
    # pstore needs a reserved region of its own; the console is a USB gadget
    # that dies with the kernel, so this is the only way to keep an oops.
    python3 "$SELF_ROOT/Tools/mk-ramoops-dtb.py" "$STAGE/boot/a3.dtb" "$STAGE/boot/.a3-rmem.dtb" \
      && mv "$STAGE/boot/.a3-rmem.dtb" "$STAGE/boot/a3.dtb" || true
    echo "   a3.dtb now carries the vendor reserved-memory map"
  else
    # Shipping the plain tree here is how the phone kept oopsing for a whole
    # round: the merge failed, the build carried on, and /boot/a3.dtb silently
    # lost the 24 vendor reservations. Fail loudly instead.
    echo "ERROR: reserved-memory merge failed; refusing to package a tree that" >&2
    echo "       will let Linux hand reserved RAM to userspace." >&2
    exit 1
  fi
else
  echo "   WARNING: dtc or lk-vendor.dtb missing, no reserved-memory merge"
fi

if [ -n "$FNOS_KO" ] && [ -f "$FNOS_KO" ]; then
  mkdir -p "$STAGE/fnnas"
  cp "$FNOS_KO" "$STAGE/fnnas/trim_acl_shim.ko"
  echo "   packaged fnnas/trim_acl_shim.ko"
fi

# Device tree variants shipped with the kernel, because the kernel and its DT
# live together in the root filesystem /boot:
#   a3.dtb       plain tree (dr_mode = peripheral)
#   a3-otg.dtb   dr_mode = otg + extcon node: the USB port follows the ID pin at
#                runtime (OTG adapter -> host, plain cable -> device)
#   a3-host.dtb  dr_mode = host, rescue tree for a local USB keyboard
if command -v dtc >/dev/null 2>&1 && command -v python3 >/dev/null 2>&1; then
  if python3 "$SELF_ROOT/Tools/mk-otg-dtb.py" "$STAGE/boot/a3.dtb" "$STAGE/boot/a3-otg.dtb"; then
    echo "   built a3-otg.dtb"
  else
    echo "   WARNING: a3-otg.dtb generation failed"
  fi
  if dtc -I dtb -O dts -o "$STAGE/boot/.a3.dts" "$STAGE/boot/a3.dtb" 2>/dev/null; then
    sed -i 's/dr_mode = "peripheral"/dr_mode = "host"/' "$STAGE/boot/.a3.dts"
    if dtc -I dts -O dtb -o "$STAGE/boot/a3-host.dtb" "$STAGE/boot/.a3.dts" 2>/dev/null; then
      echo "   built a3-host.dtb"
    fi
  fi
  rm -f "$STAGE/boot/.a3.dts"
else
  echo "   WARNING: dtc/python3 missing, no DT variants built"
fi

make -s ARCH=arm64 CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-} \
     INSTALL_MOD_PATH="$STAGE" modules_install
# Drop build/source symlinks: they point into the CI workspace and are useless
# on the device.
rm -f "$STAGE"/lib/modules/"$RELEASE"/build "$STAGE"/lib/modules/"$RELEASE"/source

cat > "$STAGE/install.sh" <<'INSTALL'
#!/bin/sh
# Install the A3 kernel into a mounted root filesystem.
#   ./install.sh /mnt/rootfs
set -eu
[ $# -eq 1 ] || { echo "usage: $0 <mounted-rootfs>" >&2; exit 1; }
R=$1
[ -d "$R/boot" ] || mkdir -p "$R/boot"
VER=$(ls -d lib/modules/*/ | head -1 | xargs basename)
echo "kernel release: $VER"
[ -d "$R/lib/modules/$VER" ] && mv "$R/lib/modules/$VER" "$R/lib/modules/$VER.bak.$(date +%s)" || true
cp -v boot/Image          "$R/boot/Image"
cp -v boot/a3.dtb         "$R/boot/a3.dtb"
if [ -f boot/a3-otg.dtb ]; then cp -v boot/a3-otg.dtb "$R/boot/a3-otg.dtb"; fi
if [ -f boot/a3-host.dtb ]; then cp -v boot/a3-host.dtb "$R/boot/a3-host.dtb"; fi
cp -v boot/config-$VER    "$R/boot/"
cp -v boot/System.map-$VER "$R/boot/"
mkdir -p "$R/lib/modules"
cp -a lib/modules/"$VER"  "$R/lib/modules/"
sync
echo "done. GRUB entry: devicetree /boot/a3.dtb ; linux /boot/Image root=PARTUUID=..."
INSTALL
chmod +x "$STAGE/install.sh"

TAR="$OUT/a3-kernel-boot.tar.gz"
# Normalise ownership and timestamps: the device clock can lag the CI runner,
# and tar then prints "time stamp ... is N s in the future" for every file.
# A fixed mtime also makes the tarball reproducible.
tar -C "$STAGE" --mtime=@0 --owner=0 --group=0 --numeric-owner --sort=name \
    -czf "$TAR" .
echo "== packaged: $TAR =="
ls -lh "$TAR"
