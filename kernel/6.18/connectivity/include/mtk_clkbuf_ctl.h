/* SPDX-License-Identifier: GPL-2.0 */
/*
 * [port 6.18] Shim for the vendor clock-buffer driver header.
 *
 * mt6771.c includes <mtk_clkbuf_ctl.h> unconditionally to name CLK_BUF_CONN, but it never calls
 * clk_buf_ctrl() directly - it goes through KERNEL_clk_buf_ctrl(), which the build-in adapter maps to
 * connectivity_export_clk_buf_ctrl(). Only the identifier is needed here.
 *
 * The XO_WCN buffer that this controls only exists when CONNADP_HAS_CLOCK_BUF_CTRL is defined; it is
 * not on this port, and WMT_SOC.cfg sets co_clock_flag=1, so the code path is compiled but inert.
 */
#ifndef _MTK_CLKBUF_CTL_PORT_H
#define _MTK_CLKBUF_CTL_PORT_H

#include <linux/types.h>

enum clk_buf_id {
	CLK_BUF_BB,
	CLK_BUF_CONN,
	CLK_BUF_NUM
};

enum clk_buf_state {
	CLK_BUF_SW_DISABLE = 0,
	CLK_BUF_SW_ENABLE = 1,
};

static inline void clk_buf_ctrl(enum clk_buf_id id, bool onoff)
{
	(void)id;
	(void)onoff;
}

static inline void clk_buf_get_xo_en_sta(enum clk_buf_id id, int *xo_en)
{
	(void)id;
	if (xo_en)
		*xo_en = 0;
}

static inline void clk_buf_show_status_info(void) { }

#endif /* _MTK_CLKBUF_CTL_PORT_H */
