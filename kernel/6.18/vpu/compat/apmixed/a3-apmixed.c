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
