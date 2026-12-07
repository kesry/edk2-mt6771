/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <mtk_devinfo.h>
 *
 * Vendor equivalent: drivers/misc/mediatek/include/mt-plat/mtk_devinfo.h,
 * whose get_devinfo_with_index() reads the SoC efuse map through the
 * MediaTek nvmem-ish "devinfo" driver.  Mainline has no such driver for
 * mt6771, so a constant is returned instead of reading the efuse word.
 *
 * The VPU driver reads index 3 to decide how many cores exist:
 *   efuse_data = (get_devinfo_with_index(3) & 0xC00) >> 10;
 * Returning 0 makes it take the "1 core" path (vpu_hw.c:2884).
 */
#ifndef __MTK_DEVINFO_H__
#define __MTK_DEVINFO_H__

#include <linux/types.h>

#define VPU_COMPAT_DEVINFO_CORE_WORD	0

static inline u32 get_devinfo_with_index(unsigned int index)
{
	return VPU_COMPAT_DEVINFO_CORE_WORD;
}

#endif /* __MTK_DEVINFO_H__ */
