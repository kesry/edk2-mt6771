/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shadow of the MediaTek <mach/mt_clkmgr.h> (the vendor clock-manager API:
 * clk_get()/clk_enable_mtcmos()/mt_clkmgr_*, plus the MT_SCP_SYS_* MTCMOS
 * bits).
 *
 * Reached only when CONFIG_MTK_CLKMGR is defined, because
 * mt6771/videocodec_kernel_driver.c does
 *
 *     #ifndef CONFIG_MTK_CLKMGR
 *     #include <linux/clk.h>
 *     #else
 *     #include "mach/mt_clkmgr.h"
 *     #endif
 *
 * We do not define CONFIG_MTK_CLKMGR (see ../ccflags.inc).  The vendored
 * driver does not need the MTK clkmgr API at all: it drives its clocks through
 * the mainline CCF - devm_clk_get(&pdev->dev, "MT_SCP_SYS_VDE" |
 * "MT_CG_VDEC" | ...), clk_prepare_enable(), clk_disable_unprepare() - and its
 * DT clock-names match the mainline-style board DTS.  Importing MTK's clkmgr
 * registry would create a second, conflicting clock tree.
 *
 * Fallback content is <linux/clk.h> only: if some other component of the
 * shared module defines CONFIG_MTK_CLKMGR globally, the videocodec code keeps
 * compiling instead of failing the whole build.  A real mt_clkmgr API would be
 * a name -> struct clk * registry on top of devm_clk_get()/clk_prepare_enable().
 */
#ifndef _MACH_MT_CLKMGR_H_
#define _MACH_MT_CLKMGR_H_

#include <linux/clk.h>

#endif /* _MACH_MT_CLKMGR_H_ */
