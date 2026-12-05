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

#ifdef DFT_TAG
#undef DFT_TAG
#endif
#define DFT_TAG "[CONNADP]"
#include "connectivity_build_in_adapter.h"

#include <kernel/sched/sched.h>
#include <linux/sched/debug.h>	/* [port 6.18] show_stack() */

/*device tree mode*/
#ifdef CONFIG_OF
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/irqreturn.h>
#include <linux/of_address.h>
#endif

#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/of_reserved_mem.h>

#include <linux/interrupt.h>
/*
 * [port 6.18] The vendor pulled <pinctrl-mtk-common-v2_debug.h> when PARIS pinctrl was enabled, to
 * dump pin state. Mainline ships pinctrl-paris.c but not that debug header, and nothing in this file
 * uses its helpers, so <linux/gpio.h> is enough.
 */
#include <linux/gpio.h>

#ifdef CONFIG_MTK_MT6306_GPIO_SUPPORT
#include <mtk_6306_gpio.h>
#endif

/*
 * [port 6.18] Unconditional: the clock buffer implementation below is compiled on this port even though
 * CONNADP_HAS_CLOCK_BUF_CTRL is not defined (it depends on CONFIG_MACH_MT6771, which this kernel does not
 * set), and it needs enum clk_buf_id / CLK_BUF_CONN from this header.
 */
#include <mtk_clkbuf_ctl.h>

/* PMIC */
#if defined(CONFIG_MTK_PMIC_CHIP_MT6359)
#include <mtk_pmic_api_buck.h>
#endif
#if defined(CONFIG_MTK_PMIC_CHIP_MT6359P)
#include <pmic_api_buck.h>
#endif
/*
 * [port 6.18] The vendor PMIC helpers below live in the stock PMIC driver, which mainline does not
 * have (no <upmu_common.h>, no pmic_read_interface()). Nothing in this tree calls the
 * connectivity_export_pmic_* / _upmu_* bridges, so they are local no-ops instead of undefined
 * references. Replace with real PMIC plumbing if a consumer appears.
 */
/*
 * [port 6.18] PMIC writer from wmt_drv/common_main/platform/mtk_wcn_consys_hw.c (regmap backed).
 * Declared with plain C types because INT32/UINT32 are not in scope yet at the top of this file.
 */
extern int mtk_wcn_consys_pmic_update_bits(unsigned int reg, unsigned int mask, unsigned int val);

static inline void pmic_config_interface(unsigned int RegNum, unsigned int val,
					 unsigned int MASK, unsigned int SHIFT)
{
	(void)RegNum; (void)val; (void)MASK; (void)SHIFT;
}
static inline void pmic_read_interface(unsigned int RegNum, unsigned int *val,
				       unsigned int MASK, unsigned int SHIFT)
{
	(void)RegNum; (void)MASK; (void)SHIFT;
	if (val)
		*val = 0;
}
static inline void pmic_set_register_value(int flagname, unsigned int val)
{
	(void)flagname; (void)val;
}
static inline unsigned short pmic_get_register_value(int flagname)
{
	(void)flagname;
	return 0;
}

/* [port 6.18] mainline has no vendor <upmu_common.h>; the two upmu exports below are
 * only a bridge for the stock PMIC driver and nothing in this tree calls them. */

/* MMC */
#include <linux/mmc/card.h>
#include <linux/mmc/host.h>
#include <sdio_ops.h>

/*
 * [port 6.18] mainline has no <mtk_spm_resource_req.h> (vendor SPM driver). The single consumer of
 * the export below is the stock SPM client, which does not exist here, so the request turns into a
 * no-op instead of an undefined symbol.
 */
static inline int spm_resource_req(unsigned int user, unsigned int req_mask)
{
	(void)user; (void)req_mask;
	return 0;
}

#ifdef CONFIG_ARCH_MT6570
#define CPU_BOOST y
#endif
#ifdef CONFIG_ARCH_MT6755
#define CPU_BOOST y
#endif
#ifdef CONFIG_MACH_MT6757
#define CPU_BOOST y
#endif
#ifdef CONFIG_MACH_MT6763
#define CPU_BOOST y
#endif

#ifdef CPU_BOOST
#include "mtk_ppm_api.h"
#endif

#ifndef TASK_STATE_TO_CHAR_STR
#define TASK_STATE_TO_CHAR_STR "RSDTtXZxKWPNn"
#endif



/*
 * [port 6.18] gConEmiPhyBase / gConEmiSize are defined by
 * wmt_drv/common_main/platform/mtk_wcn_consys_hw.c and declared in its header. The vendor build keeps
 * this adapter in a separate module, so both could define them; here everything is linked into one
 * image, which made the two definitions collide. Their home is wmt_drv, so this file only
 * declares them.
 */
