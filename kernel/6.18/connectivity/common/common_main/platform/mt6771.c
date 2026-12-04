/*
 * Copyright (C) 2016 MediaTek Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See http://www.gnu.org/licenses/gpl-2.0.html for more details.
 */
/*! \file
*    \brief  Declaration of library functions
*
*    Any definitions in this file will be shared among GLUE Layer and internal Driver Stack.
*/
/*******************************************************************************
*                         C O M P I L E R   F L A G S
********************************************************************************
*/

/*******************************************************************************
*                                 M A C R O S
********************************************************************************
*/

#ifdef DFT_TAG
#undef DFT_TAG
#endif
#define DFT_TAG "[WMT-CONSYS-HW]"

/*******************************************************************************
*                    E X T E R N A L   R E F E R E N C E S
********************************************************************************
*/
#include <connectivity_build_in_adapter.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/memblock.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include "osal_typedef.h"
#include "mt6771.h"
#include "mtk_wcn_consys_hw.h"

#ifdef CONFIG_MTK_EMI
#include <mt_emi_api.h>
#endif

#if CONSYS_PMIC_CTRL_ENABLE
#include <linux/regulator/consumer.h>
#endif

#ifdef CONFIG_MTK_HIBERNATION
#include <mtk_hibernate_dpm.h>
#endif

#include <linux/of_reserved_mem.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/pinctrl/consumer.h>
#include <linux/reset.h>
#include <linux/sizes.h>

/*******************************************************************************
*                              C O N S T A N T S
********************************************************************************
*/

/*******************************************************************************
*                             D A T A   T Y P E S
********************************************************************************
*/

/*******************************************************************************
*                  F U N C T I O N   D E C L A R A T I O N S
********************************************************************************
*/
static INT32 consys_clock_buffer_ctrl(MTK_WCN_BOOL enable);
static VOID consys_hw_reset_bit_set(MTK_WCN_BOOL enable);

/* [A3] read TOPRGU SWSYSRST (0x10007018), so a warm-reset pulse can be verified. */
#define A3_TOPRGU_BASE		0x10007000
#define A3_TOPRGU_SIZE		0x100
#define A3_TOPRGU_SWSYSRST	0x18
static void __iomem *consys_a3_toprgu;

static UINT32 consys_toprgu_read(void);
/*
 * [A3] State probe for the CONSYS domain and the WLAN HIF window.
 *
 * The reference port built exactly this to answer why the WLAN window dies after the ROM
 * patch (their 84.2/84.4), and stated the reading rule:
 *
 *   if spm loses pwr_on/rst_b or cpupcr leaves the ROM range (0x594..0x18000), the domain is
 *   off or held in reset; if spm is fine but wlan-hif@180f0000 reads zeros, the HIF block was
 *   never configured by the MCU, and the culprit is the specific step between two markers
 *   (full-mode switch, ROMv4 patch + WMT_RESET, set_mcuclk_table_4).
 *
 * Mapped independently of the WLAN driver on purpose, so a driver-side mapping problem cannot
 * be mistaken for a dead block.
 */
#define A3_WLAN_HIF_BASE	0x180f0000
#define A3_WLAN_HIF_SIZE	0x100

void a3_consys_state(const char *tag)
{
	static void __iomem *a3_hif;
	UINT32 spm, ack, cpupcr, wcir, mbox, whlpcr;

	if (!a3_hif)
		a3_hif = ioremap(A3_WLAN_HIF_BASE, A3_WLAN_HIF_SIZE);

	spm = CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET);
	ack = CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_CONN_ACK_OFFSET);
	cpupcr = mtk_wcn_consys_read_cpupcr();
	wcir = a3_hif ? readl(a3_hif + 0x00) : 0xdeadbeef;
	mbox = a3_hif ? readl(a3_hif + 0x04) : 0xdeadbeef;
	whlpcr = a3_hif ? readl(a3_hif + 0x18) : 0xdeadbeef;

	WMT_PLAT_PR_INFO("[A3] consys[%s]: spm=0x%08x ack=0x%08x cpupcr=0x%08x | WCIR=0x%08x MBOX=0x%08x WHLPCR=0x%08x\n",
			 tag, spm, ack, cpupcr, wcir, mbox, whlpcr);

	/* one-line verdict, so the log does not need decoding by hand */
	WMT_PLAT_PR_INFO("[A3] consys[%s]: %s%s\n", tag,
			 ((wcir & 0xffff) == 0x0788) ? "WLAN-HIF alive (chip id 0x0788)" :
			 ((wcir == 0) ? "WLAN-HIF reads zero" : "WLAN-HIF garbage"),
			 (cpupcr >= 0x594 && cpupcr <= 0x18000) ? ", MCU in ROM" : ", MCU out of ROM");
}

/*
 * [A3] Warm reset of the MCU CPU only - AP_RGU, not the power domain.
 *
 * The reference port measured what a partial reset must not touch (their section 70.1):
 *
 *   consys_hw_warm_reset(): only the AP_RGU CPU reset bit (0x10007018 bit 12, key 0x88):
 *   assert -> 10 ms -> deassert -> 50 ms. **Without** SPM iso/sram-pd and without
 *   wmt_plat_pwr_ctrl(OFF).
 *
 * and the state it produced (their 70.2/70.3):
 *
 *   post-warm stp reinit 0/0/0/0
 *   after quiet hwcode 0x00000788 (ret 0)
 *   after quiet wmt reset: 0
 *   reset ack after patch 1: yes
 *   t1100-hif[after-rompatch]: WCIR=0x00100788 chipid=0x0788 rev=0 POR=1 READY=0
 *
 * i.e. after the patches the WLAN block still answers - chip id 0x0788 readable. This port
 * instead used consys_hw_spm_partial_reset(), which toggles SPM 0x1000632c bit 1
 * (conn_top1_iso_en) and bit 0 (conn_ap_sw_rst_b). Asserting the isolation bit cuts the WLAN
 * block off, and that is exactly what the device showed: WCIR reads 0x10000804 (chip id 0x0804,
 * garbage) and WHLPCR reads 0, so driver own can never be taken.
 *
 * A CPU reset leaves the CONSYS power domain, its clocks and the EMI window alone, so the
 * patch we just delivered survives and the restarted MCU runs it.
 */
INT32 consys_hw_warm_reset(VOID)
{
	/*
	 * [A3] Log the reset register itself, not just that we touched it.
	 *
	 * The previous version asserted and deasserted and then reported cpupcr=0, which is what a MCU
	 * still held in reset looks like. If the deassert silently did nothing (exclusive reset
	 * controller, wrong bit, or the watchdog driver masking it), every warm-reset experiment so far
	 * was measuring "MCU held in reset", not "MCU revived or not".
	 *
	 * The register is therefore read back before, during and after the pulse.
	 */
	WMT_PLAT_PR_INFO("[A3] warm reset: AP_RGU bit12 assert (TOPRGU before=0x%08x)\n",
			 consys_toprgu_read());
	consys_hw_reset_bit_set(MTK_WCN_BOOL_TRUE);
	msleep(10);
	WMT_PLAT_PR_INFO("[A3] warm reset: asserted, TOPRGU=0x%08x\n",
			 consys_toprgu_read());
	consys_hw_reset_bit_set(MTK_WCN_BOOL_FALSE);
	msleep(50);
	WMT_PLAT_PR_INFO("[A3] warm reset: released, TOPRGU=0x%08x (bit12 must be 0)\n",
			 consys_toprgu_read());
	WMT_PLAT_PR_INFO("warm reset: released, TOP1_PWR_CTRL_OFFSET=0x%08x\n",
			 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET));
	return 0;
}

/* [A3] read TOPRGU SWSYSRST so assert/deassert can be verified instead of assumed. */
static UINT32 consys_toprgu_read(void)
{
	if (!consys_a3_toprgu)
		consys_a3_toprgu = ioremap(A3_TOPRGU_BASE, A3_TOPRGU_SIZE);
	if (!consys_a3_toprgu)
		return 0xffffffff;
	return readl(consys_a3_toprgu + A3_TOPRGU_SWSYSRST);
}

static VOID consys_hw_spm_clk_gating_enable(VOID);
static INT32 consys_hw_power_ctrl(MTK_WCN_BOOL enable);
static INT32 consys_ahb_clock_ctrl(MTK_WCN_BOOL enable);
static INT32 polling_consys_chipid(VOID);
static VOID update_consys_rom_desel(VOID);
static VOID consys_hang_debug_info(VOID);
static VOID consys_acr_reg_setting(VOID);
static VOID consys_afe_reg_setting(VOID);
static INT32 consys_hw_vcn18_ctrl(MTK_WCN_BOOL enable);
static VOID consys_vcn28_hw_mode_ctrl(UINT32 enable);
static INT32 consys_hw_vcn28_ctrl(UINT32 enable);
static INT32 consys_hw_wifi_vcn33_ctrl(UINT32 enable);
static INT32 consys_hw_bt_vcn33_ctrl(UINT32 enable);
static UINT32 consys_soc_chipid_get(VOID);
static INT32 consys_emi_mpu_set_region_protection(VOID);
static UINT32 consys_emi_set_remapping_reg(VOID);
static INT32 bt_wifi_share_v33_spin_lock_init(VOID);
static INT32 consys_clk_get_from_dts(struct platform_device *pdev);
static INT32 consys_pmic_get_from_dts(struct platform_device *pdev);
static INT32 consys_read_irq_info_from_dts(struct platform_device *pdev, PINT32 irq_num, PUINT32 irq_flag);
static INT32 consys_read_reg_from_dts(struct platform_device *pdev);
static UINT32 consys_read_cpupcr(VOID);
static VOID force_trigger_assert_debug_pin(VOID);
static INT32 consys_co_clock_type(VOID);
static P_CONSYS_EMI_ADDR_INFO consys_soc_get_emi_phy_add(VOID);
static VOID consys_set_if_pinmux(MTK_WCN_BOOL enable);
static INT32 consys_emi_coredump_remapping(UINT8 __iomem **addr, UINT32 enable);
static INT32 consys_reset_emi_coredump(UINT8 __iomem *addr);

