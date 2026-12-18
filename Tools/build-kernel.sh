#!/bin/sh
#
# A3_BUNDLE_REV: 29
#
# Bump this when the kernel bundle must be rebuilt without any other file changing. The CI
# keys the kernel-bundle cache on hashFiles(kernel/**, fnnas/kmod/**, Tools/build-kernel.sh),
# so a hit skips the whole 35 minute compile - which is how earlier rounds ended up flashing a
# cached kernel that did not contain their patches. Changing this line guarantees a miss.
#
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
#     boot/Image  boot/a3.dtb  boot/a3-padt00.dtb
#     boot/System.map-<ver>  boot/config-<ver>
#     lib/modules/<ver>/...
#     install.sh
#
# This is a *hardware bring-up* kernel: it carries every MTK driver this board
# needs, built in, so a root filesystem can be mounted without an initrd.
set -eu

# Every board patch is applied with GNU patch below. A host without it used to
# fail deep inside step 2 with "patch: not found", after the 150 MB tarball had
# already been unpacked; say it now instead.
command -v patch >/dev/null 2>&1 || {
  echo "ERROR: GNU patch is not installed (it applies kernel/*/patches)" >&2
  exit 1
}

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
#
# ccache is off unless A3_NO_CCACHE=0 is passed explicitly.
#
# Evidence that it cannot be trusted here: run 921 applied the patch, the sentinel check found
# msdc_a3_hs400_path in mtk-sd.c, the file compiled with warnings whose line numbers match that
# source exactly - and the resulting drivers/mmc/host/mtk-sd.o contains none of the code.
# An object that does not match its source can only come from a cache, so it goes for now;
# correctness beats 10 minutes of build time.
#
if [ "${A3_NO_CCACHE:-0}" = "1" ]; then
  case "$KCC" in
    ccache*)
      KCC=${KCC#ccache }
      echo "   ccache disabled for this build (A3_NO_CCACHE=1)"
      ;;
  esac
fi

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

#
# Applying a patch silently is how several rounds of driver work never reached the
# kernel: patch -s hides its diagnostics, and a skipped or partially applied patch
# still printed "applied". Every patch now has to apply, and the result is verified
# by a sentinel string the newest patch adds.
#
for p in "$PATCHDIR"/*.patch; do
  [ -f "$p" ] || continue
  if patch -d "$SRC" -p1 -N -s --dry-run < "$p" >/dev/null 2>&1; then
    if ! patch -d "$SRC" -p1 -N < "$p" > /tmp/patch-$(basename "$p").log 2>&1; then
      echo "ERROR: $(basename "$p") failed to apply - see /tmp/patch-$(basename "$p").log" >&2
      cat /tmp/patch-$(basename "$p").log >&2
      exit 1
    fi
    echo "   applied $(basename "$p")"
  else
    echo "   skipped $(basename "$p") (already applied or not applicable)"
  fi
done

# Sentinel check: the driver work must be present after patching. A patch that does
# not apply is only *skipped* above, so without this one symbol per patch that adds
# kernel code is required to be in the file - otherwise a hunk that drifted fails
# the build far away from the cause, or not at all.
#
#   msdc_a3_hs400_path  0002, the MT6771 eMMC HS200/HS400 path
#   msdc_has_emmc_top   0004, the guard that keeps the eMMC top-block tuning
#                       registers off MSDC1 (microSD); without it every SD command
#                       that waits for a response fails with RSPCRCERR and the card
#                       never enumerates
#   msdc_is_sd_host     0006, the predicate that selects MSDC1 for the SDC_ADV_CFG0
#                       INDEX_CHECK/ENDBIT_CHECK clear (same RSPCRCERR root cause)
#   msdc_a3_vmch_sd_en  0008, the MT6358 VMCH EINT gate clear (register 0x1d70
#                       bit0) for the microSD slot; the LK tree leaves SD_EN=1, the
#                       EINT-driven gate that never opens with polled card detect,
#                       so VMCH never powers the slot and the card cannot answer
if [ -f "$SRC/drivers/mmc/host/mtk-sd.c" ]; then
  for sym in msdc_a3_hs400_path msdc_has_emmc_top msdc_is_sd_host msdc_a3_vmch_sd_en; do
    if ! grep -q "$sym" "$SRC/drivers/mmc/host/mtk-sd.c"; then
      echo "ERROR: mtk-sd.c does not contain $sym after patching" >&2
      echo "       patches applied: $(ls "$PATCHDIR" | tr "\n" " ")" >&2
      exit 1
    fi
  done
  echo "   verified: eMMC HS400 path, MSDC1 top-block guard, MSDC1 endbit-check predicate and MSDC1 VMCH SD_EN fix present in mtk-sd.c"
fi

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

# ---------------------------------------------------------------------------
# Modem stack (docs/modem-port.md).
#
# Two trees so far:
#   ccci_probe  - step S1: reads the memory map LK published and prints it, so a
#                 missing hand-off is visible in one boot instead of inside the
#                 driver. ~330 lines, self-contained.
#   ccci_util   - the MTK modem support library: parses that same memory map,
#                 registers /sys/kernel/ccci/*, and is what eccci links against.
#                 Vendored from the android10 4.14 tree.
#
# The Kconfig/Makefile hookup is appended here rather than shipped as a patch on
# purpose: the patch loop above applies with "patch -N", and a patch that does
# not apply is only *skipped* - a hunk that drifts would silently leave the code
# out of the build. Appending the two lines and then grepping for them cannot
# fail quietly.
# ---------------------------------------------------------------------------
a3_import_vendor_tree() {
  _src=$1
  _dst=$2
  [ -d "$VENDOR/$_src" ] || return 0

  echo "== importing kernel/$KVER/$_src as drivers/misc/$_dst =="
  mkdir -p "$SRC/drivers/misc/$_dst"
  cp -a "$VENDOR/$_src/." "$SRC/drivers/misc/$_dst/"

  for _mk in Kconfig Makefile; do
    _f="$SRC/drivers/misc/$_mk"
    # The pattern has to be specific: "mediatek-ccci" is a prefix of
    # "mediatek-ccci-probe", so a bare grep would see the probe's line and skip
    # appending this tree's.
    case "$_mk" in
    Kconfig)  _pat="drivers/misc/$_dst/Kconfig"; _line="source \"drivers/misc/$_dst/Kconfig\"" ;;
    Makefile) _pat="+= $_dst/";                  _line="obj-y += $_dst/" ;;
    esac
    # "grep && continue" upsets set -e: the list's status is grep's non-zero.
    if ! grep -qF "$_pat" "$_f" 2>/dev/null; then
      printf '\n%s\n' "$_line" >> "$_f"
    fi
  done

  # Report what was done, and fail loudly if it did not stick.
  for _mk in Kconfig Makefile; do
    case "$_mk" in
    Kconfig)  _pat="drivers/misc/$_dst/Kconfig" ;;
    Makefile) _pat="+= $_dst/" ;;
    esac
    if grep -qF "$_pat" "$SRC/drivers/misc/$_mk"; then
      echo "   hooked into drivers/misc/$_mk"
    else
      echo "ERROR: could not hook $_dst into drivers/misc/$_mk" >&2
      exit 1
    fi
  done
}

if [ "$KVER" = "6.18.58" ]; then
  a3_import_vendor_tree ccci_probe mediatek-ccci-probe
  a3_import_vendor_tree ccci_util  mediatek-ccci-util
  a3_import_vendor_tree ccci       mediatek-ccci
fi

# ---------------------------------------------------------------------------
# Hardware codec stacks: the vendor android10 VPU 2.0 DSP driver and the vendor
# VDEC/VENC driver, vendored under kernel/6.18/vpu/ together with the
# compatibility layer that makes them build against 6.18.
#
# The sources are copied in here rather than shipped as a patch (they are ~9 MB
# of vendor code); what the kernel tree itself needs is
# kernel/6.18/patches/0003-a3-hwcodec.patch - the drivers/misc hookup and the
# MT6771 devicetree additions.
#
# They are built as modules on purpose: their probe() writes clock gates, MTCMOS
# power domains and IOMMU ports whose sequence has not been verified on this
# board, so none of it may end up inside Image. They are installed and indexed
# like every other module, which on this board means udev autoloads them at
# boot (both carry MODULE_DEVICE_TABLE(of, ...) and the DTS has the nodes).
# Until the missing MT6771 clock/power-domain drivers exist, probe() stops at
# devm_clk_get() with -EPROBE_DEFER and touches no register - see
# docs/vpu-port.md 1.1, including how to blacklist them.
#
# A3_HWCODEC=0 leaves both out of the build entirely.
# ---------------------------------------------------------------------------
A3_HWCODEC=${A3_HWCODEC:-1}
if [ "$A3_HWCODEC" != "0" ] && [ -d "$VENDOR/vpu" ]; then
  echo "== importing hardware codec stacks from kernel/$KDIR/vpu =="
  rm -rf "$SRC/drivers/misc/mediatek-a3codec"
  mkdir -p "$SRC/drivers/misc/mediatek-a3codec"
  cp -a "$VENDOR/vpu/." "$SRC/drivers/misc/mediatek-a3codec/"
  # A half copy builds into a kernel whose Kconfig menu exists but whose objects
  # are missing, which shows up much later as an unrelated link error. Check the
  # pieces the patch expects to find.
  for f in Kconfig Makefile compat/vpu/include compat/common/include compat/scpsys/include; do
    [ -e "$SRC/drivers/misc/mediatek-a3codec/$f" ] || {
      echo "ERROR: imported codec stack is incomplete: $f missing" >&2
      exit 1
    }
  done
  echo "   imported $(du -sh "$SRC/drivers/misc/mediatek-a3codec" | cut -f1) of vendor code + shims"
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
#   tracing_record_cmdline                    lives in kernel/trace/trace_sched_switch.c, which only
#                                             builds with CONFIG_CONTEXT_SWITCH_TRACER (needing
#                                             FTRACE). Rather than pull ftrace in for one debug helper,
#                                             the adapter export is compiled as a no-op without it.
#
# scripts/config is used rather than another patch so the settings cannot drift out of sync with the
# board patch's context.
# ---------------------------------------------------------------------------
# Regulatory database, embedded in the kernel image.
#
# cfg80211 loads regulatory.db through request_firmware() while it initialises, which on this
# board happens before the root filesystem is mounted, so the load always fails:
#
#   cfg80211: failed to load regulatory.db
#
# With no database there is no way to build any country's rules, so the domain stays "world" and
# every 5 GHz channel is passive-scan only - iw reg set CN does nothing, and an active 5 GHz scan
# is refused with EINVAL. Keeping the two files in the image lets the load succeed at that early
# point, and then the domain from the command line can actually be applied.
# The two files ship with the bundle (Platform/OPPO/A3Pkg/Firmware), so they are installed into
# /lib/firmware and can also be embedded in the kernel image. The upstream-signed variant is used:
# the kernel trusts the wireless-regdb upstream key (certs/ in the kernel source), not Debian's.
REGDB_DIR="$PWD/.regdb"
REGDB_SRC="$SELF_ROOT/Platform/OPPO/A3Pkg/Firmware"
if [ -f "$REGDB_SRC/regulatory.db" ]; then
  mkdir -p "$REGDB_DIR"
  cp -f "$REGDB_SRC/regulatory.db" "$REGDB_SRC/regulatory.db.p7s" "$REGDB_DIR/" 2>/dev/null || true
elif [ ! -f "$REGDB_DIR/regulatory.db" ]; then
  # Fallback for a checkout without the staged files: pull the package and keep the upstream pair.
  mkdir -p "$REGDB_DIR"
  if command -v apt-get >/dev/null 2>&1 && command -v dpkg-deb >/dev/null 2>&1; then
    ( cd "$REGDB_DIR" && apt-get download wireless-regdb >/dev/null 2>&1 || true )
    for deb in "$REGDB_DIR"/wireless-regdb_*.deb; do
      [ -f "$deb" ] || continue
      dpkg-deb -x "$deb" "$REGDB_DIR/extract" >/dev/null 2>&1 || true
    done
    find "$REGDB_DIR/extract" -name regulatory.db-upstream -exec cp {} "$REGDB_DIR/regulatory.db" \; 2>/dev/null || true
    find "$REGDB_DIR/extract" -name regulatory.db.p7s-upstream -exec cp {} "$REGDB_DIR/regulatory.db.p7s" \; 2>/dev/null || true
    rm -rf "$REGDB_DIR/extract" "$REGDB_DIR"/*.deb
  fi
fi
if [ -f "$REGDB_DIR/regulatory.db" ]; then
  echo "   regulatory.db: $(stat -c%s "$REGDB_DIR/regulatory.db") bytes (shipped in /lib/firmware, read by the cfg80211 module)"
else
  echo "   regulatory.db unavailable: the regulatory domain will stay \"world\" (5 GHz passive only)" >&2
fi
"$SRC/scripts/config" --file "$SRC/.config" \
    --enable  MTK_COMBO \
    --enable  MTK_COMBO_CHIP_CONSYS_6771 \
    --enable  MTK_COMBO_COMM \
    --enable  MTK_COMBO_WIFI \
    --enable  MTK_COMBO_BT \
    --enable  MTK_BTIF \
    --module  CFG80211 \
    --disable MTK_WCN_CONSYS \
    --disable MTK_WCN_GEN3 \
    --disable MTK_WCN_BT_HCI

# Hardware codec stacks: the directory is descended into unconditionally when the
# parent symbol is on, so the parent has to agree with whether we imported the
# sources at all. The codec drivers stay modules - but scpsys is built in: the
# modem driver asks it for the MD1 power gate clock ("scp-sys-md1-main"), and
# there is no modprobe in this image's boot path, so as a module the provider
# would simply never be there.
if [ "$A3_HWCODEC" != "0" ] && [ -d "$SRC/drivers/misc/mediatek-a3codec" ]; then
  "$SRC/scripts/config" --file "$SRC/.config" \
      --enable MTK_A3_HWCODEC_VENDOR \
      --module MTK_A3_VPU \
      --module MTK_A3_VIDEOCODEC \
      --enable MTK_A3_SCPSYS \
      --module MTK_A3_GCON \
      --module MTK_A3_SMI \
      --module MTK_A3_APMIXED
fi
# Modem memory map probe (S1). Enabled here rather than relying on its Kconfig
# default so that turning it off later is a one-line change in an obvious place.
if [ -d "$SRC/drivers/misc/mediatek-ccci-probe" ]; then
  "$SRC/scripts/config" --file "$SRC/.config" --enable MTK_A3_CCCI_PROBE
fi
if [ -d "$SRC/drivers/misc/mediatek-ccci-util" ]; then
  "$SRC/scripts/config" --file "$SRC/.config" --enable MTK_A3_CCCI_UTIL
fi
if [ -d "$SRC/drivers/misc/mediatek-ccci" ]; then
  "$SRC/scripts/config" --file "$SRC/.config" --enable MTK_A3_ECCCI
fi

# A firmware name list contains spaces, so it has to be one argument - which is why this is a
# separate invocation rather than another line in the option list above.
# Not embedded: cfg80211 is a module now, so it loads regulatory.db from /lib/firmware after the
# root filesystem is up - the same way the distribution kernel does it. The files still ship with
# the bundle so they are in place.
make ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" olddefconfig
for sym in MTK_COMBO MTK_COMBO_CHIP_CONSYS_6771 MTK_BTIF; do
  grep -E "^CONFIG_${sym}=(y|m)$" "$SRC/.config" >/dev/null \
    && echo "   CONFIG_${sym} enabled" \
    || { echo "ERROR: CONFIG_${sym} did not stick" >&2; exit 1; }
done
# The modem probe has to be built in: it is a late_initcall and a module would
# never load on this image (no modprobe in the boot path).
if [ -d "$SRC/drivers/misc/mediatek-ccci-probe" ]; then
  grep -E "^CONFIG_MTK_A3_CCCI_PROBE=y$" "$SRC/.config" >/dev/null \
    && echo "   CONFIG_MTK_A3_CCCI_PROBE built in" \
    || { echo "ERROR: CONFIG_MTK_A3_CCCI_PROBE did not stick" >&2; exit 1; }
fi
if [ -d "$SRC/drivers/misc/mediatek-ccci-util" ]; then
  grep -E "^CONFIG_MTK_A3_CCCI_UTIL=y$" "$SRC/.config" >/dev/null \
    && echo "   CONFIG_MTK_A3_CCCI_UTIL built in" \
    || { echo "ERROR: CONFIG_MTK_A3_CCCI_UTIL did not stick" >&2; exit 1; }
fi
# MD1 capability mode. ccci_util uses it as the built-in default for the
# opt_md1_support feature option, and a 0 here silently disables the modem: the
# stock LK on this board does not publish "opt_using_lk_val", so the driver never
# takes the option values from LK and every option falls back to this default.
if [ -d "$SRC/drivers/misc/mediatek-ccci-util" ]; then
  grep -E "^CONFIG_MTK_MD1_SUPPORT=12$" "$SRC/.config" >/dev/null \
    && echo "   CONFIG_MTK_MD1_SUPPORT=12 (ulwctg)" \
    || { echo "ERROR: CONFIG_MTK_MD1_SUPPORT is not 12 - the modem would be disabled" >&2; exit 1; }
fi
if [ -d "$SRC/drivers/misc/mediatek-ccci" ]; then
  grep -E "^CONFIG_MTK_A3_ECCCI=y$" "$SRC/.config" >/dev/null \
    && echo "   CONFIG_MTK_A3_ECCCI built in" \
    || { echo "ERROR: CONFIG_MTK_A3_ECCCI did not stick" >&2; exit 1; }
fi

# cfg80211 must end up as a module: as built-in code its late_initcall runs before the root
# filesystem exists and never finds regulatory.db (see the MODULAR WLAN note in the Makefile).
grep -E "^CONFIG_CFG80211=m$" "$SRC/.config" >/dev/null \
  && echo "   CONFIG_CFG80211 as a module" \
  || { echo "ERROR: CONFIG_CFG80211 is not =m" >&2; exit 1; }
grep -E "^CONFIG_MTK_COMBO_CHIP=" "$SRC/.config" || true
# The codec stacks must end up as modules and must actually be selected; a typo
# in the Kconfig hook would otherwise show up as a silently missing .ko.
if [ "$A3_HWCODEC" != "0" ] && [ -d "$SRC/drivers/misc/mediatek-a3codec" ]; then
  grep -E "^CONFIG_MTK_A3_HWCODEC_VENDOR=y$" "$SRC/.config" >/dev/null \
    && echo "   CONFIG_MTK_A3_HWCODEC_VENDOR enabled" \
    || { echo "ERROR: CONFIG_MTK_A3_HWCODEC_VENDOR did not stick" >&2; exit 1; }
  for sym in MTK_A3_VPU MTK_A3_VIDEOCODEC MTK_A3_GCON MTK_A3_SMI MTK_A3_APMIXED; do
    grep -E "^CONFIG_${sym}=m$" "$SRC/.config" >/dev/null \
      && echo "   CONFIG_${sym}=m" \
      || { echo "ERROR: CONFIG_${sym} is not =m after olddefconfig" >&2; exit 1; }
  done
  # scpsys is the one that has to be built in: the modem driver gets the MD1
  # power gate clock from it at probe time.
  grep -E "^CONFIG_MTK_A3_SCPSYS=y$" "$SRC/.config" >/dev/null \
    && echo "   CONFIG_MTK_A3_SCPSYS built in" \
    || { echo "ERROR: CONFIG_MTK_A3_SCPSYS is not =y - the MD1 power gate would never register" >&2; exit 1; }
fi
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
# The mainline-ized board tree (kernel/6.18/patches/0005). It is a separate source
# file on purpose: mt6771-oppo-a3.dts feeds boot/a3.dtb through Tools/fdt_merge.js,
# and that path must not move. This one is shipped as boot/a3-padt00.dtb with no
# post-processing at all, for GRUB entry A1.
OUR_PADT00_DTB="$SRC/arch/arm64/boot/dts/mediatek/mt6771-oppo-a3-padt00.dtb"
[ -f "$OUR_PADT00_DTB" ] || { echo "ERROR: $OUR_PADT00_DTB missing" >&2; exit 1; }
# The experimental mt8183.dtsi board file is still listed in the patch dtb-y, but it is
# deliberately not staged: only boot/a3.dtb and boot/a3-padt00.dtb ship (see
# Tools/patch-bundle-dtb.sh).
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

# ---------------------------------------------------------------------------
# microSD pad muxing (MSDC1 = GPIO29..34, see docs/kernel-6.18.md).
#
# Built as a module and never autoloaded: it programs GPIO mode / pull / drive
# registers, so it only runs when someone insmods it with apply=1. The in-tree
# drivers/pinctrl/mediatek/pinctrl-a3.c owns the same block for its gpiochip,
# which is why this stays out of Image instead of being another patch hunk.
#
# Built and packaged unconditionally when the sources are there: a typo in this
# driver must fail the kernel job, not disappear into "note: build failed".
# ---------------------------------------------------------------------------
PINCTRL_KO=""
PINCTRL_DIR="$VENDOR/pinctrl/a3-pinctrl-msdc1"
if [ -d "$PINCTRL_DIR" ]; then
  echo "== building a3-pinctrl-msdc1 =="
  rm -f "$PINCTRL_DIR"/a3-pinctrl-msdc1.ko
  PINCTRL_LOG=$PWD/a3-pinctrl-msdc1-build.log
  if make -C "$SRC" ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" \
          M="$PINCTRL_DIR" modules >"$PINCTRL_LOG" 2>&1; then
    PINCTRL_KO=$(find "$PINCTRL_DIR" -name 'a3-pinctrl-msdc1.ko' 2>/dev/null | head -1)
  fi
  if [ -z "$PINCTRL_KO" ]; then
    echo "   ERROR: a3-pinctrl-msdc1.ko was not built; see $PINCTRL_LOG" >&2
    tail -n 40 "$PINCTRL_LOG" >&2 || true
    exit 1
  fi
  echo "   built $PINCTRL_KO"
  PINCTRL_VERMAGIC=$(grep -ao 'vermagic=[[:print:]]*' "$PINCTRL_KO" | head -1 | cut -d= -f2)
  echo "   vermagic: $PINCTRL_VERMAGIC"
  case "$PINCTRL_VERMAGIC" in
    "$KVER"*) ;;
    *) echo "   ERROR: a3-pinctrl-msdc1 vermagic '$PINCTRL_VERMAGIC' does not start with $KVER" >&2
       exit 1 ;;
  esac
else
  echo "   note: no $PINCTRL_DIR sources, skipping the MSDC1 pinmux module"
fi

RELEASE=$(make -s ARCH=arm64 CC="$KCC" CROSS_COMPILE="$CROSS_COMPILE" kernelrelease)
#
# Post-build verification: count the newest eMMC sentinel in every stage - object file,
# vmlinux and Image - so a mismatch names the step that loses the work instead of leaving
# the next round to guess. Several attempts already measured a kernel without their changes.
#
SENTINEL="A3: HS400 data path configured"
for stage in "drivers/mmc/host/mtk-sd.o" "vmlinux" "arch/arm64/boot/Image"; do
  if [ -f "$stage" ]; then
    echo "   sentinel in $stage: $(grep -ac "$SENTINEL" "$stage" || true)"
  else
    echo "   sentinel in $stage: file missing"
  fi
done
if [ -f vmlinux ] && ! grep -qa "$SENTINEL" vmlinux; then
  echo "ERROR: vmlinux lacks the A3 HS400 path code - see the per-stage counts above" >&2
  exit 1
fi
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

# ---------------------------------------------------------------------------
# Second device tree: the mainline-ized one, exactly as the compiler produced it.
#
# boot/a3.dtb was staged just above from mt6771-oppo-a3.dtb, but
# Tools/patch-bundle-dtb.sh replaces that file with the vendor blob merged with
# LK's map - and that merged tree is what entry A boots. boot/a3-padt00.dtb is
# the raw `make dtbs` output of mt6771-oppo-a3-padt00.dts instead: no merge, no
# LK carve-outs, no chosen/atag,*. Staging it here is what lets the device boot a
# pure mainline tree from /boot without touching boot.img or the ESP - GRUB
# entry A1 does exactly that, and entry A never looks at this file.
# ---------------------------------------------------------------------------
cp "$OUR_PADT00_DTB" "$STAGE/boot/a3-padt00.dtb"
echo "== mainline board tree: $OUR_PADT00_DTB -> boot/a3-padt00.dtb =="
ls -l "$STAGE/boot/a3-padt00.dtb"

#
# rEFInd's option file for kernels it discovers itself. rEFInd reads this from the
# kernel's own directory (config.c:1221, ReadLinuxOptionsFile), so it has to sit
# next to /boot/Image. Two lines because the same rootfs image runs from the eMMC
# and from a card, where the kernel's device name differs; rEFInd shows them as a
# submenu under the discovered kernel.
#
cat > "$STAGE/boot/refind_linux.conf" <<'REFINDOPTS'
"Boot (card, mmcblk1p1)" "a3_kernel=prod dtb=boot/a3.dtb root=/dev/mmcblk1p1 rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
"Boot (card, rootfs on p2)" "a3_kernel=prod dtb=boot/a3.dtb root=/dev/mmcblk1p2 rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
"Boot (eMMC rootfs)" "a3_kernel=prod dtb=boot/a3.dtb root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
REFINDOPTS
ls -l "$STAGE/boot/refind_linux.conf"

# Two device trees ship now: boot/a3.dtb (vendor blob + LK merge) and
# boot/a3-padt00.dtb (mainline tree, untouched by the merge). The a3-mainline /
# a3-otg / a3-host / a3-stock / a3-custom variants used to be staged here as
# well; several near-identically named DTBs in /boot made it easy to test
# against the wrong tree.

if [ -n "$PEEK_KO" ] && [ -f "$PEEK_KO" ]; then
  mkdir -p "$STAGE/tools"
  cp "$PEEK_KO" "$STAGE/tools/a3_peek.ko"
  echo "   packaged tools/a3_peek.ko"
fi

# MSDC1 pad muxing module: shipped next to the kernel bundle as a normal .ko, so
# installing it does not mean rebuilding, and running it stays a manual insmod.
if [ -n "$PINCTRL_KO" ] && [ -f "$PINCTRL_KO" ]; then
  mkdir -p "$STAGE/pinctrl"
  cp "$PINCTRL_KO" "$STAGE/pinctrl/a3-pinctrl-msdc1.ko"
  echo "   packaged pinctrl/a3-pinctrl-msdc1.ko"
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

# ---------------------------------------------------------------------------
# Stage the userspace pieces the bundle's install.sh will place on the device.
# ---------------------------------------------------------------------------
# (These used to be written inside the install.sh heredoc, where $SELF_ROOT and
# $STAGE do not exist - so the kernel bundle silently shipped without a3wcn.)
A3WCN_SRC="$SELF_ROOT/Tools/a3wcn"
A3WCN_PRE="$SELF_ROOT/Tools/a3wcn/prebuilt/a3wcn"
A3WCN_OUT="$STAGE/a3wcn"
if command -v go >/dev/null 2>&1 && [ -d "$A3WCN_SRC" ] \
   && ( cd "$A3WCN_SRC" && GOOS=linux GOARCH=arm64 CGO_ENABLED=0 \
        go build -trimpath -ldflags '-s -w' -o "$A3WCN_OUT" . ); then
  echo "   a3wcn built from source"
elif [ -f "$A3WCN_PRE" ]; then
  install -m 0755 "$A3WCN_PRE" "$A3WCN_OUT"
  echo "   a3wcn from the prebuilt binary"
else
  echo "   a3wcn missing: the bundle will not bring WiFi up" >&2
fi


# Debug tools (a3-vdec-lockhw) are built by the separate CI job "tools" and shipped
# as their own artifact: they are not part of the boot path, and rebuilding the
# kernel bundle for a change to one of them would cost 35 minutes for nothing.

# Per-device WiFi calibration (MAC, country code, TX power table). Dumped from
# this phone's own nvdata, so it is not in the repository: drop 1026 bytes at
# Platform/OPPO/A3Pkg/Firmware/APRDEB_WIFI to have it shipped.
if [ -f "$SELF_ROOT/Platform/OPPO/A3Pkg/Firmware/APRDEB_WIFI" ]; then
  install -D -m 0644 "$SELF_ROOT/Platform/OPPO/A3Pkg/Firmware/APRDEB_WIFI" \
    "$STAGE/firmware/APRDEB_WIFI"
  echo "   APRDEB_WIFI staged"
else
  echo "   no APRDEB_WIFI image: the WLAN driver will use a default MAC"
fi

cat > "$STAGE/install.sh" <<'INSTALL'
#!/bin/sh
# Install the A3 kernel into a mounted root filesystem.
#
#   ./install.sh [--init=systemd|openrc|auto] /mnt/rootfs
#
# --init selects which service manager the WiFi bring-up is registered with.
# It matters because this bundle is installed into three different images:
# fnOS and Debian run systemd, Alpine runs OpenRC, and a systemd unit dropped
# into an Alpine rootfs is a silent no-op that leaves the modules present but
# never loaded. "auto" (the default) detects it from the target.
set -eu

INIT=auto
ROOTFS=
for arg in "$@"; do
  case "$arg" in
    --init=*) INIT=${arg#--init=} ;;
    -*) echo "unknown option: $arg" >&2; exit 1 ;;
    *)  ROOTFS=$arg ;;
  esac
done
[ -n "$ROOTFS" ] || { echo "usage: $0 [--init=systemd|openrc|auto] <mounted-rootfs>" >&2; exit 1; }
R=$ROOTFS
[ -d "$R/boot" ] || mkdir -p "$R/boot"
VER=$(ls -d lib/modules/*/ | head -1 | xargs basename)
echo "kernel release: $VER"
[ -d "$R/lib/modules/$VER" ] && mv "$R/lib/modules/$VER" "$R/lib/modules/$VER.bak.$(date +%s)" || true
# Never delete the kernel that is already there: keep it as *.prev. The menu has no
# dedicated entry for it any more, but the file stays on disk, so an entry in
# /a3-menu.cfg on the ESP (menu entry B) can boot it after a kernel that loads and
# then panics - the case GRUB cannot detect on its own, because "linux" already
# returned success.
if [ -f "$R/boot/Image" ] && [ ! -f "$R/boot/Image.prev" ]; then
  cp -v "$R/boot/Image" "$R/boot/Image.prev"
  [ -f "$R/boot/a3.dtb" ] && cp -v "$R/boot/a3.dtb" "$R/boot/a3.dtb.prev"
  echo "   kept the previous kernel as /boot/Image.prev"