extern phys_addr_t gConEmiPhyBase;
extern unsigned long long gConEmiSize;

phys_addr_t gGpsRsvMemPhyBase;
EXPORT_SYMBOL(gGpsRsvMemPhyBase);
unsigned long long gGpsRsvMemSize;
EXPORT_SYMBOL(gGpsRsvMemSize);
/*Reserved memory by device tree!*/

int reserve_memory_consys_fn(struct reserved_mem *rmem)
{
	pr_info(DFT_TAG "[W]%s: name: %s,base: 0x%llx,size: 0x%llx\n",
		__func__, rmem->name, (unsigned long long)rmem->base,
		(unsigned long long)rmem->size);
	gConEmiPhyBase = rmem->base;
	gConEmiSize = rmem->size;
	return 0;
}

RESERVEDMEM_OF_DECLARE(reserve_memory_test, "mediatek,consys-reserve-memory",
			reserve_memory_consys_fn);

int reserve_memory_gps_fn(struct reserved_mem *rmem)
{
	pr_info(DFT_TAG "[W]%s: name: %s,base: 0x%llx,size: 0x%llx\n",
		__func__, rmem->name, (unsigned long long)rmem->base,
		(unsigned long long)rmem->size);
	gGpsRsvMemPhyBase = rmem->base;
	gGpsRsvMemSize = rmem->size;
	return 0;
}
RESERVEDMEM_OF_DECLARE(reserve_memory_gps, "mediatek,gps-reserve-memory",
			reserve_memory_gps_fn);

void connectivity_export_show_stack(struct task_struct *tsk, unsigned long *sp)
{
	show_stack(tsk, sp, KERN_INFO);
}
EXPORT_SYMBOL(connectivity_export_show_stack);

void connectivity_export_tracing_record_cmdline(struct task_struct *tsk)
{
	/*
	 * [port 6.18] tracing_record_cmdline() lives in kernel/trace/trace_sched_switch.c, which
	 * only builds with CONFIG_CONTEXT_SWITCH_TRACER (and that in turn needs FTRACE). This board
	 * does not build ftrace, and the only caller is a WMT debug print macro, so the export stays
	 * but does nothing unless the tracer is present.
	 */
#ifdef CONFIG_CONTEXT_SWITCH_TRACER
	tracing_record_cmdline(tsk);
#else
	(void)tsk;
#endif
}
EXPORT_SYMBOL(connectivity_export_tracing_record_cmdline);

#ifdef CPU_BOOST
bool connectivity_export_spm_resource_req(unsigned int user,
					  unsigned int req_mask)
{
	return spm_resource_req(user, req_mask);
}
EXPORT_SYMBOL(connectivity_export_spm_resource_req);

void connectivity_export_mt_ppm_sysboost_freq(enum ppm_sysboost_user user,
					      unsigned int freq)
{
	mt_ppm_sysboost_freq(user, freq);
}
EXPORT_SYMBOL(connectivity_export_mt_ppm_sysboost_freq);

void connectivity_export_mt_ppm_sysboost_core(enum ppm_sysboost_user user,
					      unsigned int core_num)
{
	mt_ppm_sysboost_core(user, core_num);
}
EXPORT_SYMBOL(connectivity_export_mt_ppm_sysboost_core);

void connectivity_export_mt_ppm_sysboost_set_core_limit(
				enum ppm_sysboost_user user,
				unsigned int cluster,
				int min_core, int max_core)
{
	mt_ppm_sysboost_set_core_limit(user, cluster, min_core, max_core);
}
EXPORT_SYMBOL(connectivity_export_mt_ppm_sysboost_set_core_limit);

void connectivity_export_mt_ppm_sysboost_set_freq_limit(
				enum ppm_sysboost_user user,
				unsigned int cluster,
				int min_freq, int max_freq)
{
	mt_ppm_sysboost_set_freq_limit(user, cluster, min_freq, max_freq);
}
EXPORT_SYMBOL(connectivity_export_mt_ppm_sysboost_set_freq_limit);
#endif

/*******************************************************************************
 * Clock Buffer Control
 ******************************************************************************/

