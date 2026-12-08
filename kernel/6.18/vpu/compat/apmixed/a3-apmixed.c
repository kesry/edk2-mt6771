// SPDX-License-Identifier: GPL-2.0
/*
 * A3 (MT6771) apmixedsys PLLs.
 *
 * Why this module exists: the board device tree (the vendor binary DTB, patched
 * by Tools/fdt_merge.js - not a mainline dts) declares
 *
 *     apmixed@1000c000 { compatible = "mediatek,apmixed"; ... }
 *
 * which is the vendor's generic name (their CLK_OF_DECLARE_DRIVER is
 * "mediatek,apmixed", clk-mt6771.c:2021). Mainline has no driver for that name,
 * so nothing registers the PLLs at all. The only clock provider that does bind
 * is the mt6765 topckgen driver, because that node's compatible happens to be
 * "mediatek,mt6765-topckgen", and MT6765's apmixedsys PLL offsets are different
 * from MT6771's:
 *
 *     PLL        MT6765 (clk-mt6765.c)   MT6771 (vendor clk-mt6771.c:1926-1942)
 *     mainpll    0x023C                 0x0220
 *     univ2pll   0x026C                 0x0230
 *     mfgpll     0x024C                 0x0240
 *     msdcpll    0x027C                 0x0250
 *     tvdpll     -                      0x0260
 *     mmpll      0x025C                 0x0270
 *
 * Consequence on the device: mmpll never locked, mmpll_ck reported rate 0,
 * mm_sel inherited 0, and the VDEC/VENC blocks got no clock - every video
 * register read 0x00000000 and a write to the VLD reset register did not stick,
 * even though the power domains, the gcon gates and the SMI LARBs were all up.
 *
 * The table below is written with designated initialisers on purpose. The vendor
 * PLL() macro (clk-mtk-v1.h) and the mainline one (clk-mt6765.c:698) take their
 * arguments in different orders, so positional initialisers copied across would
 * silently mis-program the PLLs.
 *
 * Values, each traced to the vendor file:
 *   .reg         CON0                      clk-mt6771.c:1926+ (3rd argument)
 *   .pwr_reg     PWR_CON0                  same line (4th argument)
 *   .en_mask     0x1                       same line (5th argument)
 *   .pcw_reg     CON1 = CON0 + 4           same line, and the mt6765 pattern
 *   .pd_reg      CON1, .pd_shift 24        mt6765 pattern (clk-mt6765.c:716)
 *   .rst_bar_mask vendor BIT(23)/BIT(24)   same line (7th argument)
 *
 * apll1/apll2 are deliberately absent: the vendor table lays them out
 * differently (pcw inside CON0 with shift 1) and they only feed audio, which is
 * not what this port is for.
 */

#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#include "clk-mtk.h"
#include "clk-pll.h"

/* ids are local to this provider; parents are resolved by name */
enum {
	A3_APMIXED_MAINPLL = 0,
	A3_APMIXED_UNIV2PLL,
	A3_APMIXED_MFGPLL,
	A3_APMIXED_MSDCPLL,
	A3_APMIXED_TVDPLL,
	A3_APMIXED_MMPLL,
	A3_APMIXED_NR_CLK,
};

