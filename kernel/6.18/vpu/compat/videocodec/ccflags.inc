# Extra compiler flags for the vendor VDEC/VENC (videocodec) stack.
#
# Include order matters: compat/videocodec/include is already put in front by
# the generated Kbuild (see Tools/vendor-shim-test.sh); the vendor paths below
# are the ones the vendor mt6771/Makefile sets itself and which are missing
# when the driver is built out of tree.
ccflags-y += -I$(src)/vendor/videocodec/include
ccflags-y += -I$(src)/vendor/videocodec/include/kernel
ccflags-y += -I$(src)/vendor/videocodec/mt6771/common/drv/inc
ccflags-y += -Wno-error

# The vendor Kconfig symbol this stack is built under.  Nothing in the .c
# files tests it, but the vendor's own tree has it defined for this module.
ccflags-y += -DCONFIG_MTK_VIDEOCODEC_DRIVER=1

# 4.19 -> 6.18 API fixups that must be visible while a vendor header is parsed
# (struct timeval, do_gettimeofday, class_create arity, pud_offset arity).
ccflags-y += -include $(src)/compat/videocodec/include/videocodec_compat_early.h

# Deliberately NOT defined (see README.md "functional gaps"):
#   CONFIG_MTK_QOS_SUPPORT  - vendor PM-QoS/MMDVFS bandwidth requests; the
#                             mainline pm_qos class API they use is gone.
#   CONFIG_MTK_SMI_EXT      - SMI/LARB clock + system-RAM API; mainline uses
#                             the mtk-smi devices instead.
#   CONFIG_MTK_CLKMGR       - vendor clock-manager registry; the driver uses
#                             the mainline CCF (devm_clk_get) already.
#   CONFIG_MTK_HIBERNATION  - vendor hibernation DPM hooks.
#
# VCODEC_DVFS_V2 is defined because the vendored driver is not consistent
# about it: vcodec_lockhw() calls vcodec_venc_pmqos(enc_cur_job) outside the
# #ifdef, so the file only parses when the whole DVFS-v2 block is enabled (the
# vendor always built it that way, via CONFIG_MTK_QOS_SUPPORT).  The PM-QoS
# votes it makes are no-ops on mainline - see mmdvfs_pmqos.h.
ccflags-y += -DVCODEC_DVFS_V2