/*
 * [port 6.18] Real clock-buffer control for CONN, ported from the reference driver.
 *
 * clk_buf_ctrl() in include/mtk_clkbuf_ctl.h is an empty inline here, because mainline has no vendor
 * clkbuf driver, and the connectivity hook that would call it is gated on co_clock_type - which is 0 on
 * this chip in the reference tree too. Stock therefore relies on the clkbuf driver applying its boot
 * defaults, and this port has to do the same three writes itself.
 *
 * Taken verbatim from clkbuf_v1/mt6771/mtk_clkbuf_hw.c, case CLK_BUF_CONN, branch onoff == 1:
 *
 *   pmic_config_interface(PMIC_DCXO_CW00_CLR, 0x3, PMIC_XO_EXTBUF2_MODE_MASK, SHIFT);
 *   pmic_config_interface(PMIC_DCXO_CW00_SET, xo2_mode_set[mode_sel], MASK, SHIFT);  // mode = 0, manual
 *   pwrap_dcxo_en_flag |= DCXO_CONN_ENABLE;
 *   clkbuf_writel(DCXO_ENABLE, pwrap_dcxo_en_flag);
 *
 * with, from the same tree:
 *   MT6358_DCXO_CW00_SET = 0x78a, MT6358_DCXO_CW00_CLR = 0x78c        (PMIC_BASE = 0)
 *   PMIC_XO_EXTBUF2_MODE_MASK = 0x3, SHIFT = 3
 *   DCXO_ENABLE = PWRAP_REG(0x184)  -> pwrap base 0x1000d000 + 0x184
 *   DCXO_CONN_ENABLE = BIT(1)       (see clkbuf_v1/mt6785's definition of the same field)
 *
 * The last write is the one that actually matters: the DCXO_ENABLE register in pwrap is what hands the
 * 26 MHz from the PMIC DCXO to the CONN subsystem, i.e. what the A-die needs before it can come up.
 */
/*
 * Measured: with this on, CONSYS stops answering - hw_check cannot read the chip id, the STP write
 * reports 0 bytes written and cpupcr reads 0. The register before the write was already 0x1, i.e. bit 0
 * (the enable the bootloader leaves set) was already on, and setting bit 1 on top of it kills the CONN
 * oscillator instead of enabling it.
 *
 * So the DCXO was never the problem: TOP2 does not ack for a different reason. The implementation is
 * kept, and switched off until the correct bit/register for this chip is established from hardware.
 */
#define A3_CLK_BUF_CONN_IMPL 0
#define A3_PWRAP_BASE		0x1000d000
#define A3_PWRAP_DCXO_ENABLE	0x184
#define A3_DCXO_CONN_ENABLE	(0x1 << 1)
#define A3_DCXO_NFC_ENABLE	(0x1 << 2)
#define A3_PMIC_DCXO_CW00_SET	0x78a
#define A3_PMIC_DCXO_CW00_CLR	0x78c
#define A3_XO_EXTBUF2_MODE_MASK	0x3
#define A3_XO_EXTBUF2_MODE_SHIFT 3

static int __maybe_unused a3_clk_buf_conn(bool onoff)
{
	void __iomem *pwrap = ioremap(A3_PWRAP_BASE, 0x1000);
	u32 en;
	int ret;

	if (!pwrap) {
		pr_err("a3: clk_buf_conn: ioremap pwrap failed\n");
		return -1;
	}

	if (onoff) {
		/* manual mode for XO2/WCN, then hand the DCXO to CONN */
		mtk_wcn_consys_pmic_update_bits(A3_PMIC_DCXO_CW00_CLR,
						A3_XO_EXTBUF2_MODE_MASK << A3_XO_EXTBUF2_MODE_SHIFT,
						A3_XO_EXTBUF2_MODE_MASK << A3_XO_EXTBUF2_MODE_SHIFT);
		mtk_wcn_consys_pmic_update_bits(A3_PMIC_DCXO_CW00_SET,
						A3_XO_EXTBUF2_MODE_MASK << A3_XO_EXTBUF2_MODE_SHIFT,
						0);
		en = readl(pwrap + A3_PWRAP_DCXO_ENABLE);
		writel(en | A3_DCXO_CONN_ENABLE, pwrap + A3_PWRAP_DCXO_ENABLE);
		ret = 0;
	} else {
		en = readl(pwrap + A3_PWRAP_DCXO_ENABLE);
		writel(en & ~A3_DCXO_CONN_ENABLE, pwrap + A3_PWRAP_DCXO_ENABLE);
		ret = 0;
	}

	en = readl(pwrap + A3_PWRAP_DCXO_ENABLE);
	pr_info("a3: clk_buf_conn(%d) dcxo_enable=0x%08x\n", onoff ? 1 : 0, en);
	iounmap(pwrap);
	return ret;
}

