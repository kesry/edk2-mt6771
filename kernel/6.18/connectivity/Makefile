# SPDX-License-Identifier: GPL-2.0
#
# MediaTek MT6771 / MT6631 connectivity stack, ported from the working
# Android 11 vendor tree (Winkmoon/android_kernel_xinran_oppo_mt6771) to
# mainline 6.18.
#
# The vendor Makefile pulled headers from drivers/misc/mediatek/{base,include,eccci},
# which mainline does not have. The shims that replace them live in this
# directory's include/ folder; everything else is the vendor build.
#
ifneq ($(KERNELRELEASE),)

# --- mainline replacements for the vendor include paths -------------------
subdir-ccflags-y += -I$(srctree)/
subdir-ccflags-y += -I$(src)
subdir-ccflags-y += -I$(src)/include
subdir-ccflags-y += -I$(srctree)/drivers/clk/mediatek/
subdir-ccflags-y += -I$(srctree)/drivers/pinctrl/mediatek/
subdir-ccflags-y += -I$(srctree)/drivers/mmc/core
subdir-ccflags-y += -include $(src)/include/wcn_compat.h

# include roots of the vendor modules, so a module can see another modules headers
subdir-ccflags-y += -I$(src)/wmt_drv/common_main/include
subdir-ccflags-y += -I$(src)/wmt_drv/common_main/core/include
subdir-ccflags-y += -I$(src)/wmt_drv/common_main/linux/include
subdir-ccflags-y += -I$(src)/wmt_drv/common_main/platform/include
subdir-ccflags-y += -I$(src)/wlan_drv_gen3/include
# the build-in adapters under common/ (wmt_build_in_adapter.h, connectivity_build_in_adapter.h)
subdir-ccflags-y += -I$(src)/common
subdir-ccflags-y += -I$(src)/wlan_drv_gen3/os/linux/include

# --- the vendor build variables ------------------------------------------
MODULE_NAME := connadp
obj-y += $(MODULE_NAME).o
$(MODULE_NAME)-objs += common/connectivity_build_in_adapter.o
$(MODULE_NAME)-objs += common/wmt_build_in_adapter.o

# [port 6.18] The WLAN driver is built as a module (see the MODULAR WLAN note further down), so
# this is no longer forced on globally. The built-in parts that still test it set it themselves;
# leaving it unset for wlan_drv_gen3 makes its Makefile take the obj-m branch.
# [port 6.18] Pin the chip explicitly.
#
# wlan_drv_gen3/Makefile picks the WiFi HIF directory with
#   $(filter "CONSYS_6797" ... "CONSYS_6771", $(CONFIG_MTK_COMBO_CHIP))
# and falls back to WLAN_CHIP_ID=MT6630 (SDIO HIF, wrong chip) when that string is empty. The value
# normally comes from the Kconfig string symbol, which is not guaranteed to be visible to the
# sub-make. Exporting it here makes the selection deterministic, and it must stay in sync with
# CONFIG_MTK_COMBO_CHIP_CONSYS_6771 in the defconfig.
export CONFIG_MTK_COMBO_CHIP="CONSYS_6771"

# [port 6.18] The SoC name. Android builds pass these, and wmt_drv/Makefile turns them into
# CONNSYS_PLATFORM, which selects the platform object:
#
#     CONNSYS_PLATFORM := $(TARGET_BOARD_PLATFORM_WMT)   -> common_main/platform/mt6771.o
#     MTK_PLATFORM     := $(MTK_PLATFORM_WMT)            -> an include path, and the mt6735 checks
#
# With neither set, CONNSYS_PLATFORM is empty, mt6771.o is never built, and everything it provides
# resolves to the __weak stubs in mtk_wcn_consys_hw.c - the platform driver never probes, the IC ops
# table is NULL, and COMBO_IOCTL_GET_SOC_CHIP_ID returns 0 with
# "mtk_wcn_get_consys_ic_ops: Does not support on combo" in dmesg.
export MTK_PLATFORM_WMT=mt6771
export TARGET_BOARD_PLATFORM_WMT=mt6771
export CONFIG_MTK_COMBO_WIFI_HIF=axi
export MTK_ANDROID_WMT=y
export MTK_ANDROID_EMI=y
export ADAPTOR_OPTS=CONNAC
export WIFI_IP_SET=1
export AUTOCONF_H := $(abspath $(objtree))/include/generated/autoconf.h

# [port 6.18] The vendor tree declares many file-local helpers without prototypes (they were static
# or simply tolerated under the vendor build flags). Mainline builds with -Wmissing-prototypes, which
# turned that into a one-error-per-build whack-a-mole. Silencing it for this subtree only; each
# occurrence that actually matters has been made static as it surfaced.
subdir-ccflags-y += -Wno-missing-prototypes
# Same class: vendor globals without a prototype in any header.
subdir-ccflags-y += -Wno-missing-declarations
# [port 6.18] MODULAR WLAN: the built-in macros below are set per subtree instead of globally.
#
# cfg80211 has to be a module for the same reason the distribution builds it that way: a built-in
# cfg80211 initialises from a late_initcall, which runs before the root filesystem is mounted, so
# request_firmware() cannot find /lib/firmware/regulatory.db and the regulatory domain stays
# "world" (every 5 GHz channel passive-scan only). As a module it is loaded by udev/modprobe after
# the root filesystem is up, which is when the file is there.
#
# A module cannot be referenced from built-in code, so the WLAN driver becomes a module too. The
# rest of the connectivity stack stays built in and keeps the macros it was written against.

obj-y += btif/
obj-y += wmt_drv/
obj-y += wmt_chrdev_wifi/
obj-y += bt_drv/
obj-y += gps_drv/
obj-y += fmradio_drv/
obj-y += wlan_drv_gen3/

endif
