/* SPDX-License-Identifier: GPL-2.0 */
/*
 * [port 6.18] Shim for the vendor CCCI (modem) header.
 *
 * mt6771.c includes <mtk_ccci_common.h> but uses nothing from it on this board - the CCCI/modem
 * coupling only matters for platforms where connectivity shares state with the modem driver, which
 * mainline has no equivalent of here.
 */
#ifndef _MTK_CCCI_COMMON_PORT_H
#define _MTK_CCCI_COMMON_PORT_H
#endif /* _MTK_CCCI_COMMON_PORT_H */
