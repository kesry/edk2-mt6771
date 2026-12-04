#!/bin/sh
# Build the A3 mainline kernel and package everything that belongs in /boot
# (plus matching modules) as a tarball, so a root filesystem can be switched
# over to a UEFI/GRUB boot without repacking boot.img.
#
# Inputs (env):
#   KVER      upstream version to build against        (default 6.18.58)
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
KVER=${KVER:-6.18.58}
REPO=${REPO:-kesry/mainline-linux-mt6771}
OUT=${OUT:-$PWD/out-kernel}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
# Compiler driver. CI sets KCC="ccache aarch64-linux-gnu-gcc" so repeated builds
# reuse object files instead of recompiling the whole kernel.
CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}
KCC=${KCC:-${CROSS_COMPILE}gcc}
# CI asks for "ccache aarch64-linux-gnu-gcc"; when ccache is not installed the
# Kconfig stage fails with "C compiler not found", so degrade gracefully.
case "$KCC" in
  ccache*)
    if ! command -v ccache >/dev/null 2>&1; then
      echo "   note: ccache is not installed, building without it" >&2
      KCC=${KCC#ccache }
    fi
    ;;
esac
SRC=$PWD/work/linux-$KVER
# Set when we build the DTB from our patched source; empty if a cached kernel
# skipped the compile. staging falls back to the stock blob in that case.
OUR_DTB=""
PKG=$PWD/work/patches
# Kernel inputs that belong to this board live in the repository, under
# kernel/<version>/. They used to be cloned from kesry/mainline-linux-mt6771 on
# every build, which meant an upstream change could silently alter (or drop)
# them. The clone remains only as a fallback.
# The vendored inputs are keyed by the short series (kernel/6.18), while KVER
# carries the full stable release (6.18.58). Older kernels used the full name.
KDIR=${KVER%.*}
if [ ! -d "$SELF_ROOT/kernel/$KDIR" ] && [ -d "$SELF_ROOT/kernel/$KVER" ]; then
  KDIR=$KVER
fi
VENDOR=$SELF_ROOT/kernel/$KDIR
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
if [ -d "$VENDOR/patches" ]; then
  PATCHDIR=$VENDOR/patches
  echo "== using vendored patches from kernel/$KVER/patches =="
else
  if [ ! -d "$PKG" ]; then
    echo "== fetching $REPO patches (fallback) =="
    git clone --depth 1 "https://github.com/$REPO.git" "$PKG"
  fi
  PATCHDIR=$PKG/patch
fi

for p in "$PATCHDIR"/*.patch; do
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
# ---------------------------------------------------------------------------
# Connectivity stack (cosmo-linux618, stock MediaTek CONSYS/WMT/STP/BTIF/
# ROM patch/EMI/MT6631 WLAN/BT/GPS). The source is vendored in the repository
# under kernel/6.18/connectivity/; the Kconfig/Makefile hooks are part of the
# board patch in kernel/6.18/patches/.
# ---------------------------------------------------------------------------
if [ "$KVER" = "6.18.58" ] && [ -d "$VENDOR/connectivity" ]; then
  echo "== importing 6.18 connectivity stack from kernel/$KVER/connectivity =="
  mkdir -p "$SRC/drivers/misc/mediatek-connectivity"
  cp -a "$VENDOR/connectivity/." "$SRC/drivers/misc/mediatek-connectivity/"
fi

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
  # Extra options live in kernel/<version>/config.fragment so the kernel inputs
  # stay together and cannot be overwritten upstream.
  if [ -f "$VENDOR/config.fragment" ]; then
    # Drop symbols that the fragment sets or disables so duplicate defconfig
    # entries cannot fight during Kconfig's choice resolution. This matters for
    # DEBUG_INFO_NONE vs the board patch's DWARF choices.
    grep -E '^(CONFIG_|# CONFIG_)' "$VENDOR/config.fragment" |
      sed -E 's/^# (CONFIG_[A-Z0-9_]+) is not set$/\1/; s/^(CONFIG_[A-Z0-9_]+)=.*/\1/' |
      sort -u | while IFS= read -r sym; do
        sed -i -E "/^(# )?$sym(=| is not set)/d" "$DEFCFG"
      done
    printf '\n# --- kernel/%s/config.fragment ---\n' "$KVER" >> "$DEFCFG"
    cat "$VENDOR/config.fragment" >> "$DEFCFG"
    echo "== appended $(grep -cE '^CONFIG_' "$VENDOR/config.fragment") options from kernel/$KVER/config.fragment =="
  else
    echo "WARNING: $VENDOR/config.fragment missing, no extra options" >&2
  fi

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
make ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" a3_defconfig

# ---------------------------------------------------------------------------
# 3b. Connectivity stack configuration
# ---------------------------------------------------------------------------
# kernel/6.18/connectivity is the vendor (Winkmoon android11) connectivity tree, and it is attached
# with obj-y, i.e. built into the image. The defconfig that the board patch creates still carries the
# previous port's symbols, which the vendor build does not look at at all:
#
#   CONFIG_MTK_WCN_CONSYS / _GEN3 / _BT_HCI   symbols of the old hand-ported tree, now unused
#   CONFIG_MTK_COMBO (missing)                wmt_drv/Makefile wraps its entire object list in
#                                             ifneq ($(CONFIG_MTK_COMBO),) - without it the module
#                                             compiles zero objects and every mtk_wcn_* call from
#                                             bt_drv/wmt_chrdev_wifi/wlan becomes an undefined
#                                             reference at vmlinux link time
#   CONFIG_MTK_BTIF (missing)                 gates stp_btif.o; without it the STP transmit path
#                                             falls back to the __weak stubs and silently sends nothing
#   CONFIG_CFG80211=m                         built-in code cannot reference symbols that live in a
#                                             module, so cfg80211 has to be in-tree as well
#   CONFIG_CONTEXT_SWITCH_TRACER (missing)    tracing_record_cmdline() is defined in
#                                             kernel/trace/trace_sched_switch.c, which only builds with
#                                             this option. The WMT debug path calls it through
#                                             KERNEL_event_trace_printk(); without it the symbol is
#                                             unresolved and Image linking fails on GOT/PLT entries.
#
# scripts/config is used rather than another patch so the settings cannot drift out of sync with the
# board patch's context.
"$SRC/scripts/config" --file "$SRC/.config" \
    --enable  MTK_COMBO \
    --enable  MTK_COMBO_CHIP_CONSYS_6771 \
    --enable  MTK_COMBO_COMM \
    --enable  MTK_COMBO_WIFI \
    --enable  MTK_COMBO_BT \
    --enable  MTK_BTIF \
    --enable  CFG80211 \
    --enable  CONTEXT_SWITCH_TRACER \
    --disable MTK_WCN_CONSYS \
    --disable MTK_WCN_GEN3 \
    --disable MTK_WCN_BT_HCI
make ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" olddefconfig
for sym in MTK_COMBO MTK_COMBO_CHIP_CONSYS_6771 MTK_BTIF CFG80211 CONTEXT_SWITCH_TRACER; do
  grep -E "^CONFIG_${sym}=(y|m)$" "$SRC/.config" >/dev/null \
    && echo "   CONFIG_${sym} enabled" \
    || { echo "ERROR: CONFIG_${sym} did not stick" >&2; exit 1; }
done
grep -E "^CONFIG_MTK_COMBO_CHIP=" "$SRC/.config" || true
# objcopy computes the image base from the lowest section address, and an empty
# but allocatable .plt ends up at address 0, which makes every real section look
# like a huge negative offset - that is what truncates Image. Dropping the section
# from the objcopy output is enough; the linker script stays untouched.
IMG_MK="$SRC/arch/arm64/boot/Makefile"
if [ -f "$IMG_MK" ] && ! grep -q 'OBJCOPYFLAGS_Image +=' "$IMG_MK"; then
  printf '\nOBJCOPYFLAGS_Image += -R .plt -R .iplt -R .igot -R .igot.plt\n' >> "$IMG_MK"
  echo "   objcopy drops .plt from Image"
fi

# space guard: objcopy truncates Image when the disk fills# space guard: objcopy truncates Image when the disk fills, which is how run
# 318 failed. Report usage and drop the ccache (only a speed cache) when the
# free space looks tight.
df -h "$PWD" | tail -1
AVAIL_KB=$(df -Pk "$PWD" | awk 'NR==2 {print $4}')
echo "   free space: $((AVAIL_KB / 1024)) MB"
if [ "$AVAIL_KB" -lt 4194304 ]; then
  echo "   clearing ccache to free space"
  ccache -C >/dev/null 2>&1 || true
  rm -rf "$HOME/.ccache" 2>/dev/null || true
  df -h "$PWD" | tail -1
fi

if ! make ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" -j"$JOBS" Image; then


  # Image-link diagnostics: objcopy reports "file truncated" when vmlinux
  # carries sections it cannot lay out (a .got.plt/.rela.dyn pair means some
  # object was built position independent). Print what is actually there and
  # which symbols carry relocations, so the next fix is not a guess.
  echo "== Image-link diagnostics =="
  ls -lh vmlinux 2>/dev/null || true
  ${CROSS_COMPILE}readelf -S vmlinux 2>/dev/null | grep -E "\.got|\.plt|\.rela" || echo "   no got/plt/rela sections"
  # full section table: which section is large tells us where the image layout
  # goes wrong (full section table)
  ${CROSS_COMPILE}readelf -S vmlinux 2>/dev/null | grep -E "\[ *[0-9]+\]" | head -60 || true
  # how many relocations land in which section: a huge .rela.dyn means the
  # objects themselves are position independent
  ${CROSS_COMPILE}readelf -r vmlinux 2>/dev/null | grep -c R_AARCH64_RELATIVE || true
  ${CROSS_COMPILE}readelf -r vmlinux 2>/dev/null | grep R_AARCH64_ABS64 | head -10 || true
  ${CROSS_COMPILE}readelf -r vmlinux 2>/dev/null | head -40 || true
  exit 1
fi

# Build the board DTB from OUR patched source, not the stock blob. The source is
# a decompilation of the stock DTB plus our CONSYS/WDT/DIR fixes, so it keeps all
# LK/board properties while carrying the changes the cosmo WiFi stack needs
# (consys memory-region, reset, vcn supplies, mt8183-wdt compatible).
if ! make ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" -j"$JOBS" dtbs; then
  echo "ERROR: failed to build mt6771-oppo-a3.dtb" >&2
  exit 1
fi
OUR_DTB="$SRC/arch/arm64/boot/dts/mediatek/mt6771-oppo-a3.dtb"
[ -f "$OUR_DTB" ] || { echo "ERROR: $OUR_DTB missing" >&2; exit 1; }
# Experimental second board file (mt8183.dtsi as the SoC description). Shipped so
# it can be tried on hardware; GRUB keeps booting boot/a3.dtb unless it is
# swapped in by hand.
OUR_DTB_MAINLINE="$SRC/arch/arm64/boot/dts/mediatek/mt6771-oppo-a3-mainline.dtb"
make ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" -j"$JOBS" modules


# ---------------------------------------------------------------------------
# 4b. fnOS trim_acl_shim module
#
# fnOS userland depends on its private system.trim_acl xattr and on
# /dev/trim-trashbin, both provided by an out-of-tree module. It has to be
# built against the exact kernel it will load on, so build it here and ship it
# with the bundle; otherwise trim_main and friends come up degraded.
# ---------------------------------------------------------------------------
FNOS_KO=""
KMOD_DIR="$SELF_ROOT/fnnas/kmod"
[ -d "$KMOD_DIR" ] || KMOD_DIR="$PKG/fnnas/kmod"
if [ -d "$KMOD_DIR" ]; then
  echo "== building the fnOS trim_acl_shim module =="
  # A stale .ko from an earlier kernel version must never be packaged: its
  # vermagic would not match and fnOS would silently lose the xattr/trashbin
  # support. Delete it first so "did it build" is answered by this run alone.
  rm -f "$KMOD_DIR/trim_acl_shim.ko"
  FNOS_LOG=$PWD/fnnas-kmod-build.log
  if make -C "$SRC" ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" \
          M="$KMOD_DIR" modules >"$FNOS_LOG" 2>&1; then
    FNOS_KO=$(find "$KMOD_DIR" -name 'trim_acl_shim.ko' 2>/dev/null | head -1)
  fi
  if [ -z "$FNOS_KO" ]; then
    # The module is part of the shipped product (system.trim_acl xattr and
    # /dev/trim-trashbin), so a silent skip is not acceptable: fail the job and
    # print the compiler output that used to go to /dev/null.
    echo "   ERROR: trim_acl_shim.ko was not built; see $FNOS_LOG" >&2
    tail -n 40 "$FNOS_LOG" >&2 || true
    exit 1
  fi
  echo "   built $FNOS_KO"
  # Prove the module matches the kernel in this bundle; a mismatch means the
  # build used the wrong tree and the module would refuse to load.
  FNOS_VERMAGIC=$(grep -ao 'vermagic=[[:print:]]*' "$FNOS_KO" | head -1 | cut -d= -f2)
  echo "   vermagic: $FNOS_VERMAGIC"
  case "$FNOS_VERMAGIC" in
    "$KVER"*) ;;
    *) echo "   ERROR: trim_acl_shim vermagic '$FNOS_VERMAGIC' does not start with $KVER" >&2
       exit 1 ;;
  esac
