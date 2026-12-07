/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <mtk_vcorefs_manager.h>
 *
 * Vendor equivalent: drivers/misc/mediatek/base/power/include/
 *                    mtk_vcorefs_manager.h (and vcorefs_v3/...).
 *
 * The Android kernel patched include/linux/pm_qos.h to add a PM_QOS_VCORE_OPP
 * class.  Mainline has no such class, so the class id and the two pm_qos
 * calls are neutralised here: the driver still records what it wants, but it
 * never asks the (nonexistent) vcorefs governor for anything.  vcorefs_*()
 * return a fixed "vcore = 0.8 V / ddr = highest" answer so the driver's own
 * opp-decision logic settles on opp 0 and boots instead of spinning.
 */
#ifndef __MTK_VCOREFS_MANAGER_H__
#define __MTK_VCOREFS_MANAGER_H__

#include <linux/types.h>
#include <helio-dvfsrc-opp.h>

/* mainline pm_qos has no VCORE_OPP class; value is never passed to the core */
#define PM_QOS_VCORE_OPP		0
#define PM_QOS_VCORE_OPP_DEFAULT_VALUE	16

/* more vendor pm_qos classes that mainline does not have */
#define PM_QOS_MM_MEMORY_BANDWIDTH	0

#define pm_qos_add_request(req, class, val)		((void)(req), (void)(class), (void)(val))
#define pm_qos_update_request(req, val)			((void)(req), (void)(val))
#define pm_qos_remove_request(req)			((void)(req))

/* fixed vcore (uV) and ddr level reported to the DVFS logic */
#define VPU_COMPAT_VCORE_UV	800000
#define VPU_COMPAT_DDR_LEVEL	0

static inline int vcorefs_get_curr_vcore(void)
{
	return VPU_COMPAT_VCORE_UV;
}

static inline int vcorefs_get_curr_ddr(void)
{
	return VPU_COMPAT_DDR_LEVEL;
}

#endif /* __MTK_VCOREFS_MANAGER_H__ */
