/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat: wakeup-source (wakelock) shim.
 *
 * 4.19 had wakeup_source_init()/destroy() operating on an *embedded*
 * struct wakeup_source.  Mainline replaced them with
 * wakeup_source_register()/unregister(), which allocate the struct and return
 * a pointer, so the vendor's embedded object can never be the registered one.
 *
 * __pm_stay_awake()/__pm_relax() only behave correctly on a registered object
 * (otherwise wakeup_source_activate() prints "unregistered wakeup source" and
 * drops the vote).  So the shim keeps a small table of
 * "vendor's embedded struct -> really registered structure" and forwards the
 * votes there: the wakelock keeps working, the vendor keeps its embedded
 * object.  Implemented in compat/vpu/shims/vpu_plat_compat.c.
 */
#ifndef _VPU_WAKEUP_COMPAT_H
#define _VPU_WAKEUP_COMPAT_H

#include <linux/types.h>
#include <linux/device.h>

int vpu_compat_wakeup_source_init(void *key, const char *name);
void vpu_compat_wakeup_source_destroy(void *key);
void vpu_compat_pm_stay_awake(void *key);
void vpu_compat_pm_relax(void *key);

#define wakeup_source_init(ws, name)					\
	vpu_compat_wakeup_source_init((void *)(ws), (name))
#define wakeup_source_destroy(ws)					\
	vpu_compat_wakeup_source_destroy((void *)(ws))
#define __pm_stay_awake(ws)	vpu_compat_pm_stay_awake((void *)(ws))
#define __pm_relax(ws)		vpu_compat_pm_relax((void *)(ws))

#endif /* _VPU_WAKEUP_COMPAT_H */
