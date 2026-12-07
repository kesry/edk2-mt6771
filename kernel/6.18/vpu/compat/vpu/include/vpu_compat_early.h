/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat: forced-include header (ccflags -include) for API drift between
 * Linux 4.19 (the vendor base) and 6.18.
 *
 * Every entry is a macro or a static inline, so it is safe to include first in
 * every translation unit.  A macro is used where the API merely changed shape;
 * "x(a) -> x(b)" tricks work because a macro does not re-expand itself.
 */
#ifndef _VPU_COMPAT_EARLY_H
#define _VPU_COMPAT_EARLY_H

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/kallsyms.h>
#include <linux/platform_device.h>
#include <linux/device/class.h>
#include <linux/pm_wakeup.h>
#include <linux/hrtimer.h>
/* vpu_cmn.h uses M4U_PORT_VPU1 unconditionally, before any vendor include */
#include "m4u.h"
#include "vpu_wakeup_compat.h"

/* ---------------- libc-ish helpers removed from the kernel ------------- */
/* 4.19 had strlcpy(); 6.18 has strscpy().  The vendor code ignores the return
 * value except in vpu_algo.c, where the (strlen(src)) semantics matter. */
#ifndef strlcpy
static inline size_t vpu_compat_strlcpy(char *dst, const char *src,
					size_t size)
{
	size_t ret = strlen(src);

	if (size)
		strscpy(dst, src, size);
	return ret;
}
#define strlcpy vpu_compat_strlcpy
#endif

/* ---------------- tracing ---------------------------------------------- */
/* kallsyms_lookup_name() is no longer exported to modules (6.7+).  The vendor
 * uses it only to locate the "tracing_mark_write" atrace bridge, which this
 * compat layer stubs out (event_trace_printk below), so return "not found". */
#define kallsyms_lookup_name(name)	0UL

/* event_trace_printk() was part of the vendor's trace_events.h patch and is
 * gone; atrace/ftrace binary markers are not reconstructed here. */
#define event_trace_printk(trace_file, format, args...)			\
	do { (void)(trace_file); } while (0)

/* ---------------- time -------------------------------------------------- */
/* struct timespec + getnstimeofday() are gone (6.11+); timespec64 is the
 * replacement.  Only vpu_hw.c:3506 builds a timestamp for the firmware. */
#define timespec			timespec64
#define getnstimeofday(ts)		ktime_get_real_ts64(ts)

/* ---------------- device / driver core --------------------------------- */
/* class_create() lost its owner argument (6.4+). */
#define class_create(owner, name)	class_create(name)

/* hrtimer_init() was folded into hrtimer_setup() (6.15+).  The vendor code
 * assigns .function right after, hence the NULL callback. */
#define hrtimer_init(timer, clock_id, mode)				\
	hrtimer_setup(timer, NULL, clock_id, mode)


#endif /* _VPU_COMPAT_EARLY_H */
