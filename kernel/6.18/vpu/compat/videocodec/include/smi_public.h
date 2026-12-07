/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shadow of the MediaTek <smi_public.h> (Smart Memory Interface / LARB clock
 * and bus-hang detection API).  Vendor signatures are kept exactly; the
 * implementation is a documented no-op stub for now.
 *
 * What the vendor kernel did here: ref-a10 drivers/misc/mediatek/smi/smi_public.h
 *   smi_bus_prepare_enable(id, user)   - clk_prepare_enable() the LARB's
 *                                        "smi" clock and its two GALS clocks,
 *                                        keep a per-user refcount
 *   smi_bus_disable_unprepare(id,user)- the reverse, refcounted
 *   smi_debug_bus_hang_detect(gce,user)- dump LARB/EMI state after a hang
 *   smi_mm_first_get()                 - first-user-of-MM flag
 *   smi_sysram_enable(master_id, on,user) - SYSRAM (VLD/SRAM) access
 *
 * On 6.18 the LARB clocks are ordinary CCF clocks of the smi_larbN DT nodes
 * (drivers/memory/mtk-smi.c, compatible "mediatek,mt6779-smi-common"/larb).
 * A real implementation is a small wrapper that maps SMI_LARB1/SMI_LARB4 to
 * the larb platform device and does devm_clk_get()+clk_prepare_enable() on
 * its clocks; nothing in the structure of the vendor call sites prevents it.
 *
 * IMPORTANT (functional gap, see README.md): as a no-op the VDEC/VENC masters
 * are left with ungated/clockless LARBs, i.e. the first MM access will hang
 * the interconnect.  This is the single most important piece to implement
 * before the driver can touch hardware.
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
	pr_info_once("videocodec-compat: SMI stub - larb %u (%s) clock NOT enabled (see compat/videocodec/README.md)\n",
		     id, user ? user : "?");
	return 0;
}

static inline s32 smi_bus_disable_unprepare(const u32 id, const char *user)
{
	return 0;
}

static inline s32 smi_debug_bus_hang_detect(const bool gce, const char *user)
{
	pr_info_once("videocodec-compat: SMI stub - no LARB/EMI hang dump\n");
	return 0;
}

static inline s32 smi_sysram_enable(const u32 master_id, const bool enable,
				    const char *user)
{
	pr_info_once("videocodec-compat: SMI stub - SYSRAM access not configured\n");
	return 0;
}

#endif /* __SMI_PUBLIC_H__ */
