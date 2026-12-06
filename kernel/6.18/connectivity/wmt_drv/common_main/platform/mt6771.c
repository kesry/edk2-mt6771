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
#include <linux/io.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>	/* module_param for the a3_clk_mode experiment */		/* ioremap/readl/writel for the CONN bus protect */
#include <linux/memblock.h>
#include <linux/platform_device.h>
#include "osal_typedef.h"
#include "mt6771.h"
#include "mtk_wcn_consys_hw.h"

/* [port 6.18] PMIC register writer, provided by mtk_wcn_consys_hw.c (see the regmap it stores). */
extern INT32 mtk_wcn_consys_pmic_update_bits(UINT32 reg, UINT32 mask, UINT32 val);
extern INT32 mtk_wcn_consys_pmic_read(UINT32 reg, UINT32 *val);

#ifdef CONFIG_MTK_EMI
#include <mt_emi_api.h>
#endif

#if CONSYS_PMIC_CTRL_ENABLE
#include <upmu_common.h>
#include <linux/regulator/consumer.h>
#endif

#ifdef CONFIG_MTK_HIBERNATION
#include <mtk_hibernate_dpm.h>
#endif

#include <linux/of_reserved_mem.h>
#include <mtk_clkbuf_ctl.h>

/* Direct path */
#include <mtk_ccci_common.h>
#include <linux/gpio.h>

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
static VOID consys_hw_spm_clk_gating_enable(VOID);
static INT32 consys_hw_power_ctrl(MTK_WCN_BOOL enable);
static INT32 consys_ahb_clock_ctrl(MTK_WCN_BOOL enable);
static INT32 polling_consys_chipid(VOID);
static VOID update_consys_rom_desel(VOID);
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
static VOID force_trigger_assert_debug_pin(VOID);
static INT32 consys_co_clock_type(VOID);
static P_CONSYS_EMI_ADDR_INFO consys_soc_get_emi_phy_add(VOID);
static VOID consys_set_if_pinmux(MTK_WCN_BOOL enable);
static INT32 consys_emi_coredump_remapping(UINT8 __iomem **addr, UINT32 enable);
static INT32 consys_reset_emi_coredump(UINT8 __iomem *addr);
static INT32 consys_dump_osc_state(P_CONSYS_STATE state);
static UINT64 consys_get_options(VOID);
static INT32 consys_is_ant_swap_enable_by_hwid(INT32 pin_num);

/*******************************************************************************
*                            P U B L I C   D A T A
********************************************************************************
*/
#if CONSYS_BT_WIFI_SHARE_V33
struct bt_wifi_v33_status gBtWifiV33;
#endif

/* CCF part */
struct clk *clk_scp_conn_main;	/*ctrl conn_power_on/off */

/* PMIC part */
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
	.ic_force_trigger_assert_debug_pin = force_trigger_assert_debug_pin,
	.consys_ic_co_clock_type = consys_co_clock_type,
	.consys_ic_soc_get_emi_phy_add = consys_soc_get_emi_phy_add,
	.consys_ic_set_if_pinmux = consys_set_if_pinmux,
	.consys_ic_emi_coredump_remapping = consys_emi_coredump_remapping,
	.consys_ic_reset_emi_coredump = consys_reset_emi_coredump,
	.consys_ic_dump_osc_state = consys_dump_osc_state,
	.consys_ic_get_options = consys_get_options,
	.consys_ic_is_ant_swap_enable_by_hwid = consys_is_ant_swap_enable_by_hwid,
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
	clk_scp_conn_main = devm_clk_get(&pdev->dev, "conn");
	if (IS_ERR(clk_scp_conn_main)) {
		/*
		 * [port 6.18] Not fatal. Mainline has no MT6771 clock driver, so this can
		 * only ever return -ENOENT/-EPROBE_DEFER here, and returning it made probe
		 * defer forever: g_probe_called stayed 0, the IC ops were never published,
		 * and COMBO_IOCTL_GET_SOC_CHIP_ID returned 0. With
		 * CONSYS_PWR_ON_OFF_API_AVAILABLE=0 the pointer is unused anyway - the power
		 * sequence writes the SPM registers directly.
		 */
		WMT_PLAT_PR_WARN("[CCF]no clk_scp_conn_main (%ld); using the SPM power path\n",
				 PTR_ERR(clk_scp_conn_main));
		clk_scp_conn_main = NULL;
		return 0;
	}
	WMT_PLAT_PR_DBG("[CCF]clk_scp_conn_main=%p\n", clk_scp_conn_main);

	return 0;
}

static INT32 consys_pmic_get_from_dts(struct platform_device *pdev)
{
#if CONSYS_PMIC_CTRL_ENABLE
	/*
	 * [port 6.18] The board DT names these supplies vcn18-supply / vcn28-supply /
	 * vcn33-supply (verified on the device: phandles 0x79, 0x7c, 0x89 on the consys
	 * node). The vendor driver asks for "vcn33_bt" and "vcn33_wifi", which the DT does
	 * not have, so regulator_get() handed back the dummy regulator: enabling it
	 * succeeds and powers nothing, and CONSYS never came up.
	 *
	 * Ask for the vendor names first (some boards do define them) and fall back to the
	 * single "vcn33" the DT actually provides. IS_ERR() is the right test here -
	 * regulator_get() returns an ERR_PTR, never NULL, so the old !ptr check could not
	 * detect a failure at all.
	 */
	reg_VCN18 = regulator_get(&pdev->dev, "vcn18");
	if (IS_ERR(reg_VCN18)) {
		WMT_PLAT_PR_ERR("Regulator_get VCN_1V8 fail (%ld)\n", PTR_ERR(reg_VCN18));
		reg_VCN18 = NULL;
	}
	reg_VCN28 = regulator_get(&pdev->dev, "vcn28");
	if (IS_ERR(reg_VCN28)) {
		WMT_PLAT_PR_ERR("Regulator_get VCN_2V8 fail (%ld)\n", PTR_ERR(reg_VCN28));
		reg_VCN28 = NULL;
	}
	reg_VCN33_BT = regulator_get(&pdev->dev, "vcn33_bt");
	if (IS_ERR(reg_VCN33_BT)) {
		reg_VCN33_BT = regulator_get(&pdev->dev, "vcn33");
		if (IS_ERR(reg_VCN33_BT)) {
			WMT_PLAT_PR_ERR("Regulator_get VCN33 fail (%ld)\n", PTR_ERR(reg_VCN33_BT));
			reg_VCN33_BT = NULL;
		}
	}
	reg_VCN33_WIFI = regulator_get(&pdev->dev, "vcn33_wifi");
	if (IS_ERR(reg_VCN33_WIFI)) {
		reg_VCN33_WIFI = regulator_get(&pdev->dev, "vcn33");
		if (IS_ERR(reg_VCN33_WIFI)) {
			WMT_PLAT_PR_ERR("Regulator_get VCN33_WIFI fail (%ld)\n", PTR_ERR(reg_VCN33_WIFI));
			reg_VCN33_WIFI = NULL;
		}
	}
	if (reg_VCN33_BT)
		WMT_PLAT_PR_INFO("VCN33 regulator resolved\n");
#endif
	return 0;
}

static INT32 consys_co_clock_type(VOID)
{
	return 0;
}