void connectivity_export_clk_buf_ctrl(enum clk_buf_id id, bool onoff)
{
#if A3_CLK_BUF_CONN_IMPL
	if (id == CLK_BUF_CONN)
		a3_clk_buf_conn(onoff);
	else
#endif
		clk_buf_ctrl(id, onoff);
}
EXPORT_SYMBOL(connectivity_export_clk_buf_ctrl);

void connectivity_export_clk_buf_show_status_info(void)
{
#if defined(CONFIG_MACH_MT6768) || \
	defined(CONFIG_MACH_MT6785) || \
	defined(CONFIG_MACH_MT6771) || \
	defined(CONFIG_MACH_MT6739) || \
	defined(CONFIG_MACH_MT6785) || \
	defined(CONFIG_MACH_MT6873)
	clk_buf_show_status_info();
#endif
}
EXPORT_SYMBOL(connectivity_export_clk_buf_show_status_info);

#ifdef CONNADP_HAS_CLOCK_BUF_CTRL

int connectivity_export_clk_buf_get_xo_en_sta(/*enum xo_id id*/ int id)
{
#if defined(CONFIG_MACH_MT6768) || \
	defined(CONFIG_MACH_MT6785) || \
	defined(CONFIG_MACH_MT6771) || \
	defined(CONFIG_MACH_MT6739)
	return clk_buf_get_xo_en_sta(id);
#else
	return KERNEL_CLK_BUF_CHIP_NOT_SUPPORT;
#endif
}
EXPORT_SYMBOL(connectivity_export_clk_buf_get_xo_en_sta);
#endif

/*******************************************************************************
 * MT6306 I2C-based GPIO Expander
 ******************************************************************************/
#ifdef CONFIG_MTK_MT6306_GPIO_SUPPORT
void connectivity_export_mt6306_set_gpio_out(unsigned long pin,
					unsigned long output)
{
	mt6306_set_gpio_out(MT6306_GPIO_01, MT6306_GPIO_OUT_LOW);
}
EXPORT_SYMBOL(connectivity_export_mt6306_set_gpio_out);

void connectivity_export_mt6306_set_gpio_dir(unsigned long pin,
					unsigned long dir)
{
	mt6306_set_gpio_dir(MT6306_GPIO_01, MT6306_GPIO_DIR_OUT);
}
EXPORT_SYMBOL(connectivity_export_mt6306_set_gpio_dir);
#endif

/*******************************************************************************
 * PMIC
 ******************************************************************************/
void connectivity_export_pmic_config_interface(unsigned int RegNum,
		unsigned int val, unsigned int MASK, unsigned int SHIFT)
{
	pmic_config_interface(RegNum, val, MASK, SHIFT);
}
EXPORT_SYMBOL(connectivity_export_pmic_config_interface);

void connectivity_export_pmic_read_interface(unsigned int RegNum,
		unsigned int *val, unsigned int MASK, unsigned int SHIFT)
{
	pmic_read_interface(RegNum, val, MASK, SHIFT);
}
EXPORT_SYMBOL(connectivity_export_pmic_read_interface);

void connectivity_export_pmic_set_register_value(int flagname, unsigned int val)
{
#ifdef CONNADP_HAS_UPMU_VCN_CTRL
	upmu_set_reg_value(flagname, val);
#else
	pmic_set_register_value(flagname, val);
#endif
}
EXPORT_SYMBOL(connectivity_export_pmic_set_register_value);

unsigned short connectivity_export_pmic_get_register_value(int flagname)
{
#ifdef CONNADP_HAS_UPMU_VCN_CTRL
	return upmu_get_reg_value(flagname);
#else
	return pmic_get_register_value(flagname);
#endif
}
EXPORT_SYMBOL(connectivity_export_pmic_get_register_value);

void connectivity_export_upmu_set_reg_value(unsigned int reg,
		unsigned int reg_val)
{
	/* [port 6.18] no upmu API on mainline; kept as an exported no-op for ABI shape. */
	(void)reg;
	(void)reg_val;
}
EXPORT_SYMBOL(connectivity_export_upmu_set_reg_value);

#if defined(CONFIG_MTK_PMIC_CHIP_MT6359) || \
	defined(CONFIG_MTK_PMIC_CHIP_MT6359P)
int connectivity_export_pmic_ldo_vcn13_lp(int user,
		int op_mode, unsigned char op_en, unsigned char op_cfg)
{
	return pmic_ldo_vcn13_lp(user, op_mode, op_en, op_cfg);
}
EXPORT_SYMBOL(connectivity_export_pmic_ldo_vcn13_lp);

