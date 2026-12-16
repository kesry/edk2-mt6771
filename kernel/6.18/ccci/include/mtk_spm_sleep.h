/* SPDX-License-Identifier: GPL-2.0 */
/* Minimal stand-in for the MTK BSP's <mtk_spm_sleep.h>: the two SPM hooks ccci
 * uses are already weak-defined in ccci_util_dummy.c. */
#ifndef __MTK_SPM_SLEEP_H__
#define __MTK_SPM_SLEEP_H__

#include <linux/types.h>

extern void spm_ap_mdsrc_req(u8 lock);
extern bool spm_is_md1_sleep(void);

#endif
