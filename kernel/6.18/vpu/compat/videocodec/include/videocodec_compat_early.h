/* SPDX-License-Identifier: GPL-2.0 */
/*
 * videocodec_compat_early.h - 4.19 -> 6.18 API drift that must be fixed up
 * before the vendor sources parse.  Force-included into every translation unit
 * of the vendored VDEC/VENC stack with
 *
 *   ccflags-y += -include $(src)/compat/videocodec/include/videocodec_compat_early.h
 *
 * Only put things here that a *vendor header* or a vendor declaration needs
 * at parse time.  Everything else belongs in the named shadow headers next to
 * this file (mt-plat/, mach/, smi_public.h, ...).
 */
#ifndef _VIDEOCODEC_COMPAT_EARLY_H_
#define _VIDEOCODEC_COMPAT_EARLY_H_

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/device.h>
#include <linux/time.h>
#include <linux/timekeeping.h>
#include <linux/pgtable.h>

/* ---------------------------------------------------------------------------
 * 1. struct timeval / do_gettimeofday()
 *
 * do_gettimeofday() and the kernel-internal struct timeval were removed in
 * 5.0 (y2038 work).  The vendor code uses them as a plain wall clock:
 *   dvfs_v2.c get_time_us(), val.c eVideoGetTimeOfDay().
 * Kept as a real wall clock, not a monotonic clock, because eVideoGetTimeOfDay()
 * is exported to userspace through the VCODEC ioctl ABI.
 * ------------------------------------------------------------------------- */
struct timeval {
	long tv_sec;
	long tv_usec;
};

static inline int videocodec_compat_gettimeofday(struct timeval *tv)
{
	struct timespec64 ts;

	ktime_get_real_ts64(&ts);
	tv->tv_sec = (long)ts.tv_sec;
	tv->tv_usec = (long)(ts.tv_nsec / NSEC_PER_USEC);
	return 0;
}
#define do_gettimeofday(tv) videocodec_compat_gettimeofday(tv)

/* ---------------------------------------------------------------------------
 * 2. class_create()
 *
 * 6.4 dropped the owner argument: class_create(THIS_MODULE, name) no longer
 * builds.  The replacement is not re-expanded (C preprocessor rule), so the
 * vendor 2-argument call sites collapse to the mainline 1-argument function.
 * ------------------------------------------------------------------------- */
#undef class_create
#define class_create(owner, name) class_create(name)

/* ---------------------------------------------------------------------------
 * 3. pud_offset()
 *
 * The vendor code (videocodec_kernel.c: pmem_user_v2p_video()) walks the page
 * tables from a pgd_t *: 4.14's 3-level/4-level arm64 pud_offset() took a
 * pgd_t *.  Since 4.11 it takes a p4d_t * (p4d is folded on 4-level arm64),
 * so the walk needs one extra p4d_offset() step.  No vendor edit needed.
 * ------------------------------------------------------------------------- */
#undef pud_offset
static inline pud_t *videocodec_compat_pud_offset(const void *pgd,
						  unsigned long addr)
{
	return pud_offset(p4d_offset((pgd_t *)pgd, addr), addr);
}
#define pud_offset(pgd, addr) \
	videocodec_compat_pud_offset((const void *)(pgd), (unsigned long)(addr))

/* ---------------------------------------------------------------------------
 * 4. Vendor HAL typedefs that the vendored tree never defines.
 *
 * videocodec/include/kernel/hal_api.h and mt6771/common/hal/src/hal.c use
 * VAL_RESULT_T / HAL_CODEC_TYPE_T / HAL_CMD_T as plain typedef names, but no
 * header in the vendored tree declares HAL_CODEC_TYPE_T or HAL_CMD_T at all
 * (they lived in an MTK-private header that was not shipped), and
 * VAL_RESULT_T is only ever declared as "enum VAL_RESULT_T" (correct C
 * spelling) by val_types_public.h.  AOSP's build got away with the bare tag
 * through some other header; a mainline build cannot, so the typedef and the
 * two missing enums are supplied here.
 *
 * VAL_RESULT_T is forward-declared and completed by the vendor's own
 * val_types_public.h, so its enumerators stay exactly the vendor's.
 * HAL_CODEC_TYPE_T / HAL_CMD_T are needed only to parse the HAL prototypes and
 * the three commands hal.c switches on - see hal.c, which is a stub in the
 * vendor tree itself (eHalInit/eHalDeInit/eHalCmdProc all just return
 * VAL_RESULT_NO_ERROR).
 * ------------------------------------------------------------------------- */
typedef enum VAL_RESULT_T VAL_RESULT_T;

enum HAL_CODEC_TYPE_T {
	HAL_CODEC_TYPE_VDEC = 0,
	HAL_CODEC_TYPE_VENC,
};

typedef enum HAL_CODEC_TYPE_T HAL_CODEC_TYPE_T;

enum HAL_CMD_T {
	HAL_CMD_SET_CMD_QUEUE = 0,
	HAL_CMD_SET_POWER,
	HAL_CMD_SET_ISR,
	HAL_CMD_GET_CMD_QUEUE,
	HAL_CMD_GET_POWER,
	HAL_CMD_GET_ISR,
	HAL_CMD_MAX,
};

typedef enum HAL_CMD_T HAL_CMD_T;

/* ---------------------------------------------------------------------------
 * 5. Vendor-private externs that arrive with no header at all
 *
 * get_detect_count()/set_detect_count() (mt6771/videocodec_kernel_driver.c,
 * VCODEC_SET_LOG_COUNT) belong to MTK's aee/printk-throttling subsystem: they
 * read and write the *log* detect-count that suppresses repeated kernel
 * messages.  Nothing in the vendored tree or in ref-a10 declares them, and
 * mainline has no such knob, so the driver's own logging counters are used and
 * the ioctl becomes a no-op.  (It only implements a userspace request to
 * silence repeated VCODEC messages.)
 * ------------------------------------------------------------------------- */
static inline int get_detect_count(void)
{
	return 0;
}

static inline void set_detect_count(int count)
{
}

/* ---------------------------------------------------------------------------
 * 6. compat_alloc_user_space()
 *
 * Removed in 5.17 ("compat: remove compat_alloc_user_space()").  The vendor
 * 32-bit-user ioctl path (vcodec_unlocked_compat_ioctl) uses the classic
 * pattern: bounce the 32-bit struct into a scratch area that is still a *user*
 * address, then re-enter the native unlocked_ioctl which does copy_from_user()
 * on it.  Restoring it as "user stack below the syscall frame" is what the
 * removed upstream implementation did (compat_user_stack_pointer() - len); the
 * alternative is rewriting all six compat cases to use kernel bounce buffers
 * (that is the correct long-term fix - see README.md).
 * ------------------------------------------------------------------------- */
#ifdef CONFIG_COMPAT
#include <linux/compat.h>
#include <linux/ptrace.h>

static inline void __user *videocodec_compat_alloc_user_space(unsigned long len)
{
	unsigned long sp = compat_user_stack_pointer();

	return (void __user *)((sp - len) & ~(unsigned long)15);
}
#define compat_alloc_user_space(len) videocodec_compat_alloc_user_space(len)
#endif /* CONFIG_COMPAT */

#endif /* _VIDEOCODEC_COMPAT_EARLY_H_ */