/*******************************************************************************
*                            P U B L I C   D A T A
********************************************************************************
*/
#if CONSYS_BT_WIFI_SHARE_V33
struct bt_wifi_v33_status gBtWifiV33;
#endif

/* CCF part */
struct clk *clk_scp_conn_main;	/*ctrl conn_power_on/off */
/* [port 6.18] mainline access paths (see consys_read_reg_from_dts) */
static struct reset_control *consys_mcu_rst;	/* TOPRGU SWSYSRST bit 12 */
static struct pinctrl *consys_if_pinctrl;
static struct pinctrl_state *consys_if_pins_on, *consys_if_pins_off;
static void __iomem *consys_infra_prot;	/* INFRACFG_AO, bus protect */
#define CONSYS_INFRA_PROT_STA1		0x228
#define CONSYS_INFRA_PROT_SET		0x2a0
#define CONSYS_INFRA_PROT_CLR		0x2a4
#define CONSYS_PWR_STATUS_OFFSET	0x180
#define CONSYS_PWR_STATUS_2ND_OFFSET	0x184
#define CONSYS_PWR_STA_MASK		(0x1 << 1)
#define CONSYS_MTCMOS_POLL		1000	/* x 10 us; stock polls forever */

/* PMIC part */
/*
 * [A3] VCN33 mode control.
 *
 * The stock paldo hooks do three things and the port dropped all of them when it
 * disabled the bodies for want of hwPowerOn():
 *
 *   regulator_set_voltage / regulator_enable
 *   KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_EN,  1)
 *   KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_CFG, 0)
 *
 * Registers, from the vendor headers (mt6771 upmu_hw.h:14934-14951 and 1543-1546):
 *
 *   0x1d1e bit1  LDO_VCN33_OP_EN   = HW0_OP_EN
 *   0x1d24 bit1  LDO_VCN33_OP_CFG  = HW0_OP_CFG
 *   0x1b1c       LDO_VCN33_CON0_0  BT enable
 *   0x1b2a       LDO_VCN33_CON0_1  WiFi enable
 *   0x1c1c       VCN33_ANA_CON0    bits 0x300 gate the software enable
 *
 * Measured on device before this existed: regulator_enable() returned 0 while
 * regulator_is_enabled() read 0, so the software enable never took effect. This
 * drives the mode bits through the PMIC regmap the mt6358 MFD already owns and logs
 * the raw registers, so the next run shows what really happened.
 */
static struct regmap *a3_pmic_regmap(VOID)
{
	static struct regmap *map;
	struct device_node *np;
	struct platform_device *pdev;

	if (map)
		return map;

	/*
	 * Locate the PMIC by its device tree node, not by name. Measured: asking the
	 * platform bus for "mt6358-pmic" fails on this board
	 *
	 *   a3_pmic_regmap: A3: no mt6358-pmic device, cannot reach VCN33 bits
	 *
	 * even though /proc/device-tree/pwrap@1000d000/mt6358-pmic/ exists, so the
	 * platform device carries some other name. of_find_device_by_node() does not
	 * care about the name: the node is the pwrap child, compatible "mediatek,mt6357",
	 * which the live tree confirms.
	 */
	np = of_find_node_by_path("/pwrap@1000d000/mt6358-pmic");
	if (!np) {
		WMT_PLAT_PR_ERR("A3: no /pwrap@1000d000/mt6358-pmic node\n");
		return NULL;
	}
	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev) {
		WMT_PLAT_PR_ERR("A3: mt6358-pmic node has no platform device\n");
		return NULL;
	}

	/*
	 * The regmap belongs to the PMIC wrapper, not to the PMIC node: mt6397-core.c
	 * takes it with dev_get_regmap(pdev->dev.parent, NULL) - "mt6397 MFD is child
	 * device of soc pmic wrapper, regmap is set from its parent". Measured on device
	 * before this: the mt6358-pmic device resolves fine but carries no regmap.
	 */
	map = dev_get_regmap(&pdev->dev, NULL);
	if (!map && pdev->dev.parent) {
		map = dev_get_regmap(pdev->dev.parent, NULL);
		if (map)
			WMT_PLAT_PR_INFO("A3: PMIC regmap from parent '%s'\n",
					 dev_name(pdev->dev.parent));
	}
	if (!map)
		WMT_PLAT_PR_ERR("A3: neither '%s' nor its parent has a regmap\n",
				dev_name(&pdev->dev));
	put_device(&pdev->dev);

	return map;
}

static VOID a3_vcn33_dump(const char *tag)
{
	struct regmap *map = a3_pmic_regmap();
	unsigned int v33_op = 0, v33_cfg = 0, v33_ana = 0;
	unsigned int bt = 0, wifi = 0, v18 = 0, v28 = 0, v18_ana = 0, v18_op = 0, swcid = 0;

	if (!map) {
		WMT_PLAT_PR_ERR("A3 PMIC[%s] no regmap, cannot read the LDO state\n", tag);
		return;
	}

	/*
	 * MT6357 addresses (include/linux/mfd/mt6357/registers.h and
	 * drivers/regulator/mt6357-regulator.c:360-398). Every LDO uses BIT(0) of its
	 * CON0 as the software enable.
	 *
	 *   0x1b1e  VCN33 OP_EN     0x1b24  VCN33 OP_CFG   0x1c1c  VCN33 ANA_CON0
	 *   0x1b1c  VCN33_CON0_0 BT 0x1b2a  VCN33_CON0_1 WiFi
	 *   0x1a58  VCN18_CON0     0x1a5a  VCN18 OP_EN    0x1c44  VCN18 ANA_CON0
	 *   0x1b88  VCN28_CON0
	 */
	regmap_read(map, 0x1b1e, &v33_op);
	regmap_read(map, 0x1b24, &v33_cfg);
	regmap_read(map, 0x1c1c, &v33_ana);
	regmap_read(map, 0x1b1c, &bt);
	regmap_read(map, 0x1b2a, &wifi);
	regmap_read(map, 0x1a58, &v18);
	regmap_read(map, 0x1a5a, &v18_op);
	regmap_read(map, 0x1c44, &v18_ana);
	regmap_read(map, 0x1b88, &v28);
	/*
	 * [A3] Which PMIC is this, really? MT6357_SWCID and MT6358_SWCID are both
	 * register 0x0a, and mt6397-core takes the chip id from bits [15:8]
	 * (cid_shift = 8 for mt6357). The device tree says mediatek,mt6357 and
	 * mt6397-core bound it as such, but the vendor mt6771 headers use MT6358
	 * register names for the same LDOs at a 0x200 higher address, so print the id
	 * and stop guessing: 0x57 => MT6357, 0x58 => MT6358.
	 */
	regmap_read(map, 0xa, &swcid);
	WMT_PLAT_PR_INFO("A3 PMIC[%s] SWCID=0x%04x (id 0x%02x) V33OP=0x%x V33CFG=0x%x V33ANA=0x%x BT=0x%x WIFI=0x%x V18=0x%x V18OP=0x%x V18ANA=0x%x V28=0x%x\n",
			 tag, swcid, (swcid >> 8) & 0xff, v33_op, v33_cfg, v33_ana, bt, wifi,
			 v18, v18_op, v18_ana, v28);
}

static VOID a3_vcn33_hw_mode(MTK_WCN_BOOL enable)
{
	struct regmap *map = a3_pmic_regmap();
	int r1, r2;

	if (!map)
		return;

	/*
	 * MT6357 addresses, from include/linux/mfd/mt6357/registers.h:
	 *
	 *   0x1b1e  MT6357_LDO_VCN33_OP_EN    bit1 = HW0_OP_EN
	 *   0x1b24  MT6357_LDO_VCN33_OP_CFG   bit1 = HW0_OP_CFG
	 *
	 * The vendor header uses the MT6358 map, which sits exactly 0x200 higher for
	 * every LDO (VCN18 0x1c58 vs 0x1a58, VCN33_CON0_1 0x1d2a vs 0x1b2a,
	 * VCN28 0x1d88 vs 0x1b88). Writing 0x1d1e/0x1d24 on this MT6357 board hits
	 * unrelated registers - which is why an earlier build saw OP_EN "change" and
	 * nothing else move.
	 */
	r1 = regmap_update_bits(map, 0x1b24, 0x1 << 1, 0);
	r2 = regmap_update_bits(map, 0x1b1e, 0x1 << 1, enable ? (0x1 << 1) : 0);
	WMT_PLAT_PR_INFO("A3 VCN33 mode(%d): OP_CFG(0x1b24) ret=%d, OP_EN(0x1b1e) ret=%d\n",
			 enable, r1, r2);
}


