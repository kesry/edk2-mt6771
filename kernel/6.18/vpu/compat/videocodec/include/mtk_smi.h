/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shadow of the MediaTek <mtk_smi.h> (SMI BWC scenarios + MMDVFS voltage
 * levels).  The vendored VDEC/VENC stack only uses the MMDVFS voltage enum
 * (mt6771/videocodec_kernel_driver.c maps DVFS_LOW/HIGH onto it).
 *
 * The enum values are copied verbatim from ref-a10
 * drivers/misc/mediatek/include/mt-plat/mtk_smi.h; they are ABI to the
 * vendor's userspace (libvcodec ioctl VCODEC_SET_CPU_OPP_LIMIT carries the
 * same numbering), so they must not be "improved".
 */
#ifndef __MTK_SMI_H__
#define __MTK_SMI_H__

#include <linux/types.h>

/* SMI bandwidth-concurrency scenarios (values are ABI to libvcodec) */
enum MTK_SMI_BWC_SCEN {
	SMI_BWC_SCEN_NORMAL,
	SMI_BWC_SCEN_UI_IDLE,
	SMI_BWC_SCEN_VPMJC,
	SMI_BWC_SCEN_FORCE_MMDVFS,
	SMI_BWC_SCEN_HDMI,
	SMI_BWC_SCEN_HDMI4K,
	SMI_BWC_SCEN_WFD,
	SMI_BWC_SCEN_VENC,
	SMI_BWC_SCEN_SWDEC_VP,
	SMI_BWC_SCEN_VP,
	SMI_BWC_SCEN_VP_HIGH_FPS,
	SMI_BWC_SCEN_VP_HIGH_RESOLUTION,
	SMI_BWC_SCEN_VR,
	SMI_BWC_SCEN_VR_SLOW,
	SMI_BWC_SCEN_VSS,
	SMI_BWC_SCEN_CAM_PV,
	SMI_BWC_SCEN_CAM_CP,
	SMI_BWC_SCEN_ICFP,
	SMI_BWC_SCEN_MM_GPU,
	SMI_BWC_SCEN_CNT
};

/* MMDVFS */
enum mmdvfs_voltage_enum {
	MMDVFS_VOLTAGE_DEFAULT,
	MMDVFS_VOLTAGE_0 = MMDVFS_VOLTAGE_DEFAULT,
	MMDVFS_VOLTAGE_LOW = MMDVFS_VOLTAGE_0,
	MMDVFS_VOLTAGE_1,
	MMDVFS_VOLTAGE_HIGH = MMDVFS_VOLTAGE_1,
	MMDVFS_VOLTAGE_DEFAULT_STEP,
	MMDVFS_VOLTAGE_LOW_LOW,
	MMDVFS_VOLTAGE_COUNT
};

#endif /* __MTK_SMI_H__ */