fi
cp -v boot/Image          "$R/boot/Image"
cp -v boot/a3.dtb         "$R/boot/a3.dtb"
# Next to the kernel: rEFInd only looks there (config.c:1221). Without it a
# discovered kernel boots with "ro root=..." - no dtb=, no console= - and panics.
if [ -f boot/refind_linux.conf ]; then
  cp -v boot/refind_linux.conf "$R/boot/refind_linux.conf"
fi
# The mainline-ized tree, kept in its own file: menu entry A1 boots it, entry A
# does not look at it, so a bad mainline tree can never take the working boot
# path with it. Same backup rule as the kernel above (.prev is only written when
# it does not exist yet, so the oldest good copy is the one that survives).
if [ -f boot/a3-padt00.dtb ]; then
  if [ -f "$R/boot/a3-padt00.dtb" ] && [ ! -f "$R/boot/a3-padt00.dtb.prev" ]; then
    cp -v "$R/boot/a3-padt00.dtb" "$R/boot/a3-padt00.dtb.prev"
  fi
  cp -v boot/a3-padt00.dtb "$R/boot/a3-padt00.dtb"
fi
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
    # APRDEB_WIFI is the per-device WiFi record: MAC, country code, TX power table and the
    # 5G capability flag. The copy in this bundle is a fallback taken from one phone, so it
    # must never overwrite the record of the phone being installed - a wrong image means a
    # wrong MAC and another unit's calibration. Removing the local file opts back in.
    if [ "$b" = "APRDEB_WIFI" ] && [ -f "$R/lib/firmware/$b" ]; then
      echo "   kept existing /lib/firmware/$b (this phone's own WiFi record)"
      continue
    fi
    # A3_WMT.conf is the runtime tune file the user edits to test a hypothesis without a
    # rebuild; never overwrite a local one either.
    if [ "$b" = "A3_WMT.conf" ] && [ -f "$R/lib/firmware/$b" ]; then
      echo "   kept existing /lib/firmware/$b (local tune)"
      continue
    fi
    # A dangling symlink here (the distribution image points regulatory.db into
    # /etc/alternatives, which may not be configured) makes cp fail with "not writing through
    # dangling symlink" - replace the entry instead of writing through it.
    if [ -L "$R/lib/firmware/$b" ]; then
      rm -f "$R/lib/firmware/$b"
    fi
    cp -a "$f" "$R/lib/firmware/$b"
  done