/*
 * [A3] Measured state before this existed (run550):
 *
 *   ANA=0x0  BT(CON0_0 0x1b1c)=0x1   WIFI(CON0_1 0x1b2a)=0xc000
 *
 * The BT rail is in software control (bit0 = 1, no HW bits) and is on. The WiFi rail
 * has bits 14 and 15 set and bit0 clear, and mt6357-regulator uses
 * enable_reg 0x1b2a with enable_mask BIT(0) - so the software enable is being
 * ignored and that is exactly why regulator_enable() returned 0 while
 * regulator_is_enabled() read back 0.
 *
 * This walks the possibilities once and logs each step, instead of assuming which of
 * bits 14/15 is the gate:
 *
 *   1. read CON0_1
 *   2. set bit0 (software enable) and read back
 *   3. if bit0 still clear, drop bits 14|15 and set bit0 again, then read back
 *
 * The pair of values says whether the HW bits gate the SW enable, and whether
 * clearing them lets the rail come up.
 */
static VOID a3_vcn33_wifi_probe(VOID)
{
	struct regmap *map = a3_pmic_regmap();
	unsigned int v = 0;
	int rr, w1, w2, w3;

	if (!map)
		return;
	rr = regmap_read(map, 0x1b2a, &v);
	WMT_PLAT_PR_INFO("A3 VCN33 wifi CON0_1 before=0x%x (read ret=%d)\n", v, rr);

	w1 = regmap_update_bits(map, 0x1b2a, 0x1 << 0, 0x1 << 0);
	rr = regmap_read(map, 0x1b2a, &v);
	WMT_PLAT_PR_INFO("A3 VCN33 wifi CON0_1 after sw-en=0x%x (write ret=%d, read ret=%d)\n",
			 v, w1, rr);

	if (!(v & (0x1 << 0))) {
		w2 = regmap_update_bits(map, 0x1b2a, (0x1 << 14) | (0x1 << 15), 0);
		w3 = regmap_update_bits(map, 0x1b2a, 0x1 << 0, 0x1 << 0);
		rr = regmap_read(map, 0x1b2a, &v);
		WMT_PLAT_PR_INFO("A3 VCN33 wifi CON0_1 after hwclr+sw-en=0x%x (clr ret=%d, sw ret=%d, read ret=%d)\n",
				 v, w2, w3, rr);
	}
}

#if CONSYS_PMIC_CTRL_ENABLE
struct regulator *reg_VCN18;
struct regulator *reg_VCN28;
struct regulator *reg_VCN33_BT;
struct regulator *reg_VCN33_WIFI;
#endif

EMI_CTRL_STATE_OFFSET mtk_wcn_emi_state_off = {
	.emi_apmem_ctrl_state = EXP_APMEM_CTRL_STATE,
	.emi_apmem_ctrl_host_sync_state = EXP_APMEM_CTRL_HOST_SYNC_STATE,
	.emi_apmem_ctrl_host_sync_num = EXP_APMEM_CTRL_HOST_SYNC_NUM,
	.emi_apmem_ctrl_chip_sync_state = EXP_APMEM_CTRL_CHIP_SYNC_STATE,
	.emi_apmem_ctrl_chip_sync_num = EXP_APMEM_CTRL_CHIP_SYNC_NUM,
	.emi_apmem_ctrl_chip_sync_addr = EXP_APMEM_CTRL_CHIP_SYNC_ADDR,
	.emi_apmem_ctrl_chip_sync_len = EXP_APMEM_CTRL_CHIP_SYNC_LEN,
	.emi_apmem_ctrl_chip_print_buff_start = EXP_APMEM_CTRL_CHIP_PRINT_BUFF_START,
	.emi_apmem_ctrl_chip_print_buff_len = EXP_APMEM_CTRL_CHIP_PRINT_BUFF_LEN,
	.emi_apmem_ctrl_chip_print_buff_idx = EXP_APMEM_CTRL_CHIP_PRINT_BUFF_IDX,
	.emi_apmem_ctrl_chip_int_status = EXP_APMEM_CTRL_CHIP_INT_STATUS,
	.emi_apmem_ctrl_chip_paded_dump_end = EXP_APMEM_CTRL_CHIP_PAGED_DUMP_END,
	.emi_apmem_ctrl_host_outband_assert_w1 = EXP_APMEM_CTRL_HOST_OUTBAND_ASSERT_W1,
	.emi_apmem_ctrl_chip_page_dump_num = EXP_APMEM_CTRL_CHIP_PAGE_DUMP_NUM,
	.emi_apmem_ctrl_assert_flag = EXP_APMEM_CTRL_ASSERT_FLAG,
};

CONSYS_EMI_ADDR_INFO mtk_wcn_emi_addr_info = {
	.emi_phy_addr = CONSYS_EMI_FW_PHY_BASE,
	.paged_trace_off = CONSYS_EMI_PAGED_TRACE_OFFSET,
	.paged_dump_off = CONSYS_EMI_PAGED_DUMP_OFFSET,
	.full_dump_off = CONSYS_EMI_FULL_DUMP_OFFSET,
	.emi_remap_offset = CONSYS_EMI_MAPPING_OFFSET,
	.p_ecso = &mtk_wcn_emi_state_off,
	.emi_core_dump_offset = CONSYS_EMI_COREDUMP_OFFSET,
};

WMT_CONSYS_IC_OPS consys_ic_ops = {
	.consys_ic_clock_buffer_ctrl = consys_clock_buffer_ctrl,
	.consys_ic_hw_reset_bit_set = consys_hw_reset_bit_set,
	.consys_ic_hw_spm_clk_gating_enable = consys_hw_spm_clk_gating_enable,
	.consys_ic_hw_power_ctrl = consys_hw_power_ctrl,
	.consys_ic_ahb_clock_ctrl = consys_ahb_clock_ctrl,
	.polling_consys_ic_chipid = polling_consys_chipid,
	.update_consys_rom_desel_value = update_consys_rom_desel,
	.consys_hang_debug = consys_hang_debug_info,
	.consys_ic_acr_reg_setting = consys_acr_reg_setting,
	.consys_ic_afe_reg_setting = consys_afe_reg_setting,
	.consys_ic_hw_vcn18_ctrl = consys_hw_vcn18_ctrl,
	.consys_ic_vcn28_hw_mode_ctrl = consys_vcn28_hw_mode_ctrl,
	.consys_ic_hw_vcn28_ctrl = consys_hw_vcn28_ctrl,
	.consys_ic_hw_wifi_vcn33_ctrl = consys_hw_wifi_vcn33_ctrl,
	.consys_ic_hw_bt_vcn33_ctrl = consys_hw_bt_vcn33_ctrl,
	.consys_ic_soc_chipid_get = consys_soc_chipid_get,
	.consys_ic_emi_mpu_set_region_protection = consys_emi_mpu_set_region_protection,
	.consys_ic_emi_set_remapping_reg = consys_emi_set_remapping_reg,
	.ic_bt_wifi_share_v33_spin_lock_init = bt_wifi_share_v33_spin_lock_init,
	.consys_ic_clk_get_from_dts = consys_clk_get_from_dts,
	.consys_ic_pmic_get_from_dts = consys_pmic_get_from_dts,
	.consys_ic_read_irq_info_from_dts = consys_read_irq_info_from_dts,
	.consys_ic_read_reg_from_dts = consys_read_reg_from_dts,
	.consys_ic_read_cpupcr = consys_read_cpupcr,
	.ic_force_trigger_assert_debug_pin = force_trigger_assert_debug_pin,
	.consys_ic_co_clock_type = consys_co_clock_type,
	.consys_ic_soc_get_emi_phy_add = consys_soc_get_emi_phy_add,
	.consys_ic_set_if_pinmux = consys_set_if_pinmux,
	.consys_ic_emi_coredump_remapping = consys_emi_coredump_remapping,
	.consys_ic_reset_emi_coredump = consys_reset_emi_coredump,
};

/*******************************************************************************
*                           P R I V A T E   D A T A
********************************************************************************
*/

/*******************************************************************************
*                              F U N C T I O N S
********************************************************************************
*/
UINT32 gJtagCtrl;

#if CONSYS_ENALBE_SET_JTAG
#define JTAG_ADDR1_BASE 0x10005000
#define JTAG_ADDR2_BASE 0x11E80000
#define JTAG_ADDR3_BASE 0x11D20000
#define AP2CONN_JTAG_2WIRE_OFFSET 0xF00
#endif

