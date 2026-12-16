/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Small compatibility shims for APIs that no longer exist in 6.18.
 * Everything here is a rename or a two-line wrapper; nothing changes behaviour.
 */
#ifndef __CCCI_COMPAT_H__
#define __CCCI_COMPAT_H__

#include <linux/ktime.h>
#include <linux/time.h>

/*
 * do_gettimeofday() was removed in 5.5. The callers only want the wall clock as
 * seconds and microseconds, which ktime_get_real_ts64() gives as a timespec64.
 * __kernel_old_timeval is the two-long struct the kernel headers no longer call
 * "struct timeval".
 */
static inline void ccci_gettimeofday(struct __kernel_old_timeval *tv)
{
	struct timespec64 ts;

	ktime_get_real_ts64(&ts);
	tv->tv_sec = ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / 1000;
}

#endif /* __CCCI_COMPAT_H__ */