static const struct mtk_pll_data a3_plls[] = {
	{
		.id = A3_APMIXED_MAINPLL,
		.name = "mainpll",
		.reg = 0x0220,
		.pwr_reg = 0x022C,
		.en_mask = 0x1,
		.flags = HAVE_RST_BAR,
		.rst_bar_mask = BIT(24),
		.pcwbits = 22,
		.pcwibits = 8,
		.pd_reg = 0x0224,
		.pd_shift = 24,
		.pcw_reg = 0x0224,
		.pcw_shift = 0,
	}, {
		.id = A3_APMIXED_UNIV2PLL,
		.name = "univ2pll",
		.reg = 0x0230,
		.pwr_reg = 0x023C,
		.en_mask = 0x1,
		.flags = HAVE_RST_BAR,
		.rst_bar_mask = BIT(24),
		.pcwbits = 22,
		.pcwibits = 8,
		.pd_reg = 0x0234,
		.pd_shift = 24,
		.pcw_reg = 0x0234,
		.pcw_shift = 0,
	}, {
		.id = A3_APMIXED_MFGPLL,
		.name = "mfgpll",
		.reg = 0x0240,
		.pwr_reg = 0x024C,
		.en_mask = 0x1,
		.pcwbits = 22,
		.pcwibits = 8,
		.pd_reg = 0x0244,
		.pd_shift = 24,
		.pcw_reg = 0x0244,
		.pcw_shift = 0,
	}, {
		.id = A3_APMIXED_MSDCPLL,
		.name = "msdcpll",
		.reg = 0x0250,
		.pwr_reg = 0x025C,
		.en_mask = 0x1,
		.pcwbits = 22,
		.pcwibits = 8,
		.pd_reg = 0x0254,
		.pd_shift = 24,
		.pcw_reg = 0x0254,
		.pcw_shift = 0,
	}, {
		.id = A3_APMIXED_TVDPLL,
		.name = "tvdpll",
		.reg = 0x0260,
		.pwr_reg = 0x026C,
		.en_mask = 0x1,
		.pcwbits = 22,
		.pcwibits = 8,
		.pd_reg = 0x0264,
		.pd_shift = 24,
		.pcw_reg = 0x0264,
		.pcw_shift = 0,
	}, {
		.id = A3_APMIXED_MMPLL,
		.name = "mmpll",
		.reg = 0x0270,
		.pwr_reg = 0x027C,
		.en_mask = 0x1,
		.flags = HAVE_RST_BAR,
		.rst_bar_mask = BIT(23),
		.pcwbits = 22,
		.pcwibits = 8,
		.pd_reg = 0x0274,
		.pd_shift = 24,
		.pcw_reg = 0x0274,
		.pcw_shift = 0,
	},
};

/*
 * Select the parent of the video domain mux, using the vendor's bit layout.
 *
 * This is not optional decoration: mainline drives this board's topckgen with
 * clk-mt6765.c, because the vendor DTB's topckgen node says
 * "mediatek,mt6765-topckgen", and the two SoCs put mm_sel in different bits of
 * the same register:
 *
 *   MT6771 (vendor clk-mt6771.c:762)  CLK_CFG_0 bits [10:8], update bit 1
 *   MT6765 (mainline clk-mt6765.c:376) CLK_CFG_0 bits [18:16], update bit 2
 *
 * So the mt6765 driver writes and reads a field that on MT6771 belongs to
 * img_sel, and the mux that actually feeds VDEC/VENC is left at whatever value
 * firmware put there. Clock-framework bookkeeping cannot see this: it reports a
 * rate for mm_sel computed from its own (wrong) parent table.
 *
 * Vendor parent order for mm_sel (clk-mt6771.c:413):
 *   0 clk26m  1 mmpll_d7  2 syspll_d3  3 univpll_d2_d2
 *   4 syspll_d2_d2  5 syspll_d3_d2
 *
 * Index 0 (clk26m) is the safe probe value: it is always running, so if VDEC
 * becomes readable with it, the mux was the missing piece.
 *
 *     modprobe a3-apmixed mm_mux=0
 */
/*
 * Default 0 = clk26m: the only mm_sel parent guaranteed to be running, so the
 * video blocks get a real clock at boot without depending on the PLL having
 * been programmed correctly first. Override with a3-apmixed.mm_mux=<idx> in
 * /etc/modprobe.d/ - passing it on the modprobe command line does nothing,
 * because this module has no exit path and is already loaded by then.
 *
 *   -1 leave the firmware value   0 clk26m      1 mmpll_d7
 *    2 syspll_d3                  3 univpll_d2_d2
 *    4 syspll_d2_d2               5 syspll_d3_d2
 */
