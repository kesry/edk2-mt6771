// SPDX-License-Identifier: GPL-2.0
/*
 * Platform hooks that the MTK BSP provides on the vendor tree and that this
 * tree does not carry.
 *
 * None of these are optional in the vendor code - they are called straight
 * through - but on this board they either have nothing to talk to (no PBM, no
 * VCORE manager, no clock-buffer driver, no mmkey log) or are pure diagnostics.
 * Each one says what the vendor implementation did and why a no-op is the right
 * stand-in here, so that when a real driver appears it is obvious what to wire
 * back up.
 *
 * What is NOT here, and why:
 *   - CONFIG_MTK_CONN_MD, CONFIG_MTK_EMI_BWL, CONFIG_MTK_OTP, CONFIG_MTK_AUXADC,
 *     CONFIG_MEDIATEK_MT6577_AUXADC, CCCI_WP_DEBUG: all undefined in this
 *     kernel, so the calls behind them are compiled out.
 *   - MD_GENERATION >= 6297 (mt6771 is 6293) and SET_EMI_STEP_BY_STAGE: the
 *     EMI/MPU and second-stage memory-protection paths are compiled out.
 *   - FEATURE_INFORM_NFC_VSIM_CHANGE: not defined in mt6771/ccci_config.h.
 *   - SCP IPI: FEATURE_SCP_CCCI_SUPPORT is switched off in mt6771/ccci_config.h.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/skbuff.h>
#include <linux/types.h>

#include <mt-plat/env.h>
#include <mt-plat/mtk_boot_common.h>
#include <mach/mtk_pbm.h>
#include <mtk_clkbuf_ctl.h>
#include <mtk_vcorefs_manager.h>
#include <soc/oppo/mmkey_log.h>

#include "ccci_config.h"
#include "ccci_core.h"
#include "ccci_hif.h"
#include "hif/ccci_hif_dpmaif.h"
#include "port_net.h"

/*
 * META and advanced-META are the vendor factory and test boot modes. This board
 * boots only through rEFInd, so both are false - the same answer the ccci_util
 * stubs give from get_boot_mode() (NORMAL_BOOT). ccci uses these two to decide
 * whether to skip modem start-up; false keeps the normal boot path.
 */
bool is_meta_mode(void)
{
	return false;
}

bool is_advanced_meta_mode(void)
{
	return false;
}

/*
 * The vendor tree writes small boot-time strings into a "meta" environment that
 * only exists in META/ADVMETA boot modes. This board has neither (see
 * ccci_platform_stubs.c in ccci_util: get_boot_mode() returns NORMAL_BOOT).
 */
int set_env(char *name, char *value)
{
	pr_debug("ccci: set_env(%s) ignored - no META environment on this board\n",
		 name ? name : "?");
	return 0;
}

/*
 * PBM (power budget manager) is told when the modem is awake so it can budget
 * current. Without the PBM driver there is nothing to tell.
 */
void kicker_pbm_by_md(enum pbm_kicker kicker, bool status)
{
}

/* Pairs with kicker_pbm_by_md(): PBM would record which section the modem draws
 * from. Same story - no PBM driver, nothing to record. */
void init_md_section_level(enum pbm_kicker kicker)
{
}

/*
 * The PMIC has no modem-specific voltage rails configured on this port; the
 * vendor implementation writes a table of PMIC registers here. Left as a no-op
 * until the PMIC driver is ported - MD1 power comes up through the SPM/CCIF
 * path instead.
 */
void vmd1_pmic_setting_on(void)
{
}

void vmd1_pmic_setting_off(void)
{
}

/*
 * The 26 MHz clock buffer is switched to "flight mode" around modem power
 * on/off. Without the clock-buffer driver the request is dropped; the clocks
 * themselves are enabled through the CLDMA/CCIF drivers' clk handles.
 */
void clk_buf_set_by_flightmode(bool enable)
{
}