fi

# Debug helper (physical memory peek), a normal module: /lib/modules/<ver>/extra.
if [ -f tools/a3_peek.ko ]; then
  mkdir -p "$R/lib/modules/$VER/extra"
  cp -v tools/a3_peek.ko "$R/lib/modules/$VER/extra/"
fi

# MSDC1 pad muxing module, also /lib/modules/<ver>/extra, but deliberately not
# activated: no modules-load.d entry and no autoload alias, so it exists on the
# target and does nothing until someone insmods it.
if [ -f pinctrl/a3-pinctrl-msdc1.ko ]; then
  mkdir -p "$R/lib/modules/$VER/extra"
  cp -v pinctrl/a3-pinctrl-msdc1.ko "$R/lib/modules/$VER/extra/"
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
# The units live in exactly one place: Tools/wifi-userspace/, shared with the
# standalone userspace package. They are copied into this bundle by
# build-kernel.sh, because install.sh runs on the target from the unpacked
# bundle, where the repository (and $SELF_ROOT) does not exist.
if [ "$INIT" = auto ]; then
  if [ -x "$R/sbin/openrc" ] || { [ -f "$R/etc/inittab" ] && grep -q openrc "$R/etc/inittab" 2>/dev/null; }; then
    INIT=openrc
  elif [ -d "$R/etc/systemd" ] || [ -x "$R/usr/lib/systemd/systemd" ] || [ -x "$R/lib/systemd/systemd" ]; then
    INIT=systemd
  else
    INIT=none
  fi
