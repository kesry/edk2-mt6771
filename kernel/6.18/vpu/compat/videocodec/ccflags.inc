# Extra compiler flags for the vendor VDEC/VENC (videocodec) stack.
#
# Scoped per object on purpose: kernel/6.18/vpu/Makefile builds *both* the VPU
# and the videocodec modules from one directory, so a bare `ccflags-y` would
# force-include this stack's early header into the VPU sources and define its
# vendor Kconfig symbols module-wide.
#
# The plain -I vendor paths stay in the parent Makefile: they are just include
# directories and cannot leak semantics. Everything that could - the forced
# early header and the -D's - lives here.

# 4.19 -> 6.18 API fixups that must be visible while a vendor header is parsed
# (struct timeval, do_gettimeofday, class_create arity, pud_offset arity).
VIDEOCODEC_COMPAT_FLAGS  := -include $(src)/compat/videocodec/include/videocodec_compat_early.h
# The vendor Kconfig symbol this stack is built under. Nothing in the .c files
# tests it, but the vendor's own tree defines it for this module.
VIDEOCODEC_COMPAT_FLAGS += -DCONFIG_MTK_VIDEOCODEC_DRIVER=1
# VCODEC_DVFS_V2 is defined because the vendored driver is not consistent about
# it: vcodec_lockhw() calls vcodec_venc_pmqos(enc_cur_job) outside the #ifdef, so
# the file only parses when the whole DVFS-v2 block is enabled (the vendor always
# built it that way, via CONFIG_MTK_QOS_SUPPORT). The PM-QoS votes it makes are
# no-ops on mainline - see mmdvfs_pmqos.h.
VIDEOCODEC_COMPAT_FLAGS += -DVCODEC_DVFS_V2
# The vendor code's own warnings (missing prototypes, empty bodies under an
# #undef'd pr_debug) are not ours to fix.
VIDEOCODEC_COMPAT_FLAGS += -Wno-error

# Deliberately NOT defined anywhere in this module (see README.md "functional
# gaps"): CONFIG_MTK_QOS_SUPPORT, CONFIG_MTK_CLKMGR, CONFIG_MTK_SMI_EXT,
# CONFIG_MTK_HIBERNATION. They would switch on vendor code paths whose kernel
# APIs no longer exist in 6.18 (pm_qos_add_request, struct dev_pm_domain.owner,
# the old clock-manager registry). They must stay undefined for the VPU module
# as well, which is the other reason these flags are per-object.

CFLAGS_vendor/videocodec/videocodec_kernel.o                     += $(VIDEOCODEC_COMPAT_FLAGS)
CFLAGS_vendor/videocodec/mt6771/videocodec_kernel_driver.o        += $(VIDEOCODEC_COMPAT_FLAGS)
CFLAGS_vendor/videocodec/mt6771/common/drv/src/drv_base.o        += $(VIDEOCODEC_COMPAT_FLAGS)
CFLAGS_vendor/videocodec/mt6771/common/drv/src/dvfs_v2.o         += $(VIDEOCODEC_COMPAT_FLAGS)
CFLAGS_vendor/videocodec/mt6771/common/hal/src/hal.o             += $(VIDEOCODEC_COMPAT_FLAGS)
CFLAGS_vendor/videocodec/mt6771/common/val/src/val.o             += $(VIDEOCODEC_COMPAT_FLAGS)