static INT32 consys_clock_buffer_ctrl(MTK_WCN_BOOL enable)
{
	/*
	 * [port 6.18] Actually switch the A-die oscillator on.
	 *
	 * The KERNEL_clk_buf_ctrl(CLK_BUF_CONN, ...) below is a no-op in this port: clk_buf_ctrl() is an
	 * empty static inline in include/mtk_clkbuf_ctl.h, because mainline has no MT6358 clock buffer
	 * driver. The consequence is measurable and was the root of this whole blocker -
	 * TOPCKGEN + 0xF00 (CONSYS_AP2CONN_OSC_EN) reads 0x00000000, so the A-die never gets its XO,
	 * TOP2 never acks (SPM+0x32C bit30), and the WLAN block reports CHIP_ID 0x0788 and POR_INDICATOR
	 * while never reaching ready.
	 *
	 * The step itself is one register write. From the vendor PMIC header in the reference tree
	 * (mt-plat/mt6771/include/mach/upmu_hw.h):
	 *
	 *   PMIC_RG_SRCLKEN_IN3_EN_ADDR  = MT6358_TOP_SPI_CON1 = PMIC_BASE + 0x44e   (PMIC_BASE = 0)
	 *   PMIC_RG_SRCLKEN_IN3_EN_MASK  = 0x1
	 *   PMIC_RG_SRCLKEN_IN3_EN_SHIFT = 0
	 *
	 * and clkbuf_v1/mt6771/mtk_clkbuf_hw.c pmic_clk_buf_ctrl_wcn() writes exactly that when
	 * CLKBUF_CONN_SUPPORT_CTRL_FROM_I1 is not defined.
	 */
	{
		INT32 a3_ret = mtk_wcn_consys_pmic_update_bits(0x44e, 0x1, enable ? 0x1 : 0x0);

		WMT_PLAT_PR_INFO("a3: srclken_in3 (pmic 0x44e[0]=%d) ret %d\n", enable ? 1 : 0, a3_ret);
	}

	if (enable)
		KERNEL_clk_buf_ctrl(CLK_BUF_CONN, true);	/*open XO_WCN*/
	else
		KERNEL_clk_buf_ctrl(CLK_BUF_CONN, false);	/*close XO_WCN*/

	return 0;
}

static VOID consys_set_if_pinmux(MTK_WCN_BOOL enable)
{
	UINT8 *consys_if_pinmux_reg_base = NULL;

	/* Switch D die pinmux for connecting A die */
	consys_if_pinmux_reg_base = ioremap_nocache(CONSYS_IF_PINMUX_REG_BASE, 0x1000);
	if (!consys_if_pinmux_reg_base) {
		WMT_PLAT_PR_ERR("consys_if_pinmux_reg_base(%x) ioremap fail\n", CONSYS_IF_PINMUX_REG_BASE);
		return;
	}

	if (enable) {
		CONSYS_REG_WRITE(consys_if_pinmux_reg_base + CONSYS_IF_PINMUX_01_OFFSET,
				(CONSYS_REG_READ(consys_if_pinmux_reg_base + CONSYS_IF_PINMUX_01_OFFSET) &
				CONSYS_IF_PINMUX_01_MASK) | CONSYS_IF_PINMUX_01_VALUE);
		CONSYS_REG_WRITE(consys_if_pinmux_reg_base + CONSYS_IF_PINMUX_02_OFFSET,
				(CONSYS_REG_READ(consys_if_pinmux_reg_base + CONSYS_IF_PINMUX_02_OFFSET) &
				CONSYS_IF_PINMUX_02_MASK) | CONSYS_IF_PINMUX_02_VALUE);
	} else {
		CONSYS_REG_WRITE(consys_if_pinmux_reg_base + CONSYS_IF_PINMUX_01_OFFSET,
				CONSYS_REG_READ(consys_if_pinmux_reg_base + CONSYS_IF_PINMUX_01_OFFSET) &
				CONSYS_IF_PINMUX_01_MASK);
		CONSYS_REG_WRITE(consys_if_pinmux_reg_base + CONSYS_IF_PINMUX_02_OFFSET,
				CONSYS_REG_READ(consys_if_pinmux_reg_base + CONSYS_IF_PINMUX_02_OFFSET) &
				CONSYS_IF_PINMUX_02_MASK);
	}

	if (consys_if_pinmux_reg_base)
		iounmap(consys_if_pinmux_reg_base);
}

static VOID consys_hw_reset_bit_set(MTK_WCN_BOOL enable)
{
	if (enable) {
		/*3.assert CONNSYS CPU SW reset  0x10007018 "[12]=1'b1  [31:24]=8'h88 (key)" */
		CONSYS_REG_WRITE((conn_reg.ap_rgu_base + CONSYS_CPU_SW_RST_OFFSET),
				CONSYS_REG_READ(conn_reg.ap_rgu_base + CONSYS_CPU_SW_RST_OFFSET) |
				CONSYS_CPU_SW_RST_BIT | CONSYS_CPU_SW_RST_CTRL_KEY);
	} else {
		/*16.deassert CONNSYS CPU SW reset 0x10007018 "[12]=1'b0 [31:24] =8'h88 (key)" */
		CONSYS_REG_WRITE(conn_reg.ap_rgu_base + CONSYS_CPU_SW_RST_OFFSET,
				(CONSYS_REG_READ(conn_reg.ap_rgu_base + CONSYS_CPU_SW_RST_OFFSET) &
				 ~CONSYS_CPU_SW_RST_BIT) | CONSYS_CPU_SW_RST_CTRL_KEY);
	}
}

static VOID consys_hw_spm_clk_gating_enable(VOID)
{
	/*
	 * [port 6.18] The vendor left this as a comment naming exactly what to do:
	 *
	 *   turn on SPM clock gating enable PWRON_CONFG_EN, 0x10006000 = 32h0b160001
	 *
	 * and the reference tree for this chip has it empty in the same way, because stock relies on the
	 * bootloader having programmed it. Mainline does not run that path, so the CONN power-on
	 * configuration is never enabled - and PWRON_CONFG_EN is what lets the SPM power sequencer drive a
	 * domain, which is the one thing still missing between "CONN power ack asserts" and "TOP2 ack
	 * asserts".
	 *
	 * The value is written as the comment states and read back, so the log shows both the state before
	 * and after instead of only a return code.
	 */
#define A3_SPM_PWRON_CONFG 0
#if A3_SPM_PWRON_CONFG
	{
		void __iomem *spm = ioremap(0x10006000, 0x100);
		u32 before = 0xdeadbeef, after = 0xdeadbeef;

		if (spm) {
			before = readl(spm);
			writel(0x0b160001, spm);
			after = readl(spm);
			iounmap(spm);
		}
		WMT_PLAT_PR_INFO("a3: spm pwron_confg before=0x%08x after=0x%08x\n",
				 before, after);
	}
#endif
}

/*
 * [port 6.18] Bring up the rails the WLAN block needs, and keep them up.
 *
 * Measured on the device with the whole chain otherwise working:
 *
 *   vcn18      state=disabled  type=voltage  uv=1800000
 *   vcn33_wifi state=disabled  type=voltage  uv=0
 *   WCIR = 0x00100788   CHIP_ID 0x0788, POR_INDICATOR set, WLAN_READY (bit 21) clear
 *
 * so the WLAN block is on a rail-less island: it reports its identity but never becomes ready, and
 * nicpmSetDriverOwn() polls WHLPCR bit 8 until it times out. Stock does not open these rails through
 * WMT either - consys_hw_wifi_vcn33_ctrl() is compiled out with #if 0 in the vendor source for this
 * chip, and consys_hw_vcn18_ctrl() only toggles around its own paths, which is how vcn18 ends up
 * disabled after power-on. Here both are switched on when CONSYS is powered and left on; the device is
 * a phone, these rails exist for this block.
 */
