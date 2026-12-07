/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shadow of the MediaTek <mt-plat/sync_write.h>.
 *
 * The MTK kernel had a "synchronised" MMIO write helper: store + full barrier.
 * Mainline has the same primitives, so this is a 1:1 mapping, not a stub:
 *
 *   mt_reg_sync_writel(v, a)  ->  writel(v, a); wmb()
 *
 * The vendor implementation used __raw_writel() + mb().  __raw_writel() is
 * __iomem-little-endian and unordered; writel() adds the LE byteswap/release,
 * wmb() keeps the ordering guarantee the vendor code relies on (the VDEC/VENC
 * register writes followed by an IRQ-visible doorbell write).
 */
#ifndef _MT_SYNC_WRITE_H
#define _MT_SYNC_WRITE_H

#include <linux/io.h>
#include <asm/barrier.h>

#define mt_reg_sync_writel(v, a) \
	do { \
		writel((v), (void __iomem *)(a)); \
		wmb(); \
	} while (0)

#define mt_reg_sync_writew(v, a) \
	do { \
		writew((v), (void __iomem *)(a)); \
		wmb(); \
	} while (0)

#define mt_reg_sync_writeb(v, a) \
	do { \
		writeb((v), (void __iomem *)(a)); \
		wmb(); \
	} while (0)

#ifdef CONFIG_64BIT
#define mt_reg_sync_writeq(v, a) \
	do { \
		writeq((v), (void __iomem *)(a)); \
		wmb(); \
	} while (0)
#endif

#define mt_reg_sync_readl(a)   readl((const void __iomem *)(a))
#define mt_reg_sync_readw(a)   readw((const void __iomem *)(a))
#define mt_reg_sync_readb(a)   readb((const void __iomem *)(a))

#endif /* _MT_SYNC_WRITE_H */