INT32 mtk_wcn_consys_jtag_set_for_mcu(VOID)
{
#if CONSYS_ENALBE_SET_JTAG
	INT32 ret = 0;
	UINT32 tmp = 0;
	PVOID addr = 0;
	PVOID remap_addr1 = 0;
	PVOID remap_addr2 = 0;
	PVOID remap_addr3 = 0;

	if (gJtagCtrl) {

		remap_addr1 = ioremap(JTAG_ADDR1_BASE, 0x1000);
		if (remap_addr1 == 0) {
			WMT_PLAT_PR_ERR("remap jtag_addr1 fail!\n");
			ret = -1;
			goto error;
		}

		remap_addr2 = ioremap(JTAG_ADDR2_BASE, 0x100);
		if (remap_addr2 == 0) {
			WMT_PLAT_PR_ERR("remap jtag_addr2 fail!\n");
			ret = -1;
			goto error;
		}

		remap_addr3 = ioremap(JTAG_ADDR3_BASE, 0x100);
		if (remap_addr3 == 0) {
			WMT_PLAT_PR_ERR("remap jtag_addr3 fail!\n");
			ret =  -1;
			goto error;
		}

		WMT_PLAT_PR_INFO("WCN jtag set for mcu start...\n");
		switch (gJtagCtrl) {
		case 1:
			/* 7-wire jtag pinmux setting*/
#if 1
			/* PAD AUX Function Selection */
			addr = remap_addr1 + 0x320;
			tmp = readl(addr);
			tmp = tmp & 0x0000000f;
			tmp = tmp | 0x33333330;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);

			/* PAD Driving Selection */
			addr = remap_addr2 + 0xA0;
			tmp = readl(addr);
			tmp = tmp & 0xfff00fff;
			tmp = tmp | 0x00077000;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);

			/* PAD PULL Selection */
			addr = remap_addr2 + 0x60;
			tmp = readl(addr);
			tmp = tmp & 0xfffe03ff;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);

			addr = remap_addr2 + 0x60;
			tmp = readl(addr);
			tmp = tmp & 0xfff80fff;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);

#else
			/* backup */
			/* PAD AUX Function Selection */
			addr = remap_addr1 + 0x310;
			tmp = readl(addr);
			tmp = tmp & 0xfffff000;
			tmp = tmp | 0x00000444;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);

			addr = remap_addr1 + 0x3C0;
			tmp = readl(addr);
			tmp = tmp & 0xf00ff00f;
			tmp = tmp | 0x04400440;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);

			/* PAD Driving Selection */
			addr = remap_addr3 + 0xA0;
			tmp = readl(addr);
			tmp = tmp & 0x0ffffff0;
			tmp = tmp | 0x70000007;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);

			addr = remap_addr3 + 0xB0;
			tmp = readl(addr);
			tmp = tmp & 0xfff0f0ff;
			tmp = tmp | 0x0007070f;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);

			/* PAD PULL Selection */
			addr = remap_addr3 + 0x60;
			tmp = readl(addr);
			tmp = tmp & 0xf333fffe;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);
#endif
			break;
		case 2:
			/* 2-wire jtag pinmux setting*/
#if 0
			CONSYS_SET_BIT(conn_reg.topckgen_base + AP2CONN_JTAG_2WIRE_OFFSET, 1 << 8);
			addr = remap_addr1 + 0x340;
			tmp = readl(addr);
			tmp = tmp & 0xfff88fff;
			tmp = tmp | 0x00034000;
			writel(tmp, addr);
			tmp = readl(addr);
			WMT_PLAT_PR_INFO("(RegAddr, RegVal):(0x%p, 0x%x)\n", addr, tmp);
#endif
			break;
		default:
			WMT_PLAT_PR_INFO("unsupported options!\n");
		}

	}
#endif

error:

	if (remap_addr1)
		iounmap(remap_addr1);
	if (remap_addr2)
		iounmap(remap_addr2);
	if (remap_addr3)
		iounmap(remap_addr3);

	return ret;
}

UINT32 mtk_wcn_consys_jtag_flag_ctrl(UINT32 en)
{
	WMT_PLAT_PR_INFO("%s jtag set for MCU\n", en ? "enable" : "disable");
	gJtagCtrl = en;
	return 0;
}

static INT32 consys_clk_get_from_dts(struct platform_device *pdev)
{
	/*
	 * [port 6.18] Stock powers CONN through the vendor clock driver
	 * (SCP_SYS_CONN = clk-mt6771-pg.c spm_mtcmos_ctrl_conn()). The mainline
	 * scpsys driver does not probe on this board, so consys_hw_power_ctrl()
	 * runs that MTCMOS sequence itself. No clock to get.
	 */
	return 0;
}

static INT32 consys_pmic_get_from_dts(struct platform_device *pdev)
{
#if CONSYS_PMIC_CTRL_ENABLE
	/*
	 * [port 6.18] mainline mt6358-regulator merges VCN33_BT and VCN33_WIFI
	 * into one "vcn33" regulator (two enable bits kept in sync). Stock only
	 * drives the BT side here (the WIFI-side control is compiled out).
	 */
	reg_VCN18 = devm_regulator_get(&pdev->dev, "vcn18");
	if (IS_ERR(reg_VCN18)) {
		WMT_PLAT_PR_ERR("Regulator_get VCN_1V8 fail\n");
		reg_VCN18 = NULL;
	}
	reg_VCN28 = devm_regulator_get(&pdev->dev, "vcn28");
	if (IS_ERR(reg_VCN28)) {
		WMT_PLAT_PR_ERR("Regulator_get VCN_2V8 fail\n");
		reg_VCN28 = NULL;
	}
	reg_VCN33_BT = devm_regulator_get(&pdev->dev, "vcn33");
	if (IS_ERR(reg_VCN33_BT)) {
		WMT_PLAT_PR_ERR("Regulator_get VCN33 fail\n");
		reg_VCN33_BT = NULL;
	}
	reg_VCN33_WIFI = NULL;
#endif
	return 0;
}

static INT32 consys_co_clock_type(VOID)
{
	return 0;
}

static INT32 consys_clock_buffer_ctrl(MTK_WCN_BOOL enable)
{
	/* [port 6.18] only called in co-clock mode; MT6771 is not co-clock
	 * (consys_co_clock_type() == 0, WMT_SOC.cfg co_clock_flag=0). */
	WMT_PLAT_PR_WARN("clock buffer ctrl(%d) not supported\n", enable);
	return 0;
}

/*
 * [A3] CONSYS A-die pinmux, direct register form.
 *
 * The vendor consys_set_if_pinmux() calls mt_set_gpio_mode(GPIO113..121, 1) at
 * power-on and mode 0 at power-off, which lands in the IOCFG mode registers
 * 0x100053e0 (pins 113..119) and 0x100053f0 (pins 120..127): 3-bit field,
 * 4-bit stride, so pin N sits at (N / 8) * 0x10 + 0x300 with a bit offset of
 * (N % 8) * 4. Verified against the vendor pinctrl-mtk-mt6771.h function
 * table: CONN_TOP_CLK/DATA, CONN_BT_CLK/DATA, CONN_WF_HB0..2, CONN_WB_PTA and
 * CONN_HRST_B are all function 1 on those pins.
 */
#define A3_GPIO_MODE_BASE	0x10005000
#define A3_GPIO_MODE_SIZE	0x1000
#define A3_CONN_PIN_FIRST	113
#define A3_CONN_PIN_LAST	121
#define A3_CONN_PIN_MODE	1

static void __iomem *consys_a3_gpio_base;

static VOID consys_set_if_pinmux_direct(MTK_WCN_BOOL enable)
{
	UINT32 pin, reg, bit, val;

	if (!consys_a3_gpio_base) {
		consys_a3_gpio_base = ioremap(A3_GPIO_MODE_BASE, A3_GPIO_MODE_SIZE);
		if (!consys_a3_gpio_base) {
			WMT_PLAT_PR_ERR("A-die pinmux: cannot map GPIO controller\n");
			return;
		}
	}

	for (pin = A3_CONN_PIN_FIRST; pin <= A3_CONN_PIN_LAST; pin++) {
		reg = 0x300 + (pin / 8) * 0x10;
		bit = (pin % 8) * 4;
		val = readl(consys_a3_gpio_base + reg);
		val &= ~(0x7U << bit);
		val |= ((enable ? A3_CONN_PIN_MODE : 0U) & 0x7U) << bit;
		writel(val, consys_a3_gpio_base + reg);
	}
	WMT_PLAT_PR_INFO("A-die pinmux: GPIO%d-%d -> mode %d (direct)\n",
			 A3_CONN_PIN_FIRST, A3_CONN_PIN_LAST,
			 enable ? A3_CONN_PIN_MODE : 0);
}

static VOID consys_set_if_pinmux(MTK_WCN_BOOL enable)
{
	/*
	 * [port 6.18] Stock writes GPIO_MODE 0x100053e0/0x3f0 directly: pins
	 * GPIO113-121 to mode 1 (CONN_*) on, mode 0 off. The DT "on"/"off"
	 * pin states hold the same muxes; the pinctrl driver owns the registers.
	 * [A3] When no pinctrl provider exists the mux is written directly, as
	 * stock does (see consys_set_if_pinmux_direct()).
	 */
	struct pinctrl_state *st = enable ? consys_if_pins_on : consys_if_pins_off;

	if (!consys_if_pinctrl || IS_ERR_OR_NULL(st)) {
		consys_set_if_pinmux_direct(enable);
		return;
	}
	if (pinctrl_select_state(consys_if_pinctrl, st))
		WMT_PLAT_PR_ERR("A-die pinmux %s failed\n", enable ? "on" : "off");
}

