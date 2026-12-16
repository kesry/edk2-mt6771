# SPDX-License-Identifier: GPL-2.0
#
# MT6771 ECCCI modem driver, vendored from the android10 4.14 tree.
#
# The vendor Makefile pulled include paths out of drivers/misc/mediatek/{ccmni,
# conn_md,base/power,scp,pmic} and drivers/devfreq, none of which exist here. The
# replacements live in this tree:
#   include/            stand-ins for the BSP headers ccci includes
#   ccci_platform_stubs.c  the BSP functions those headers declare
#   ../mediatek-ccci-util/include   the shared mt-plat headers (mtk_ccci_common.h)
#
# Only the mt6771 platform directory is imported. DPMAIF (mt6873+ data path) and
# C2K/MD3 are not: MD_GENERATION 6293 selects CLDMA for data and CCIF for
# control, and MD3 support is off.
subdir-ccflags-y += -I$(src)
subdir-ccflags-y += -I$(src)/inc
subdir-ccflags-y += -I$(src)/mt6771
subdir-ccflags-y += -I$(src)/port
subdir-ccflags-y += -I$(src)/udc
subdir-ccflags-y += -I$(src)/udc/udc_lib_inc
subdir-ccflags-y += -I$(src)/include
subdir-ccflags-y += -I$(src)/../mediatek-ccci-util/include

obj-$(CONFIG_MTK_A3_ECCCI) += ccci_core.o ccci_bm.o ccci_modem.o modem_sys1.o
obj-$(CONFIG_MTK_A3_ECCCI) += ccci_platform_stubs.o
obj-$(CONFIG_MTK_A3_ECCCI) += fsm/
obj-$(CONFIG_MTK_A3_ECCCI) += hif/
obj-$(CONFIG_MTK_A3_ECCCI) += port/
obj-$(CONFIG_MTK_A3_ECCCI) += udc/
obj-$(CONFIG_MTK_A3_ECCCI) += mt6771/