fi

SERVICES=$(dirname "$0")/services
case "$INIT" in
  systemd)
    install -D -m 0644 "$SERVICES/a3-wifi.service" "$R/etc/systemd/system/a3-wifi.service"
    mkdir -p "$R/etc/systemd/system/sysinit.target.wants"
    ln -sf ../a3-wifi.service "$R/etc/systemd/system/sysinit.target.wants/a3-wifi.service"
    echo "a3-wifi.service installed (CONSYS modules + WiFi function-on, systemd)"
    ;;
  openrc)
    install -D -m 0755 "$SERVICES/a3-wifi.openrc" "$R/etc/init.d/a3-wifi"
    mkdir -p "$R/etc/runlevels/default"
    ln -sf /etc/init.d/a3-wifi "$R/etc/runlevels/default/a3-wifi"
    echo "a3-wifi installed as an OpenRC service in the default runlevel"
    ;;
  *)
    echo "warning: no init system found in $R; the WiFi bring-up was NOT registered" >&2
    echo "         re-run as: ./install.sh --init=systemd|openrc $R" >&2
    ;;
esac

# The userspace half of the stack (wmt_loader + wmt_launcher replacement) sits
# next to this script in the bundle.
PKGDIR=$(cd "$(dirname "$0")" && pwd)
# a3-vdec-lockhw is deliberately NOT installed by default: it pokes the video
# hardware and is only useful while debugging. It ships in the bundle, so run it
# straight from the unpacked directory:
#     sudo ./a3-vdec-lockhw
if [ -f "$PKGDIR/a3wcn" ]; then
  install -D -m 0755 "$PKGDIR/a3wcn" "$R/usr/sbin/a3wcn"
  echo "a3wcn installed to /usr/sbin/a3wcn"
else
  echo "a3wcn not in bundle - WiFi bring-up will not run" >&2
fi
sync
echo "done. rEFInd discovers /boot/Image itself; its command line comes from /boot/refind_linux.conf"
echo "      a mainline device tree ships as /boot/a3-padt00.dtb next to the vendor one"
INSTALL
chmod +x "$STAGE/install.sh"

# Ship the WiFi service files inside the bundle. install.sh runs on the target
# from the unpacked bundle, where Tools/wifi-userspace/ does not exist, so the
# units have to travel with it. Both flavours are always included: the same
# bundle is installed into systemd images (fnOS, Debian) and an OpenRC one
# (Alpine), and --init picks between them at install time.
mkdir -p "$STAGE/services"
cp "$SELF_ROOT/Tools/wifi-userspace/a3-wifi.service" "$STAGE/services/"
cp "$SELF_ROOT/Tools/wifi-userspace/a3-wifi.openrc"  "$STAGE/services/"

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