/*
 * [A3] TOPRGU software reset, direct form.
 *
 * The board tree this kernel boots with (the vendor blob) keeps the vendor
 * compatible on toprgu@10007000, so no reset provider exists and there is no
 * "resets" property to look up. Stock programmed the register itself, and
 * drivers/watchdog/mtk_wdt.c:150-178 shows the exact sequence: read
 * WDT_SWSYSRST (offset 0x18), set/clear BIT(id), OR in the 0x88000000 key,
 * write back. MT8183_TOPRGU_CONN_MCU_SW_RST is 12.
 */
#define A3_TOPRGU_KEY		0x88000000
#define A3_TOPRGU_CONN_MCU	12


static VOID consys_hw_reset_bit_set_direct(MTK_WCN_BOOL enable)
{
	UINT32 v;

	if (!consys_a3_toprgu) {
		consys_a3_toprgu = ioremap(A3_TOPRGU_BASE, A3_TOPRGU_SIZE);
		if (!consys_a3_toprgu) {
			WMT_PLAT_PR_ERR("CONN MCU reset: cannot map TOPRGU\n");
			return;
		}
	}
	v = readl(consys_a3_toprgu + A3_TOPRGU_SWSYSRST);
	if (enable)
		v |= (1U << A3_TOPRGU_CONN_MCU);
	else
		v &= ~(1U << A3_TOPRGU_CONN_MCU);
	writel(v | A3_TOPRGU_KEY, consys_a3_toprgu + A3_TOPRGU_SWSYSRST);
}

static VOID consys_hw_reset_bit_set(MTK_WCN_BOOL enable)
{
	/*
	 * [port 6.18] TOPRGU 0x10007018 bit 12 with key 0x88 << 24, as stock,
	 * through the mtk_wdt reset controller (same read-modify-write, under
	 * the watchdog driver's lock). [A3] Fall back to the register write when
	 * the board tree has no reset provider.
	 */
	if (!consys_mcu_rst) {
		consys_hw_reset_bit_set_direct(enable);
		return;
	}
	if (enable)
		reset_control_assert(consys_mcu_rst);
	else
		reset_control_deassert(consys_mcu_rst);
}

static VOID consys_hw_spm_clk_gating_enable(VOID)
{
	/*turn on SPM clock gating enable PWRON_CONFG_EN 0x10006000 32'h0b160001 */
}

static VOID consys_conn_pwr_rmw(UINT32 clr, UINT32 set)
{
	UINT32 v = CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET);

	CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET, (v & ~clr) | set);
}

static MTK_WCN_BOOL consys_conn_pwr_sta(VOID)
{
	return (CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_STATUS_OFFSET) & CONSYS_PWR_STA_MASK) &&
	       (CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_STATUS_2ND_OFFSET) & CONSYS_PWR_STA_MASK);
}

/*
 * [port 6.18] stock clk-mt6771-pg.c spm_mtcmos_ctrl_conn(), the code behind
 * stock's clk_prepare_enable(SCP_SYS_CONN); polls bounded. Checked on glass
 * (W1a): chip ID 0x0788 after power-on, registers back to the boot values
 * after power-off.
 */
/*
 * [A3] Vendor code after the AXI bus protect is released:
 *
 *   value = CONSYS_TOP2_PWR_ON_ACK_BIT & READ(spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET);
 *   while (value == 0) value = ...;
 *   value = CONSYS_TOP2_PWR_ON_ACK_S_BIT & READ(spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET);
 *   while (value == 0) value = ...;
 *
 * Both macros are (0x1 << 30) and both reads use the same register, so the vendor
 * polls one bit twice; a single bounded wait covers it. The port dropped this step
 * entirely, which is the last remaining difference in the CONSYS power sequence and a
 * plausible reason BT/STP works while the Wi-Fi side never answers: the TOP2 domain
 * ack is what says the connectivity subsystem has actually come up.
 *
 * Unlike the vendor the wait is bounded and does not fail the power-on: if it never
 * asserts, BT must keep working, so this logs and continues.
 */
/*
 * [A3] The vendor does not time out here at all - it loops on bit 30 of 0x1000632c until it sets:
 *
 *   value = CONSYS_TOP2_PWR_ON_ACK_BIT & CONSYS_REG_READ(spm_base + TOP1_PWR_CTRL_OFFSET);
 *   while (value == 0) value = ...;
 *
 * This port gave it 100 ms and moved on, and the device log shows the timeout firing on every boot
 * while everything downstream of it (the WLAN HIF window at 0x180f0000) reads zero. TOP2 is a second
 * power domain in CONSYS; if it never comes up, the WLAN half of the subsystem stays unclocked, which
 * is exactly what a WCIR of 0.00000000 looks like.
 *
 * 2 s instead of 100 ms, and the last value is logged either way so the wait is measurable.
 */
/*
 * [A3] Stock does not have this wait at all: "top2" does not appear anywhere in the stock
 * wmt_drv.ko string table (0 hits), so the TOP2 power-ack polling belongs to another chip
 * variant and was copied in here from mt6765/mt6761. Keeping it short costs nothing and
 * removes 2 s of noise from every power-on.
 */
#define CONSYS_TOP2_ACK_POLL		10000	/* x 10 us = 100 ms; stock has no such wait */	/* x 10 us = 100 ms */

/*
 * [A3] Partial reset of the CONNSYS MCU: isolation plus reset, no power gating.
 *
 * Delivering the ROM patch makes the MCU jump into the patch, i.e. it restarts, but nothing
 * in our power-on flow restarts it *cleanly* afterwards: the chip stays alive (cpupcr moves)
 * while every WMT command goes unanswered, which is what has been blocking the WLAN probe
 * for several rounds:
 *
 *   [A3] patch done: cpupcr 0x60272b08 -> 0x6037ee5c (MCU executing)
 *   [A3] init_table_3 (WMT reset) got no ack (-1)
 *   set_mcuclk_table_4 fail(-1) ... init_coex fail(-1) -> sw_init fail
 *
 * The reference port measured the fix on the same register this file already drives
 * (SPM 0x1000632c == spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET), and reports the chip answering
 * immediately afterwards ("hwcode 0x00000788 (ret 0)", STP codes 0/0/0/0 - their section
 * 75.1/75.3):
 *
 *   before                       0x0000010d
 *   iso+rst asserted             0x0000010e     (bit1 set, bit0 cleared)
 *   iso released, rst released   0x0000010d
 *
 * Bit 1 is conn_top1_iso_en, bit 0 is conn_ap_sw_rst_b. SRAM_PD, CLK_DIS and PWR_ON/OFF are
 * deliberately left alone so the patch that sits in EMI is not lost.
 */
INT32 consys_hw_spm_partial_reset(VOID)
{
	UINT32 v;
	UINT32 before;

	before = CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET);
	WMT_PLAT_PR_INFO("A3 spm partial: 0x%x before = 0x%08x\n",
			 CONSYS_TOP1_PWR_CTRL_OFFSET, before);

	/* assert isolation and hold the MCU in reset: bit1 = 1, bit0 = 0 */
	CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
			 (before | CONSYS_SPM_PWR_ISO_S_BIT) & ~CONSYS_SPM_PWR_RST_BIT);
	v = CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET);
	WMT_PLAT_PR_INFO("A3 spm partial: iso+rst asserted = 0x%08x\n", v);
	msleep(10);

	/* release both again */
	CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
			 before | CONSYS_SPM_PWR_RST_BIT);
	WMT_PLAT_PR_INFO("A3 spm partial: iso released, rst released = 0x%08x\n",
			 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET));
	msleep(50);

	WMT_PLAT_PR_INFO("A3 spm partial: final = 0x%08x\n",
			 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET));
	return 0;
}
EXPORT_SYMBOL(consys_hw_spm_partial_reset);

static MTK_WCN_BOOL consys_wait_top2_ack(void)
{
	UINT32 v = 0;
	INT32 i;

	for (i = 0; i < CONSYS_TOP2_ACK_POLL; i++) {
		v = CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET);
		if (v & CONSYS_TOP2_PWR_ON_ACK_BIT)
			return MTK_WCN_BOOL_TRUE;
		udelay(10);
	}

	WMT_PLAT_PR_ERR("CONN TOP2 power ack timeout after %d us, TOP1_PWR_CTRL_OFFSET(0x%x)=0x%08x\n",
			CONSYS_TOP2_ACK_POLL * 10, CONSYS_TOP1_PWR_CTRL_OFFSET, v);
	return MTK_WCN_BOOL_FALSE;
}