int connectivity_export_pmic_ldo_vcn18_lp(int user,
		int op_mode, unsigned char op_en, unsigned char op_cfg)
{
	return pmic_ldo_vcn18_lp(user, op_mode, op_en, op_cfg);
}
EXPORT_SYMBOL(connectivity_export_pmic_ldo_vcn18_lp);

void connectivity_export_pmic_ldo_vfe28_lp(unsigned int user,
		int op_mode, unsigned char op_en, unsigned char op_cfg)
{
	pmic_ldo_vfe28_lp(user, op_mode, op_en, op_cfg);
}
EXPORT_SYMBOL(connectivity_export_pmic_ldo_vfe28_lp);

int connectivity_export_pmic_ldo_vcn33_1_lp(int user,
		int op_mode, unsigned char op_en, unsigned char op_cfg)
{
	return pmic_ldo_vcn33_1_lp(user, op_mode, op_en, op_cfg);
}
EXPORT_SYMBOL(connectivity_export_pmic_ldo_vcn33_1_lp);

int connectivity_export_pmic_ldo_vcn33_2_lp(int user,
		int op_mode, unsigned char op_en, unsigned char op_cfg)
{
	return pmic_ldo_vcn33_2_lp(user, op_mode, op_en, op_cfg);
}
EXPORT_SYMBOL(connectivity_export_pmic_ldo_vcn33_2_lp);
#endif
/*******************************************************************************
 * MMC
 ******************************************************************************/
int connectivity_export_mmc_io_rw_direct(struct mmc_card *card,
				int write, unsigned int fn,
				unsigned int addr, u8 in, u8 *out)
{
	return mmc_io_rw_direct(card, write, fn, addr, in, out);
}
EXPORT_SYMBOL(connectivity_export_mmc_io_rw_direct);

/******************************************************************************
 * GPIO dump information
 ******************************************************************************/
#ifndef CONFIG_MTK_GPIO
void __weak gpio_dump_regs_range(int start, int end)
{
	pr_info(DFT_TAG "[W]%s: is not define!\n", __func__);
}
#endif
#ifndef CONFIG_MTK_GPIO
void connectivity_export_dump_gpio_info(int start, int end)
{
	gpio_dump_regs_range(start, end);
}
EXPORT_SYMBOL(connectivity_export_dump_gpio_info);
#endif

void connectivity_export_dump_thread_state(const char *name)
{
	static const char stat_nam[] = TASK_STATE_TO_CHAR_STR;
	struct task_struct *p;
	int cpu;
	struct rq *rq;
	struct task_struct *curr;
	struct thread_info *ti;

	if (name == NULL || strlen(name) > 255) {
		pr_info("invalid name:%p or thread name too long\n", name);
		return;
	}

	pr_info("start to show debug info of %s\n", name);

	rcu_read_lock();
	for_each_process(p) {
		unsigned long state;

		if (strncmp(p->comm, name, strlen(name)) != 0)
			continue;
		state = READ_ONCE(p->__state);
		cpu = task_cpu(p);
		rq = cpu_rq(cpu);
		curr = rq->curr;
		ti = task_thread_info(curr);
		if (state)
			state = __ffs(state) + 1;
		pr_info("%d:%-15.15s %c", p->pid, p->comm,
			state < sizeof(stat_nam) - 1 ? stat_nam[state] : '?');
		pr_info("cpu=%d on_cpu=%d ", cpu, p->on_cpu);
		show_stack(p, NULL, KERN_INFO);
		pr_info("CPU%d curr=%d:%-15.15s preempt_count=0x%x", cpu,
			curr->pid, curr->comm, ti->preempt_count);

		if (state == TASK_RUNNING && curr != p)
			show_stack(curr, NULL, KERN_INFO);

		break;
	}
	rcu_read_unlock();
}
EXPORT_SYMBOL(connectivity_export_dump_thread_state);

int connectivity_export_gpio_get_tristate_input(unsigned int pin)
{
/* [port 6.18] mainline has no gpio_get_tristate_input(); report the pin level instead. */
	return gpio_get_value(pin);
}
EXPORT_SYMBOL(connectivity_export_gpio_get_tristate_input);

#ifdef CONNADP_HAS_UPMU_VCN_CTRL
void conn_upmu_set_vcn35_on_ctrl_bt(unsigned int val)
{
	upmu_set_vcn35_on_ctrl_bt(val);
}
EXPORT_SYMBOL(conn_upmu_set_vcn35_on_ctrl_bt);

void conn_upmu_set_vcn35_on_ctrl_wifi(unsigned int val)
{
	upmu_set_vcn35_on_ctrl_wifi(val);
}
EXPORT_SYMBOL(conn_upmu_set_vcn35_on_ctrl_wifi);
#endif