else
  echo "   note: no fnnas/kmod sources, skipping the fnOS shim"
fi
# ---------------------------------------------------------------------------
# Debug helper: read physical addresses from Linux (see docs/vpu-p0-report.md).
# /dev/mem cannot reach the reserved VPU firmware region, so ship a tiny
# read-only module that can.
# ---------------------------------------------------------------------------
PEEK_KO=""
PEEK_DIR="$SELF_ROOT/tools/a3-peek"
if [ -d "$PEEK_DIR" ]; then
  echo "== building a3_peek =="
  if make -C "$SRC" ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" \
          M="$PEEK_DIR" modules >/dev/null 2>&1; then
    PEEK_KO=$(find "$PEEK_DIR" -name 'a3_peek.ko' 2>/dev/null | head -1)
    [ -n "$PEEK_KO" ] && echo "   built $PEEK_KO"
  else
    echo "   note: a3_peek build failed, skipping"
  fi
fi

RELEASE=$(make -s ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" kernelrelease)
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
# Our own copy is authoritative: the mainline vendor/ directory is gitignored
# there, so preferring it would make the shipped tree depend on a clone that may
# or may not carry the file.
if [ -f "$OUR_DTB" ]; then
  cp "$OUR_DTB" "$STAGE/boot/a3.dtb"
  echo "== using DTB built from our kernel tree: $OUR_DTB =="
elif [ -f "$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb" ]; then
  cp "$SELF_ROOT/Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb" "$STAGE/boot/a3.dtb"
else
  cp "$PKG/vendor/a3-v186-tgpio.dtb" "$STAGE/boot/a3.dtb"
fi
ls -l "$STAGE/boot/a3.dtb"

if [ -n "$OUR_DTB_MAINLINE" ] && [ -f "$OUR_DTB_MAINLINE" ]; then
  cp "$OUR_DTB_MAINLINE" "$STAGE/boot/a3-mainline.dtb"
  echo "== staged experimental a3-mainline.dtb =="
  ls -l "$STAGE/boot/a3-mainline.dtb"
fi

if [ -n "$PEEK_KO" ] && [ -f "$PEEK_KO" ]; then
  mkdir -p "$STAGE/tools"
  cp "$PEEK_KO" "$STAGE/tools/a3_peek.ko"
  echo "   packaged tools/a3_peek.ko"
fi


if [ -n "$FNOS_KO" ] && [ -f "$FNOS_KO" ]; then
  mkdir -p "$STAGE/fnnas"
  cp "$FNOS_KO" "$STAGE/fnnas/trim_acl_shim.ko"
  echo "   packaged fnnas/trim_acl_shim.ko"
fi
# Device tree work (reserved-memory merge, ramoops, otg/host variants) lives in
# Tools/patch-bundle-dtb.sh. Keeping it out of this script means the 35 minute
# kernel build stays cacheable and only the cheap post-processing runs when the
# device tree changes.

make -s ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" \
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
# Never delete the kernel that is already there: keep it as *.prev so GRUB entry
# "A2) Previous kernel from rootfs /boot/Image.prev" can boot it. A kernel that
# loads and then panics is invisible to GRUB ("linux" already succeeded), so this
# is the only fallback that costs a reboot instead of a reflash.
if [ -f "$R/boot/Image" ] && [ ! -f "$R/boot/Image.prev" ]; then
  cp -v "$R/boot/Image" "$R/boot/Image.prev"
  [ -f "$R/boot/a3.dtb" ] && cp -v "$R/boot/a3.dtb" "$R/boot/a3.dtb.prev"
  echo "   kept the previous kernel as /boot/Image.prev"
fi
cp -v boot/Image          "$R/boot/Image"
cp -v boot/a3.dtb         "$R/boot/a3.dtb"
if [ -f boot/a3-otg.dtb ]; then cp -v boot/a3-otg.dtb "$R/boot/a3-otg.dtb"; fi
if [ -f boot/a3-host.dtb ]; then cp -v boot/a3-host.dtb "$R/boot/a3-host.dtb"; fi
cp -v boot/config-$VER    "$R/boot/"
cp -v boot/System.map-$VER "$R/boot/"
mkdir -p "$R/lib/modules"
cp -a lib/modules/"$VER"  "$R/lib/modules/"

# fnOS expects its private module at /opt/fnnas/trim_acl_shim.ko; that is where
# a3-trimacl-shim.service insmods it from, so keep the two in step.
if [ -f fnnas/trim_acl_shim.ko ]; then
  mkdir -p "$R/opt/fnnas"
  install -m 0644 fnnas/trim_acl_shim.ko "$R/opt/fnnas/trim_acl_shim.ko"
fi

# WiFi firmware
if [ -d firmware ]; then
  mkdir -p "$R/lib/firmware"
  # WIFI_NVRAM is per-device (MAC, factory tx-power tables and the efuse mapping), so
  # never overwrite the one already on the target: installing a bundle built for another
  # unit would otherwise clone its MAC onto this phone. Everything else is generic
  # firmware and is refreshed normally.
  for f in firmware/*; do
    [ -f "$f" ] || continue
    b=$(basename "$f")
    if [ "$b" = "WIFI_NVRAM" ] && [ -f "$R/lib/firmware/$b" ]; then
      echo "   kept existing /lib/firmware/$b (device-local calibration)"
      continue
    fi
    # A3_WMT.conf is the runtime tune file the user edits to test a hypothesis without a
    # rebuild; never overwrite a local one either.
    if [ "$b" = "A3_WMT.conf" ] && [ -f "$R/lib/firmware/$b" ]; then
      echo "   kept existing /lib/firmware/$b (local tune)"
      continue
    fi
    cp -a "$f" "$R/lib/firmware/$b"
  done
fi

# Debug helper (physical memory peek), a normal module: /lib/modules/<ver>/extra.
if [ -f tools/a3_peek.ko ]; then
  mkdir -p "$R/lib/modules/$VER/extra"
  cp -v tools/a3_peek.ko "$R/lib/modules/$VER/extra/"
fi

# Refresh the module index for the target rootfs.
if command -v depmod >/dev/null 2>&1; then
  depmod -b "$R" "$VER" && echo "depmod: module index rebuilt"
else
  echo "warning: depmod not found, run 'depmod -b $R $VER' on the target" >&2
fi


# Install the CONSYS/WiFi loader service. This is otherwise only created by
# build-rootfs-uefi.sh, so installing just the kernel bundle would leave the
# modules present but never loaded (and no wlan0).
cat > "$R/etc/systemd/system/a3-wifi.service" <<'WIFIUNIT'
[Unit]
Description=A3: bring up MT6631 CONSYS WiFi (wmt_loader + wmt_launcher contract)
DefaultDependencies=no
After=systemd-modules-load.service
Before=sysinit.target shutdown.target
ConditionPathExists=/lib/firmware/WMT_SOC.cfg
ConditionPathExists=/usr/sbin/a3wcn

[Service]
Type=oneshot
RemainAfterExit=yes
# This unit runs before sysinit.target, so every step has a deadline. The WiFi
# power-on is a blocking write that spans CONSYS power-up, the ROM patch download
# and the WLAN probe - budget tens of seconds, not one.
TimeoutStartSec=200s
TimeoutStopSec=10s
# a3wcn bringup is the userspace half of the stock Android stack (wmt_loader plus
# wmt_launcher). The connectivity drivers are built in, so /dev/wmtdetect exists at
# boot; the nodes the rest of the system needs - /dev/stpwmt and /dev/wmtWifi - are
# created only when the driver's COMBO_IOCTL_DO_MODULE_INIT runs, which is what
# a3wcn load does. Waiting for /dev/wmtWifi to appear by itself never works.
#
# Order inside a3wcn bringup:
#   GET_SOC_CHIP_ID -> SET_CHIP_ID(0x6771) -> MODULE_CLEANUP -> DO_MODULE_INIT
#   open /dev/stpwmt, SET_STP_MODE(0x23 = STP_BTIF_FULL), answer srh_patch
#   WR-BUF:NVRAM (1026 bytes of per-device calibration) if the image is present
#   write("1") to /dev/wmtWifi - power on, patch, probe
# The srh_patch answerer has to be running first: the driver requests it
# synchronously from inside that blocking write and stalls 6 s per request without
# a listener.
ExecStart=/usr/bin/timeout 180 /usr/sbin/a3wcn bringup -f /lib/firmware -t 150
ExecStop=-/usr/sbin/a3wcn off
mkdir -p "$R/etc/systemd/system/sysinit.target.wants"
ln -sf ../a3-wifi.service "$R/etc/systemd/system/sysinit.target.wants/a3-wifi.service"
echo "a3-wifi.service installed (CONSYS modules + WiFi function-on)"

# The userspace half of the stock stack: wmt_loader + wmt_launcher replacement.
# Built here when a Go toolchain is present (the source is Tools/a3wcn), otherwise
# the prebuilt aarch64 binary is used.
A3WCN_SRC="$SELF_ROOT/Tools/a3wcn"
A3WCN_BIN="$STAGE/a3wcn"
build_a3wcn() {
  command -v go >/dev/null 2>&1 || return 1
  ( cd "$A3WCN_SRC" && GOOS=linux GOARCH=arm64 CGO_ENABLED=0 \
      go build -trimpath -ldflags '-s -w' -o "$A3WCN_BIN" . )
}
if [ -d "$A3WCN_SRC" ]; then
  if build_a3wcn; then
    echo "a3wcn built from source"
  elif [ -x "$A3WCN_SRC/a3wcn" ]; then
    cp "$A3WCN_SRC/a3wcn" "$A3WCN_BIN"
    echo "a3wcn: used the prebuilt binary"
  else
    echo "a3wcn: no Go toolchain and no prebuilt binary - WiFi bring-up will not run" >&2
  fi
fi
if [ -f "$A3WCN_BIN" ]; then
  install -D -m 0755 "$A3WCN_BIN" "$R/usr/sbin/a3wcn"
  rm -f "$A3WCN_BIN"
  echo "a3wcn installed to /usr/sbin/a3wcn"
fi

# Per-device WiFi calibration (MAC, country code, TX power table). This is a dump
# of the phone's own nvdata partition - it is NOT shipped in the repository, both
# because it is device specific and because it carries the device MAC. Drop it in
# Platform/OPPO/A3Pkg/Firmware/APRDEB_WIFI (1026 bytes) to have it installed;
# without it the driver still connects, with a default MAC and power table.
if [ -f "$SELF_ROOT/Platform/OPPO/A3Pkg/Firmware/APRDEB_WIFI" ]; then
  install -D -m 0644 "$SELF_ROOT/Platform/OPPO/A3Pkg/Firmware/APRDEB_WIFI" \
    "$R/lib/firmware/APRDEB_WIFI"
  echo "a3wcn: NVRAM image installed"
else
  echo "a3wcn: no APRDEB_WIFI image - the WLAN driver will use a default MAC"
fi
sync
echo "done. GRUB entry: devicetree /boot/a3.dtb ; linux /boot/Image root=PARTUUID=..."
INSTALL
chmod +x "$STAGE/install.sh"

# WiFi firmware: the driver asks request_firmware() for these and the
# vendor partition is gone on this device, so ship them with the bundle.
if [ -d "$SELF_ROOT/Platform/OPPO/A3Pkg/Firmware" ]; then
  mkdir -p "$STAGE/firmware"
  cp "$SELF_ROOT"/Platform/OPPO/A3Pkg/Firmware/* "$STAGE/firmware/" 2>/dev/null || true
  # Only the vendor names are shipped. Earlier this copied WIFI_RAM_CODE_6759 to
  # WIFI_RAM_CODE_soc1_0{.bin} for a gen4m experiment; the gen3 driver we build asks
  # for the 6759 name (device log: "Open FW image /lib/firmware/WIFI_RAM_CODE_6759
  # success"), so the two extra copies were 960 KB of dead weight in every bundle.
  echo "   packaged $(ls "$STAGE/firmware" | tr '\n' ' ')"
fi

TAR="$OUT/a3-kernel-boot.tar.gz"
# Normalise ownership and timestamps: the device clock can lag the CI runner,
# and tar then prints "time stamp ... is N s in the future" for every file.
# A fixed mtime also makes the tarball reproducible.
tar -C "$STAGE" --mtime=@0 --owner=0 --group=0 --numeric-owner --sort=name \
    -czf "$TAR" .
echo "== packaged: $TAR =="
ls -lh "$TAR"
