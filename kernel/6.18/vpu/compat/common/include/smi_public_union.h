/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The one <smi_public.h> both vendored codec stacks see.
 *
 * Two shadow headers used to exist - compat/vpu/include/smi_public.h (macros,
 * no SMI_LARB ids) and compat/videocodec/include/smi_public.h (functions, with
 * the LARB ids). Both directories are on the same include path in the in-tree
 * build (drivers/misc/mediatek-a3codec/Makefile), so whichever came first won
 * and the other stack either lost SMI_LARB1/SMI_LARB4 or got macros where it
 * assigns the return value. Keep one union instead; the two stack-local files
 * are now one-line forwarders to this one.
 *
 * Vendor equivalent: drivers/misc/mediatek/smi/smi_public.h
 *   smi_bus_prepare_enable(id, user)    - clk_prepare_enable() the LARB's "smi"
 *                                         clock and its two GALS clocks, refcounted
 *   smi_bus_disable_unprepare(id, user)- the reverse
 *   smi_debug_bus_hang_detect(gce,user)- dump LARB/EMI state after a hang
 *   smi_mm_first_get()                  - first-user-of-MM flag
 *   smi_sysram_enable(master, en, user) - SYSRAM (VLD/SRAM) access
 *
 * On 6.18 the LARB clocks are ordinary CCF clocks of the smi_larbN DT nodes
 * (drivers/memory/mtk-smi.c). The functions below are no-op stubs with the
 * vendor's exact signatures, so both stacks compile unchanged. They are a real
 * functional gap for the videocodec stack (ungated LARBs: the first MM access
 * hangs the interconnect) - see compat/videocodec/README.md.
 */
#ifndef __SMI_PUBLIC_H__
#define __SMI_PUBLIC_H__

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/printk.h>

enum {
	SMI_LARB0, SMI_LARB1, SMI_LARB2, SMI_LARB3, SMI_LARB4,
	SMI_LARB5, SMI_LARB6, SMI_LARB7, SMI_LARB8, SMI_LARB9,
	SMI_LARB10, SMI_LARB11, SMI_LARB12, SMI_LARB13, SMI_LARB14,
	SMI_LARB15, SMI_LARB16, SMI_LARB17, SMI_LARB18, SMI_LARB19,
	SMI_LARB20,
};

static inline bool smi_mm_first_get(void)
{
	return true;
}

static inline s32 smi_bus_prepare_enable(const u32 id, const char *user)
{
	pr_info_once("a3codec-compat: SMI stub - larb %u (%s) clock NOT enabled\n",
		     id, user ? user : "?");
	return 0;
}

static inline s32 smi_bus_disable_unprepare(const u32 id, const char *user)
{
	(void)id;
	(void)user;
	return 0;
}

static inline s32 smi_debug_bus_hang_detect(const bool gce, const char *user)
{
	(void)gce;
	(void)user;
	return 0;
}

static inline s32 smi_sysram_enable(const u32 master_id, const bool enable,
				    const char *user)
{
	(void)master_id;
	(void)enable;
	(void)user;
	return 0;
}

#endif /* __SMI_PUBLIC_H__ */
