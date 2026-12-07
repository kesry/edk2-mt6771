/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shadow of the MediaTek <mmdvfs_pmqos.h> (MM DVFS dynamic voltage/frequency
 * scaling over PM-QoS).
 *
 * Mainline 6.18 has NO MMDVFS: there is no mmdvfs driver, no PM_QOS_VDEC_FREQ
 * class, and the generic pm_qos_add_request()/pm_qos_update_request() API that
 * the vendor kernel used was removed in 5.6 (only cpu_latency_qos_* and
 * dev_pm_qos_* survive).  Everything here is therefore a stub with the exact
 * vendor signature, and every call site in the vendored stack is dead code on
 * mainline: the VDEC/VENC run at whatever rate the DT/OPP default gives them.
 *
 * The two PM-QoS class ids below are vendor-private numbers.  They are only
 * ever passed to our own stub (the driver's pm_qos_add_request()/
 * pm_qos_update_request() calls live behind CONFIG_MTK_QOS_SUPPORT, which we
 * do not define), so they are local placeholders, not mainline class ids - do
 * NOT pass them to any mainline pm_qos function.
 */
#ifndef __MMDVFS_PMQOS_H__
#define __MMDVFS_PMQOS_H__

#include <linux/types.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/pm_qos.h>

/* size of the freq-step table the vendor driver passes around */
#define MAX_FREQ_STEP 6

/* vendor-private PM-QoS class ids (no mainline equivalent) */
#define PM_QOS_VDEC_FREQ		100
#define PM_QOS_VENC_FREQ		101
#define PM_QOS_MM_MEMORY_BANDWIDTH	102

/*
 * mmdvfs_qos_get_freq_steps() - vendor prototype:
 *   int mmdvfs_qos_get_freq_steps(u32 pm_qos_class, u64 *freq_steps,
 *                                 u32 *step_size)
 * Without MMDVFS there are no DVFS steps: report none (-ENODEV) so the caller
 * keeps the single fallback step it pre-seeded (dec_step_size = 1).
 */
static inline int mmdvfs_qos_get_freq_steps(u32 pm_qos_class,
					    u64 *freq_steps,
					    u32 *step_size)
{
	pr_info_once("videocodec-compat: MMDVFS stub - no DVFS freq steps for class %u\n",
		     pm_qos_class);
	if (step_size)
		*step_size = 0;
	return -ENODEV;
}

static inline u64 mmdvfs_qos_get_freq(u32 pm_qos_class)
{
	return 0;
}

static inline int mmdvfs_qos_force_step(int step)
{
	return -ENODEV;
}

static inline void mmdvfs_qos_enable(bool enable)
{
}

/* ---------------------------------------------------------------------------
 * PM-QoS request API used by the VDEC/VENC DVFS-v2 code
 * (mt6771/videocodec_kernel_driver.c vcodec_{dec,venc}_pmqos()):
 *
 *   pm_qos_update_request(&vcodec_qos_request_f, target_freq_64);
 *
 * 6.18 has no generic pm_qos_update_request() any more (removed in 5.6 along
 * with pm_qos_add_request(); only cpu_latency_qos_* and dev_pm_qos_* remain)
 * and struct pm_qos_request is still there but carries no vendor "owner" field.
 * Since the whole MMDVFS/EMI-bandwidth mechanism has no mainline counterpart,
 * the request collapses to a no-op.  The struct itself is mainline's, so the
 * driver's globals stay valid objects.
 * ------------------------------------------------------------------------- */
static inline void videocodec_compat_pm_qos_update(struct pm_qos_request *req,
						   s64 value)
{
	/* no MMDVFS on mainline: nothing to vote on */
}

#define pm_qos_update_request(req, value) \
	videocodec_compat_pm_qos_update((req), (s64)(value))

#endif /* __MMDVFS_PMQOS_H__ */
