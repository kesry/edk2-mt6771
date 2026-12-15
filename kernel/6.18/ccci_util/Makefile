# SPDX-License-Identifier: GPL-2.0
ccflags-y += -I$(srctree)/drivers/misc/mediatek/ccci-util
ccflags-y += -I$(srctree)/drivers/misc/mediatek/ccci-util/include

obj-$(CONFIG_MTK_A3_CCCI_UTIL) += ccci_util_lib.o
ccci_util_lib-y := ccci_util_lib_fo.o
ccci_util_lib-y += ccci_util_lib_load_img.o
ccci_util_lib-y += ccci_util_lib_sys.o
ccci_util_lib-y += ccci_private_log.o
ccci_util_lib-y += ccci_util_lib_time.o
ccci_util_lib-y += ccci_util_lib_main.o
ccci_util_lib-y += ccci_util_ld_md_errno.o
ccci_util_lib-y += ccci_util_broadcast.o
ccci_util_lib-y += ccci_util_sib.o
ccci_util_lib-y += ccci_platform_stubs.o
