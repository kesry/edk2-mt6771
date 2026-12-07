/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <helio-dvfsrc-opp.h>
 *
 * Vendor equivalent: none in the reference tree (it came from MediaTek's
 * dvfsrc branch).  The VPU driver only needs the VCORE OPP level numbers that
 * it feeds to pm_qos / vcorefs.  Values follow the mt6771 vcorefs table
 * (drivers/misc/mediatek/base/power/spm_v4/mtk_spm_vcorefs_mt6771.c):
 * opp 0 = highest voltage, opp 1 = next.
 */
#ifndef __HELIO_DVFSRC_OPP_H__
#define __HELIO_DVFSRC_OPP_H__

enum {
	VCORE_OPP_0 = 0,
	VCORE_OPP_1 = 1,
	VCORE_OPP_NUM = 2,
};

/* "no request" sentinel used by the vendor code when it releases the OPP */
#define VCORE_OPP_UNREQ	0x7fffffff

#endif /* __HELIO_DVFSRC_OPP_H__ */