static int mm_mux_idx = 0;
module_param_named(mm_mux, mm_mux_idx, int, 0444);
MODULE_PARM_DESC(mm_mux, "mm_sel parent index (vendor order), -1 = leave alone");

#define A3_TOPCKGEN_BASE	0x10000000UL
#define A3_CK_CFG_0		0x40
#define A3_CK_CFG_0_SET		0x44
#define A3_CK_CFG_0_CLR		0x48
#define A3_CLK_CFG_UPDATE	0x04
#define A3_MM_SEL_SHIFT		8
#define A3_MM_SEL_WIDTH		3
#define A3_MM_SEL_UPDATE_BIT	1

void a3_set_mm_mux(int idx)
{
	void __iomem *top;
	u32 mask = ((1u << A3_MM_SEL_WIDTH) - 1) << A3_MM_SEL_SHIFT;

	top = ioremap(A3_TOPCKGEN_BASE, 0x1000);
	if (!top) {
		pr_err("a3-apmixed: cannot ioremap topckgen\n");
		return;
	}

	pr_info("a3-apmixed: mm_sel before=%08x (field %u)\n",
		readl(top + A3_CK_CFG_0),
		(readl(top + A3_CK_CFG_0) & mask) >> A3_MM_SEL_SHIFT);

	/* clear the field, then set the new value, then commit */
	writel(mask, top + A3_CK_CFG_0_CLR);
	writel(((u32)idx << A3_MM_SEL_SHIFT) & mask, top + A3_CK_CFG_0_SET);
	writel(BIT(A3_MM_SEL_UPDATE_BIT), top + A3_CLK_CFG_UPDATE);

	pr_info("a3-apmixed: mm_sel after=%08x (field %u, asked %d)\n",
		readl(top + A3_CK_CFG_0),
		(readl(top + A3_CK_CFG_0) & mask) >> A3_MM_SEL_SHIFT, idx);

	iounmap(top);
}


static int a3_apmixed_probe(struct platform_device *pdev)
{
	struct clk_hw_onecell_data *clk_data;
	struct device *dev = &pdev->dev;
	void __iomem *base;
	int ret;

	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);

	clk_data = mtk_alloc_clk_data(A3_APMIXED_NR_CLK);
	if (!clk_data)
		return -ENOMEM;

	ret = mtk_clk_register_plls(dev, a3_plls, ARRAY_SIZE(a3_plls), clk_data);
	if (ret)
		return ret;

	ret = of_clk_add_hw_provider(dev->of_node, of_clk_hw_onecell_get,
				     clk_data);
	if (ret) {
		dev_err(dev, "cannot add clock provider: %d\n", ret);
		return ret;
	}

	dev_info(dev, "MT6771 apmixedsys PLLs registered (%zu PLLs)\n",
		 ARRAY_SIZE(a3_plls));

	/*
	 * Set the video domain mux here, as part of clock bring-up, rather than
	 * leaving it to a debug knob: mainline's mt6765 topckgen driver cannot do it
	 * correctly on this SoC (different bit field), so whoever provides the PLLs
	 * has to place the mux. Default -1 keeps the firmware value; pass
	 * a3-apmixed.mm_mux=<idx> to override.
	 */
	if (mm_mux_idx >= 0)
		a3_set_mm_mux(mm_mux_idx);

	return 0;
}

static const struct of_device_id a3_apmixed_of_match[] = {
	{ .compatible = "mediatek,apmixed" },
	{ }
};
MODULE_DEVICE_TABLE(of, a3_apmixed_of_match);

static struct platform_driver a3_apmixed_driver = {
	.probe = a3_apmixed_probe,
	.driver = {
		.name = "a3-apmixed",
		.of_match_table = a3_apmixed_of_match,
	},
};
module_platform_driver(a3_apmixed_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MT6771 apmixedsys PLLs (vendor table)");
