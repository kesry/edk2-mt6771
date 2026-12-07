/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shadow of the MediaTek <mtk_hibernate_dpm.h> (hibernation DPM hooks).
 *
 * Only included by mt6771/videocodec_kernel_driver.c under
 * CONFIG_MTK_HIBERNATION, which we do not define: MTK hibernation is a vendor
 * subsystem (register_swsusp_restore_noirq_func(), ID_M_* ids) with no
 * mainline equivalent.  The vendor code only uses it to restore the VDEC/VENC
 * IRQ trigger type after resume:
 *
 *     mt_irq_set_sens(VDEC_IRQ_ID, MT_LEVEL_SENSITIVE);
 *     mt_irq_set_polarity(VDEC_IRQ_ID, MT_POLARITY_LOW);
 *
 * Both have exact mainline replacements (irq_set_irq_type()), so the stubs
 * below are real, not fake - they are just unused unless the config is forced
 * on.
 */
#ifndef _MTK_HIBERNATE_DPM_H_
#define _MTK_HIBERNATE_DPM_H_

#include <linux/irq.h>
#include <linux/interrupt.h>

#define MT_LEVEL_SENSITIVE	1
#define MT_EDGE_SENSITIVE	0
#define MT_POLARITY_LOW		0
#define MT_POLARITY_HIGH	1

static inline void mt_irq_set_sens(unsigned int irq, unsigned int sens)
{
	/* level only; nothing to do for edge-sensitive on 6.18 */
	if (sens == MT_LEVEL_SENSITIVE)
		irq_set_irq_type(irq, IRQ_TYPE_LEVEL_LOW);
}

static inline void mt_irq_set_polarity(unsigned int irq, unsigned int polarity)
{
	irq_set_irq_type(irq, polarity == MT_POLARITY_LOW ?
			 IRQ_TYPE_LEVEL_LOW : IRQ_TYPE_LEVEL_HIGH);
}

#endif /* _MTK_HIBERNATE_DPM_H_ */
