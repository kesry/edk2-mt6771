/* SPDX-License-Identifier: GPL-2.0 */
/*
 * VPU compat shim: <sync_write.h>
 *
 * Vendor equivalent: drivers/misc/mediatek/include/mt-plat/sync_write.h
 * (Android 4.19, MediaTek). On mainline only the register-write macros are
 * needed; the original kernel-side body is kept nearly verbatim:
 * __raw_writel() + mb().  mt_reg_sync_writel() is used by the VPU register
 * code with an already-__iomem address, so __raw_* is right here (no
 * endianness swap on arm64, same as vendor).
 */
#ifndef _MT_SYNC_WRITE_H
#define _MT_SYNC_WRITE_H

#include <linux/io.h>
#include <asm/barrier.h>

#define mt_reg_sync_writel(v, a)					\
	do {								\
		__raw_writel((v), (void __force __iomem *)((a)));	\
		mb();							\
	} while (0)

#define mt_reg_sync_writew(v, a)					\
	do {								\
		__raw_writew((v), (void __force __iomem *)((a)));	\
		mb();							\
	} while (0)

#define mt_reg_sync_writeb(v, a)					\
	do {								\
		__raw_writeb((v), (void __force __iomem *)((a)));	\
		mb();							\
	} while (0)

#ifdef CONFIG_64BIT
#define mt_reg_sync_writeq(v, a)					\
	do {								\
		__raw_writeq((v), (void __force __iomem *)((a)));	\
		mb();							\
	} while (0)
#endif

#endif /* _MT_SYNC_WRITE_H */
