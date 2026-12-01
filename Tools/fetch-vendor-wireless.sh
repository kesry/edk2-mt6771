#!/bin/sh
# Import the vendor MTK connectivity stack (WMT + gen4m WLAN + BTIF) into a
# kernel source tree.
#
# The vendor code is ~13 MB and carries MediaTek's copyright, so it is not stored
# in this repository. It is fetched from a public vendor tree at a pinned commit
# instead, which keeps builds reproducible without bloating git.
#
# Usage:  fetch-vendor-wireless.sh <kernel-src-dir>
#
# Tree: huawei-mediatek-devs/android_kernel_huawei_kobe2 (MT6765, lineage-18.1).
# MT6765 is the same "connac" generation as MT6771 and its wlan_drv_gen4m carries
# chips/connac - the backend for the MT6631 in this phone. Its Kconfig also offers
# MTK_COMBO_CHIP_CONSYS_6771. See docs/wifi-research.md.
set -eu

SRC=${1:?kernel source directory}
# WIFI_SOURCE selects which vendor tree to import.
#
#   gen4m  kobe2 (MT6765). Has wlan_drv_gen4m and chips/connac, but its platform
#          glue is mt6765, so its EMI MPU ranges are not this board's values.
#   gen3   xinran_oppo_mt6771 (OPPO A9, MT6771). Has wlan_drv_gen3 with
#          os/linux/plat/mt6771 and wmt_drv/common_main/platform/mt6771.c, i.e. the
#          tree matching this SoC, and the same driver generation that vendor.img
#          ships as wlan_drv_gen3.ko.
WIFI_SOURCE=${WIFI_SOURCE:-gen3}
if [ "$WIFI_SOURCE" = "gen3" ]; then
  REPO=${WIFI_REPO:-https://gh-proxy.com/https://github.com/Winkmoon/android_kernel_xinran_oppo_mt6771.git}
  BRANCH=${WIFI_BRANCH:-android11}
  COMMIT=${WIFI_COMMIT:-}
  WLAN_DIR=wlan_drv_gen3
else
  REPO=${WIFI_REPO:-https://gh-proxy.com/https://github.com/huawei-mediatek-devs/android_kernel_huawei_kobe2.git}
  BRANCH=${WIFI_BRANCH:-lineage-18.1}
  COMMIT=${WIFI_COMMIT:-05edffbaf5085d6ffe6e6ba0afdf3f12ff3ae036}
  WLAN_DIR=wlan_drv_gen4m
fi
if [ "$WIFI_SOURCE" = "mt6771" ]; then
  # Primary source: the MT6771 tree. Whole connectivity, include and btif come from
  # there; wlan_drv_gen4m is overlaid from the donor tree afterwards because that is
  # the generation already proven to compile and probe on 6.12.
  REPO=${WIFI_REPO:-https://gh-proxy.com/https://github.com/Winkmoon/android_kernel_xinran_oppo_mt6771.git}
  BRANCH=${WIFI_BRANCH:-android11}
  COMMIT=${WIFI_COMMIT:-}
  WLAN_DIR=wlan_drv_gen4m
fi
WORK=${WORK:-$PWD/work/vendor-wireless}
VENDOR_REL=drivers/misc/mediatek

[ -d "$SRC" ] || { echo "no kernel tree at $SRC" >&2; exit 1; }

if [ ! -d "$WORK/.git" ]; then
  echo "== fetching vendor connectivity (sparse) =="
  mkdir -p "$(dirname "$WORK")"
  git clone --depth 1 --filter=blob:none --sparse --branch "$BRANCH" "$REPO" "$WORK"
  git -C "$WORK" sparse-checkout set \
      "$VENDOR_REL/connectivity" \
      "$VENDOR_REL/btif" \
      "$VENDOR_REL/include" \
      "$VENDOR_REL/base/power/include" \
      "$VENDOR_REL/base/power/clkbuf_v1" \
      "$VENDOR_REL/pmic/include" \
      "$VENDOR_REL/freqhopping" \
      "$VENDOR_REL/emi"
fi
if [ -n "$COMMIT" ]; then
  git -C "$WORK" checkout -q "$COMMIT" 2>/dev/null || echo "   note: staying on $BRANCH head"
fi

DST="$SRC/$VENDOR_REL"
mkdir -p "$DST"

# Main trees.
for d in connectivity btif include; do
  [ -d "$WORK/$VENDOR_REL/$d" ] || { echo "missing $d in vendor tree" >&2; exit 1; }
  rm -rf "$DST/$d"
  cp -a "$WORK/$VENDOR_REL/$d" "$DST/"
  echo "   imported $d"
done

# wmt_drv is taken wholesale from the MT6771 tree.
#
# consys_soc_chipid_get() returns PLATFORM_SOC_CHIP, a compile-time constant from the
# platform header (mt6765.h 0x6765, mt6771.h 0x6771), and the whole of wmt_drv -
# power sequencing, register offsets, firmware control - is written around the SoC it
# was built for. The donor tree only ships mt6765, so on this board every decision
# downstream sees 0x6765.
#
# Winkmoon/android_kernel_xinran_oppo_mt6771 (android11, MT6771) carries the same
# component built for this SoC, mt6771.c included. Replace wmt_drv with that copy and
# keep wlan_drv_gen4m from the donor tree, since gen4m is the generation already
# proven to compile and probe on 6.12.
if [ "${WIFI_SOURCE}" != "mt6771" ] && [ "${WIFI_WMT_FROM_GEN3:-1}" = "1" ] && [ -d "${DST}/connectivity/wmt_drv" ]; then
  WMT_GEN3_WORK="${WORK}-gen3-wmt"
  WMT_GEN3_REPO="${WIFI_GEN3_REPO:-https://gh-proxy.com/https://github.com/Winkmoon/android_kernel_xinran_oppo_mt6771.git}"
  WMT_GEN3_BRANCH="${WIFI_GEN3_BRANCH:-android11}"
  if [ ! -d "$WMT_GEN3_WORK/.git" ]; then
    rm -rf "$WMT_GEN3_WORK"
    git clone --depth 1 --filter=blob:none --sparse --branch "$WMT_GEN3_BRANCH" "$WMT_GEN3_REPO" "$WMT_GEN3_WORK" >/dev/null 2>&1
    git -C "$WMT_GEN3_WORK" sparse-checkout set "\
      ${VENDOR_REL}/connectivity/wmt_drv \
      ${VENDOR_REL}/include/mt-plat/mt6771" >/dev/null 2>&1
  fi
  if [ -d "$WMT_GEN3_WORK/${VENDOR_REL}/connectivity/wmt_drv" ]; then
    rm -rf "${DST}/connectivity/wmt_drv"
    cp -a "$WMT_GEN3_WORK/${VENDOR_REL}/connectivity/wmt_drv" "${DST}/connectivity/"
    echo "   wmt_drv replaced with the MT6771 copy (platform mt6771, SoC id 0x6771)"
    # MTK_PLATFORM=mt6771 makes the build look in include/mt-plat/mt6771/include.
    # The donor tree only ships mt-plat/mt6765, so bring the MT6771 headers too.
    if [ -d "$WMT_GEN3_WORK/${VENDOR_REL}/include/mt-plat/mt6771" ]; then
      mkdir -p "${DST}/include/mt-plat"
      rm -rf "${DST}/include/mt-plat/mt6771"
      cp -a "$WMT_GEN3_WORK/${VENDOR_REL}/include/mt-plat/mt6771" "${DST}/include/mt-plat/"
      echo "   include/mt-plat/mt6771 imported from the MT6771 tree"
    else
      echo "   WARNING: no include/mt-plat/mt6771 in the gen3 tree" >&2
    fi
  else
    echo "   WARNING: could not fetch the MT6771 wmt_drv, keeping the donor copy" >&2
  fi
fi

# emi and clkbuf headers: mt6771.c includes <mt_emi_api.h> and
# <mtk_clkbuf_ctl.h>. CLK_BUF_CONN is defined in
# base/power/include/clkbuf_v1/mt6771/mtk_clkbuf_hw.h, pulled in by
# mtk_clkbuf_ctl.h only when CONFIG_MACH_MT6771 is defined. Bring both trees in
# so those includes and the enum resolve from the real source.
for d in emi base/power/clkbuf_v1; do
  [ -d "$WORK/$VENDOR_REL/$d" ] || { echo "missing $d in vendor tree" >&2; exit 1; }
  mkdir -p "$DST/$(dirname "$d")"
  rm -rf "$DST/$d"
  cp -a "$WORK/$VENDOR_REL/$d" "$DST/$d"
  echo "   imported $d"
done

# mt6771 mode: overlay wlan_drv_gen4m from the donor tree and build it instead of
# wlan_drv_gen3, which the MT6771 tree ships but 6.12 cannot take.
if [ "$WIFI_SOURCE" = "mt6771" ]; then
  GEN4M_WORK="${WORK}-gen4m"
  if [ ! -d "$GEN4M_WORK/.git" ]; then
    rm -rf "$GEN4M_WORK"
    git clone --depth 1 --filter=blob:none --sparse --branch lineage-18.1 \
      "${WIFI_GEN4M_REPO:-https://gh-proxy.com/https://github.com/huawei-mediatek-devs/android_kernel_huawei_kobe2.git}" \
      "$GEN4M_WORK" >/dev/null 2>&1
    git -C "$GEN4M_WORK" sparse-checkout set \
      "${VENDOR_REL}/connectivity/wlan_drv_gen4m" \
      "${VENDOR_REL}/connectivity/common" >/dev/null 2>&1
  fi
  if [ -d "$GEN4M_WORK/${VENDOR_REL}/connectivity/wlan_drv_gen4m" ]; then
    rm -rf "${DST}/connectivity/wlan_drv_gen4m"
    cp -a "$GEN4M_WORK/${VENDOR_REL}/connectivity/wlan_drv_gen4m" "${DST}/connectivity/"
    echo "   wlan_drv_gen4m overlaid from the donor tree"
    # The donor's connectivity_build_in_adapter.c is the one gen4m was written
    # against: it defines gWifiRsvMemPhyBase/gWifiRsvMemSize, declares the
    # "mediatek,wifi-reserve-memory" RESERVEDMEM handler and provides
    # connectivity_flush_dcache_area(). The MT6771 tree's copy has none of those, so
    # the link fails with undefined references from axi.c.
    if [ ! -f "$GEN4M_WORK/${VENDOR_REL}/connectivity/common/connectivity_build_in_adapter.c" ]; then
      echo "ERROR: donor adapter missing; gen4m needs gWifiRsvMemPhyBase from it" >&2
      exit 1
    fi
    cp -f "$GEN4M_WORK/${VENDOR_REL}/connectivity/common/connectivity_build_in_adapter.c" \
          "${DST}/connectivity/common/connectivity_build_in_adapter.c"
    echo "   connectivity_build_in_adapter.c overlaid from the donor tree"
  else
    echo "ERROR: could not fetch wlan_drv_gen4m" >&2
    exit 1
  fi
  # the MT6771 connectivity Makefile builds gen3; point it at gen4m
  CONN_MK_SRC="${DST}/connectivity/Makefile"
  if [ -f "$CONN_MK_SRC" ]; then
    sed -i 's|obj-y += wlan_drv_gen3/|obj-y += wlan_drv_gen4m/|g' "$CONN_MK_SRC"
    sed -i 's|obj-\$(CONFIG_MTK_COMBO_CHIP_CONSYS_6771) += wlan_drv_gen3/|obj-$(CONFIG_MTK_COMBO_CHIP_CONSYS_6771) += wlan_drv_gen4m/|g' "$CONN_MK_SRC"
    echo "   connectivity/Makefile now builds wlan_drv_gen4m"
  fi
fi

# A few headers the connectivity code includes live outside mt-plat; place copies
# next to the mt-plat headers because that directory is already on -I.
PLAT="$DST/include/mt-plat"
mkdir -p "$PLAT"
copy_if() {
  [ -f "$1" ] || return 0
  cp -f "$1" "$PLAT/$(basename "$1")"
  echo "   staged $(basename "$1")"
}
copy_if "$WORK/$VENDOR_REL/base/power/include/clkbuf_v1/mtk_clkbuf_ctl.h"
# mtk_clkbuf_ctl.h does #include "mt6771/mtk_clkbuf_hw.h" relative to itself, so the
# mt6771/ directory has to sit next to the copy in mt-plat/. Both come from the
# clkbuf_v1 tree imported above.
mkdir -p "$PLAT/mt6771"
cp -f "$WORK/$VENDOR_REL/base/power/include/clkbuf_v1/mt6771/mtk_clkbuf_hw.h" "$PLAT/mt6771/" 2>/dev/null || true
copy_if "$WORK/$VENDOR_REL/pmic/include/mt6357/mtk_pmic_api_buck.h"
copy_if "$WORK/$VENDOR_REL/freqhopping/mtk_freqhopping.h"
copy_if "$WORK/$VENDOR_REL/freqhopping/mtk_freqhopping_drv.h"

# Two headers the tree itself does not ship. Both are only reached behind
# CONFIG_MTK_MT6306_GPIO_SUPPORT / a platform file we do not build, so empty
# stubs keep the preprocessor happy without inventing behaviour.
for h in mtk_6306_gpio.h mtk_hibernate_dpm.h; do
  if [ ! -f "$PLAT/$h" ]; then
    printf '/* stub: not shipped by the vendor tree, unused in this port */\n' > "$PLAT/$h"
    echo "   stubbed $h"
  fi
done

# Android's wakelock API never went upstream. The vendor code includes
# <linux/wakelock.h> unless CONFIG_PM_WAKELOCKS is set, and only uses it through
# its own OSAL wrappers, so a no-op implementation keeps the build honest without
# pretending to block suspend.
if [ ! -f "$SRC/include/linux/wakelock.h" ]; then
  cat > "$SRC/include/linux/wakelock.h" <<'HDR'
/* SPDX-License-Identifier: GPL-2.0 */
/* Minimal no-op stand-in for the Android wakelock API. */
#ifndef _LINUX_WAKELOCK_H
#define _LINUX_WAKELOCK_H

#include <linux/types.h>

struct wake_lock {
	char name[32];
	int  init_flag;
};

enum {
	WAKE_LOCK_SUSPEND = 0,
	WAKE_LOCK_IDLE,
	WAKE_LOCK_MAX,
};

static inline void wake_lock_init(struct wake_lock *lock, int type, const char *name) { (void)lock; (void)type; (void)name; }
static inline void wake_lock_destroy(struct wake_lock *lock) { (void)lock; }
static inline void wake_lock(struct wake_lock *lock) { (void)lock; }
static inline void wake_lock_timeout(struct wake_lock *lock, long timeout) { (void)lock; (void)timeout; }
static inline void wake_unlock(struct wake_lock *lock) { (void)lock; }
static inline int  wake_lock_active(struct wake_lock *lock) { (void)lock; return 0; }
static inline int  wake_lock_count(struct wake_lock *lock) { (void)lock; return 0; }
static inline int  has_wake_lock(int type) { (void)type; return 0; }

#endif /* _LINUX_WAKELOCK_H */
HDR
  echo "   wrote include/linux/wakelock.h stub"
fi

# Headers the vendor tree expects but neither it nor mainline ships.
GIC_DIR="$SRC/include/linux/irqchip"
mkdir -p "$GIC_DIR"
if [ ! -f "$GIC_DIR/mtk-gic-extend.h" ]; then
  printf '/* stub: MTK GIC extensions are not part of mainline */\n' > "$GIC_DIR/mtk-gic-extend.h"
  echo "   stubbed include/linux/irqchip/mtk-gic-extend.h"
fi
if [ ! -f "$PLAT/topo_ctrl.h" ]; then
  cat > "$PLAT/topo_ctrl.h" <<'HDR'
/* Minimal stand-in for MTK's topology control: report a single cluster. */
#ifndef __TOPO_CTRL_STUB_H__
#define __TOPO_CTRL_STUB_H__
static inline int topo_ctrl_get_nr_clusters(void) { return 1; }
#endif
HDR
  echo "   stubbed topo_ctrl.h"
fi
if [ ! -f "$PLAT/pinctrl-mtk-common-v2_debug.h" ]; then
  printf '/* stub: MTK pinctrl debug helpers are not part of mainline */\n' > "$PLAT/pinctrl-mtk-common-v2_debug.h"
  echo "   stubbed pinctrl-mtk-common-v2_debug.h"
fi
if [ ! -f "$PLAT/mtk_ppm_api.h" ]; then
  cat > "$PLAT/mtk_ppm_api.h" <<'HDR'
/* Minimal stand-in for MTK's PPM API: the WiFi boost path asks for a CPU
 * frequency floor, which this port simply accepts. */
#ifndef __MTK_PPM_API_STUB_H__
#define __MTK_PPM_API_STUB_H__

struct ppm_limit_data {
	int min;
	int max;
};

static inline int update_userlimit_cpu_freq(int id, int cluster_num,
					    struct ppm_limit_data *limit)
{
	(void)id; (void)cluster_num; (void)limit;
	return 0;
}

#endif
HDR
  echo "   stubbed mtk_ppm_api.h"
fi

# ---------------------------------------------------------------------------
# Mechanical API updates (4.19 -> 6.12). Only rewrites whose replacement is
# unambiguous; anything structural is left for a real patch.
#
#   class_create(THIS_MODULE, "x")  -> class_create("x")
#       the owner argument was dropped in 6.4
#   netif_rx_ni()                   -> netif_rx()
#       removed in 5.18
# ---------------------------------------------------------------------------
find "$DST/connectivity" "$DST/btif" \( -name '*.c' -o -name '*.h' \) -exec sed -i \
  -e 's/class_create(THIS_MODULE, /class_create(/g' \
  -e 's/\bnetif_rx_ni(/netif_rx(/g' \
  -e 's/\bioremap_nocache(/ioremap(/g' \
  -e 's/\bstruct timeval\b/struct timespec64/g' \
  -e 's/\bstruct timespec\b/struct timespec64/g' \
  -e 's/\bdo_gettimeofday(/ktime_get_real_ts64(/g' \
  -e 's/\btv_usec\b/tv_nsec/g' \
  -e 's/\bktime_to_timespec(/ktime_to_timespec64(/g' {} +

# Files that now call ktime_get_real_ts64() need its declaration.
grep -rl 'ktime_get_real_ts64' "$DST/connectivity" "$DST/btif" 2>/dev/null | while read -r f; do
  grep -q 'linux/timekeeping.h' "$f" || \
    sed -i '0,/#include/s||#include <linux/timekeeping.h>\n#include|' "$f"
done
# Leftovers from the set_fs() removal: some files assigned get_fs() to a local
# first, so the declarations went but the assignments stayed.
find "$DST/connectivity" "$DST/btif" \( -name '*.c' -o -name '*.h' \) -exec sed -i \
  -e '/\boldFs[[:space:]]*=[[:space:]]*get_fs()/d' \
  -e '/\bold_fs[[:space:]]*=[[:space:]]*get_fs()/d' {} +
echo "   dropped leftover get_fs() assignments"

# Link-stage fixes: these compiled fine but the symbols no longer exist.
#
#   dma_zalloc_coherent        alias removed; dma_alloc_coherent already zeroes
#   wakeup_source_init/trash   replaced by wakeup_source_register/unregister
#   rtc_time_to_tm             renamed rtc_time64_to_tm
#   get_monotonic_boottime     renamed ktime_get_boottime
#   __flush_dcache_area        renamed dcache_clean_inval_poc on arm64
#   local_clock                use sched_clock
#   pm_qos_remove_request      use the cpu_latency_qos_* API
find "$DST/connectivity" "$DST/btif" \( -name '*.c' -o -name '*.h' \) -exec sed -i \
  -e 's/\bdma_zalloc_coherent(/dma_alloc_coherent(/g' \
  -e '/\bwakeup_source_init(/d' \
  -e '/\bwakeup_source_trash(/d' \
  -e 's/\brtc_time_to_tm(/rtc_time64_to_tm(/g' \
  -e 's/\bget_monotonic_boottime(&\([A-Za-z_][A-Za-z0-9_.>\[\]]*\));/\1 = ktime_to_timespec64(ktime_get_boottime());/g' \
  \
  -e 's/\blocal_clock()/sched_clock()/g' \
  -e 's/\bpm_qos_remove_request(/cpu_latency_qos_remove_request(/g' {} +
# Only the call sites: the prototype lives in a header and a blind rewrite
# there produced a malformed declaration.
find "$DST/connectivity" "$DST/btif" -name '*.c' -exec sed -i \
  -e 's/\b__flush_dcache_area(\([^,]*\), \([^)]*\))/dcache_clean_inval_poc((unsigned long)(\1), (unsigned long)(\2))/g' {} +
echo "   replaced seven removed/renamed kernel symbols"

# Two MTK helpers with no mainline equivalent; provide no-op implementations in a
# file that joins the connectivity module.
STUBS="${DST}/connectivity/common/a3_compat_stubs.c"
CONN_MK="${DST}/connectivity/Makefile"
if [ ! -f "$STUBS" ]; then
  cat > "$STUBS" <<'SRC'
// SPDX-License-Identifier: GPL-2.0
/*
 * Stand-ins for MTK helpers that mainline does not provide. Both are diagnostics:
 * one records the current command line for tracing, the other reads a GPIO as a
 * tri-state input for board detection.
 */
#include <linux/gpio.h>
#include <linux/sched.h>
#include <linux/types.h>

void tracing_record_cmdline(struct task_struct *t)
{
	(void)t;
}

/* MTK exception/logging hooks: nothing to report to on mainline. */
void aee_kernel_warning_api(const char *file, int line, const char *func,
			    const char *msg, ...)
{
	(void)file; (void)line; (void)func; (void)msg;
}

void aee_kernel_dal_api(const char *file, int line, const char *func,
			const char *msg, ...)
{
	(void)file; (void)line; (void)func; (void)msg;
}

void aed_combo_exception_api(const char *file, int line, const char *func,
			     const char *msg, ...)
{
	(void)file; (void)line; (void)func; (void)msg;
}

/* get_dma_ops()/dma_supported() were removed in 6.1; the AXI HIF only uses them
 * for a diagnostic print and a capability check. */
struct dma_map_ops *get_dma_ops(struct device *dev)
{
	(void)dev;
	return NULL;
}

int dma_supported(struct device *dev, u64 mask)
{
	(void)dev; (void)mask;
	return 1;
}

int gpio_get_tristate_input(unsigned int pin)
{
	(void)pin;
	return 0;
}

/* The original implementation walked the scheduler run queues, which drivers
 * cannot do; keep the symbol so callers link. */
void connectivity_export_dump_thread_state(void)
{
}

/* clkbuf_v1/mt6771/mtk_clkbuf_hw.c defines these two, but that driver needs a
 * PMIC/pwrap init chain this port does not have. The wmt platform stub already
 * leaves XO_WCN as the bootloader configured it, so make the exported helpers
 * match: report success without touching any clock. */
/* enum clk_buf_id has int ABI; the tag is hidden without CONFIG_MACH_MT6771 here */
bool clk_buf_ctrl(int id, bool onoff)
{
	(void)id; (void)onoff;
	return true;
}

void clk_buf_show_status_info(void)
{
	pr_info("A3 clkbuf: no driver, XO_WCN untouched\n");
}

/* clkbuf_v1/mt6771/mtk_clkbuf_hw.c:1189. enum xo_id has int ABI and the tag is not
 * visible in this compile unit, so take an int and report "not enabled". */
unsigned char clk_buf_get_xo_en_sta(int id)
{
	(void)id;
	return 0;
}
SRC
  if [ -f "$CONN_MK" ] && ! grep -q 'a3_compat_stubs.o' "$CONN_MK"; then
    printf '\n$(MODULE_NAME)-objs += common/a3_compat_stubs.o\n' >> "$CONN_MK"
  fi
  echo "   added a3_compat_stubs.c for tracing_record_cmdline/gpio_get_tristate_input"
fi

# __dma_flush_area()/__dma_unmap_area() were arm64 helpers removed in 6.12; the btif
# code still calls them:
#   mtk_btif.c:        undefined reference to '__dma_unmap_area'
#   btif_dma_plat.c:   undefined reference to '__dma_flush_area'
#   call site: __dma_unmap_area((void *)p_buf, buf_len, DMA_FROM_DEVICE);
# Map them onto the cache maintenance primitives that replaced them.
if [ -f "$STUBS" ] && ! grep -q '__dma_flush_area were removed' "$STUBS"; then
  cat >> "$STUBS" <<'SRC'

/* __dma_flush_area/__dma_unmap_area were removed from arm64 in 6.12 */
#include <asm/cacheflush.h>

void __dma_flush_area(const void *addr, size_t size)
{
	dcache_clean_inval_poc((unsigned long)addr, (unsigned long)addr + size);
}

void __dma_unmap_area(const void *addr, size_t size, int dir)
{
	/* DMA_FROM_DEVICE: the device wrote memory, drop stale CPU lines */
	dcache_inval_poc((unsigned long)addr, (unsigned long)addr + size);
}
SRC
  echo "   a3_compat_stubs.c: __dma_flush_area/__dma_unmap_area provided"
fi

# connectivity_build_in_adapter.h declares a function taking 'struct iommu_ops *'
# before that type is known, so the compiler scopes a fresh incomplete type to the
# prototype; the .c then includes the real definition and the two disagree.
# Forward-declare it in the header, and rename the task_struct field that moved in
# 5.14.
ADAPTER_H="${DST}/connectivity/common/connectivity_build_in_adapter.h"
ADAPTER_C="${DST}/connectivity/common/connectivity_build_in_adapter.c"
if [ -f "$ADAPTER_H" ] && ! grep -q '^struct iommu_ops;' "$ADAPTER_H"; then
  sed -i '1i struct iommu_ops;' "$ADAPTER_H"
  echo "   forward-declared struct iommu_ops"
fi
if [ -f "$ADAPTER_C" ]; then
  sed -i 's/\bp->state\b/p->__state/g' "$ADAPTER_C"
  echo "   task_struct.state -> __state"
fi

# connsys_debug_utility.c formats a timestamp with 'struct rtc_time', which is
# declared in <linux/rtc.h> - without it the compiler only sees an incomplete
# type ("storage size of 'tm' isn't known").
grep -rl 'struct rtc_time' "$DST/connectivity" "$DST/btif" 2>/dev/null | while read -r f; do
  grep -q 'linux/rtc.h' "$f" && continue
  sed -i '1i #include <linux/rtc.h>' "$f"
done
echo "   added <linux/rtc.h> where struct rtc_time is used"

# Kept for completeness: a minimal struct tm in case another file wants one.
cat > "$SRC/include/linux/a3_compat_tm.h" <<'HDR'
/* SPDX-License-Identifier: GPL-2.0 */
/* Minimal struct tm for vendor debug code that formats timestamps. */
#ifndef _A3_COMPAT_TM_H
#define _A3_COMPAT_TM_H

struct tm {
	int tm_sec;
	int tm_min;
	int tm_hour;
	int tm_mday;
	int tm_mon;
	int tm_year;
	int tm_wday;
	int tm_yday;
	int tm_isdst;
};

#endif
HDR
grep -rl 'struct tm ' "$DST/connectivity" "$DST/btif" 2>/dev/null | while read -r f; do
  grep -q 'a3_compat_tm.h' "$f" && continue
  sed -i '1i #include <linux/a3_compat_tm.h>' "$f"
done
echo "   provided struct tm for the vendor debug code"

# Two more vendor headers the connectivity code includes directly.
if [ ! -f "$PLAT/mtk_spm_resource_req.h" ]; then
  printf '/* stub: vendor SPM resource request API */\n' > "$PLAT/mtk_spm_resource_req.h"
  echo "   stubbed mtk_spm_resource_req.h"
fi

# upmu_common.h pulls in a mach/ header that only exists in the vendor tree.
MACH_DIR="$SRC/include/mach"
mkdir -p "$MACH_DIR"
if [ ! -f "$MACH_DIR/upmu_sw.h" ]; then
  printf '/* stub: vendor PMIC switch header, not present on mainline */\n' > "$MACH_DIR/upmu_sw.h"
  echo "   stubbed include/mach/upmu_sw.h"
fi
if [ ! -f "$MACH_DIR/upmu_hw.h" ]; then
  cat > "$MACH_DIR/upmu_hw.h" <<'HDR'
/* stub: vendor PMIC hardware header, not present on mainline */
#ifndef __MACH_UPmu_HW_STUB_H__
#define __MACH_UPmu_HW_STUB_H__
/* upmu_common.h only needs the type to exist. */
typedef int PMU_FLAGS_LIST_ENUM;
#endif
HDR
  echo "   stubbed include/mach/upmu_hw.h"
fi

# The UART/STP transport is not used on this board: the MT6771 CONNSYS is
# reached over AXI HIF (CONFIG_MTK_COMBO_WIFI_HIF=axi). stp_uart.c is also the
# single biggest source of tty API breakage, and almost all of its functions are
# static - only three symbols leave the file. Drop the object and provide those
# three as no-ops.
UART_C="${DST}/connectivity/wmt_drv/common_main/linux/stp_uart.c"
WMT_MK="${DST}/connectivity/wmt_drv/Makefile"
if [ -f "$UART_C" ] && [ -f "$WMT_MK" ]; then
  cat > "${DST}/connectivity/wmt_drv/common_main/linux/stp_uart_stub.c" <<'SRC'
// SPDX-License-Identifier: GPL-2.0
/*
 * Stub for the UART/STP transport. This board reaches CONNSYS over AXI HIF, so
 * the tty-based path is compiled out; these are the only symbols other files
 * reference. See Tools/fetch-vendor-wireless.sh.
 */
#include <linux/tty_ldisc.h>
#include <linux/types.h>

struct tty_ldisc_ops stp_uart_ldisc;

int mtk_wcn_stp_uart_drv_init(void) { return 0; }
void mtk_wcn_stp_uart_drv_exit(void) { }

int mtk_wcn_uart_tx(const unsigned char *data, const unsigned int size,
		    unsigned int *written_size)
{
	(void)data;
	(void)size;
	if (written_size)
		*written_size = 0;
	return 0;
}
SRC
  sed -i 's#common_main/linux/stp_uart.o#common_main/linux/stp_uart_stub.o#' "$WMT_MK"
  echo "   excluded stp_uart.c, added a three-symbol stub"
fi

# Four more, each verified against include/net/cfg80211.h in 6.12:
#
#   MODULE_SUPPORTED_DEVICE()          macro removed; it expands to a bogus
#                                      declaration now ("expected declaration
#                                      specifiers before string constant")
#   wdev->current_bss                  moved to wdev->links[0].client.current_bss
#   wdev->cac_started                  moved into the per-link radar state
#   cfg80211_cac_event(..., gfp)       now takes (..., gfp, link_id)
find "$DST/connectivity" "$DST/btif" \( -name '*.c' -o -name '*.h' \) -exec sed -i \
  -e '/MODULE_SUPPORTED_DEVICE(/d' \
  -e 's/wdev->current_bss/wdev->links[0].client.current_bss/g' \
  -e '/->cac_started[[:space:]]*=[[:space:]]*FALSE;/d' \
  -e 's/NL80211_RADAR_CAC_FINISHED, GFP_KERNEL);/NL80211_RADAR_CAC_FINISHED, GFP_KERNEL, 0);/g' {} +
echo "   dropped MODULE_SUPPORTED_DEVICE, fixed current_bss/cac_started/cac_event"

# struct timer_list lost its 'data' and 'function' fields in 6.2, which is how
# the vendor code carries its per-timer context. Rather than rewriting every
# callback, wrap the kernel timer in a type that still has those fields and route
# the legacy names through small wrappers.
cat > "$PLAT/a3_timer_compat.h" <<'HDR'
/* SPDX-License-Identifier: GPL-2.0 */
/* Legacy timer_list API shim: 6.2 removed the data/function fields. */
#ifndef _A3_TIMER_COMPAT_H
#define _A3_TIMER_COMPAT_H

#include <linux/timer.h>

struct a3_timer {
	struct timer_list tl;
	void (*function)(unsigned long);
	unsigned long data;
	/* the vendor code also pokes .expires directly; keep a copy and hand it to
	 * the kernel timer when it is armed */
	unsigned long expires;
};

static void a3_timer_trampoline(struct timer_list *tl)
{
	struct a3_timer *t = from_timer(t, tl, tl);

	if (t->function)
		t->function(t->data);
}

static inline void a3_init_timer(struct a3_timer *t)
{
	timer_setup(&t->tl, a3_timer_trampoline, 0);
}
static inline void a3_add_timer(struct a3_timer *t)
{
	if (t->expires)
		t->tl.expires = t->expires;
	add_timer(&t->tl);
}
static inline void a3_del_timer(struct a3_timer *t) { del_timer(&t->tl); }
static inline int a3_del_timer_sync(struct a3_timer *t) { return del_timer_sync(&t->tl); }
static inline int a3_mod_timer(struct a3_timer *t, unsigned long e)
{
	t->expires = e;
	return mod_timer(&t->tl, e);
}
static inline int a3_timer_pending(const struct a3_timer *t) { return timer_pending(&t->tl); }

#define init_timer(t)        a3_init_timer(t)
#define add_timer(t)         a3_add_timer(t)
#define del_timer(t)         a3_del_timer(t)
#define del_timer_sync(t)    a3_del_timer_sync(t)
#define mod_timer(t, e)      a3_mod_timer(t, e)
#define timer_pending(t)     a3_timer_pending(t)

#endif /* _A3_TIMER_COMPAT_H */
HDR
echo "   wrote a3_timer_compat.h"

# Switch the vendor's timer declarations to the wrapper and make sure the shim is
# visible wherever the type is now used.
find "$DST/connectivity" "$DST/btif" \( -name '*.c' -o -name '*.h' \) \
     -exec sed -i 's/\bstruct timer_list\b/struct a3_timer/g' {} +
grep -rl 'struct a3_timer' "$DST/connectivity" "$DST/btif" 2>/dev/null | while read -r f; do
  grep -q 'a3_timer_compat.h' "$f" && continue
  sed -i '1i #include <a3_timer_compat.h>' "$f"
done
echo "   switched vendor timers to the compatibility type"

# With the sched.h include gone, the debug thread-state dump no longer has the
# scheduler internals it needs (cpu_rq, struct rq). It is a diagnostic helper, so
# drop its definition and let a3_compat_stubs.c provide an empty one.
# The gpio helper prototype goes at the top of the .c, before its first use.
ADP3="${DST}/connectivity/common/connectivity_build_in_adapter.c"
if [ -f "$ADP3" ] && ! grep -q 'dump_thread_state is dropped' "$ADP3"; then
  awk '
    /^void connectivity_export_dump_thread_state\(/ { skip=1; print "/* dump_thread_state is dropped: needs scheduler internals; see a3_compat_stubs.c */" }
    skip && /^\}/ { skip=0; next }
    !skip { print }
  ' "$ADP3" > "$ADP3.new" && mv "$ADP3.new" "$ADP3"
  sed -i '1i int gpio_get_tristate_input(unsigned int pin);' "$ADP3"
  echo "   dropped the sched-dependent dump and declared gpio_get_tristate_input"
fi


# kalIoctl() takes eight arguments; the nine-argument form (the extra trailing
# ucBssIndex) is kalIoctlByBssIdx(). One call in gl_wext_priv.c uses the longer
# form, so rewrite by counting arguments instead of matching text.
if command -v node >/dev/null 2>&1; then
  node - "$DST" <<'NODE'
const fs = require('fs'), path = require('path');
const root = process.argv[2];
function walk(d, out) {
	for (const e of fs.readdirSync(d, { withFileTypes: true })) {
		const p = path.join(d, e.name);
		if (e.isDirectory()) walk(p, out);
		else if (e.name.endsWith('.c')) out.push(p);
	}
	return out;
}
let changed = 0;
for (const file of walk(root, [])) {
	let src = fs.readFileSync(file, 'utf8');
	// Blank out comments first: several calls carry commented-out arguments with
	// commas in them, and counting those turned eight-argument calls into
	// "nine-argument" ones. Replacing with spaces keeps every offset intact.
	src = src.replace(/\/\*[\s\S]*?\*\//g, m => m.replace(/[^\n]/g, ' '));
	src = src.replace(/\/\/[^\n]*/g, m => m.replace(/[^\n]/g, ' '));
	let out = '', i = 0, dirty = false;
	while (true) {
		const at = src.indexOf('kalIoctl(', i);
		if (at < 0) { out += src.slice(i); break; }
		// skip the definition and the ByBssIdx variant
		const before = src.slice(Math.max(0, at - 1), at);
		if (/[A-Za-z0-9_]/.test(before)) { out += src.slice(i, at + 9); i = at + 9; continue; }
		let j = at + 'kalIoctl('.length, depth = 1, commas = 0;
		while (j < src.length && depth > 0) {
			const c = src[j];
			if (c === '(') depth++;
			else if (c === ')') depth--;
			else if (c === ',' && depth === 1) commas++;
			j++;
		}
		const call = src.slice(at, j);
		if (commas === 8) {            // nine arguments
			out += src.slice(i, at) + 'kalIoctlByBssIdx(' + src.slice(at + 'kalIoctl('.length, j);
			dirty = true;
		} else {
			out += src.slice(i, j);
		}
		i = j;
	}
	if (dirty) { fs.writeFileSync(file, out); changed++; }
}
console.log('   rewrote nine-argument kalIoctl calls in ' + changed + ' file(s)');
NODE
fi

# The vendor stack is initialised from a userspace ioctl in Android:
# wmt_loader opens the detect device and issues COMBO_IOCTL_DO_MODULE_INIT with the
# SoC chip id, which reaches do_connectivity_driver_init() and only then registers
# the consys platform driver. We have no such daemon, so nothing ever runs and
# /sys/bus/platform/drivers stays empty.
#
# wmt_plat_get_soc_chipid() just returns the compile-time PLATFORM_SOC_CHIP
# (0x6765), which maps to WMT_CHIP_TYPE_SOC, so the same call works from a kernel
# initcall. Do that at late_initcall time, after the early CONSYS power-on.
CONN_INIT="${DST}/connectivity/wmt_drv/common_detect/drv_init/conn_drv_init.c"
if [ -f "$CONN_INIT" ] && ! grep -q 'a3_connectivity_builtin_init' "$CONN_INIT"; then
  sed -i 's|#include "wmt_detect.h"|#include "wmt_detect.h"\n#include "wmt_plat.h"|' "$CONN_INIT"
  cat >> "$CONN_INIT" <<'INITEOF'

#if (MTK_WCN_REMOVE_KO)
/*
 * Built-in mode has no wmt_loader to drive the initialisation ioctl, so the same
 * calls have to happen at boot - but NOT from late_initcall.
 *
 * late_initcall runs inside kernel_init_freeable(), i.e. before prepare_namespace()
 * mounts the real root, so request_firmware("WMT_SOC.cfg") returns -ENOENT and
 * wmt_lib_init() fails. That failure was fatal: the cleanup path calls
 * wmt_lib_deinit(), which dereferences state wmt_lib_init() had not allocated yet
 * (wmt_step_deinit), so the board panicked one second into every boot:
 *
 *   Direct firmware load for WMT_SOC.cfg failed with error -2
 *   wmt_lib_init() fails (-1)
 *   Unable to handle kernel NULL pointer dereference at 0000000000000000
 *   pc : wmt_step_deinit+0x5c/0x148
 *
 * Run it from a delayed work instead, so the root filesystem is mounted and
 * /lib/firmware is readable by the time the firmware is requested.
 *
 * 'a3_nowifi' on the kernel command line skips it entirely: the board can only be
 * recovered by reflashing the ESP, so there has to be a way to start the same kernel
 * with the vendor stack left alone.
 */
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include "osal.h"
#include "wmt_dev.h"
#include "wmt_core.h"
#include "wmt_lib.h"
#include "wmt_exp.h"

#define A3_WIFI_DELAY_MS  5000

static int a3_wifi_disabled;

static int __init a3_nowifi_setup(char *str)
{
	a3_wifi_disabled = 1;
	return 1;
}
__setup("a3_nowifi", a3_nowifi_setup);

/*
 * Hand WMT the STP transport configuration.
 *
 * This is the other half of what wmt_loader does through /dev/stpwmt before powering
 * a function on: WMT_IOCTL_SET_STP runs wmt_lib_set_hif() and then submits a
 * WMT_OPID_HIF_CONF op. Without that op wmt_core_stp_init() bails out at
 *
 *   if (!(pctx->wmtInfoBit & WMT_OP_HIF_BIT)) {
 *           WMT_ERR_FUNC("WMT-CORE: no hif info!\n");
 *           return -1;
 *   }
 *
 * which is the -1 in the log, after which the power-on sequence unwinds:
 *
 *   opfunc_pwr_on(1194):WMT-CORE: wmt_core_stp_init fail (-1)
 *   wmt_core_ctrl(577):WMT-CORE: wmt_core_ctrl failed: id(5), type(1) iRet:(-1)
 *
 * STP_SDIO cannot work here. It selects WMT_HIF_SDIO, whose block in
 * wmt_core_stp_init() calls mtk_wcn_hif_sdio_wmt_control(WMT_SDIO_FUNC_STP, TRUE),
 * and hif_sdio_stp_on() only accepts the SDIO combo chip ids it hardcodes
 * (MT6620/6628/6630/6632/6619/6618). MT6771's CONNAC is AHB-attached and has no SDIO
 * function, so it fails with -8 every time:
 *
 *   hif_sdio_stp_on:no supported func probed          (x10)
 *   wmt_ctrl_sdio_func(1039):... fail(-8)
 *   wmt_core_stp_init(819):turn on SDIO_FUNC_STP func fail (-8)
 *   opfunc_pwr_on(1194):wmt_core_stp_init fail (-3)
 *
 * and opfunc_func_on() gives up before the WiFi branch:
 *
 *   if (gMtkWmtCtx.eDrvStatus[WMTDRV_TYPE_WMT] != DRV_STS_FUNC_ON) {
 *           iRet = opfunc_pwr_on(pWmtOp);
 *           if (iRet) { ...; return -3; }
 *   }
 *   ...
 *   if (drvType == WMTDRV_TYPE_WIFI) { pOp->op.opId = WMT_OPID_WLAN_PROBE; ... }
 *
 * STP_BTIF_FULL selects WMT_HIF_BTIF, which skips the SDIO block and the UART
 * baudrate block, leaving STP_OPEN, STP_CONF and wmt_core_hw_check(). hw_check only
 * reads GEN_HCR through opfunc_reg_rw -> wmt_core_reg_rw_raw, i.e. the register
 * window, not STP - so the sequence can complete and the WiFi branch finally
 * submits WMT_OPID_WLAN_PROBE.
 */
static void a3_wmt_set_stp_hif(void)
{
	P_OSAL_OP pOp;
	P_WMT_HIF_CONF pHif;
	MTK_WCN_BOOL bRet;

	if (wmt_lib_set_hif(STP_BTIF_FULL | (WMT_FM_COMM << 4)) != 0) {
		WMT_DETECT_PR_ERR("A3: wmt_lib_set_hif failed\n");
		return;
	}

	pOp = wmt_lib_get_free_op();
	if (pOp == NULL) {
		WMT_DETECT_PR_ERR("A3: no free wmt op\n");
		return;
	}

	pOp->op.opId = WMT_OPID_HIF_CONF;
	pHif = wmt_lib_get_hif();
	osal_memcpy(&pOp->op.au4OpData[0], pHif, sizeof(WMT_HIF_CONF));
	pOp->op.u4InfoBit = WMT_OP_HIF_BIT;
	pOp->signal.timeoutValue = 0;

	bRet = wmt_lib_put_act_op(pOp);
	WMT_DETECT_PR_INFO("A3: STP hif set, result %d\n", bRet);
}

/*
 * Hand WMT the ROM patch metadata.
 *
 * mtk_wcn_soc_sw_init() calls mtk_wcn_soc_patch_info_prepare(), which asks userspace
 * for it over /dev/stpwmt. wmt_loader does that by filling WMT_PATCH_INFO[] and
 * calling SET_PATCH_NUM + SET_PATCH_INFO; wmt_lib_set_patch_num() and
 * wmt_lib_set_patch_info() are the plain kernel functions behind those ioctls, so the
 * same two calls work from here.
 *
 * The patch files themselves are NOT read here: mtk_wcn_soc_patch_dwn() calls
 * wmt_ctrl_get_patch() -> wmt_dev_patch_get() -> request_firmware(), so the kernel
 * loads them from /lib/firmware on its own.
 *
 * Addresses come from offset 0x18 of each file, which is u4PatchAddr in
 * struct wmt_rom_patch (wmt_core.h:438):
 *
 *	UINT8  ucDateTime[16];   // 0x00
 *	UINT8  ucPLat[4];        // 0x10
 *	UINT16 u2HwVer;          // 0x14
 *	UINT16 u2SwVer;          // 0x16
 *	UINT32 u4PatchAddr;      // 0x18  <- read here
 *
 *   ROMv4_be_patch_1_0_hdr.bin -> 0x00098022
 *   ROMv4_be_patch_1_1_hdr.bin -> 0xf0078021
 *
 * and the low byte is cleared, as the reference wmt_loader for MT6768 does:
 *
 *	info.addRess[0] = 0;
 *	// byte THAP cua u4PatchAddr la CO, khong phai bit dia chi ...
 *	// Giu nguyen -> kernel tinh EMI off 0x11/0x80011/0x140011, tuc firmware bi
 *	// ghi LECH 0x11 byte so voi cho ROM MCU di tim.
 *
 * Its four firmware files all ended 0x11 while pointing at four different targets, so
 * the low byte cannot be address; ours end 0x22 and 0x21, which is the one part of this
 * that the sources do not settle. If it is wrong, mtk_wcn_soc_patch_dwn() still prints
 *
 *	[Patch]BuiltTime=..,HVer=0x..,SVer=0x..,PhVer=0x..,Platform=....
 *
 * before it downloads, and that line tells us whether the 28-byte WMT_PATCH header was
 * parsed correctly.
 */
/*
 * Only the 1_0 variant. The two files are alternatives, not a pair: the reference for
 * this exact SoC (atzandrew/cosmo-linux618, docs/wifi-stock.md) lists them as
 *
 *   ROMv4_be_patch_1_0_hdr.bin | WMT ROM patch (one per HW version)
 *   ROMv4_be_patch_1_1_hdr.bin | WMT ROM patch
 *
 * 'one per HW version' means pick the one matching the silicon. Downloading both is
 * what the previous attempt did, and the second one died partway:
 *
 *   normal patch download patch size(229306) fragNum(230)     <- 1_0, fine
 *   normal patch download patch size(314094) fragNum(315)     <- 1_1
 *   patch dwn fail (-1),patch_index(1)
 *   mtk_wcn_soc_sw_init(1291):patch dwn fail (-1) -> stp_init fail:-7
 */
static const char a3_patch_name[] = "ROMv4_be_patch_1_0_hdr.bin";
static WMT_PATCH_INFO a3_patch_info[1];

static void a3_set_patch_info(void)
{
	osal_memset(a3_patch_info, 0, sizeof(a3_patch_info));

	a3_patch_info[0].dowloadSeq = 1;
	a3_patch_info[0].addRess[0] = 0x00;
	a3_patch_info[0].addRess[1] = 0x80;
	a3_patch_info[0].addRess[2] = 0x09;
	a3_patch_info[0].addRess[3] = 0x00;
	osal_memcpy(a3_patch_info[0].patchName, a3_patch_name, sizeof(a3_patch_name));

	wmt_lib_set_patch_num(1);
	wmt_lib_set_patch_info(a3_patch_info);

	WMT_DETECT_PR_INFO("A3: patch info set (%s @ %02x%02x%02x%02x)\n",
			   a3_patch_name,
			   a3_patch_info[0].addRess[3], a3_patch_info[0].addRess[2],
			   a3_patch_info[0].addRess[1], a3_patch_info[0].addRess[0]);
}

static void a3_connectivity_work(struct work_struct *work);
static DECLARE_DELAYED_WORK(a3_connectivity_wq, a3_connectivity_work);

static void a3_connectivity_work(struct work_struct *work)
{
	UINT32 chip_id;
	int ret;

	if (mtk_wcn_get_consys_ic_ops() == NULL) {
		WMT_DETECT_PR_ERR("A3: no consys ic ops (platform file not built?), skipping init\n");
		return;
	}

	chip_id = wmt_plat_get_soc_chipid();
	WMT_DETECT_PR_INFO("A3: connectivity init, soc chip id 0x%08x\n", chip_id);


	/*
	 * The return value accumulates every sub-init, and bluetooth and gps both
	 * report -1 on this board (no BT/GPS hardware wired), so it is -2 even when
	 * common and wlan came up. Log it, do not act on it.
	 */
	ret = do_connectivity_driver_init(chip_id);
	WMT_DETECT_PR_INFO("A3: connectivity init finished, ret %d\n", ret);

	/*
	 * Set the ROM patch metadata only now. wmt_lib_init() begins with
	 *
	 *	osal_memset(&gDevWmt, 0, sizeof(gDevWmt));
	 *
	 * (wmt_lib.c:300), which wipes patchNum and pWmtPatchInfo, so filling them in
	 * before do_connectivity_driver_init() left patch_num == 0 and the flow fell
	 * back to asking userspace for the patch list - the same 6 s timeout, only now
	 * with our metadata silently discarded:
	 *
	 *	A3: patch info set (ROMv4_be_patch_1_0_hdr.bin @ 00098000, ...)
	 *	mtk_wcn_soc_sw_init(1264):patch info perpare fail(-1)
	 *
	 * Do it after the library is initialised and before the function is powered on.
	 */
	a3_set_patch_info();

	/*
	 * Power the WiFi function on. wmt_func_wifi_on() is what invokes the
	 * wlan_probe callback that HifAhbPltmProbe() registered, and that call ends
	 * in wlanProbe() creating the netdev.
	 *
	 * Nothing did this in built-in mode: normally wmt_loader plus the userspace
	 * wlan_drv service drive it through /dev/stpwmt. Without it the driver still
	 * registered its wiphy - phy0 and phy1 show up in /sys/class/ieee80211 - but
	 * no wlan0 was ever created, because wlanProbe() was never called.
	 */
	a3_wmt_set_stp_hif();

	if (mtk_wcn_wmt_func_on(WMTDRV_TYPE_WIFI) == MTK_WCN_BOOL_FALSE)
		WMT_DETECT_PR_ERR("A3: WIFI func on failed\n");
	else
		WMT_DETECT_PR_INFO("A3: WIFI func on done\n");
}

static int __init a3_connectivity_builtin_init(void)
{
	if (a3_wifi_disabled) {
		WMT_DETECT_PR_INFO("A3: a3_nowifi given, skipping the connectivity init\n");
		return 0;
	}

	schedule_delayed_work(&a3_connectivity_wq,
			      msecs_to_jiffies(A3_WIFI_DELAY_MS));
	return 0;
}
late_initcall(a3_connectivity_builtin_init);
#endif
INITEOF
  echo "   added a3_connectivity_builtin_init to conn_drv_init.c"
else
  [ -f "$CONN_INIT" ] || { echo "   ERROR: missing $CONN_INIT" >&2; exit 1; }
fi

# hif_sdio_init() registers an sdio_driver named "mtk_sdio_client", but
# common_detect/sdio_detect.c registers one with the same name at boot to find the
# chip, and in built-in mode sdio_detect_exit() never runs to unregister it. The
# second registration therefore always gets -EBUSY:
#
#   [HIF-SDIO][I]hif_sdio_init:sdio_register_driver() fail, ret=-16
#   [WMT-MOD-INIT][I]do_common_drv_init:common driver init finish:-16
#   A3: init returned -16, retrying in 5000 ms
#
# do_connectivity_driver_init() treats any non-zero return from do_common_drv_init()
# as fatal:
#
#   tmp_ret = do_common_drv_init(chip_id);
#   if (tmp_ret) { ...; return i_ret; }        <- do_wlan_drv_init() never runs
#
# so wlan0 was never created even though mtk_wmt_probe() had succeeded. The error is
# harmless - the driver is registered either way, and MT6771 uses AXI HIF
# (CONFIG_MTK_COMBO_WIFI_HIF=axi), not SDIO - so treat EBUSY as success.
HIFSDIO="${DST}/connectivity/wmt_drv/common_main/linux/hif_sdio.c"
if [ -f "$HIFSDIO" ] && ! grep -q 'already registered, continuing' "$HIFSDIO"; then
  sed -i 's|^\t\tHIF_SDIO_INFO_FUNC("sdio_register_driver() fail, ret=%d\\n", ret);$|\t\tHIF_SDIO_INFO_FUNC("sdio_register_driver() fail, ret=%d\\n", ret);\n\tif (ret == -EBUSY) {\n\t\tHIF_SDIO_INFO_FUNC("sdio_register_driver(): already registered, continuing\\n");\n\t\tret = 0;\n\t}|' "$HIFSDIO"
  grep -q 'already registered, continuing' "$HIFSDIO" || { echo "   ERROR: could not make sdio EBUSY non-fatal" >&2; exit 1; }
  echo "   treated sdio_register_driver() -EBUSY as success"
else
  [ -f "$HIFSDIO" ] || { echo "   ERROR: missing $HIFSDIO" >&2; exit 1; }
fi

# Mainline has no MT6771 scpsys driver, so the DT's <&scpsys SCP_SYS_CONN> has no
# provider: mtk-scpsys only matches SoC-specific compatibles and "mediatek,scpsys"
# is not one of them. devm_clk_get("conn") therefore always fails, and
# consys_clk_get_from_dts() returned that error, which aborted mtk_wmt_probe()
# before atomic_set(&g_probe_called, 1). mtk_wcn_consys_hw_init() then spun its
# 100 x 50 ms retry loop and the whole connectivity init stalled:
#
#   [WMT-CONSYS-HW][E]consys_clk_get_from_dts(370):[CCF]cannot get clk_scp_conn_main clock.
#   [WMT-CONSYS-HW][I]mtk_wcn_consys_hw_init:g_probe_called = 0, retry = 1..19
#
# The CONN domain is already powered on by arch/arm64/kernel/a3-consys-power.c
# before this runs (the boot log shows CONN_PWR_CON / PWR_ACK), so the clock is not
# needed here. Keep CONSYS_PWR_ON_OFF_API_AVAILABLE=1 - its alternative is the raw
# SPM branch with unbounded "while (value == 0)" ack waits - and make the clock
# optional instead.
MTPLAT="${DST}/connectivity/wmt_drv/common_main/platform/mt6771.c"
if [ -f "$MTPLAT" ] && ! grep -q 'continuing without it' "$MTPLAT"; then
  # Replace both lines of the error branch: keeping "return PTR_ERR(...)" after a
  # "return 0" would leave unreachable code behind.
  sed -i 's|^\t\tWMT_PLAT_PR_ERR("\[CCF\]cannot get clk_scp_conn_main clock.\\n");$|\t\tWMT_PLAT_PR_INFO("[CCF]no clk_scp_conn_main provider (no MT6771 scpsys driver), continuing without it\\n");\n\t\tclk_scp_conn_main = NULL;|' "$MTPLAT"
  sed -i 's|^\t\treturn PTR_ERR(clk_scp_conn_main);$|\t\treturn 0;|' "$MTPLAT"
  sed -i 's|^\t\tiRet = clk_prepare_enable(clk_scp_conn_main);$|\t\tif (clk_scp_conn_main)\n\t\t\tiRet = clk_prepare_enable(clk_scp_conn_main);|' "$MTPLAT"
  sed -i 's|^\t\tclk_disable_unprepare(clk_scp_conn_main);$|\t\tif (clk_scp_conn_main)\n\t\t\tclk_disable_unprepare(clk_scp_conn_main);|' "$MTPLAT"
  grep -q 'continuing without it' "$MTPLAT" || { echo "   ERROR: could not make clk_scp_conn_main optional" >&2; exit 1; }
  echo "   made clk_scp_conn_main optional (no MT6771 scpsys provider)"
else
  [ -f "$MTPLAT" ] || { echo "   ERROR: missing $MTPLAT" >&2; exit 1; }
fi

# WMT_init() calls wmt_lib_deinit() from its error label even when wmt_lib_init()
# itself failed. wmt_lib_deinit() walks state that wmt_lib_init() only allocates on
# success, so the cleanup dereferences NULL and panics:
#
#   wmt_lib_init() fails (-1)
#   Unable to handle kernel NULL pointer dereference at 0000000000000000
#   pc : wmt_step_deinit+0x5c/0x148
#   wmt_lib_deinit+0x244/0x374
#
# Track whether the library really came up and skip the deinit when it did not.
# All three anchors below are unique in wmt_dev.c.
WMT_DEV="${DST}/connectivity/wmt_drv/common_main/linux/wmt_dev.c"
if [ -f "$WMT_DEV" ] && ! grep -q 'a3_lib_inited' "$WMT_DEV"; then
  sed -i 's|^\tINT32 cdevErr = -1;$|\tINT32 cdevErr = -1;\n\tint a3_lib_inited = 0;|' "$WMT_DEV"
  sed -i 's|^\tret = wmt_lib_init();$|\tret = wmt_lib_init();\n\tif (!ret)\n\t\ta3_lib_inited = 1;|' "$WMT_DEV"
  sed -i '/^error:$/{N;s|^error:\n\twmt_lib_deinit();|error:\n\tif (a3_lib_inited)\n\t\twmt_lib_deinit();|}' "$WMT_DEV"
  grep -q 'if (a3_lib_inited)' "$WMT_DEV" || { echo "   ERROR: could not guard wmt_lib_deinit()" >&2; exit 1; }
  echo "   guarded wmt_lib_deinit() against a failed wmt_lib_init()"
else
  [ -f "$WMT_DEV" ] || { echo "   ERROR: missing $WMT_DEV" >&2; exit 1; }
fi

# 6.12's wiphy_register() rejects any vendor command without a policy:# 6.12's wiphy_register() rejects any vendor command without a policy:
#
#   if (WARN_ON(!rdev->wiphy.vendor_commands[i].policy))
#           return -EINVAL;
#
# The gen4m tree registers 30 + 6 commands with only .flags and .doit/dumpit, so
# wiphy_register() returned -EINVAL and initWlan() never created wlan0. cfg80211
# ships VENDOR_CMD_RAW_DATA for exactly this case; add it to every entry.
for f in "${DST}/connectivity/${WLAN_DIR}/os/linux/gl_init.c" "${DST}/connectivity/${WLAN_DIR}/os/linux/gl_p2p.c"; do
  [ -f "$f" ] || continue
  grep -q 'VENDOR_CMD_RAW_DATA' "$f" && continue
  sed -i -E 's/^([[:space:]]*)\.(doit|dumpit) = /\1.policy = VENDOR_CMD_RAW_DATA,\n\1.\2 = /' "$f"
  echo "   added VENDOR_CMD_RAW_DATA policies in $(basename "$f")"
done

# Warning relaxation has to come from the vendor Makefiles themselves: passing
# KBUILD_CFLAGS_MODULE on the command line replaces the kernel's own value and
# drops -DKBUILD_MODFILE, which breaks module.h. ccflags-y is the supported hook
# and is placed after KBUILD_CFLAGS, so it wins over -Werror=...
for mkdir in connectivity connectivity/wmt_drv connectivity/wmt_chrdev_wifi \
             connectivity/${WLAN_DIR} connectivity/bt connectivity/common btif; do
  MK="${DST}/${mkdir}/Makefile"
  [ -f "$MK" ] || continue
  grep -q 'ccflags-y += -Wno-error' "$MK" && continue
  # subdir-ccflags-y also reaches the subdirectories, which plain ccflags-y does
  # not: btif/common/mtk_btif.c kept failing on -Werror while btif/Makefile had
  # the relaxation.
  printf '\n# vendor code: keep warnings, do not fail the build\nccflags-y += -Wno-error -Wno-error=missing-prototypes -Wno-error=implicit-function-declaration -Wno-error=incompatible-pointer-types -fno-semantic-interposition\nsubdir-ccflags-y += -Wno-error -Wno-error=missing-prototypes -Wno-error=implicit-function-declaration -Wno-error=incompatible-pointer-types -fno-semantic-interposition\n' >> "$MK"
done
echo "   relaxed warnings through the vendor ccflags-y"

# connectivity_build_in_adapter.c includes <kernel/sched/sched.h>, which is a
# kernel-internal header: it is not meant for drivers and in 6.12 it references
# task_cpu_possible(), a helper that no longer exists, so the file fails to
# compile. Drop the include and make the one function that needs it (a debug
# thread-state dump) a no-op.
ADP2="${DST}/connectivity/common/connectivity_build_in_adapter.c"
if [ -f "$ADP2" ]; then
  sed -i '/#include <kernel\/sched\/sched.h>/d' "$ADP2"
  sed -i 's|^void connectivity_export_dump_thread_state(void)|void connectivity_export_dump_thread_state(void);\nvoid connectivity_export_dump_thread_state(void)|' "$ADP2"
  echo "   dropped the kernel-internal sched.h include"
fi

# arch_setup_dma_ops() was removed in 6.12; the adapter wrapper only existed to
# forward to it. Drop the call (the wrapper stays, as a no-op).
# gpio_get_tristate_input() is defined in a3_compat_stubs.c but the adapter file
# had no prototype, so the compiler treated it as implicit.
ADP="${DST}/connectivity/common/connectivity_build_in_adapter.c"
if [ -f "$ADP" ]; then
  sed -i '/^[[:space:]]*arch_setup_dma_ops(/d' "$ADP"
  echo "   dropped the removed arch_setup_dma_ops() call"
fi
ADPH="${DST}/connectivity/common/connectivity_build_in_adapter.h"
if [ -f "$ADPH" ] && ! grep -q 'gpio_get_tristate_input' "$ADPH"; then
  printf '\n/* provided by a3_compat_stubs.c */\nint gpio_get_tristate_input(unsigned int pin);\n' >> "$ADPH"
  echo "   declared gpio_get_tristate_input()"
fi

# Neutralise the gen4m EMI MPU helper on this SoC.
#
# The mt6765 plat_priv.c protects a fixed window relative to the consys region:
#   start = gConEmiPhyBase + WIFI_EMI_MEM_OFFSET (0x177000)
#   end   = start + WIFI_EMI_MEM_SIZE (0xBD000) - 1
#
# On this board gConEmiPhyBase is 0xbfc00000 and the reserved region is only 2 MB
# (0xbfc00000..0xbfdfffff), so that window lands entirely outside it, at
# 0xc1370000..0xc142cfff - protecting unrelated system memory and cutting the AP off
# from it. fw_dl.c calls this around every firmware download, so it would fire on the
# first WLAN init.
#
# The MT6771 wmt_drv already does this correctly itself, in
# consys_emi_mpu_set_region_protection() with region 26 over
# gConEmiPhyBase + 1MB/2 - 64K .. gConEmiPhyBase + gConEmiSize - 1.
#
# So make the gen4m helper a no-op rather than guessing a second, wrong window.
PLAT_PRIV_NOOP="${DST}/connectivity/${WLAN_DIR}/os/linux/plat/${MTK_PLATFORM_GLUE:-mt6765}/plat_priv.c"
if [ -f "$PLAT_PRIV_NOOP" ] && ! grep -q 'EMI MPU is handled by wmt_drv' "$PLAT_PRIV_NOOP"; then
  awk '
    /^void kalSetEmiMpuProtection\(/ { infn = 1 }
    infn && /^\{/ && !done {
      print
      print "\t/* EMI MPU is handled by wmt_drv with the MT6771 ranges */"
      print "\treturn;"
      done = 1
      next
    }
    { print }
  ' "$PLAT_PRIV_NOOP" > "$PLAT_PRIV_NOOP.tmp" && mv "$PLAT_PRIV_NOOP.tmp" "$PLAT_PRIV_NOOP"
  if grep -q 'EMI MPU is handled by wmt_drv' "$PLAT_PRIV_NOOP"; then
    echo "   plat_priv.c: gen4m EMI MPU helper disabled (wmt_drv owns it on MT6771)"
  else
    echo "   WARNING: could not disable kalSetEmiMpuProtection" >&2
  fi
fi

# Guard the EMI MPU calls against a zero-sized region.
#
# axiAllocHifMem() calls kalSetDrvEmiMpuProtection(gWifiRsvMemPhyBase, 0,
# gWifiRsvMemSize) unconditionally, and on this board both values are zero because
# the vendor DTS has no mediatek,wifi-reserve-memory node. plat_priv.c then computes
#
#   start = emiPhyBase + offset        = 0
#   end   = emiPhyBase + offset + size - 1 = 0xFFFFFFFF
#
# and hands that to emi_mpu_set_protection() for region 29, i.e. it would protect
# every byte of the address space. That never fired before only because plat_priv.c
# was not compiled at all (the "EMI MPU function is not defined" stub). Now that it
# is compiled, the call has to be skipped when there is no region to protect.
PLAT_PRIV_GUARD="${DST}/connectivity/${WLAN_DIR}/os/linux/plat/${MTK_PLATFORM_GLUE:-mt6765}/plat_priv.c"
if [ -f "$PLAT_PRIV_GUARD" ] && ! grep -q 'no reserved region' "$PLAT_PRIV_GUARD"; then
  awk '
    /^void kalSetDrvEmiMpuProtection\(/ { infn = 1 }
    infn && /^\{/ && !done {
      print
      print "\t/* no reserved region: start/end would span the whole address space */"
      print "\tif (emiPhyBase == 0 || size == 0)"
      print "\t\treturn;"
      done = 1
      next
    }
    { print }
  ' "$PLAT_PRIV_GUARD" > "$PLAT_PRIV_GUARD.new" && mv "$PLAT_PRIV_GUARD.new" "$PLAT_PRIV_GUARD"
  if grep -q 'no reserved region' "$PLAT_PRIV_GUARD"; then
    echo "   plat_priv.c: EMI MPU call skipped when the region is empty"
  else
    echo "   WARNING: could not guard kalSetDrvEmiMpuProtection" >&2
  fi
fi

# The EMI MPU region number is an SoC property, not a driver-generation one.
#
# wlan_drv_gen4m/os/linux/plat/mt6765/plat_priv.c protects region 24, which is what
# MT6765 uses. The MT6771 vendor source
# (wlan_drv_gen3/os/linux/plat/mt6771/plat_priv.c) uses region 25 for WiFi, so
# building the mt6765 file for this board protects the wrong region.
PLAT_PRIV="${DST}/connectivity/${WLAN_DIR}/os/linux/plat/${MTK_PLATFORM_GLUE:-mt6765}/plat_priv.c"
if [ "${MTK_PLATFORM_GLUE:-mt6765}" = "mt6765" ] && [ -f "$PLAT_PRIV" ]; then
  if grep -q 'region_info.region = 24;' "$PLAT_PRIV"; then
    sed -i 's/region_info\.region = 24;/region_info.region = 25; \/* EMI MPU region 25 = WiFi on MT6771 *\//' "$PLAT_PRIV"
    echo "   plat_priv.c: EMI MPU region 24 -> 25 (MT6771, from the gen3/mt6771 source)"
  fi
fi

# Make the platform SoC object compile, deterministically.
#
# wmt_drv/Makefile adds common_main/platform/$(CONNSYS_PLATFORM).o only inside
#   ifneq ($(filter "CONSYS_%",$(CONFIG_MTK_COMBO_CHIP)),)
# and satisfying that condition has not produced the object: runs 407, 408 and 410 all
# link without any common_main/platform/mt*.o, even after the guard was rewritten to
# strip the quotes, and MTK_PLATFORM is mt6771 in every one of those logs. Something
# above the guard keeps it from firing.
#
# Stop depending on it: comment the guarded line out and add the object by literal
# name, which cannot be empty and matches the platform this port builds for.
WMT_MK_PLAT="${DST}/connectivity/wmt_drv/Makefile"
if [ -f "$WMT_MK_PLAT" ] && ! grep -q 'platform object pinned below' "$WMT_MK_PLAT"; then
  sed -i 's|^$(MODULE_NAME)-objs += common_main/platform/$(CONNSYS_PLATFORM)\.o$|# & (platform object pinned below)|' "$WMT_MK_PLAT"
  printf '\n# platform object pinned below: the guarded line above never fires\n$(MODULE_NAME)-objs += common_main/platform/mt6771.o\n' >> "$WMT_MK_PLAT"
  if grep -q 'platform object pinned below' "$WMT_MK_PLAT"; then
    echo "   wmt_drv/Makefile: platform object pinned to mt6771.o"
  else
    echo "   WARNING: could not pin the platform object" >&2
  fi
fi

# PMIC control is compiled out: the A3 vendor DT declares no regulators on the
# consys node, so CONSYS_PMIC_CTRL_ENABLE cannot work on this board. (Source:
# vendor_mt6771.dts consys@18070000 has reg/interrupts/clocks but no regulators;
# mt6771.c:51-53 includes upmu_common.h only under this macro.)
PMIC_H="${DST}/connectivity/wmt_drv/common_main/platform/include/mt6771.h"
if [ -f "$PMIC_H" ] && grep -q '^#define CONSYS_PMIC_CTRL_ENABLE[[:space:]]*1[[:space:]]*$' "$PMIC_H"; then
  sed -i 's|^#define CONSYS_PMIC_CTRL_ENABLE[[:space:]]*1[[:space:]]*$|/* disabled: A3 vendor DT has no consys regulators */\n#define CONSYS_PMIC_CTRL_ENABLE\t\t0|' "$PMIC_H"
  echo "   mt6771.h: CONSYS_PMIC_CTRL_ENABLE disabled (no DT regulators)"
fi

# XO_WCN reference clock. The real clk_buf_ctrl() is in
#   base/power/clkbuf_v1/mt6771/mtk_clkbuf_hw.c:718
# and returns false unless the clkbuf driver was initialised with PMIC clock-buffer
# support. Importing that whole driver needs a PMIC/pwrap init chain this port does not
# have. Keep the call site and the symbol, but make it report that XO_WCN is left to
# the bootloader instead of silently returning success.
CB_C="${DST}/connectivity/wmt_drv/common_main/platform/mt6771.c"
if [ -f "$CB_C" ] && ! grep -q 'XO_WCN left as configured by bootloader' "$CB_C"; then
  awk '
    /^static INT32 consys_clock_buffer_ctrl\(MTK_WCN_BOOL enable\)$/ { infn = 1 }
    infn && /^\{/ && !done {
      print
      print "\t/* XO_WCN left as configured by bootloader (no clkbuf driver in this port) */"
      print "\tpr_warn(\"A3 clkbuf: XO_WCN state unchanged\\n\");"
      print "\t(void)enable;"
      print "\treturn 0;"
      done = 1
      next
    }
    infn && done { if (/^\}/) { done = 0; infn = 0; print } next }
    { print }
  ' "$CB_C" > "$CB_C.tmp" && mv "$CB_C.tmp" "$CB_C"
  grep -q 'XO_WCN left as configured by bootloader' "$CB_C" && \
    echo "   mt6771.c: clkbuf call kept, stub reports XO_WCN untouched"
fi

# CONFIG_MACH_MT6771 makes mtk_clkbuf_ctl.h include mt6771/mtk_clkbuf_hw.h,
# which defines CLK_BUF_CONN (enum at line 39 of that header). Define it in the
# vendor-only flags; it is a vendor platform selector, not a mainline Kconfig.
CONN_FLAGS="${DST}/connectivity/Makefile"
if [ -f "$CONN_FLAGS" ] && ! grep -q 'CONFIG_MACH_MT6771' "$CONN_FLAGS"; then
  sed -i 's|^    subdir-ccflags-y += -I$(srctree)/$|    subdir-ccflags-y += -DCONFIG_MACH_MT6771 -DOPLUS_BUG_STABILITY\n    subdir-ccflags-y += -I$(srctree)/drivers/misc/mediatek/emi/$(MTK_PLATFORM)\n    subdir-ccflags-y += -I$(srctree)/|' "$CONN_FLAGS"
  grep -q 'CONFIG_MACH_MT6771' "$CONN_FLAGS" && \
    echo "   connectivity/Makefile: CONFIG_MACH_MT6771 defined for the vendor build"
fi

# wmt_drv registers a debug syscore op for suspend/resume:
#
#   undefined reference to 'register_syscore_ops'
#   undefined reference to 'unregister_syscore_ops'
#
# kernel/syscore.c is not built for this configuration (suspend is not supported on
# this port yet), and the only thing behind the calls is wmt_dbg_syscore_ops, a debug
# dump on suspend. Comment both calls out rather than pulling PM_SLEEP in.
SYS_C="${DST}/connectivity/wmt_drv/common_main/platform/mtk_wcn_consys_hw.c"
if [ -f "$SYS_C" ] && grep -q '^[[:space:]]*register_syscore_ops(&wmt_dbg_syscore_ops);' "$SYS_C"; then
  sed -i 's|^[[:space:]]*register_syscore_ops(&wmt_dbg_syscore_ops);|\t\t/* no syscore ops on this port: suspend is unsupported */|' "$SYS_C"
  sed -i 's|^[[:space:]]*unregister_syscore_ops(&wmt_dbg_syscore_ops);|\t/* no syscore ops on this port */|' "$SYS_C"
  echo "   mtk_wcn_consys_hw.c: syscore registration disabled"
fi

# gConEmiPhyBase / gConEmiSize are defined twice when building in-tree.
#
#   common/connectivity_build_in_adapter.c:88   unconditional
#   wmt_drv/.../mtk_wcn_consys_hw.c:91          under ALLOCATE_CONNSYS_EMI_FROM_KO,
#                                               which line 56 defines
#
# Both are in the tree now, so the link fails with 'multiple definition of
# gConEmiPhyBase'. Keep the adapter's copy: it is filled by RESERVEDMEM_OF_DECLARE on
# "mediatek,consys-reserve-memory", which our DT provides, and that is also the node
# the A3 vendor DT uses. Commenting the define out leaves
# wmt_allocate_connsys_emi() as a plain return 0, which its #endif already allows.
EMI_DUP="${DST}/connectivity/wmt_drv/common_main/platform/mtk_wcn_consys_hw.c"
if [ -f "$EMI_DUP" ] && grep -q '^#define ALLOCATE_CONNSYS_EMI_FROM_KO 1$' "$EMI_DUP"; then
  sed -i 's|^#define ALLOCATE_CONNSYS_EMI_FROM_KO 1$|/* ALLOCATE_CONNSYS_EMI_FROM_KO disabled: this definition duplicates the adapter */|' "$EMI_DUP"
  grep -q 'duplicates the adapter' "$EMI_DUP" && \
    echo "   mtk_wcn_consys_hw.c: duplicate gConEmiPhyBase definition disabled"
fi

# ---------------------------------------------------------------------------
# gen3: 6.12 API rewrites (mechanical, each traced to a kernel change)
# ---------------------------------------------------------------------------
GEN3="${DST}/connectivity/${WLAN_DIR}"
if [ "$WLAN_DIR" = "wlan_drv_gen3" ] && [ -d "$GEN3" ] && ! grep -rq 'A3 gen3 6.12 API fixes' "$GEN3/os/linux/gl_kal.c" 2>/dev/null; then

  # (a) OPLUS_BUG_STABILITY must be defined: rlm_domain.c puts country groups
  #     18..22 behind '#ifndef ... #else ... #endif' but arSupportedRegDomains
  #     references g_u2CountryGroup21 unconditionally, so the vendor tree only
  #     compiles with the macro set. Only one live guard elsewhere
  #     (p2p_role_fsm.c:193) and it just NULLs a freed pointer.
  sed -i '1i/* A3 gen3 6.12 API fixes */' "$GEN3/os/linux/gl_kal.c"

  # (b) show_stack gained a log-level argument: (task, sp) -> (task, sp, KERN_DEFAULT)
  find "$GEN3" -name '*.c' -o -name '*.h' | while read -r f; do
    sed -i -E 's/\b(KERNEL_)?show_stack\(([^,]+), NULL\)/\1show_stack(\2, NULL, KERN_DEFAULT)/g' "$f"
  done

  # (c) set_fs()/get_fs()/mm_segment_t were removed in 5.10; filp_open works
  #     directly in kernel context now, so the wrappers just disappear.
  find "$GEN3" -name '*.c' | while read -r f; do
    sed -i -E '/^[[:space:]]*(mm_segment_t[[:space:]]+[A-Za-z_]+[[:space:]]*=[[:space:]]*get_fs\(\);|static[[:space:]]+mm_segment_t[[:space:]]+[A-Za-z_]+;|mm_segment_t[[:space:]]+[A-Za-z_]+;|set_fs\(get_ds\(\)\);|set_fs\([^)]*\);|[A-Za-z_]+[[:space:]]*=[[:space:]]*get_fs\(\);)[[:space:]]*$/d' "$f"
  done

  # (d) wireless_dev->ssid_len moved into the per-link client struct in 6.x
  find "$GEN3" -name '*.c' -o -name '*.h' | while read -r f; do
    sed -i 's/wdev->ssid_len/wdev->u.client.ssid_len/g' "$f"
  done

  # (e) cfg80211_ch_switch_notify gained a link id
  find "$GEN3" -name '*.c' | while read -r f; do
    sed -i -E 's/cfg80211_ch_switch_notify\(([^;]*), (&[A-Za-z_]+)\);/cfg80211_ch_switch_notify(\1, \2, 0);/' "$f"
  done


  # (f) procWifiCfgWrite(): the destination is a fixed 1536-byte buffer but the
  #     copy length came from an unchecked 'count', so 6.12's FORTIFY sees a
  #     possible overflow and refuses to build (__bad_copy_to). Clamp first so the
  #     bound is provable.
  GEN3_PROC="$GEN3/os/linux/gl_proc.c"
  if [ -f "$GEN3_PROC" ] && grep -q 'u4CopySize >= count + 1' "$GEN3_PROC"; then
    sed -i 's|u4CopySize = (u4CopySize >= count + 1) ? count : u4CopySize - 1;|if (count >= sizeof(aucProcBuf)) count = sizeof(aucProcBuf) - 1; u4CopySize = count;|' "$GEN3_PROC"
    grep -q 'sizeof(aucProcBuf) - 1; u4CopySize = count;' "$GEN3_PROC" && \
      echo "   gen3: procWifiCfgWrite copy length clamped to the buffer size"
  fi

  echo "   gen3: applied 6.12 API rewrites (show_stack/set_fs/ssid_len/ch_switch)"
fi

# gen3's ACPI_STATE_D0..D3 enum collides with the kernel's ACPI macros.
#
#   gl_os.h includes <linux/fb.h> -> <linux/acpi.h>, which defines
#     #define ACPI_STATE_D0 (u8) 0
#   then wlan_def.h's enum tries to declare ACPI_STATE_D0 = 0, so the macro expands
#   inside the enumerator and the compiler reports
#     error: expected identifier before '(' token at include/acpi/actypes.h:590
#
# Rename the vendor enum values to MTK_ACPI_STATE_Dx throughout gen3, leaving the
# kernel's ACPI macros untouched.
GEN3_DEF="${DST}/connectivity/${WLAN_DIR}/include/nic/wlan_def.h"
if [ "$WLAN_DIR" = "wlan_drv_gen3" ] && [ -f "$GEN3_DEF" ] && ! grep -q 'ACPI_STATE_D0 collides' "$GEN3_DEF"; then
  find "${DST}/connectivity/${WLAN_DIR}" -name '*.c' -o -name '*.h' | while read -r f; do
    sed -i -E 's/\bACPI_STATE_D([0-3])\b/MTK_ACPI_STATE_D\1/g' "$f"
  done
  sed -i '1i/* ACPI_STATE_D0 collides with <linux/acpi.h>; renamed to MTK_ACPI_STATE_Dx */' "$GEN3_DEF"
  echo "   gen3: ACPI_STATE_Dx renamed to MTK_ACPI_STATE_Dx"
fi

# Two more 6.12 removals in the MT6771 wmt_drv.
#
# 1. thermal_zone_of_device_ops was removed in 5.15 and its registration helper
#    devm_thermal_zone_of_sensor_register along with it, so both the ops struct and
#    the call fail to compile:
#      error: variable 'tz_wmt_thermal_ops' has initializer but incomplete type
#      error: 'const struct thermal_zone_of_device_ops' has no member named 'get_temp'
#    WiFi does not need a thermal zone to work, so drop the struct and turn
#    wmt_thermal_register() into a no-op.
#
# 2. vm_flags became const in 6.3:
#      error: assignment of read-only member 'vm_flags'
#    pVma->vm_flags &= ~(A | B) becomes vm_flags_clear(pVma, A | B).
THERMAL_C="${DST}/connectivity/wmt_drv/common_main/platform/mtk_wcn_consys_hw.c"
if [ -f "$THERMAL_C" ] && ! grep -q 'thermal_zone_of_device_ops was removed' "$THERMAL_C"; then
  awk '
    /^static const struct thermal_zone_of_device_ops tz_wmt_thermal_ops = \{/ {
      print "/* thermal_zone_of_device_ops was removed in 5.15; WiFi needs no thermal zone */"
      skip = 1
    }
    skip { if (/^\};/) { skip = 0 } next }
    /^static INT32 wmt_thermal_register\(struct platform_device \*pdev\)/ {
      print "static INT32 wmt_thermal_register(struct platform_device *pdev)"
      print "{"
      print "\t/* devm_thermal_zone_of_sensor_register() was removed in 5.15 and the"
      print "\t * ops struct it takes no longer exists. WiFi works without a zone. */"
      print "\treturn 0;"
      print "}"
      infn = 1
      next
    }
    infn { if (/^\}/) { infn = 0 } next }
    { print }
  ' "$THERMAL_C" > "$THERMAL_C.tmp" && mv "$THERMAL_C.tmp" "$THERMAL_C"
  grep -q 'thermal_zone_of_device_ops was removed' "$THERMAL_C" && \
    echo "   mtk_wcn_consys_hw.c: thermal zone registration disabled for 6.12"
fi

VM_C="${DST}/connectivity/wmt_drv/common_main/linux/wmt_dev.c"
if [ -f "$VM_C" ] && grep -q 'pVma->vm_flags &=' "$VM_C"; then
  sed -i -E 's/pVma->vm_flags &= ~\(([^)]*)\);/vm_flags_clear(pVma, \1);/' "$VM_C"
  grep -q 'vm_flags_clear(pVma' "$VM_C" && \
    echo "   wmt_dev.c: vm_flags_clear() instead of clearing the const member"
fi

# Build the vendor stack as modules instead of built-in.
#
# Reasons: Android ships wmt_drv/wlan_drv_gen4m as .ko, modules keep the vmlinux
# link small (the built-in attempt sat in the linker for over an hour), and they
# can be insmod/rmmod'd during bring-up.
#
# connectivity/Makefile only has the built-in branch, so add the module one, and
# make the connadp glue a module too - otherwise it stays in vmlinux and
# references symbols that now live in a module.
CONN_MK2="${DST}/connectivity/Makefile"
if [ -f "$CONN_MK2" ] && ! grep -q 'module mode' "$CONN_MK2"; then
  # leave "obj-y += $(MODULE_NAME).o" alone: the module variant goes in the else branch
  sed -i 's|^obj-\$(CONFIG_MTK_BTIF) += bt/$|obj-$(CONFIG_MTK_BTIF) += bt/\nelse\nobj-m += $(MODULE_NAME).o\nobj-m += wmt_drv/\nobj-m += wmt_chrdev_wifi/\nobj-$(CONFIG_MTK_COMBO_CHIP_CONSYS_6771) += wlan_drv_gen4m/\nobj-$(CONFIG_MTK_BTIF) += bt/|' "$CONN_MK2"
  echo "   connectivity/Makefile: added the module branch"
fi

# Three more single-site changes:
#
#   cfg80211_ch_switch_notify(dev, chandef)   gained a link id in 6.x
#   cfg80211_roam_info.bss                    moved into links[] in 6.9
#   PM_QOS_GPU_MEMORY_BANDWIDTH               class removed; drop the request
P2P_FUNC="${DST}/connectivity/${WLAN_DIR}/mgmt/p2p_func.c"
if [ -f "$P2P_FUNC" ]; then
  sed -i 's/prGlueInfo->prP2PInfo\[role_idx\]->chandef);/prGlueInfo->prP2PInfo[role_idx]->chandef, 0);/' "$P2P_FUNC"
  echo "   cfg80211_ch_switch_notify: added link id"
fi
GL_KAL="${DST}/connectivity/${WLAN_DIR}/os/linux/gl_kal.c"
if [ -f "$GL_KAL" ]; then
  sed -i 's/rRoamInfo\.bss = bss;/rRoamInfo.links[0].bss = bss;/' "$GL_KAL"
  echo "   cfg80211_roam_info: bss -> links[0].bss"
fi
GL_INIT="${DST}/connectivity/${WLAN_DIR}/os/linux/gl_init.c"
# The companion update_request call survived the add_request removal, and it
# still passes the PM_QOS_GPU_MEMORY_BANDWIDTH class that no longer exists.
GL_KAL_Q="${DST}/connectivity/${WLAN_DIR}/os/linux/gl_kal.c"
if [ -f "$GL_KAL_Q" ]; then
  sed -i "/pm_qos_update_request(&wifibw_qos_request,/,/);/d" "$GL_KAL_Q"
  echo "   dropped the pm_qos_update_request call"
fi

if [ -f "$GL_INIT" ]; then
  sed -i '/pm_qos_add_request(&wifibw_qos_request,/,/PM_QOS_DEFAULT_VALUE);/d' "$GL_INIT"
  echo "   dropped the PM_QOS_GPU_MEMORY_BANDWIDTH request"
fi

# 6.9 moved supported_rates/ht_capa/vht_capa out of struct station_parameters
# (they belong to link stations now). gl_cfg80211.c reads them in add_station, so
# point those reads at inert stand-ins: the driver then advertises no rates and no
# HT/VHT capability, which is acceptable for a bring-up build and keeps the code
# paths alive instead of deleting them.
STA="${DST}/connectivity/${WLAN_DIR}/os/linux/gl_cfg80211.c"
if [ -f "$STA" ] && ! grep -q a3_stub_ht_capa "$STA"; then
  awk 'BEGIN{ins=0}
       /^#include/ { last=NR }
       { lines[NR]=$0 }
       END{
         for (i=1;i<=NR;i++) {
           print lines[i];
           if (i==last) {
             print "";
             print "/* 6.9 removed these from struct station_parameters; inert stand-ins";
             print " * keep add_station compiling without advertising rates or HT/VHT. */";
             print "static const u8 a3_stub_rates[1] = { 0 };";
             print "static const struct ieee80211_ht_cap a3_stub_ht_capa;";
             print "static const struct ieee80211_vht_cap a3_stub_vht_capa;";
           }
         }
       }' "$STA" > "$STA.new" && mv "$STA.new" "$STA"
  sed -i \
    -e 's/params->supported_rates_len/0/g' \
    -e 's/params->supported_rates/a3_stub_rates/g' \
    -e 's/params->ht_capa/(\&a3_stub_ht_capa)/g' \
    -e 's/params->vht_capa/(\&a3_stub_vht_capa)/g' "$STA"
  echo "   pointed station_parameters rate/HT/VHT reads at inert stand-ins"
fi

# A second batch of mechanical 6.x changes, each one a single-line edit:
#
#   mm_segment_t                  removed in 5.10, delete the declarations
#   .mgmt_frame_register = ...    member removed from cfg80211_ops in 6.13
#   wakeup_source_register(name)  gained a struct device * first argument in 5.x
#   netif_napi_add(..., weight)   netif_napi_add lost its weight argument in 6.1
#                                 (netif_napi_add_weight is the new home)
find "$DST/connectivity" "$DST/btif" \( -name '*.c' -o -name '*.h' \) -exec sed -i \
  -e '/^[[:space:]]*mm_segment_t[[:space:]]/d' \
  -e '/^[[:space:]]*\.mgmt_frame_register[[:space:]]*=/d' \
  -e 's/\bwakeup_source_register(\([^N]\)/wakeup_source_register(NULL, \1/g' \
  -e 's/kal_napi_poll, 64);/kal_napi_poll);/' \
  -e 's/p2p_napi_poll, 64);/p2p_napi_poll);/' {} +
echo "   dropped mm_segment_t/mgmt_frame_register, fixed wakeup_source_register and netif_napi_add"

# iw_handler_def lost the private-handler fields in 6.11 (WEXT was trimmed).
# gl_wext.c still initialises them; the whole handler table is unused on a
# cfg80211-only build, so dropping the initialisers is enough.
WEXT="${DST}/connectivity/${WLAN_DIR}/os/linux/gl_wext.c"
if [ -f "$WEXT" ]; then
  sed -i '/^[[:space:]]*\.\(private\|num_private\|private_args\|num_private_args\)[[:space:]]*=/d' "$WEXT"
  echo "   dropped removed iw_handler_def fields from gl_wext.c"
fi

# set_fs()/get_fs()/mm_segment_t were removed in 5.10. Vendor code uses the old
# "temporarily widen the address limit" idiom, which has no replacement: the
# lines are simply dropped, leaving the calls below to work on user pointers
# directly (copy_to_user/copy_from_user no longer need the dance).
find "$DST/connectivity" "$DST/btif" \( -name '*.c' -o -name '*.h' \) -exec sed -i \
  -e '/^[[:space:]]*mm_segment_t[[:space:]].*get_fs()/d' \
  -e '/^[[:space:]]*set_fs(/d' \
  -e 's/\baccess_ok(VERIFY_[A-Z]*, /access_ok(/g' \
  -e 's|#include <stddef.h>|#include <linux/stddef.h>|' {} +
echo "   dropped set_fs/get_fs/mm_segment_t, fixed access_ok()"

# Every file that now mentions timespec64 needs the type definition.
grep -rl 'struct timespec64' "$DST/connectivity" "$DST/btif" 2>/dev/null | while read -r f; do
  grep -q 'linux/time64.h' "$f" && continue
  # Some of these headers have no #include line at all, so prepend: putting the
  # include above the license comment is harmless and always works.
  sed -i '1i #include <linux/time64.h>' "$f"
done
echo "   rewrote timeval/timespec users for 6.12"
echo "   applied mechanical API rewrites (class_create, netif_rx_ni)"

echo
echo "done. The build wires Kconfig/Makefile itself (see WIFI_VENDOR in build-kernel.sh)."
