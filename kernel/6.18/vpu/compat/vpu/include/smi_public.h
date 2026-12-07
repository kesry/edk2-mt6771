/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <smi_public.h>
 *
 * Vendor equivalent: drivers/misc/mediatek/smi/smi_public.h.
 * Only used from the MTK_VPU_SMI_DEBUG_ON path (off in this source); the
 * no-op forms are the same ones the vendor header itself defines for the
 * "SMI is not a module" configuration.
 */
#ifndef __SMI_PUBLIC_H__
#define __SMI_PUBLIC_H__

#include <linux/types.h>

#define smi_mm_first_get()			(true)
#define smi_bus_prepare_enable(id, user)	((void)(id), (void)(user))
#define smi_bus_disable_unprepare(id, user)	((void)(id), (void)(user))
#define smi_debug_bus_hang_detect(gce, user)	((void)(gce), (void)(user))
#define smi_sysram_enable(master, en, user)				\
	((void)(master), (void)(en), (void)(user))

#endif /* __SMI_PUBLIC_H__ */
