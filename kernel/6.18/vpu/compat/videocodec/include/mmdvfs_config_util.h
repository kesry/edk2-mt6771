/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shadow of the MediaTek <mmdvfs_config_util.h> (MMDVFS fine-step OPP
 * configuration helper).  Included by mt6771/videocodec_kernel_driver.c under
 * ENABLE_MMDVFS_VDEC.
 *
 * Only the constants are used by the vendored driver: the OPP numbering and
 * the "unrequest" sentinel, which travel through the VCODEC ioctl ABI
 * (VCODEC_SET_CPU_OPP_LIMIT).  Values copied verbatim from ref-a10
 * drivers/misc/mediatek/smi/mmdvfs_config_util.h.
 *
 * mmdvfs_set_fine_step() itself is a stub: there is no MMDVFS on mainline and
 * the only reference in the vendored driver is inside a pr_debug() string.
 */
#ifndef __MMDVFS_CONFIG_UTIL_H__
#define __MMDVFS_CONFIG_UTIL_H__

#include <linux/types.h>
#include <linux/errno.h>
#include "mtk_smi.h"

/* MMDVFS OPPs (external interface, Vcore and MMCLK combined) */
#define MMDVFS_FINE_STEP_UNREQUEST (-1)
#define MMDVFS_FINE_STEP_OPP0 (0)
#define MMDVFS_FINE_STEP_OPP1 (1)
#define MMDVFS_FINE_STEP_OPP2 (2)
#define MMDVFS_FINE_STEP_OPP3 (3)
#define MMDVFS_FINE_STEP_OPP4 (4)
#define MMDVFS_FINE_STEP_OPP5 (5)

#define MMDVFS_OPP_NUM_LIMITATION		(6)
#define MMDVFS_CLK_OPP_NUM_LIMITATION		(6)
#define MMDVFS_VCORE_OPP_NUM_LIMITATION		(6)

/*
 * Vendor prototype: int mmdvfs_set_fine_step(enum MTK_SMI_BWC_SCEN, int step)
 * No MMDVFS driver on mainline -> always -ENODEV.
 */
static inline int mmdvfs_set_fine_step(enum MTK_SMI_BWC_SCEN smi_scenario,
				       int step)
{
	return -ENODEV;
}

#endif /* __MMDVFS_CONFIG_UTIL_H__ */
