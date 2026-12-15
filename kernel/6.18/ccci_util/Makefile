# SPDX-License-Identifier: GPL-2.0
# $(src) rather than $(srctree)/drivers/misc/mediatek-ccci-util: the tree is
# copied in under that name at build time, and a hand-written path silently
# pointed at a directory that does not exist (mediatek/ccci-util vs
# mediatek-ccci-util) - the headers were simply not found.
ccflags-y += -I$(src)
ccflags-y += -I$(src)/include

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
ccci_util_lib-y += ccci_util_dummy.o
ccci_util_lib-y += ccci_platform_stubs.o