static INT32 consys_hw_power_ctrl(MTK_WCN_BOOL enable)
{
	INT32 i;

	if (enable) {
		consys_conn_pwr_rmw(0, CONSYS_SPM_PWR_ON_BIT);
		consys_conn_pwr_rmw(0, CONSYS_SPM_PWR_ON_S_BIT);
		for (i = 0; i < CONSYS_MTCMOS_POLL && !consys_conn_pwr_sta(); i++)
			udelay(10);
		if (i == CONSYS_MTCMOS_POLL) {
			WMT_PLAT_PR_ERR("CONN power ack timeout\n");
			return -1;
		}
		consys_conn_pwr_rmw(CONSYS_CLK_CTRL_BIT, 0);
		consys_conn_pwr_rmw(CONSYS_SPM_PWR_ISO_S_BIT, 0);
		consys_conn_pwr_rmw(0, CONSYS_SPM_PWR_RST_BIT);
		writel(CONSYS_PROT_MASK, consys_infra_prot + CONSYS_INFRA_PROT_CLR);

		if (consys_wait_top2_ack())
			WMT_PLAT_PR_INFO("CONN TOP2 power ack ok, TOP1_PWR_CTRL_OFFSET=0x%08x\n",
					 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET));
	} else {
		writel(CONSYS_PROT_MASK, consys_infra_prot + CONSYS_INFRA_PROT_SET);
		for (i = 0; i < CONSYS_MTCMOS_POLL; i++) {
			if ((readl(consys_infra_prot + CONSYS_INFRA_PROT_STA1) & CONSYS_PROT_MASK) ==
			    CONSYS_PROT_MASK)
				break;
			udelay(10);
		}
		if (i == CONSYS_MTCMOS_POLL) {
			/* cutting power with the bus unprotected can hang it */
			WMT_PLAT_PR_ERR("CONN bus protect ack timeout, CONN stays on\n");
			return -1;
		}
		consys_conn_pwr_rmw(0, CONSYS_SPM_PWR_ISO_S_BIT);
		consys_conn_pwr_rmw(0, CONSYS_CLK_CTRL_BIT);
		consys_conn_pwr_rmw(CONSYS_SPM_PWR_RST_BIT, 0);
		consys_conn_pwr_rmw(CONSYS_SPM_PWR_ON_BIT, 0);
		consys_conn_pwr_rmw(CONSYS_SPM_PWR_ON_S_BIT, 0);
		for (i = 0; i < CONSYS_MTCMOS_POLL; i++) {
			if (!(CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_STATUS_OFFSET) &
			      CONSYS_PWR_STA_MASK) &&
			    !(CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_STATUS_2ND_OFFSET) &
			      CONSYS_PWR_STA_MASK))
				break;
			udelay(10);
		}
		if (i == CONSYS_MTCMOS_POLL) {
			WMT_PLAT_PR_ERR("CONN power-off status timeout\n");
			return -1;
		}
	}
	return 0;
}

static INT32 consys_ahb_clock_ctrl(MTK_WCN_BOOL enable)
{
	return 0;
}

static INT32 polling_consys_chipid(VOID)
{
	UINT32 retry = 10;
	UINT32 consysHwChipId = 0;

	/*12.poll CONNSYS CHIP ID until chipid is returned  0x18070008 */
	while (retry-- > 0) {
		consysHwChipId = CONSYS_REG_READ(conn_reg.mcu_base + CONSYS_CHIP_ID_OFFSET);
		if (consysHwChipId == 0x0788) {
			WMT_PLAT_PR_INFO("retry(%d)consys chipId(0x%08x)\n", retry, consysHwChipId);
			break;
		}
		msleep(20);
	}

	if ((retry == 0) || (consysHwChipId == 0)) {
		WMT_PLAT_PR_ERR("Maybe has a consys power on issue,(0x%08x)\n", consysHwChipId);
		WMT_PLAT_PR_INFO("reg dump:CONSYS_CPU_SW_RST_REG(0x%x)\n",
				CONSYS_REG_READ(conn_reg.ap_rgu_base + CONSYS_CPU_SW_RST_OFFSET));
		WMT_PLAT_PR_INFO("reg dump:CONSYS_PWR_CONN_ACK_REG(0x%x)\n",
				CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_CONN_ACK_OFFSET));
		WMT_PLAT_PR_INFO("reg dump:CONSYS_PWR_CONN_ACK_S_REG(0x%x)\n",
				CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_CONN_ACK_S_OFFSET));
		WMT_PLAT_PR_INFO("reg dump:CONSYS_TOP1_PWR_CTRL_REG(0x%x)\n",
				CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET));
	}

	return 0;
}

static VOID update_consys_rom_desel(VOID)
{
	CONSYS_REG_WRITE(conn_reg.mcu_base + CONSYS_ROM_DESEL_OFFSET, CONSYS_ROM_DESEL_MASK);
	WMT_PLAT_PR_INFO("Update consys rom desel value(0x%x)\n",
			CONSYS_REG_READ(conn_reg.mcu_base + CONSYS_ROM_DESEL_OFFSET));
}

static VOID consys_hang_debug_info(VOID)
{
	SIZE_T addr_1;
	SIZE_T addr_2;
	SIZE_T addr_3;

	UINT32 rv1, wv1[2], rv2[2], rv3, wv3 = 0;
	UINT32 i = 0;

	addr_1 = conn_reg.mcu_base + CONSYS_HANG_DBG_OFFSET_1;
	addr_2 = conn_reg.mcu_base + CONSYS_HANG_DBG_OFFSET_2;
	addr_3 = conn_reg.mcu_base + CONSYS_HANG_DBG_OFFSET_3;
	rv1 = CONSYS_REG_READ(addr_1);
	rv3 = CONSYS_REG_READ(addr_3);
	WMT_PLAT_PR_INFO("addr1:%zx:0x%x/addr2:%zx/addr3:%zx:0x%x\n",
			   addr_1, rv1, addr_2, addr_3, rv3);

	wv1[0] = (rv1 & 0xFF0000FF) | (0x0201 << 8);
	CONSYS_REG_WRITE(addr_1, wv1[0]);
	rv2[0] = CONSYS_REG_READ(addr_2);

	wv1[1] = (rv1 & 0xFF0000FF) | (0x0403 << 8);
	CONSYS_REG_WRITE(addr_1, wv1[1]);
	rv2[1] = CONSYS_REG_READ(addr_2);
	WMT_PLAT_PR_INFO("0x%x->addr1, addr2:0x%x/0x%x->addr1, addr2:0x%x\n",
			   wv1[0], rv2[0], wv1[1], rv2[1]);

	for (i = 0; i < 9; i++) {
		wv3 = (rv3 & 0xFFFFFF0F) | (i << 4);
		CONSYS_REG_WRITE(addr_3, wv3);

		wv1[0] = (rv1 & 0xFF0000FF) | (0x5251 << 8);
		CONSYS_REG_WRITE(addr_1, wv1[0]);
		rv2[0] = CONSYS_REG_READ(addr_2);

		wv1[1] = (rv1 & 0xFF0000FF) | (0x5453 << 8);
		CONSYS_REG_WRITE(addr_1, wv1[1]);
		rv2[1] = CONSYS_REG_READ(addr_2);
		WMT_PLAT_PR_INFO("0x%x->addr3,0x%x->addr1,addr2:0x%x/0x%x->addr1,addr2:0x%x\n",
				   wv3, wv1[0], rv2[0], wv1[1], rv2[1]);
	}

	WMT_PLAT_PR_INFO("apb0_dbg_prob\n");
	for (i = 0; i < 10; i++) {
		wv3 = (rv3 & 0xFFFF0FFF) | (i << 12);
		CONSYS_REG_WRITE(addr_3, wv3);

		wv1[0] = (rv1 & 0xFF0000FF) | (0x5655 << 8);
		CONSYS_REG_WRITE(addr_1, wv1[0]);
		rv2[0] = CONSYS_REG_READ(addr_2);

		wv1[1] = (rv1 & 0xFF0000FF) | (0x5857 << 8);
		CONSYS_REG_WRITE(addr_1, wv1[1]);
		rv2[1] = CONSYS_REG_READ(addr_2);
		WMT_PLAT_PR_INFO("0x%x->addr3,0x%x->addr1,addr2:0x%x/0x%x->addr1,addr2:0x%x\n",
				   wv3, wv1[0], rv2[0], wv1[1], rv2[1]);
	}

	WMT_PLAT_PR_INFO("apb1_dbg_prob\n");
	for (i = 0; i < 10; i++) {
		wv3 = (rv3 & 0xFF0FFFFF) | (i << 20);
		CONSYS_REG_WRITE(addr_3, wv3);

		wv1[0] = (rv1 & 0xFF0000FF) | (0x5A59 << 8);
		CONSYS_REG_WRITE(addr_1, wv1[0]);
		rv2[0] = CONSYS_REG_READ(addr_2);

		wv1[1] = (rv1 & 0xFF0000FF) | (0x5C5B << 8);
		CONSYS_REG_WRITE(addr_1, wv1[1]);
		rv2[1] = CONSYS_REG_READ(addr_2);
		WMT_PLAT_PR_INFO("0x%x->addr3,0x%x->addr1,addr2:0x%x/0x%x->addr1,addr2:0x%x\n",
				   wv3, wv1[0], rv2[0], wv1[1], rv2[1]);
	}
}

static VOID consys_acr_reg_setting(VOID)
{
	/*
	 * if bypass at-speed MBIST (default is at-speed) 0x18070140[1:0] 2'b11
	 */
	CONSYS_REG_WRITE(conn_reg.mcu_base + CONSYS_MCU_CFG_ACR_OFFSET,
			CONSYS_REG_READ(conn_reg.mcu_base + CONSYS_MCU_CFG_ACR_OFFSET) |
			CONSYS_MCU_CFG_ACR_MBIST_BIT);
}

