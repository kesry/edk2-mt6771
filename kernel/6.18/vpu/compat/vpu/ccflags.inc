# Extra compiler flags for the vendor VPU 2.0 stack.
#
# Scoped per object on purpose: kernel/6.18/vpu/Makefile builds *both* the VPU
# and the videocodec modules from one directory, so a bare `ccflags-y` would
# also apply the VPU only -D's and the forced-include header to a3-videocodec.
# The vendor Makefiles set these themselves; out of tree (vendor-shim-test.sh)
# they have to come from here.
VPU_COMPAT_FLAGS := -DMTK_VPU_CORE=2 -DMTK_VPU_DVT
VPU_COMPAT_FLAGS += -include $(src)/compat/vpu/include/vpu_compat_early.h

# The six vendor objects ...
CFLAGS_vendor/vpu/2.0/vpu_drv.o     += $(VPU_COMPAT_FLAGS)
CFLAGS_vendor/vpu/2.0/vpu_algo.o    += $(VPU_COMPAT_FLAGS)
CFLAGS_vendor/vpu/2.0/vpu_dbg.o     += $(VPU_COMPAT_FLAGS)
CFLAGS_vendor/vpu/mt6771/vpu_hw.o   += $(VPU_COMPAT_FLAGS)
CFLAGS_vendor/vpu/mt6771/vpu_reg.o  += $(VPU_COMPAT_FLAGS)
CFLAGS_vendor/vpu/mt6771/vpu_profile.o += $(VPU_COMPAT_FLAGS)
# ... and the shim that implements ION/M4U/fault-callback/wakeup for them.
CFLAGS_compat/vpu/shims/vpu_plat_compat.o += $(VPU_COMPAT_FLAGS)

# -Wno-error for the vendor code's own warnings (missing prototypes, bool ++).
CFLAGS_vendor/vpu/2.0/vpu_drv.o     += -Wno-error
CFLAGS_vendor/vpu/2.0/vpu_algo.o    += -Wno-error
CFLAGS_vendor/vpu/2.0/vpu_dbg.o     += -Wno-error
CFLAGS_vendor/vpu/mt6771/vpu_hw.o   += -Wno-error
CFLAGS_vendor/vpu/mt6771/vpu_reg.o  += -Wno-error
CFLAGS_vendor/vpu/mt6771/vpu_profile.o += -Wno-error
CFLAGS_compat/vpu/shims/vpu_plat_compat.o += -Wno-error
