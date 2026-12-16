// SPDX-License-Identifier: GPL-2.0
/*
 * Platform hooks that ccci_util expects from the MTK BSP and that this tree does
 * not carry. Two symbols, both with an obvious "we are not on the vendor
 * platform" answer; keeping them here instead of patching every call site makes
 * the difference between the vendor tree and this one visible in one file.
 */

#include <linux/kernel.h>
#include <linux/module.h>

#include <mt-plat/aee.h>
#include <mt-plat/mtk_boot_common.h>

/*
 * ccci_util_lib_fo.c asks whether we booted into META or ADVMETA mode and skips
 * the modem-environment-ready flag when we did. This board has no such modes -
 * the only way in is the normal boot path through rEFInd - so NORMAL_BOOT keeps
 * those checks on their normal branch.
 */
enum boot_mode_t get_boot_mode(void)
{
	return NORMAL_BOOT;
}

/*
 * AEE is the vendor exception engine that captures a modem coredump when the MD
 * crashes. Nothing here collects it, so the call becomes a log line: the caller
 * does not branch on the result, and the modem's own state machine already
 * reports the exception through the normal path.
 */
void aed_md_exception_api(const int *log, int log_size, const int *phy,
			  int phy_size, const char *detail, const int db_opt)
{
	pr_warn("ccci: modem exception reported (%d log bytes, %d phy bytes)%s%s\n",
		log_size, phy_size,
		detail ? ": " : "", detail ? detail : "");
}
