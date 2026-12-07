/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <mt-plat/met_drv.h>
 *
 * Vendor equivalent: drivers/misc/mediatek/include/mt-plat/met_drv.h
 * (MediaTek Enhanced Tracing).  met_vpusys_events.h defines its own
 * tracepoints and does not need MET, so only the few macros the VPU sources
 * could reach for are provided as no-ops.
 */
#ifndef MET_DRV
#define MET_DRV

#include <linux/types.h>

extern int met_mode;

#define MET_MODE_TRACE_CMD_OFFSET	(1)
#define MET_MODE_TRACE_CMD		(1 << MET_MODE_TRACE_CMD_OFFSET)

#define MET_PRINTK(fmt, args...)	pr_debug(fmt, ##args)
#define TRACE_PUTS(p)			((void)(p))
#define GET_MET_PRINTK_BUFFER_ENTER_CRITICAL()	({ char *p = NULL; p; })
#define PUT_MET_PRINTK_BUFFER_EXIT_CRITICAL(p)	((void)(p))

static inline int met_tag_start(unsigned int class_id, const char *name)
{
	return 0;
}

static inline int met_tag_end(unsigned int class_id, const char *name)
{
	return 0;
}

static inline int met_tag_oneshot(unsigned int class_id, const char *name,
				  unsigned int value)
{
	return 0;
}

#endif /* MET_DRV */
