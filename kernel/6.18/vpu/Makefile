# A3 hardware codec stacks - in-tree build file.
#
# Tools/build-kernel.sh copies kernel/6.18/vpu/ to
# <kernel-src>/drivers/misc/mediatek-a3codec/; the board patch adds the
# Kconfig/Makefile hookup. Everything below therefore describes the layout of
# that copy, not of the repository directory.
#
# Tools/vendor-shim-test.sh generates a nearly identical Kbuild for out-of-tree
# iteration; keep the two object lists in sync.

obj-$(CONFIG_MTK_A3_VPU) += a3-vpu.o
a3-vpu-y := vendor/vpu/2.0/vpu_drv.o \
            vendor/vpu/2.0/vpu_algo.o \
            vendor/vpu/2.0/vpu_dbg.o \
            vendor/vpu/mt6771/vpu_hw.o \
            vendor/vpu/mt6771/vpu_reg.o \
            vendor/vpu/mt6771/vpu_profile.o

obj-$(CONFIG_MTK_A3_SCPSYS) += a3-scpsys.o
a3-scpsys-y := compat/scpsys/a3-scpsys.o

obj-$(CONFIG_MTK_A3_GCON) += a3-gcon.o
a3-gcon-y := compat/gcon/a3-gcon.o

obj-$(CONFIG_MTK_A3_SMI) += a3-smi.o
a3-smi-y := compat/smi/a3-smi.o

obj-$(CONFIG_MTK_A3_APMIXED) += a3-apmixed.o
a3-apmixed-y := compat/apmixed/a3-apmixed.o

obj-$(CONFIG_MTK_A3_VIDEOCODEC) += a3-videocodec.o
a3-videocodec-y := vendor/videocodec/videocodec_kernel.o \
                   vendor/videocodec/mt6771/videocodec_kernel_driver.o \
                   vendor/videocodec/mt6771/common/drv/src/drv_base.o \
                   vendor/videocodec/mt6771/common/drv/src/dvfs_v2.o \
                   vendor/videocodec/mt6771/common/hal/src/hal.o \
                   vendor/videocodec/mt6771/common/val/src/val.o

# Shims that need their own translation unit (the rest are header-only). Both
# lists exist even when empty so adding a .c shim never means editing this file.
include $(src)/compat/common/objs.inc
include $(src)/compat/vpu/objs.inc
include $(src)/compat/videocodec/objs.inc

# The compat layer has to come first on the include path: the vendor sources
# include vendor-private headers by name (m4u.h, ion.h, mach/mt_iommu.h, ...)
# and the shim supplies those names.
ccflags-y += -I$(src)/compat/vpu/include
ccflags-y += -I$(src)/compat/videocodec/include
ccflags-y += -I$(src)/compat/common/include
ccflags-y += -I$(src)/compat/scpsys/include
# a3-apmixed needs clk-mtk.h and clk-pll.h from the in-tree MediaTek clock drivers
ccflags-y += -I$(srctree)/drivers/clk/mediatek
ccflags-y += -I$(src)/vendor/vpu/2.0
ccflags-y += -I$(src)/vendor/vpu/mt6771
ccflags-y += -I$(src)/vendor/videocodec
ccflags-y += -I$(src)/vendor/videocodec/include
ccflags-y += -I$(src)/vendor/videocodec/include/kernel
ccflags-y += -I$(src)/vendor/videocodec/mt6771
ccflags-y += -I$(src)/vendor/videocodec/mt6771/common/drv/inc

include $(src)/compat/common/ccflags.inc
include $(src)/compat/vpu/ccflags.inc
include $(src)/compat/videocodec/ccflags.inc
