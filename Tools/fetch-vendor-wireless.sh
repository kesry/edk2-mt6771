#!/bin/sh
# Import the vendor MTK connectivity stack (WMT + gen4m WLAN + BTIF) into a
# kernel source tree.
#
# The vendor code is ~13 MB / 400+ files and carries MediaTek's copyright, so it
# is not stored in this repository. It is fetched from a public vendor tree at a
# pinned commit instead, which keeps builds reproducible without bloating git.
#
# Usage:
#   fetch-vendor-wireless.sh <kernel-src-dir>
#
# The tree used is huawei-mediatek-devs/android_kernel_huawei_kobe2 (MT6765,
# lineage-18.1). MT6765 is the same "connac" generation as MT6771, and its
# wlan_drv_gen4m has chips/connac - the backend that drives the MT6631 in this
# phone. See docs/wifi-research.md.
set -eu

SRC=${1:?kernel source directory}
REPO=${WIFI_REPO:-https://gh-proxy.com/https://github.com/huawei-mediatek-devs/android_kernel_huawei_kobe2.git}
BRANCH=${WIFI_BRANCH:-lineage-18.1}
COMMIT=${WIFI_COMMIT:-05edffbaf5085d6ffe6e6ba0afdf3f12ff3ae036}
WORK=${WORK:-$PWD/work/vendor-wireless}

[ -d "$SRC" ] || { echo "no kernel tree at $SRC" >&2; exit 1; }

if [ ! -d "$WORK/.git" ]; then
  echo "== fetching vendor connectivity (sparse) =="
  mkdir -p "$(dirname "$WORK")"
  git clone --depth 1 --filter=blob:none --sparse --branch "$BRANCH" "$REPO" "$WORK"
  git -C "$WORK" sparse-checkout set \
      drivers/misc/mediatek/connectivity \
      drivers/misc/mediatek/btif
fi

echo "== checking out $COMMIT =="
git -C "$WORK" fetch --depth 1 origin "$COMMIT" 2>/dev/null || true
git -C "$WORK" checkout -q "$COMMIT" 2>/dev/null || \
  echo "   note: staying on $BRANCH head"

DST="$SRC/drivers/misc/mediatek"
mkdir -p "$DST"
for d in connectivity btif; do
  [ -d "$WORK/drivers/misc/mediatek/$d" ] || { echo "missing $d in vendor tree" >&2; exit 1; }
  rm -rf "$DST/$d"
  cp -a "$WORK/drivers/misc/mediatek/$d" "$DST/"
  echo "   imported $d"
done

# The vendor code includes two MTK platform headers that mainline does not have.
# Both are only used for logging/diagnostics, so minimal stubs are enough.
INC="$SRC/include/mt-plat"
mkdir -p "$INC"
if [ ! -f "$INC/met_drv.h" ]; then
  cat > "$INC/met_drv.h" <<'HDR'
/* Minimal stub: the vendor connectivity code only uses these for tracing. */
#ifndef __MT_PLAT_MET_DRV_H__
#define __MT_PLAT_MET_DRV_H__
#define MET_START(_id)        do { } while (0)
#define MET_STOP(_id)         do { } while (0)
#define MET_TAG_HIT(_id)      do { } while (0)
#define met_tag_oneshot(_id, _name, _val) do { } while (0)
#endif
HDR
  echo "   wrote include/mt-plat/met_drv.h stub"
fi
if [ ! -f "$INC/aee.h" ]; then
  cat > "$INC/aee.h" <<'HDR'
/* Minimal stub: aee (MTK exception engine) is not present on mainline. */
#ifndef __MT_PLAT_AEE_H__
#define __MT_PLAT_AEE_H__
#define aee_kernel_exception(...)      do { } while (0)
#define aee_kernel_warning(...)        do { } while (0)
#define aee_kernel_warning_api(...)    do { } while (0)
#endif
HDR
  echo "   wrote include/mt-plat/aee.h stub"
fi

# The WMT detect code asks the platform RTC for a 32k clock so GPS can settle.
# Mainline has neither mtk_rtc.h nor the vendor's rtc_misc.h, and this port does
# not use GPS, so provide no-op stubs for both include paths.
if [ ! -f "$INC/mtk_rtc.h" ]; then
  cat > "$INC/mtk_rtc.h" <<'HDR'
/* Minimal stub: 32k clock hand-off used only by the GPS path. */
#ifndef __MTK_RTC_STUB_H__
#define __MTK_RTC_STUB_H__
enum {
	RTC_GPIO_USER_GPS = 0,
	RTC_GPIO_USER_BT  = 1,
	RTC_GPIO_USER_FM  = 2,
	RTC_GPIO_USER_WIFI = 3,
};
static inline int rtc_gpio_enable_32k(int user) { return 0; }
static inline int rtc_gpio_disable_32k(int user) { return 0; }
#endif
HDR
  echo "   wrote include/mt-plat/mtk_rtc.h stub"
fi

RTC_DIR="$SRC/include/linux/mfd/mt6397"
if [ ! -f "$RTC_DIR/rtc_misc.h" ]; then
  mkdir -p "$RTC_DIR"
  cat > "$RTC_DIR/rtc_misc.h" <<'HDR'
/* Minimal stub: the vendor WMT code includes this when CONFIG_RTC_DRV_MT6397
 * is set, but only ever calls rtc_gpio_enable_32k() from the GPS path. */
#ifndef __LINUX_MFD_MT6397_RTC_MISC_STUB_H__
#define __LINUX_MFD_MT6397_RTC_MISC_STUB_H__
enum {
	RTC_GPIO_USER_GPS = 0,
	RTC_GPIO_USER_BT  = 1,
	RTC_GPIO_USER_FM  = 2,
	RTC_GPIO_USER_WIFI = 3,
};
static inline int rtc_gpio_enable_32k(int user) { return 0; }
static inline int rtc_gpio_disable_32k(int user) { return 0; }
#endif
HDR
  echo "   wrote include/linux/mfd/mt6397/rtc_misc.h stub"
fi

echo
echo "done. Next: wire Kconfig/Makefile (patch 0009) and enable the configs."
