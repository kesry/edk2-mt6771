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

/*
 * connectivity_build_in_adapter.h only maps KERNEL_clk_buf_ctrl when CONNADP_HAS_CLOCK_BUF_CTRL is
 * defined, which this port does not define. mt6771.c calls it unconditionally, so map it to the no-op
 * above.
 */
/*
 * [port 6.18] Route it to the real implementation.
 *
 * connectivity_build_in_adapter.h only maps KERNEL_clk_buf_ctrl to
 * connectivity_export_clk_buf_ctrl when CONNADP_HAS_CLOCK_BUF_CTRL is defined, and that depends on
 * CONFIG_MACH_MT6771 which this kernel does not set. The previous mapping sent the call to the empty
 * static inline above, so mt6771.c's "open XO_WCN" request did nothing at all - which is why the run
 * that added a clkbuf implementation printed no clk_buf_conn line.
 *
 * connectivity_export_clk_buf_ctrl() is declared here for the same reason: the adapter header only
 * declares it inside the CONNADP_HAS_CLOCK_BUF_CTRL branch.
 */
void connectivity_export_clk_buf_ctrl(enum clk_buf_id id, bool onoff);

#ifndef KERNEL_clk_buf_ctrl
#define KERNEL_clk_buf_ctrl connectivity_export_clk_buf_ctrl
#endif

#endif /* _MTK_CLKBUF_CTL_PORT_H */