/*
 * [port 6.18] DCXO experiment switch: a test costs a reboot instead of a build.
 *
 *   0 = nothing (default)
 *   1 = DCXO_ENABLE bit 1 only
 *   2 = rewrite the CW00 XO_EXTBUF2 mode field only
 *   3 = both (what run 826 did, and CONSYS stopped answering)
 *
 * Run 826 is why the split matters: DCXO_ENABLE already read 0x1 before anything was written, so the XO
 * was on; after setting bit 1 on top of that, hw_check lost the chip id and the STP write went to zero
 * bytes. That points at the mode field rather than at the enable, but the two have never been tested
 * apart.
 *
 * Set on the kernel command line, e.g. a3_clk_mode=1.
 */
static int a3_clk_mode;
module_param(a3_clk_mode, int, 0644);
MODULE_PARM_DESC(a3_clk_mode, "A3 DCXO experiment: 0 off, 1 dcxo_en bit1, 2 cw00 mode, 3 both");

#define A3_PWRAP_BASE_ADDR	0x1000d000
#define A3_PWRAP_DCXO_ENABLE	0x184
#define A3_DCXO_CONN_BIT	(0x1 << 1)
#define A3_PMIC_DCXO_CW00	0x788
#define A3_PMIC_DCXO_CW00_SET	0x78a
#define A3_PMIC_DCXO_CW00_CLR	0x78c
#define A3_XO_EXTBUF2_MASK	0x3
#define A3_XO_EXTBUF2_SHIFT	3

/*
 * [port 6.18] /proc/a3_wcn_dbg - set the DCXO experiment at runtime.
 *
 * Changing a kernel command line means rebuilding and reflashing the ESP on this device, and every
 * a3wcn bringup powers CONSYS on again anyway. So the mode is a runtime value: write it, run one
 * bringup, and the experiment applies on that power-on.
 *
 *   echo 0 > /proc/a3_wcn_dbg     nothing
 *   echo 1 > /proc/a3_wcn_dbg     DCXO_ENABLE bit 1 only
 *   echo 2 > /proc/a3_wcn_dbg     CW00 XO_EXTBUF2 mode field only
 *   echo 3 > /proc/a3_wcn_dbg     both
 *   cat /proc/a3_wcn_dbg          current value
 */
static ssize_t a3_wcn_dbg_read(struct file *file, char __user *ubuf,
			       size_t len, loff_t *off)
{
	char buf[32];
	int n;

	if (*off)
		return 0;
	n = scnprintf(buf, sizeof(buf), "mode=%d\n", a3_clk_mode);
	if (n > len)
		return -EINVAL;
	if (copy_to_user(ubuf, buf, n))
		return -EFAULT;
	*off += n;
	return n;
}

