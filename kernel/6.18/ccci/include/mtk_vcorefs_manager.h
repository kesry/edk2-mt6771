/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal stand-in for the MTK BSP's <mtk_vcorefs_manager.h>. ccci asks for a
 * VCORE DVFS operating point around modem power on/off; without the vendor
 * VCORE manager the request is accepted and ignored.
 */
#ifndef __MTK_VCOREFS_MANAGER_H__
#define __MTK_VCOREFS_MANAGER_H__

enum vcorefs_kicker_id {
	KIR_APCCCI = 0,
	KIR_MAX,
};

enum vcorefs_opp {
	OPP_UNREQ = 0,
	OPP_0,
	OPP_1,
	OPP_2,
};

extern int vcorefs_request_dvfs_opp(int id, int opp);

#endif
