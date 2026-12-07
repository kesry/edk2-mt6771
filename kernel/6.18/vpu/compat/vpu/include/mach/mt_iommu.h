/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: "mach/mt_iommu.h"
 *
 * Vendor equivalent: drivers/misc/mediatek/include/mt-plat/mt6771/include/
 * mach/mt_iommu.h -> drivers/iommu/mtk_iommu_ext.h.
 *
 * Mainline has no MediaTek-specific fault callback registration; the generic
 * iommu_set_fault_handler() (include/linux/iommu.h) is used instead.  The
 * callback signature is kept identical to the vendor typedef -- including the
 * "unsigned int mva" that vpu_drv.c uses -- so vpu_drv.c needs no edit.
 */
#ifndef __MT_IOMMU_H__
#define __MT_IOMMU_H__

#include <linux/types.h>

enum mtk_iommu_callback_ret_t {
	MTK_IOMMU_CALLBACK_HANDLED,
	MTK_IOMMU_CALLBACK_NOT_HANDLED,
};

typedef enum mtk_iommu_callback_ret_t (*mtk_iommu_fault_callback_t)
		(int port, unsigned int mva, void *cb_data);

int mtk_iommu_register_fault_callback(int port,
				      mtk_iommu_fault_callback_t fn,
				      void *cb_data);
int mtk_iommu_unregister_fault_callback(int port);

#endif /* __MT_IOMMU_H__ */