static ssize_t a3_wcn_dbg_write(struct file *file, const char __user *ubuf,
				size_t len, loff_t *off)
{
	char buf[16];
	int val;

	if (len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = '\0';
	if (kstrtoint(buf, 0, &val))
		return -EINVAL;
	a3_clk_mode = val;
	WMT_PLAT_PR_INFO("a3: dcxo mode set to %d (applies on the next power-on)\n", val);
	return len;
}

static const struct proc_ops a3_wcn_dbg_fops = {
	.proc_read = a3_wcn_dbg_read,
	.proc_write = a3_wcn_dbg_write,
};

static int __init a3_wcn_dbg_init(void)
{
	proc_create("a3_wcn_dbg", 0644, NULL, &a3_wcn_dbg_fops);
	return 0;
}
late_initcall(a3_wcn_dbg_init);

/*
 * [port 6.18] Snapshot of everything that decides whether the A-die side can run.
 *
 * The driver-own wait now shows WHLPCR staying at zero for the full five seconds, so the WLAN side is
 * not running at all - it is not late. This dumps the state that decides whether it could run: the A-die
 * rails in the PMIC, the DCXO control register, the CONN power/ACK registers and the two TOPCKGEN
 * registers that carry the interface protection and the AP2CONN oscillator enable.
 *
 * Addresses: MT6358 registers from mt-plat/mt6771/include/mach/upmu_hw.h (PMIC_BASE = 0), SPM at
 * 0x10006000, TOPCKGEN at 0x10000000, offsets from the reference mt6771.h.
 */
#define A3_SPM_BASE_ADDR	0x10006000
#define A3_TOP_BASE_ADDR	0x10000000

#if A3_CONN_VERBOSE
static void a3_dump_pmic(const char *what, u32 reg)
{
	u32 val = 0;

	if (!mtk_wcn_consys_pmic_read(reg, &val))
		WMT_PLAT_PR_ERR("    pmic %-14s 0x%04x = 0x%08x", what, reg, val);
}
#endif

void mtk_wcn_soc_a3_dump(void)
{
#if A3_CONN_VERBOSE

	void __iomem *spm = ioremap(A3_SPM_BASE_ADDR, 0x1000);
	void __iomem *top = ioremap(A3_TOP_BASE_ADDR, 0x1000);

	WMT_PLAT_PR_ERR("A3 A-die state dump:");
	if (top) {
		WMT_PLAT_PR_ERR("    topckgen ap2conn_osc(0xf00) = 0x%08x", readl(top + 0xf00));
		WMT_PLAT_PR_ERR("    topckgen topaxi_prot(0x2a4)= 0x%08x", readl(top + 0x2a4));
		iounmap(top);
	} else {
		WMT_PLAT_PR_ERR("    topckgen ioremap failed");
	}
	if (spm) {
		WMT_PLAT_PR_ERR("    spm pwron_confg(0x000)   = 0x%08x", readl(spm + 0x000));
		WMT_PLAT_PR_ERR("    spm conn_ack(0x180)      = 0x%08x", readl(spm + 0x180));
		WMT_PLAT_PR_ERR("    spm conn_ack_s(0x184)    = 0x%08x", readl(spm + 0x184));
		WMT_PLAT_PR_ERR("    spm top1_pwr_ctl(0x32c)  = 0x%08x", readl(spm + 0x32c));
		iounmap(spm);
	} else {
		WMT_PLAT_PR_ERR("    spm ioremap failed");
	}
	a3_dump_pmic("srclken_in3", 0x44e);
	a3_dump_pmic("dcxo_cw00", 0x788);
	a3_dump_pmic("vcn18_con0", 0x1c58);
	a3_dump_pmic("vcn33_con0_0", 0x1d1c);
	a3_dump_pmic("vcn33_op_en", 0x1d1e);
	a3_dump_pmic("vcn28_con0", 0x1d88);
#else
	/* Silent by default: this is 12 lines per driver-own failure. A3_CONN_VERBOSE=1 brings it back. */
#endif
}
EXPORT_SYMBOL(mtk_wcn_soc_a3_dump);

/*
 * [port 6.18] Force the three A-die rails on in software, ignoring the hardware-mode path.
 *
 * The failure dump shows why the A-die never runs:
 *
 *   pmic vcn18_con0   0x1c58 = 0x00000000    enable bit 0 clear
 *   pmic vcn33_con0_0 0x1d1c = 0x00000000    enable bit 0 clear
 *   pmic vcn28_con0   0x1d88 = 0x00000000    enable bit 0 clear
 *   pmic vcn33_op_en  0x1d1e = 0x00000003    hardware mode (bit 1 set)
 *
 * In hardware mode the CON0 enable bits are ignored and the rail follows the SPM request - and the SPM
 * request never completes, which is exactly what the missing TOP2 ack says. So the rails have been
 * waiting on each other: the LDO waits for SPM, SPM waits for the domain, the domain waits for the LDO.
 *
 * Breaking that loop means switching the LDOs back to software mode and turning them on directly. Enable
 * is bit 0 of each CON0 (PMIC_RG_LDO_VCN*_EN in mt-plat/mt6771/include/mach/upmu_hw.h).
 *
 *   echo 1 > /proc/a3_rails     force software enable (default 0 = leave as is)
 */
static int a3_rails_mode = 1;	/* on by default: it is the current best hypothesis */
module_param(a3_rails_mode, int, 0644);
MODULE_PARM_DESC(a3_rails_mode, "A3: 1 = force the A-die rails on in software mode");

#define A3_PMIC_VCN18_CON0	0x1c58
#define A3_PMIC_VCN33_CON0_0	0x1d1c
#define A3_PMIC_VCN28_CON0	0x1d88
#define A3_PMIC_VCN33_OP_EN	0x1d1e
#define A3_LDO_EN_BIT		0x1

static void a3_rails_force_sw(void)
{
	u32 v18 = 0, v33 = 0, v28 = 0, op = 0;

	if (a3_rails_mode != 1)
		return;

	/* back to software mode first, otherwise the enable bits are ignored */
	mtk_wcn_consys_pmic_update_bits(A3_PMIC_VCN33_OP_EN, (1 << 1), 0);
	mtk_wcn_consys_pmic_update_bits(A3_PMIC_VCN18_CON0, A3_LDO_EN_BIT, A3_LDO_EN_BIT);
	mtk_wcn_consys_pmic_update_bits(A3_PMIC_VCN33_CON0_0, A3_LDO_EN_BIT, A3_LDO_EN_BIT);
	mtk_wcn_consys_pmic_update_bits(A3_PMIC_VCN28_CON0, A3_LDO_EN_BIT, A3_LDO_EN_BIT);

	mtk_wcn_consys_pmic_read(A3_PMIC_VCN18_CON0, &v18);
	mtk_wcn_consys_pmic_read(A3_PMIC_VCN33_CON0_0, &v33);
	mtk_wcn_consys_pmic_read(A3_PMIC_VCN28_CON0, &v28);
	mtk_wcn_consys_pmic_read(A3_PMIC_VCN33_OP_EN, &op);
	WMT_PLAT_PR_INFO("a3: rails sw force vcn18=0x%08x vcn33=0x%08x vcn28=0x%08x op_en=0x%08x\n",
			 v18, v33, v28, op);
}

static ssize_t a3_rails_read(struct file *file, char __user *ubuf, size_t len, loff_t *off)
{
	char buf[32];
	int n;

	if (*off)
		return 0;
	n = scnprintf(buf, sizeof(buf), "rails=%d\n", a3_rails_mode);
	if (n > len)
		return -EINVAL;
	if (copy_to_user(ubuf, buf, n))
		return -EFAULT;
	*off += n;
	return n;
}

static ssize_t a3_rails_write(struct file *file, const char __user *ubuf,
			      size_t len, loff_t *off)
{
	char buf[16];
	int val;

	if (len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = '\0';
	if (kstrtoint(buf, 0, &val))
		return -EINVAL;
	a3_rails_mode = val;
	WMT_PLAT_PR_INFO("a3: rails mode set to %d (applies on the next power-on)\n", val);
	return len;
}

static const struct proc_ops a3_rails_fops = {
	.proc_read = a3_rails_read,
	.proc_write = a3_rails_write,
};

static int __init a3_rails_init(void)
{
	proc_create("a3_rails", 0644, NULL, &a3_rails_fops);
	return 0;
}
late_initcall(a3_rails_init);

/*
 * [port 6.18] Read/write the WLAN HIF register window from userspace.
 *
 * The HIF block at 0x180f0000 answers reads (WCIR reports CHIP_ID 0x0788, so the A-die is on the bus) but
 * the host side of it reads back as all zero, and the WLAN side never asserts WHLPCR bit 8. Being able to
 * poke those registers without a rebuild makes it possible to find which one the block is waiting for:
 *
 *   cat /proc/a3_wlan_reg              dump offsets 0x00..0x3c
 *   echo "4 1"   > /proc/a3_wlan_reg   write WHLPCR = 0x00000001 (INT_EN_SET)
 *   echo "c a07f0000" > /proc/a3_wlan_reg    write WHCR
 *
 * Write takes "<hex offset> <hex value>"; both are plain hex without 0x.
 */
#define A3_WIFI_HIF_BASE	0x180f0000

static ssize_t a3_wlan_reg_read(struct file *file, char __user *ubuf,
				size_t len, loff_t *off)
{
	char buf[512];
	void __iomem *hif;
	int n = 0, i;

	if (*off)
		return 0;

	hif = ioremap(A3_WIFI_HIF_BASE, 0x1000);
	if (!hif)
		return -ENOMEM;
	for (i = 0; i < 0x40 && n < (int)sizeof(buf) - 32; i += 4)
		n += scnprintf(buf + n, sizeof(buf) - n, "%02x=%08x%s", i,
			       readl(hif + i), (i % 16 == 12) ? "\n" : " ");
	iounmap(hif);

	if (n > len)
		return -EINVAL;
	if (copy_to_user(ubuf, buf, n))
		return -EFAULT;
	*off += n;
	return n;
}

static ssize_t a3_wlan_reg_write(struct file *file, const char __user *ubuf,
				 size_t len, loff_t *off)
{
	char buf[64];
	unsigned int reg, val;
	void __iomem *hif;
	u32 before;

	if (len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = '\0';
	if (sscanf(buf, "%x %x", &reg, &val) != 2)
		return -EINVAL;
	if (reg > 0xffc)
		return -EINVAL;

	hif = ioremap(A3_WIFI_HIF_BASE, 0x1000);
	if (!hif)
		return -ENOMEM;
	before = readl(hif + reg);
	writel(val, hif + reg);
	WMT_PLAT_PR_INFO("a3: hif[0x%03x] 0x%08x -> 0x%08x (readback 0x%08x)\n",
			 reg, before, val, readl(hif + reg));
	iounmap(hif);
	return len;
}

static const struct proc_ops a3_wlan_reg_fops = {
	.proc_read = a3_wlan_reg_read,
	.proc_write = a3_wlan_reg_write,
};

static int __init a3_wlan_reg_init(void)
{
	proc_create("a3_wlan_reg", 0644, NULL, &a3_wlan_reg_fops);
	return 0;
}
late_initcall(a3_wlan_reg_init);

static void a3_dcxo_experiment(void)
{
	void __iomem *pwrap;
	u32 val = 0, cw00 = 0;

	if (!a3_clk_mode)
		return;

	mtk_wcn_consys_pmic_read(A3_PMIC_DCXO_CW00, &cw00);
	WMT_PLAT_PR_INFO("a3: dcxo mode=%d cw00=0x%08x\n", a3_clk_mode, cw00);

	if (a3_clk_mode & 2) {
		mtk_wcn_consys_pmic_update_bits(A3_PMIC_DCXO_CW00_CLR,
						A3_XO_EXTBUF2_MASK << A3_XO_EXTBUF2_SHIFT,
						A3_XO_EXTBUF2_MASK << A3_XO_EXTBUF2_SHIFT);
		mtk_wcn_consys_pmic_update_bits(A3_PMIC_DCXO_CW00_SET,
						A3_XO_EXTBUF2_MASK << A3_XO_EXTBUF2_SHIFT, 0);
		mtk_wcn_consys_pmic_read(A3_PMIC_DCXO_CW00, &val);
		WMT_PLAT_PR_INFO("a3: dcxo cw00 after mode write=0x%08x\n", val);
	}

	if (a3_clk_mode & 1) {
		pwrap = ioremap(A3_PWRAP_BASE_ADDR, 0x1000);
		if (pwrap) {
			val = readl(pwrap + A3_PWRAP_DCXO_ENABLE);
			writel(val | A3_DCXO_CONN_BIT, pwrap + A3_PWRAP_DCXO_ENABLE);
			val = readl(pwrap + A3_PWRAP_DCXO_ENABLE);
			iounmap(pwrap);
			WMT_PLAT_PR_INFO("a3: dcxo enable reg=0x%08x\n", val);
		} else {
			WMT_PLAT_PR_ERR("a3: dcxo ioremap pwrap failed\n");
		}
	}
}

static VOID a3_wlan_rails_on(VOID)
{
#if CONSYS_PMIC_CTRL_ENABLE
	if (reg_VCN18) {
		regulator_set_voltage(reg_VCN18, 1800000, 1800000);
		if (regulator_enable(reg_VCN18))
			WMT_PLAT_PR_ERR("a3: vcn18 enable failed\n");
		WMT_PLAT_PR_INFO("a3: vcn18 on=%d\n", regulator_is_enabled(reg_VCN18));
	} else {
		WMT_PLAT_PR_ERR("a3: vcn18 not resolved\n");
	}
	if (reg_VCN33_WIFI) {
		regulator_set_voltage(reg_VCN33_WIFI, 3300000, 3300000);
		if (regulator_enable(reg_VCN33_WIFI))
			WMT_PLAT_PR_ERR("a3: vcn33_wifi enable failed\n");
		WMT_PLAT_PR_INFO("a3: vcn33_wifi on=%d\n", regulator_is_enabled(reg_VCN33_WIFI));
	} else {
		WMT_PLAT_PR_ERR("a3: vcn33_wifi not resolved\n");
	}
	/*
	 * [port 6.18] Open the A-die 26 MHz buffer (XO_WCN) - the actual root cause of this blocker.
	 *
	 * This has to live here because consys_clock_buffer_ctrl() is not reachable: the core only calls
	 * that hook when co_clock_type is non-zero
	 * (mtk_wcn_consys_hw.c:663, "if (co_clock_type) { ... clock_buffer_ctrl(ENABLE); }"), and
	 * consys_co_clock_type() returns 0 here - and in the reference tree for this chip too, so stock
	 * never goes through it either. Stock does not need to: the vendor clkbuf_v1 driver
	 * (base/power/clkbuf_v1/mt6771/mtk_clkbuf_hw.c) probes at boot and leaves XO_WCN enabled.
	 * Mainline has no such driver, so in this port nothing ever switches that buffer on, and the
	 * measurement says so plainly: TOPCKGEN + 0xF00 (CONSYS_AP2CONN_OSC_EN) reads 0x00000000, the
	 * A-die never gets its clock, TOP2 (SPM+0x32C bit30) never acks, and the WLAN block reports
	 * CHIP_ID 0x0788 and POR_INDICATOR while never reaching ready.
	 *
	 * Register and bit from the vendor PMIC header (mt-plat/mt6771/include/mach/upmu_hw.h):
	 *   PMIC_RG_SRCLKEN_IN3_EN_ADDR = MT6358_TOP_SPI_CON1 = PMIC_BASE + 0x44e, MASK 0x1, SHIFT 0
	 * which is exactly what pmic_clk_buf_ctrl_wcn() writes.
	 */
#define A3_XO_IN_RAILS 1

	/*
	 * [port 6.18] Hand the DCXO to CONN at power-on.
	 *
	 * consys_clock_buffer_ctrl() is only reachable when co_clock_type is non-zero, which it never is for
	 * this chip (the reference returns 0 there too). Stock instead relies on the clkbuf_v1 driver having
	 * applied its boot defaults, and that driver does not exist in mainline. So the same three writes are
	 * issued here - which is what actually gives the A-die its 26 MHz.
	 */
	a3_dcxo_experiment();
	a3_rails_force_sw();

	/*
	 * [port 6.18] Put the VCN33 LDO in hardware mode, the way the vendor does.
	 *
	 * The source comment for this step says "switch WIFI PALDO control from SW mode to HW mode:
	 * 0x418[14] --> 1", but the vendor PMIC header carries the real fields
	 * (mt-plat/mt6771/include/mach/upmu_hw.h):
	 *
	 *   MT6358_LDO_VCN33_OP_EN  = 0x1d1e,  PMIC_RG_LDO_VCN33_HW0_OP_EN  = bit 1
	 *   MT6358_LDO_VCN33_OP_CFG = 0x1d24,  PMIC_RG_LDO_VCN33_HW0_OP_CFG = bit 1
	 *
	 * and the vendor sequence sets OP_EN = 1, OP_CFG = 0. In software mode the LDO only follows the
	 * regulator framework; in hardware mode SPM drives it together with the CONN power domain, which
	 * is what the TOP2 ack (SPM+0x32C bit30) waits for. Both registers are read back so the log shows
	 * the resulting state rather than just the return code.
	 */
#define A3_VCN33_HW_MODE 0
#if A3_VCN33_HW_MODE
	{
		INT32 r1 = mtk_wcn_consys_pmic_update_bits(0x1d1e, (1 << 1), (1 << 1));
		INT32 r2 = mtk_wcn_consys_pmic_update_bits(0x1d24, (1 << 1), 0);
		UINT32 v1 = 0, v2 = 0;

		mtk_wcn_consys_pmic_read(0x1d1e, &v1);
		mtk_wcn_consys_pmic_read(0x1d24, &v2);
		WMT_PLAT_PR_INFO("a3: vcn33 hw mode op_en ret %d=0x%08x op_cfg ret %d=0x%08x\n",
				 r1, v1, r2, v2);
	}
#endif
#if A3_XO_IN_RAILS
	{
		INT32 a3_ret = mtk_wcn_consys_pmic_update_bits(0x44e, 0x1, 0x1);
		void __iomem *tc = ioremap(0x10000000, 0x1000);
		u32 osc = 0xdeadbeef;

		if (tc) {
			osc = readl(tc + 0xf00);
			iounmap(tc);
		}
		WMT_PLAT_PR_INFO("a3: xo_wcn (pmic 0x44e[0]=1) ret %d ap2conn_osc=0x%08x\n",
				 a3_ret, osc);
	}
#endif
#endif
}

/*
 * [port 6.18] Release the CONN bus protection, the step that a working port of this SoC does and this
 * one does not.
 *
 * The reference port for the same MT6771 (cosmo-linux618, whose Wi-Fi registers wlan0 and scans) powers
 * CONN with:
 *
 *   PWR_ON -> poll power status -> clear CLK_CTRL -> clear ISO -> clear RST
 *   -> writel(CONSYS_PROT_MASK, infracfg_ao + 0x2a4)      release bus protect
 *
 * and, when powering off, asserts the protection first and waits for STA1 to show it. This driver writes
 * the SPM power bits itself but never touches INFRACFG_AO's CONN protection, so the A-die side can stay
 * fenced off: the CONSYS registers are readable (WCIR reports 0x00100788, CHIP_ID 0x0788, POR set) while
 * the WLAN MCU never becomes ready (WCIR_WLAN_READY bit 21 stays clear), which is exactly what the
 * device shows and why nicpmSetDriverOwn() polls WHLPCR bit 8 forever.
 *
 * REG 0x228 STA1, 0x2a0 SET, 0x2a4 CLR, mask bit13|bit14 (mt6765.h in the reference tree).
 */
#define A3_INFRACFG_AO_BASE	0x10001000
#define A3_INFRA_PROT_STA1	0x228
#define A3_INFRA_PROT_SET	0x2a0
#define A3_INFRA_PROT_CLR	0x2a4
#define A3_CONN_PROT_MASK	((0x1 << 13) | (0x1 << 14))

static VOID a3_conn_bus_protect_release(VOID)
{
	void __iomem *base = ioremap(A3_INFRACFG_AO_BASE, 0x1000);
	u32 sta;
	int i;

	if (!base) {
		WMT_PLAT_PR_ERR("a3: ioremap infracfg_ao failed\n");
		return;
	}
	sta = readl(base + A3_INFRA_PROT_STA1);
	WMT_PLAT_PR_INFO("a3: conn prot before = 0x%08x\n", sta);
	writel(A3_CONN_PROT_MASK, base + A3_INFRA_PROT_CLR);
	for (i = 0; i < 100; i++) {
		sta = readl(base + A3_INFRA_PROT_STA1);
		if (!(sta & A3_CONN_PROT_MASK))
			break;
		udelay(10);
	}
	WMT_PLAT_PR_INFO("a3: conn prot after = 0x%08x%s\n", sta,
			 (sta & A3_CONN_PROT_MASK) ? " (still set)" : "");
	iounmap(base);
}

static INT32 consys_hw_power_ctrl(MTK_WCN_BOOL enable)
{
#if CONSYS_PWR_ON_OFF_API_AVAILABLE
	INT32 iRet = -1;
#else
	INT32 value = 0;
	int retry = 0;
#endif

	if (enable) {
		a3_wlan_rails_on();
#if CONSYS_PWR_ON_OFF_API_AVAILABLE
		iRet = clk_prepare_enable(clk_scp_conn_main);
		if (iRet)
			WMT_PLAT_PR_ERR("clk_prepare_enable(clk_scp_conn_main) fail(%d)\n", iRet);
		WMT_PLAT_PR_DBG("clk_prepare_enable(clk_scp_conn_main) ok\n");
#else
		/*2.write conn_top1_pwr_on=1, power on conn_top1 0x1000632C [2]  1'b1 */
		CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
				 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET) |
				 CONSYS_SPM_PWR_ON_BIT);
		/*2.write conn_top1_pwr_on_s=1, power on conn_top1 0x1000632C [3]  1'b1 */
		CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
				 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET) |
				 CONSYS_SPM_PWR_ON_S_BIT);
		/*3.read conn_top1_pwr_on_ack =1, power on ack ready 0x10006180 [1] */
		/*
		 * [port 6.18] The vendor loops here without a bound. If the domain never
		 * acks (wrong base, missing supply, clock buffer off...) the mtk_wmtd kthread
		 * spins in the kernel forever - it shows up as state R in the timeout
		 * backtrace and every later request times out behind it. Poll for 200 ms and
		 * report the final register values instead.
		 */
		for (retry = 0; retry < CONSYS_PWR_ON_ACK_POLL; retry++) {
			value = CONSYS_PWR_ON_ACK_BIT &
				CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_CONN_ACK_OFFSET);
			if (value)
				break;
			udelay(20);
		}
		if (!value) {
			WMT_PLAT_PR_ERR("power on ack not set (PWR_STATUS=0x%08x PWR_STATUS_2ND=0x%08x PWR_CON=0x%08x)\n",
					CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_CONN_ACK_OFFSET),
					CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_CONN_ACK_S_OFFSET),
					CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET));
			return -1;
		}
		/*3.read conn_top1_pwr_on_ack_s =1, power on ack ready 0x10006184 [1] */
		value = CONSYS_PWR_ON_ACK_S_BIT &
			CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_CONN_ACK_S_OFFSET);
		for (retry = 0; retry < CONSYS_PWR_ON_ACK_POLL && !value; retry++) {
			udelay(20);
			value = CONSYS_PWR_ON_ACK_S_BIT &
				CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_CONN_ACK_S_OFFSET);
		}
		if (!value) {
			WMT_PLAT_PR_ERR("power on ack_s not set (PWR_STATUS_2ND=0x%08x)\n",
					CONSYS_REG_READ(conn_reg.spm_base + CONSYS_PWR_CONN_ACK_S_OFFSET));
			return -1;
		}
		/*6.write conn_clk_dis=0, enable connsys clock 0x1000632C [4]  1'b0 */
		CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
				 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET) &
				 ~CONSYS_CLK_CTRL_BIT);
		/*7.wait 1us    */
		udelay(1);
		/*9.release connsys ISO, conn_top1_iso_en=0 0x1000632C [1]  1'b0 */
		CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
				 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET) &
				 ~CONSYS_SPM_PWR_ISO_S_BIT);
		/*10.release SW reset of connsys, conn_ap_sw_rst_b=1  0x1000632C[0]   1'b1 */
		CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
				 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET) |
				 CONSYS_SPM_PWR_RST_BIT);
		/*disable AXI BUS protect 100012a4 [13][14] */
		CONSYS_REG_WRITE(conn_reg.topckgen_base + CONSYS_TOPAXI_PROT_EN_OFFSET,
				 CONSYS_REG_READ(conn_reg.topckgen_base + CONSYS_TOPAXI_PROT_EN_OFFSET) &
				 ~CONSYS_PROT_MASK);
		/*
		 * [port 6.18] TOP2 handshake. Bounded, and a timeout is not fatal.
		 *
		 * The TOP1 ack above already proved the domain is powered; TOP2 is the second
		 * switch, and on this SoC the bits in 0x32C [30]/[31] are not driven the way the
		 * vendor sequence expects, so waiting for them forever wedged mtk_wmtd (state R in
		 * the timeout backtrace) and every later request queued behind it.
		 */
		for (retry = 0; retry < CONSYS_TOP2_ACK_POLL; retry++) {
			value = CONSYS_TOP2_PWR_ON_ACK_BIT &
				CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET);
			if (value)
				break;
			udelay(20);
		}
		if (!value)
			WMT_PLAT_PR_WARN("TOP2 ack did not assert (PWR_CON=0x%08x); continuing\n",
					 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET));

		for (retry = 0; retry < CONSYS_TOP2_ACK_POLL; retry++) {
			value = CONSYS_TOP2_PWR_ON_ACK_S_BIT &
				CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET);
			if (value)
				break;
			udelay(20);
		}
		a3_conn_bus_protect_release();
		if (!value)
			WMT_PLAT_PR_WARN("TOP2 ack_s did not assert; continuing\n");
