/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <mmdvfs_mgr.h>
 *
 * Vendor equivalent: drivers/misc/mediatek/smi/mmdvfs_mgr.h.
 * The vendor VPU code only uses MMDVFS when its local MMDVFS define is on, and
 * it is off in this source (vpu_hw.c: "/* #define MMDVFS *\/").  The scenario
 * enum is reproduced so the header is a drop-in if it is ever enabled; the
 * call itself is a stub.
 */
#ifndef __MMDVFS_MGR_H__
#define __MMDVFS_MGR_H__

#include <linux/types.h>

enum MTK_SMI_BWC_SCEN {
	MMDVFS_SCEN_VPU,
	MMDVFS_MGR,
	MMDVFS_SCEN_VPU_KERNEL,
	MMDVFS_PMQOS_ISP,
};

#define MMDVFS_FINE_STEP_UNREQUEST	0

static inline int mmdvfs_set_fine_step(enum MTK_SMI_BWC_SCEN scenario,
				       int step)
{
	return 0;	/* stub: no DVFS governor in mainline */
}

#endif /* __MMDVFS_MGR_H__ */
