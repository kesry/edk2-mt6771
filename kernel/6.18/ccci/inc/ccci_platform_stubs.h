/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Declarations for the BSP functions that ccci_platform_stubs.c implements as
 * no-ops. Most of them have a header of their own under include/ (mach/mtk_pbm.h,
 * mtk_clkbuf_ctl.h, ...); these two have nowhere else to live, because the vendor
 * tree declared them in mach/mt6605.h, which only exists on trees that also have
 * the NFC driver.
 */
#ifndef __CCCI_PLATFORM_STUBS_H__
#define __CCCI_PLATFORM_STUBS_H__

extern void vmd1_pmic_setting_on(void);
extern void vmd1_pmic_setting_off(void);

#endif