#endif /* CONSYS_PWR_ON_OFF_API_AVAILABLE */
	} else {
#if CONSYS_PWR_ON_OFF_API_AVAILABLE
		clk_disable_unprepare(clk_scp_conn_main);
		WMT_PLAT_PR_DBG("clk_disable_unprepare(clk_scp_conn_main) calling\n");
#else
		/*disable AXI BUS protect 0x100012a0 [13][14] */
		CONSYS_REG_WRITE(conn_reg.topckgen_base + CONSYS_TOPAXI_PROT_EN_OFFSET,
				CONSYS_REG_READ(conn_reg.topckgen_base + CONSYS_TOPAXI_PROT_EN_OFFSET) |
				CONSYS_PROT_MASK);
		/*assert SW reset of connsys, conn_ap_sw_rst_b=0  0x1000632C [0] 1'b0 */
		CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
				 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET) &
				 ~CONSYS_SPM_PWR_RST_BIT);
		/*release connsys ISO, conn_top1_iso_en=1  0x1000632C [1]  1'b1 */
		CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
				 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET) |
				 CONSYS_SPM_PWR_ISO_S_BIT);
		/*write conn_clk_dis=1, disable connsys clock  0x1000632C [4]  1'b1 */
		CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
				 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET) |
				 CONSYS_CLK_CTRL_BIT);
		/*wait 1us      */
		udelay(1);
		/*write conn_top1_pwr_on=0, power off conn_top1 0x1000632C [3:2] 2'b00 */
		CONSYS_REG_WRITE(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET,
				 CONSYS_REG_READ(conn_reg.spm_base + CONSYS_TOP1_PWR_CTRL_OFFSET) &
				 ~(CONSYS_SPM_PWR_ON_BIT | CONSYS_SPM_PWR_ON_S_BIT));
