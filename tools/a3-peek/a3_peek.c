// SPDX-License-Identifier: GPL-2.0
/*
 * a3_peek - read a few 32-bit words from a physical address.
 *
 * Needed because the interesting regions on this board are either device MMIO
 * (readable through /dev/mem) or reserved RAM that STRICT_DEVMEM refuses to map -
 * for example the VPU firmware LK is believed to place at 0x9d5f0000
 * (vpu_core0 bin-phy-addr in the LK device tree, bin-size 0x2a10000).
 *
 * Read-only on purpose: it maps with memremap(MEMREMAP_WB) for RAM or
 * ioremap() for MMIO depending on the "mmio" parameter, prints the words and
 * never writes.
 *
 * Usage:
 *   insmod a3_peek.ko addr=0x9d5f0000 count=16
 *   insmod a3_peek.ko addr=0x19100000 count=8 mmio=1
 *   dmesg | tail -20
 */
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>

static unsigned long addr;
static unsigned int  count = 8;
static unsigned int  mmio;
static unsigned int  width = 4;

module_param(addr, ulong, 0444);
module_param(count, uint, 0444);
module_param(mmio, uint, 0444);
module_param(width, uint, 0444);
MODULE_PARM_DESC(addr, "physical address to read");
MODULE_PARM_DESC(count, "number of words to read (max 256)");
MODULE_PARM_DESC(mmio, "1 = ioremap (device registers), 0 = memremap (RAM)");
MODULE_PARM_DESC(width, "bytes per read: 4 (default) or 1");

static int __init a3_peek_init(void)
{
	void __iomem *p;
	unsigned int i;

	if (!addr) {
		pr_err("a3_peek: addr= is required\n");
		return -EINVAL;
	}
	if (count > 256)
		count = 256;

	/*
	 * Reserved no-map regions are not in the linear map, so memremap() can
	 * fail there; ioremap() maps any physical range. Try the cheap path
	 * first and fall back.
	 */
	if (mmio) {
		p = ioremap(addr, count * width);
	} else {
		p = memremap(addr, count * width, MEMREMAP_WB);
		if (!p) {
			pr_info("a3_peek: memremap failed, falling back to ioremap\n");
			p = ioremap(addr, count * width);
			mmio = 1;
		}
	}
	if (!p) {
		pr_err("a3_peek: cannot map 0x%lx (%u bytes)\n", addr, count * width);
		return -ENOMEM;
	}

	pr_info("a3_peek: 0x%lx (%s, %u x %u bytes)\n",
		addr, mmio ? "ioremap" : "memremap", count, width);

	for (i = 0; i < count; i++) {
		if (width == 1) {
			u8 v = readb(p + i);
			pr_info("  +0x%03x: %02x\n", i, v);
		} else {
			u32 v = readl(p + i * 4);
			pr_info("  +0x%03x: %08x\n", i * 4, v);
		}
	}

	if (mmio)
		iounmap(p);
	else
		memunmap(p);

	return 0;
}

static void __exit a3_peek_exit(void)
{
}

module_init(a3_peek_init);
module_exit(a3_peek_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("OPPO A3 (MT6771) physical memory peek");