/*
 * VCORE DVFS operating point request around modem power on/off. The vendor
 * VCORE manager is not ported, so the request is accepted and ignored: the
 * modem's own clock plan does not depend on it to boot.
 */
int vcorefs_request_dvfs_opp(int id, int opp)
{
	return 0;
}

/*
 * OPPO writes a modem crash hash into a "critical log" partition for their
 * after-sales tooling. The crash itself is still logged by ccci.
 */
void mm_keylog_write_modemdump(unsigned int hashId, const char *cause, int id)
{
	pr_info("ccci: modem crash hash 0x%x (mmkey log not available)\n", hashId);
}

/*
 * IRQ diagnostics from the vendor GIC extensions; nothing to dump here.
 */
void mt_irq_dump_status(int irq)
{
}

/*
 * DPMAIF is the mt6873+ data path. mt6771 selects CLDMA for data and CCIF for
 * control (MD_GENERATION 6293), so ccci_hif.c's runtime dispatch never reaches
 * these. They exist so the dispatch links.
 */
int ccci_dpmaif_hif_init(unsigned char hif_id, unsigned char md_id)
{
	return 0;
}

int ccci_dpmaif_hif_dump_status(unsigned char hif_id,
	enum MODEM_DUMP_FLAG dump_flag, int length)
{
	return 0;
}

int ccci_dpmaif_hif_set_wakeup_src(unsigned char hif_id, int value)
{
	return 0;
}

int ccci_dpma_hif_send_skb(unsigned char hif_id, int tx_qno,
	struct sk_buff *skb, int from_pool, int blocking)
{
	return -CCCI_ERR_INVALID_PARAM;
}

int ccci_dpma_hif_write_room(unsigned char hif_id, unsigned char qno)
{
	return 0;
}

int ccci_dpma_hif_give_more(unsigned char hif_id, int rx_qno)
{
	return 0;
}

int dpmaif_start(unsigned char hif_id)
{
	return 0;
}

int dpmaif_stop(unsigned char hif_id)
{
	return 0;
}

void dpmaif_stop_hw(void)
{
}

/*
 * ccmni is the data path (netdevs ccmni0..ccmni20). It is a separate driver
 * that has not been ported yet, so port_net.c's calls into it are no-ops.
 * get_ch() must return NULL rather than garbage: ccmni_send_pkt() checks it.
 */
static int a3_ccmni_init(int md_id, struct ccmni_ccci_ops *ccci_info)
{
	return 0;
}

static int a3_ccmni_rx_callback(int md_id, int ccmni_idx,
	struct sk_buff *skb, void *priv_data)
{
	dev_kfree_skb_any(skb);
	return 0;
}

static void a3_ccmni_md_state_callback(int md_id, int ccmni_idx,
	enum MD_STATE state)
{
}

static void a3_ccmni_queue_state_callback(int md_id, int ccmni_idx,
	enum HIF_STATE state, int is_ack)
{
}

static void a3_ccmni_exit(int md_id)
{
}

static void a3_ccmni_dump(int md_id, int ccmni_idx, unsigned int flag)
{
}

static void a3_ccmni_dump_rx_status(int md_id, unsigned long long *status)
{
}

static struct ccmni_ch *a3_ccmni_get_ch(int md_id, int ccmni_idx)
{
	return NULL;
}

static int a3_ccmni_is_ack_skb(int md_id, struct sk_buff *skb)
{
	return 0;
}

struct ccmni_dev_ops ccmni_ops = {
	.skb_alloc_size = 0,
	.init = a3_ccmni_init,
	.rx_callback = a3_ccmni_rx_callback,
	.md_state_callback = a3_ccmni_md_state_callback,
	.queue_state_callback = a3_ccmni_queue_state_callback,
	.exit = a3_ccmni_exit,
	.dump = a3_ccmni_dump,
	.dump_rx_status = a3_ccmni_dump_rx_status,
	.get_ch = a3_ccmni_get_ch,
	.is_ack_skb = a3_ccmni_is_ack_skb,
};