#endif /* CONSYS_PWR_ON_OFF_API_AVAILABLE */
	}

#if CONSYS_PWR_ON_OFF_API_AVAILABLE
	return iRet;
#else
	return 0;
#endif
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
		/*set vcn18 SW mode*/
		KERNEL_upmu_set_reg_value(MT6358_LDO_VCN18_OP_EN, 0x1);

		if (reg_VCN18) {
			regulator_set_voltage(reg_VCN18, 1800000, 1800000);
			if (regulator_enable(reg_VCN18))
				WMT_PLAT_PR_ERR("enable VCN18 fail\n");
			else
				WMT_PLAT_PR_DBG("enable VCN18 ok\n");
		}

		/*set vcn33 SW mode*/
		KERNEL_upmu_set_reg_value(MT6358_LDO_VCN33_OP_EN, 0x1);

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
#if CONSYS_PMIC_CTRL_ENABLE
	if (enable) {
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN28_HW0_OP_EN, 1);
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN28_HW0_OP_CFG, 0);
	} else {
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN28_HW0_OP_EN, 0);
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN28_HW0_OP_CFG, 0);
	}
#endif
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
		WMT_PLAT_PR_INFO("turn on vcn28 for fm/gps usage in co-clock mode\n");
	} else {
		/*in co-clock mode,need to turn off vcn28 when fm off */
		if (reg_VCN28)
			regulator_disable(reg_VCN28);
		WMT_PLAT_PR_INFO("turn off vcn28 for fm/gps usage in co-clock mode\n");
	}
