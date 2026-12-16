/* SPDX-License-Identifier: GPL-2.0 */
/*
 * DPMAIF is the newer AP-MD data path (mt6873 and later). mt6771 uses CLDMA for
 * data and CCIF for control - MD_GENERATION 6293 in mt6771/ccci_config.h picks
 * exactly that in inc/ccci_hif.h - so nothing here is ever called at runtime.
 *
 * ccci_hif.c still dispatches to it through runtime hif_flag tests, so the
 * symbols have to exist. They are no-ops in ccci_platform_stubs.c.
 */
#ifndef __CCCI_HIF_DPMAIF_H__
#define __CCCI_HIF_DPMAIF_H__

#include <linux/skbuff.h>

/*
 * ccci_hif_resume()/ccci_hif_suspend() reach through this to ops->resume/suspend.
 * The real struct is hundreds of lines of ring/queue state for a data path this
 * board does not use; only the shape those two calls need is declared.
 */
struct hif_dpmaif_ops {
	int (*resume)(unsigned char hif_id);
	int (*suspend)(unsigned char hif_id);
};

struct hif_dpmaif_ctrl {
	struct hif_dpmaif_ops *ops;
};

int ccci_dpmaif_hif_init(unsigned char hif_id, unsigned char md_id);
int ccci_dpmaif_hif_dump_status(unsigned char hif_id,
	enum MODEM_DUMP_FLAG dump_flag, int length);
int ccci_dpmaif_hif_set_wakeup_src(unsigned char hif_id, int value);
int ccci_dpma_hif_send_skb(unsigned char hif_id, int tx_qno,
	struct sk_buff *skb, int from_pool, int blocking);
int ccci_dpma_hif_write_room(unsigned char hif_id, unsigned char qno);
int ccci_dpma_hif_give_more(unsigned char hif_id, int rx_qno);
int dpmaif_start(unsigned char hif_id);
int dpmaif_stop(unsigned char hif_id);
void dpmaif_stop_hw(void);

#endif
