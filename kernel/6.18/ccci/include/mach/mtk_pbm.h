/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal stand-in for the MTK BSP's <mach/mtk_pbm.h> (power budget manager).
 * The vendor driver tells PBM when the modem is awake so it can budget power;
 * without the PBM driver the kicker is a no-op.
 */
#ifndef __MACH_MTK_PBM_H__
#define __MACH_MTK_PBM_H__

#include <linux/types.h>

enum pbm_kicker {
	KR_AP = 0,
	KR_MD1,
	KR_MD2,
	KR_MD3,
	KR_GPU,
	KR_MAX,
};

extern void kicker_pbm_by_md(enum pbm_kicker kicker, bool status);
/* Tells PBM which power section the modem sits in. Called once from
 * modem_sys1.c unless DISABLE_PBM_FEATURE is set. */
extern void init_md_section_level(enum pbm_kicker kicker);

#endif