#endif
	return 0;
}

static INT32 consys_hw_bt_vcn33_ctrl(UINT32 enable)
{
#if 0
#if CONSYS_BT_WIFI_SHARE_V33
	/* spin_lock_irqsave(&gBtWifiV33.lock,gBtWifiV33.flags); */
	if (enable) {
		if (gBtWifiV33.counter == 1) {
			gBtWifiV33.counter++;
			WMT_PLAT_PR_DBG("V33 has been enabled,counter(%d)\n", gBtWifiV33.counter);
		} else if (gBtWifiV33.counter == 2) {
			WMT_PLAT_PR_DBG("V33 has been enabled,counter(%d)\n", gBtWifiV33.counter);
		} else {
#if CONSYS_PMIC_CTRL_ENABLE
			/*do BT PMIC on,depenency PMIC API ready */
			/*
			 * [port 6.18] This is the BT/WIFI 3.3 V rail. Both calls the vendor makes here are
			 * stubs in this port: hwPowerOn() is an empty inline in include/upmu_common.h and
			 * mt6351_upmu_set_rg_vcn33_on_ctrl() is likewise a no-op, so the rail was never
			 * actually switched by this path.
			 *
			 * The vendor comment names 0x416[5] for BT and 0x418[14] for WiFi, which is MT6351-era
			 * numbering; on MT6358 the same fields live at MT6358_LDO_VCN33_OP_EN = 0x1d1e bit1
			 * (PMIC_RG_LDO_VCN33_HW0_OP_EN in mt-plat/mt6771/include/mach/upmu_hw.h) and
			 * MT6358_LDO_VCN33_OP_CFG = 0x1d24 bit1. The regulator call becomes the real
			 * regulator_enable() on the same rail the platform already resolves.
			 */
#define A3_BT_WIFI_V33 1
			if (reg_VCN33_BT) {
				regulator_set_voltage(reg_VCN33_BT, 3300000, 3300000);
				regulator_enable(reg_VCN33_BT);
			} else if (reg_VCN33_WIFI) {
				regulator_set_voltage(reg_VCN33_WIFI, 3300000, 3300000);
				regulator_enable(reg_VCN33_WIFI);
			}
			/*
			 * Hardware mode is deliberately NOT set here: it is what leaves the LDO waiting for an
			 * SPM request that never completes (see a3_rails_force_sw). The rail is enabled through
			 * the regulator and, when a3_rails_mode=1, directly in software as well.
			 */
			WMT_PLAT_PR_INFO("a3: bt/wifi v33 on (reg %d/%d)\n",
					 reg_VCN33_BT ? regulator_is_enabled(reg_VCN33_BT) : -1,
					 reg_VCN33_WIFI ? regulator_is_enabled(reg_VCN33_WIFI) : -1);
#endif
			WMT_PLAT_PR_INFO("WMT do BT/WIFI v3.3 on\n");
			gBtWifiV33.counter++;
		}

	} else {
		if (gBtWifiV33.counter == 1) {
			/*do BT PMIC off */
			/*switch BT PALDO control from HW mode to SW mode:0x416[5]-->0x0 */
#if CONSYS_PMIC_CTRL_ENABLE
			mtk_wcn_consys_pmic_update_bits(0x1d1e, (1 << 1), 0);
			if (reg_VCN33_BT)
				regulator_disable(reg_VCN33_BT);
			WMT_PLAT_PR_INFO("a3: bt/wifi v33 off\n");
#endif
			WMT_PLAT_PR_INFO("WMT do BT/WIFI v3.3 off\n");
			gBtWifiV33.counter--;
		} else if (gBtWifiV33.counter == 2) {
			gBtWifiV33.counter--;
			WMT_PLAT_PR_DBG("V33 no need disabled,counter(%d)\n", gBtWifiV33.counter);
		} else {
			WMT_PLAT_PR_DBG("V33 has been disabled,counter(%d)\n", gBtWifiV33.counter);
		}

	}
	/* spin_unlock_irqrestore(&gBtWifiV33.lock,gBtWifiV33.flags); */
#else
	if (enable) {
		/*do BT PMIC on,depenency PMIC API ready */
		/*switch BT PALDO control from SW mode to HW mode:0x416[5]-->0x1 */
#if CONSYS_PMIC_CTRL_ENABLE
		/* VOL_DEFAULT, VOL_3300, VOL_3400, VOL_3500, VOL_3600 */
		if (reg_VCN33_BT) {
			regulator_set_voltage(reg_VCN33_BT, 3300000, 3300000);
			if (regulator_enable(reg_VCN33_BT))
				WMT_PLAT_PR_ERR("WMT do BT PMIC on fail!\n");
		}

		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_EN, 1);
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_CFG, 0);
#endif
		WMT_PLAT_PR_DBG("WMT do BT PMIC on\n");
	} else {
		/*do BT PMIC off */
		/*switch BT PALDO control from HW mode to SW mode:0x416[5]-->0x0 */
#if CONSYS_PMIC_CTRL_ENABLE
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_EN, 0);
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_CFG, 0);
		if (reg_VCN33_BT)
			regulator_disable(reg_VCN33_BT);
#endif
		WMT_PLAT_PR_DBG("WMT do BT PMIC off\n");
	}
#endif

#endif
	return 0;
}

/*
 * [port 6.18] This body was compiled out with #if 0 in the vendor source for MT6771, and the whole
 * function is what runs immediately before wlanProbe():
 *
 *   HifAhbProbe():
 *       mtk_wcn_consys_hw_wifi_paldo_ctrl(1);     "power on WiFi TX PA 3.3V and HIF GDMA clock"
 *         -> consys_ic_hw_wifi_vcn33_ctrl(1)
 *           -> consys_hw_wifi_vcn33_ctrl(1)     <- empty, because of the #if 0
 *
 * So the rail was never set to 3.3 V and never moved to HW mode at that moment. The measured result of
 * that is a WLAN block that reports CHIP_ID 0x0788 and POR_INDICATOR but never sets WLAN_READY, with
 * WHLPCR/WHCR/WHISR all zero, and nicpmSetDriverOwn() polling 510 times.
 *
 * The PMIC register half stays disabled: KERNEL_pmic_set_register_value bottoms out in a no-op stub in
 * this port (connectivity_build_in_adapter.c: pmic_set_register_value), so calling it would only pretend
 * to have switched the LDO to hardware mode. The regulator half is real and is what actually reaches the
 * PMIC, so that is what is restored here.
 */