static VOID consys_afe_reg_setting(VOID)
{
#if CONSYS_AFE_REG_SETTING
	UINT8 i = 0;
	UINT8 *consys_afe_reg_base = NULL;

	/*15.default no need,update ANA_WBG(AFE) CR if needed, CONSYS_AFE_REG */
	consys_afe_reg_base = ioremap_nocache(CONSYS_AFE_REG_BASE, 0x100);
	if (consys_afe_reg_base) {
		CONSYS_REG_WRITE(consys_afe_reg_base + CONSYS_AFE_RG_WBG_PLL_03_OFFSET,
				CONSYS_AFE_RG_WBG_PLL_03_VALUE);
		CONSYS_REG_WRITE(consys_afe_reg_base + CONSYS_AFE_RG_WBG_GPS_02_OFFSET,
				CONSYS_AFE_RG_WBG_GPS_02_VALUE);

		WMT_PLAT_PR_DBG("Dump AFE register\n");
		for (i = 0; i < 64; i++) {
			WMT_PLAT_PR_DBG("reg:0x%08x|val:0x%08x\n",
					CONSYS_AFE_REG_BASE + 4*i,
					CONSYS_REG_READ(consys_afe_reg_base + 4*i));
		}
		iounmap(consys_afe_reg_base);
	} else
		WMT_PLAT_PR_ERR("AFE base(0x%x) ioremap fail!\n", CONSYS_AFE_REG_BASE);
#endif
}

static INT32 consys_hw_vcn18_ctrl(MTK_WCN_BOOL enable)
{
#if CONSYS_PMIC_CTRL_ENABLE
	if (enable) {
		/*need PMIC driver provide new API protocol */
		/*1.AP power on VCN_1V8 LDO (with PMIC_WRAP API) VCN_1V8  */
		/* [port 6.18] VCN18_OP_EN (0x1c5a) already 0x1: no raw PMIC write */

		if (reg_VCN18) {
			regulator_set_voltage(reg_VCN18, 1800000, 1800000);
			if (regulator_enable(reg_VCN18))
				WMT_PLAT_PR_ERR("enable VCN18 fail\n");
			else
				WMT_PLAT_PR_DBG("enable VCN18 ok\n");
		}

		/* [port 6.18] VCN33_OP_EN (0x1d1e) already 0x1: no raw PMIC write */

		if (reg_VCN33_BT) {
			regulator_set_voltage(reg_VCN33_BT, 3500000, 3500000);
			if (regulator_enable(reg_VCN33_BT))
				WMT_PLAT_PR_ERR("WMT do BT PMIC on fail!\n");
		}

	} else {
		if (reg_VCN33_BT)
			regulator_disable(reg_VCN33_BT);

		/*AP power off MT6351L VCN_1V8 LDO */
		if (reg_VCN18) {
			if (regulator_disable(reg_VCN18))
				WMT_PLAT_PR_ERR("disable VCN_1V8 fail!\n");
			else
				WMT_PLAT_PR_DBG("disable VCN_1V8 ok\n");
		}
	}
#endif
	return 0;
}

static VOID consys_vcn28_hw_mode_ctrl(UINT32 enable)
{
	/*
	 * [port 6.18] Stock sets VCN28 HW0 op mode (PMIC 0x1d8a bit 1 = 1,
	 * 0x1d90 bit 1 = 0): VCN28 also follows SRCLKEN0, which only matters
	 * once the SW enable is off in sleep. Not written (no raw PMIC writes
	 * outside the regulator driver); VCN28 stays on by its SW enable.
	 */
}

static INT32 consys_hw_vcn28_ctrl(UINT32 enable)
{
#if CONSYS_PMIC_CTRL_ENABLE
	if (enable) {
		/*in co-clock mode,need to turn on vcn28 when fm on */
		if (reg_VCN28) {
			regulator_set_voltage(reg_VCN28, 2800000, 2800000);
			if (regulator_enable(reg_VCN28))
				WMT_PLAT_PR_ERR("WMT do VCN28 PMIC on fail!\n");
		}
		WMT_PLAT_PR_INFO("turn on vcn28 for fm/gps usage in co-clock mode, enabled=%d\n",
				 reg_VCN28 ? regulator_is_enabled(reg_VCN28) : -1);
		/* the efuse rail is the last one enabled before RF calibration runs */
		a3_vcn33_dump("vcn28 on");
	} else {
		/*in co-clock mode,need to turn off vcn28 when fm off */
		if (reg_VCN28)
			regulator_disable(reg_VCN28);
		WMT_PLAT_PR_INFO("turn off vcn28 for fm/gps usage in co-clock mode\n");
		a3_vcn33_dump("vcn28 off");
	}
#endif
	return 0;
}

static INT32 consys_hw_bt_vcn33_ctrl(UINT32 enable)
{
#if CONSYS_PMIC_CTRL_ENABLE
	/*
	 * [A3] Same story as consys_hw_wifi_vcn33_ctrl: the stock body needs APIs that
	 * mainline does not have, so the port disabled it and the function became a
	 * no-op. BT PALDO is this rail, and RF calibration powers BT PALDO first.
	 */
	if (enable) {
		a3_vcn33_hw_mode(MTK_WCN_BOOL_TRUE);
		a3_vcn33_dump("bt on");
		if (reg_VCN33_BT) {
			regulator_set_voltage(reg_VCN33_BT, 3300000, 3300000);
			if (regulator_enable(reg_VCN33_BT))
				WMT_PLAT_PR_ERR("WMT do BT PMIC on fail!\n");
			else
				WMT_PLAT_PR_INFO("WMT do BT PMIC on, vcn33 enabled=%d\n",
						 regulator_is_enabled(reg_VCN33_BT));
		} else {
		a3_vcn33_hw_mode(MTK_WCN_BOOL_FALSE);
		a3_vcn33_dump("bt off");
			WMT_PLAT_PR_ERR("WMT do BT PMIC on: no vcn33 regulator\n");
		}
	} else {
		if (reg_VCN33_BT)
			regulator_disable(reg_VCN33_BT);
		WMT_PLAT_PR_INFO("WMT do BT PMIC off\n");
	}
#endif
	return 0;
}

static INT32 consys_hw_wifi_vcn33_ctrl(UINT32 enable)
{
#if CONSYS_PMIC_CTRL_ENABLE
	/*
	 * [A3] The stock body is compiled out on mainline - it needs hwPowerOn() and
	 * KERNEL_pmic_set_register_value(), which do not exist here - and that left the
	 * whole function empty. BT PALDO and WiFi PALDO both resolve to the VCN33 rail
	 * (mtk_wcn_consys_hw_wifi_paldo_ctrl -> consys_ic_hw_wifi_vcn33_ctrl), so while
	 * this was empty nothing powered the efuse for RF calibration:
	 *
	 *   sw_init: BT_PALDO on, WIFI_PALDO on, "start RF calibration data" ...
	 *   -> expected 6 bytes, got 0
	 *
	 * mt6358-regulator exposes ldo-vcn33-wifi and keeps the BT/WIFI enable bits in
	 * sync, and consys_pmic_get_from_dts() already resolved it as reg_VCN33_BT
	 * through the vcn33-supply property. Drive that; the regulator core refcounts
	 * the shared rail, so BT and WiFi can both enable and disable it.
	 */
	if (enable) {
		a3_vcn33_hw_mode(MTK_WCN_BOOL_TRUE);
		a3_vcn33_dump("wifi on");
		a3_vcn33_wifi_probe();
		if (reg_VCN33_BT) {
			regulator_set_voltage(reg_VCN33_BT, 3300000, 3300000);
			if (regulator_enable(reg_VCN33_BT))
				WMT_PLAT_PR_ERR("WMT do WIFI PMIC on fail!\n");
			else
				WMT_PLAT_PR_INFO("WMT do WIFI PMIC on, vcn33 enabled=%d\n",
						 regulator_is_enabled(reg_VCN33_BT));
		} else {
		a3_vcn33_hw_mode(MTK_WCN_BOOL_FALSE);
		a3_vcn33_dump("wifi off");
			WMT_PLAT_PR_ERR("WMT do WIFI PMIC on: no vcn33 regulator\n");
		}
	} else {
		if (reg_VCN33_BT)
			regulator_disable(reg_VCN33_BT);
		WMT_PLAT_PR_INFO("WMT do WIFI PMIC off\n");
	}
#endif
	return 0;
}

static INT32 consys_emi_mpu_set_region_protection(VOID)
{
#ifdef CONFIG_MTK_EMI
	struct emi_region_info_t region_info;

	/*set MPU for EMI share Memory */
	WMT_PLAT_PR_INFO("setting MPU for EMI share memory\n");

	region_info.start = gConEmiPhyBase + SZ_1M / 2 - SZ_64K;
	region_info.end = gConEmiPhyBase + gConEmiSize - 1;
	region_info.region = 26;
	SET_ACCESS_PERMISSION(region_info.apc, LOCK,
			FORBIDDEN, FORBIDDEN, FORBIDDEN, FORBIDDEN, FORBIDDEN, FORBIDDEN, FORBIDDEN,
			FORBIDDEN, FORBIDDEN, FORBIDDEN, FORBIDDEN, FORBIDDEN, FORBIDDEN,
			NO_PROTECTION, FORBIDDEN, NO_PROTECTION);
	emi_mpu_set_protection(&region_info);
#endif
	return 0;
}