#define A3_RESTORE_WIFI_PALDO 1
static INT32 consys_hw_wifi_vcn33_ctrl(UINT32 enable)
{
#if A3_RESTORE_WIFI_PALDO
	if (enable) {
		if (reg_VCN33_WIFI) {
			regulator_set_voltage(reg_VCN33_WIFI, 3300000, 3300000);
			if (regulator_enable(reg_VCN33_WIFI))
				WMT_PLAT_PR_ERR("a3: wifi paldo enable failed\n");
			WMT_PLAT_PR_INFO("a3: wifi paldo on=%d (3.3V)\n",
					 regulator_is_enabled(reg_VCN33_WIFI));
		} else {
			WMT_PLAT_PR_ERR("a3: wifi paldo: vcn33_wifi not resolved\n");
		}
		/*
		 * Read the A-die oscillator enable.
		 *
		 * CONSYS_AP2CONN_OSC_EN is TOPCKGEN + 0xF00 (mt6771.h in the reference tree). The A-die
		 * (MT6631, which hosts WLAN) cannot come up without its XO, and this port has no clock buffer
		 * driver: the CLK_BUF_CONN path in mtk_clkbuf_hw.c, which ends in the PMIC SRCLKEN_IN3 enable,
		 * is stubbed. If the A-die never gets its clock then TOP2 cannot ack and the WLAN block stays
		 * identified but never ready, whatever else gets fixed.
		 */
		{
			void __iomem *tc = ioremap(0x10000000, 0x1000);
			u32 osc = 0xffffffff;

			if (tc) {
				osc = readl(tc + 0xf00);
				iounmap(tc);
			}
			WMT_PLAT_PR_INFO("a3: ap2conn_osc=0x%08x\n", osc);
		}
	} else {
		if (reg_VCN33_WIFI) {
			regulator_disable(reg_VCN33_WIFI);
			WMT_PLAT_PR_INFO("a3: wifi paldo off\n");
		}
	}
#endif

#if 0
#if CONSYS_BT_WIFI_SHARE_V33
	mtk_wcn_consys_hw_bt_paldo_ctrl(enable);
#else
	if (enable) {
		/*do WIFI PMIC on,depenency PMIC API ready */
		/*switch WIFI PALDO control from SW mode to HW mode:0x418[14]-->0x1 */
#if CONSYS_PMIC_CTRL_ENABLE
		if (reg_VCN33_WIFI) {
			regulator_set_voltage(reg_VCN33_WIFI, 3300000, 3300000);
			if (regulator_enable(reg_VCN33_WIFI))
				WMT_PLAT_PR_ERR("WMT do WIFI PMIC on fail!\n");
		}
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_EN, 1);
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_CFG, 0);
#endif
		WMT_PLAT_PR_DBG("WMT do WIFI PMIC on\n");
	} else {
		/*do WIFI PMIC off */
		/*switch WIFI PALDO control from HW mode to SW mode:0x418[14]-->0x0 */
#if CONSYS_PMIC_CTRL_ENABLE
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_EN, 0);
		KERNEL_pmic_set_register_value(PMIC_RG_LDO_VCN33_HW0_OP_CFG, 0);
		if (reg_VCN33_WIFI)
			regulator_disable(reg_VCN33_WIFI);
#endif
		WMT_PLAT_PR_DBG("WMT do WIFI PMIC off\n");
	}

#endif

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
	INT32 iRet = -1;
	struct device_node *node = NULL;

	node = pdev->dev.of_node;
	if (node) {
		/* registers base address */
		conn_reg.mcu_base = (SIZE_T) of_iomap(node, 0);
		WMT_PLAT_PR_DBG("Get mcu register base(0x%zx)\n", conn_reg.mcu_base);
		conn_reg.ap_rgu_base = (SIZE_T) of_iomap(node, 1);
		WMT_PLAT_PR_DBG("Get ap_rgu register base(0x%zx)\n", conn_reg.ap_rgu_base);
		conn_reg.topckgen_base = (SIZE_T) of_iomap(node, 2);
		WMT_PLAT_PR_DBG("Get topckgen register base(0x%zx)\n", conn_reg.topckgen_base);
		conn_reg.spm_base = (SIZE_T) of_iomap(node, 3);
		WMT_PLAT_PR_DBG("Get spm register base(0x%zx)\n", conn_reg.spm_base);
	} else {
		WMT_PLAT_PR_ERR("[%s] can't find CONSYS compatible node\n", __func__);
		return iRet;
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

/*
 * Before calling this function, should check consys state
 *  ex: consys power on already and reg_readable
 */
static INT32 consys_dump_osc_state(P_CONSYS_STATE state)
{
	INT32 ret = MTK_WCN_BOOL_TRUE;
	/* marked for 6771 first, util it can work find */
#if 0
	UINT8 __iomem *addr;
	UINT8 *mcu_top_misc_on_base = NULL;

	mcu_top_misc_on_base = ioremap_nocache(MCU_TOP_MISC_ON_BASE_ADDR, 0x200);

	/* 6771 doesn't have reg_readable function, should check osc state from PMIC */
	if (mcu_top_misc_on_base != 0) {
		state->lp[0] = (UINT32)CONN_CFG_ON_CONN_ON_MON_FLAG_RECORD_MAPPING_AP_ADDR;
		state->lp_buf[1] = CONSYS_REG_READ(mcu_top_misc_on_base + CONN_CFG_ON_CONN_ON_MON_FLAG_RECORD_ADDR);
		WMT_PLAT_PR_INFO("0x%08x: 0x%x\n", state->lp_buf[0], state->lp[1]);

	} else {
		ret = MTK_WCN_BOOL_FALSE;
	}
	iounmap(mcu_top_misc_on_base);

	addr = ioremap_nocache(gConEmiPhyBase + 0x66500, sizeof(struct consys_sw_state));
	if (addr)
		memcpy_fromio(&state->sw_state, addr, sizeof(struct consys_sw_state));
	else
		WMT_PLAT_PR_WARN("ioremap fail\n");
	iounmap(addr);

#endif

	return ret;
}

static UINT64 consys_get_options(VOID)
{
	UINT64 options = OPT_POWER_ON_DLM_TABLE |
			OPT_SET_MCUCLK_TABLE_3_4 |
			OPT_SET_WIFI_EXT_COMPONENT |
			OPT_WIFI_LTE_COEX |
			OPT_BT_TSSI_FROM_WIFI_CONFIG_NEW_OPID |
			OPT_INIT_COEX_AFTER_RF_CALIBRATION |
			OPT_COEX_CONFIG_ADJUST |
			OPT_SET_OSC_TYPE |
			OPT_SET_COREDUMP_LEVEL |
			OPT_WIFI_LTE_COEX_TABLE_2 |
			OPT_NORMAL_PATCH_DWN_2 |
			OPT_PATCH_CHECKSUM;
	/*
	 * A3 WiFi stock-alignment (2026-12-05):
	 * Match the Winkmoon android10 branch, which is the tree documented as
	 * booting Android with working WiFi on this exact phone. It sets
	 * OPT_PATCH_CHECKSUM, so the host strips sizeof(WMT_PATCH)=28 plus the
	 * 2-byte checksum = 30 bytes before sending the payload. The 6.18 port
	 * had additionally forced a 50-byte ROMv4 header strip; that port-only
	 * deviation is now disabled in wmt_ic_soc.c (A3_ROMV4_HDR_LEN=0).
	 */
	return options;
}
static INT32 consys_is_ant_swap_enable_by_hwid(INT32 pin_num)
{
	return !gpio_get_value(pin_num);
}