static UINT32 consys_emi_set_remapping_reg(VOID)
{
	UINT32 addrPhy = 0;

	/*consys to ap emi remapping register:10000380, cal remapping address */
	addrPhy = (gConEmiPhyBase >> 21) & 0x1FFF;

	/*enable consys to ap emi remapping bit13 */
	addrPhy = addrPhy | 0x2000;

	CONSYS_REG_WRITE(conn_reg.topckgen_base + CONSYS_EMI_MAPPING_OFFSET,
			CONSYS_REG_READ(conn_reg.topckgen_base + CONSYS_EMI_MAPPING_OFFSET) | addrPhy);

	WMT_PLAT_PR_INFO("CONSYS_EMI_MAPPING dump in restore cb(0x%08x)\n",
			CONSYS_REG_READ(conn_reg.topckgen_base + CONSYS_EMI_MAPPING_OFFSET));

	return 0;
}

static INT32 bt_wifi_share_v33_spin_lock_init(VOID)
{
#if CONSYS_BT_WIFI_SHARE_V33
	gBtWifiV33.counter = 0;
	spin_lock_init(&gBtWifiV33.lock);
#endif
	return 0;
}

static INT32 consys_read_irq_info_from_dts(struct platform_device *pdev, PINT32 irq_num, PUINT32 irq_flag)
{
	struct device_node *node;
	UINT32 irq_info[3] = { 0, 0, 0 };

	INT32 iret = -1;

	node = pdev->dev.of_node;
	if (node) {
		*irq_num = irq_of_parse_and_map(node, 0);
		/* get the interrupt line behaviour */
		if (of_property_read_u32_array(node, "interrupts", irq_info, ARRAY_SIZE(irq_info))) {
			WMT_PLAT_PR_ERR("get irq flags from DTS fail!!\n");
			return iret;
		}
		*irq_flag = irq_info[2];
		WMT_PLAT_PR_INFO("get irq id(%d) and irq trigger flag(%d) from DT\n", *irq_num,
				   *irq_flag);
	} else {
		WMT_PLAT_PR_ERR("[%s] can't find CONSYS compatible node\n", __func__);
		return iret;
	}

	return 0;
}

static INT32 consys_read_reg_from_dts(struct platform_device *pdev)
{
	struct device_node *node = pdev->dev.of_node;
	struct device_node *mem_np;
	struct reserved_mem *rmem;

	if (!node) {
		WMT_PLAT_PR_ERR("[%s] can't find CONSYS compatible node\n", __func__);
		return -1;
	}

	/* registers base address, stock order (vendor mt6771.dts consys node) */
	conn_reg.mcu_base = (SIZE_T) of_iomap(node, 0);
	conn_reg.ap_rgu_base = (SIZE_T) of_iomap(node, 1);
	conn_reg.topckgen_base = (SIZE_T) of_iomap(node, 2);
	conn_reg.spm_base = (SIZE_T) of_iomap(node, 3);
	consys_infra_prot = (void __iomem *)conn_reg.topckgen_base;
	if (!conn_reg.mcu_base || !conn_reg.ap_rgu_base || !conn_reg.topckgen_base ||
	    !conn_reg.spm_base) {
		WMT_PLAT_PR_ERR("CONSYS register map failed\n");
		return -1;
	}

	/*
	 * [port 6.18] stock sets gConEmiPhyBase/Size from a built-in
	 * RESERVEDMEM_OF_DECLARE hook (connectivity_build_in_adapter.c); a
	 * module looks the region up through memory-region instead.
	 */
	mem_np = of_parse_phandle(node, "memory-region", 0);
	rmem = mem_np ? of_reserved_mem_lookup(mem_np) : NULL;
	of_node_put(mem_np);
	if (!rmem) {
		WMT_PLAT_PR_ERR("CONSYS reserved memory not found\n");
		return -1;
	}
	gConEmiPhyBase = rmem->base;
	gConEmiSize = rmem->size;
	WMT_PLAT_PR_INFO("CONSYS EMI %pa size 0x%llx\n", &gConEmiPhyBase,
			 (unsigned long long)gConEmiSize);

	consys_mcu_rst = devm_reset_control_get_exclusive(&pdev->dev, "mcu");
	if (IS_ERR(consys_mcu_rst)) {
		/*
		 * [A3] Not fatal: the board tree keeps the vendor compatible on
		 * toprgu, so there is no reset provider. consys_hw_reset_bit_set()
		 * then writes TOPRGU itself, exactly like stock did.
		 */
		WMT_PLAT_PR_WARN("CONN MCU reset line missing, using direct TOPRGU writes\n");
		consys_mcu_rst = NULL;
	}

	consys_if_pinctrl = devm_pinctrl_get(&pdev->dev);
	if (IS_ERR(consys_if_pinctrl)) {
		consys_if_pinctrl = NULL;
	} else {
		consys_if_pins_on = pinctrl_lookup_state(consys_if_pinctrl, "on");
		consys_if_pins_off = pinctrl_lookup_state(consys_if_pinctrl, "off");
	}
	if (!consys_if_pinctrl || IS_ERR(consys_if_pins_on) || IS_ERR(consys_if_pins_off)) {
		/*
		 * [A3] Not fatal any more. The OPPO A3 board port has no pinctrl
		 * provider for the MT6771 pin controller (drivers/pinctrl/
		 * mediatek/pinctrl-a3.c only registers a gpio_chip), so the DT
		 * "on"/"off" states cannot be resolved. Stock did not use DT
		 * states either: consys_set_if_pinmux() below programs the
		 * GPIO_MODE registers itself, exactly like the vendor
		 * mt_set_gpio_mode() calls.
		 */
		WMT_PLAT_PR_WARN("A-die pinmux states on/off missing, using direct GPIO_MODE writes\n");
		consys_if_pinctrl = NULL;
		consys_if_pins_on = NULL;
		consys_if_pins_off = NULL;
	}

	return 0;
}

static VOID force_trigger_assert_debug_pin(VOID)
{
	CONSYS_REG_WRITE(conn_reg.topckgen_base + CONSYS_AP2CONN_OSC_EN_OFFSET,
			CONSYS_REG_READ(conn_reg.topckgen_base +
				CONSYS_AP2CONN_OSC_EN_OFFSET) & ~CONSYS_AP2CONN_WAKEUP_BIT);
	WMT_PLAT_PR_INFO("enable:dump CONSYS_AP2CONN_OSC_EN_REG(0x%x)\n",
			CONSYS_REG_READ(conn_reg.topckgen_base + CONSYS_AP2CONN_OSC_EN_OFFSET));
	usleep_range(64, 96);
	CONSYS_REG_WRITE(conn_reg.topckgen_base + CONSYS_AP2CONN_OSC_EN_OFFSET,
			CONSYS_REG_READ(conn_reg.topckgen_base +
				CONSYS_AP2CONN_OSC_EN_OFFSET) | CONSYS_AP2CONN_WAKEUP_BIT);
	WMT_PLAT_PR_INFO("disable:dump CONSYS_AP2CONN_OSC_EN_REG(0x%x)\n",
			CONSYS_REG_READ(conn_reg.topckgen_base + CONSYS_AP2CONN_OSC_EN_OFFSET));
}

static UINT32 consys_read_cpupcr(VOID)
{
	return CONSYS_REG_READ(conn_reg.mcu_base + CONSYS_CPUPCR_OFFSET);
}

static UINT32 consys_soc_chipid_get(VOID)
{
	return PLATFORM_SOC_CHIP;
}

static P_CONSYS_EMI_ADDR_INFO consys_soc_get_emi_phy_add(VOID)
{
	return &mtk_wcn_emi_addr_info;
}

P_WMT_CONSYS_IC_OPS mtk_wcn_get_consys_ic_ops(VOID)
{
	return &consys_ic_ops;
}

static INT32 consys_emi_coredump_remapping(UINT8 __iomem **addr, UINT32 enable)
{
	if (enable) {
		*addr = ioremap_nocache(gConEmiPhyBase + CONSYS_EMI_COREDUMP_OFFSET, CONSYS_EMI_MEM_SIZE);
		if (*addr) {
			WMT_PLAT_PR_INFO("COREDUMP EMI mapping OK virtual(0x%p) physical(0x%x)\n",
					   *addr, (UINT32) gConEmiPhyBase + CONSYS_EMI_COREDUMP_OFFSET);
			memset_io(*addr, 0, CONSYS_EMI_MEM_SIZE);
		} else {
			WMT_PLAT_PR_ERR("EMI mapping fail\n");
			return -1;
		}
	} else {
		if (*addr) {
			iounmap(*addr);
			*addr = NULL;
		}
	}
	return 0;
}

static INT32 consys_reset_emi_coredump(UINT8 __iomem *addr)
{
	if (!addr) {
		WMT_PLAT_PR_ERR("get virtual address fail\n");
		return -1;
	}
	WMT_PLAT_PR_INFO("Reset EMI(0xF0080000 ~ 0xF0080400) and (0xF0088400 ~ 0xF0090400)\n");
	/* reset 0xF0080000 ~ 0xF0080400 (1K) */
	memset_io(addr, 0, 0x400);
	/* reset 0xF0088400 ~ 0xF0090400 (32K)  */
	memset_io(addr + CONSYS_EMI_PAGED_DUMP_OFFSET, 0, 0x8000);
	return 0;
}
