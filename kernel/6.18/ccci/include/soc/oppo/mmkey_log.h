/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal stand-in for the OPPO <soc/oppo/mmkey_log.h>. The vendor tree writes
 * a modem crash hash into a "critical log" partition; without that driver the
 * write is dropped (the crash is still logged by ccci itself).
 */
#ifndef __SOC_OPPO_MMKEY_LOG_H__
#define __SOC_OPPO_MMKEY_LOG_H__

#define MODEM_MONITOR_ID 1

extern void mm_keylog_write_modemdump(unsigned int hashId, const char *cause,
				      int id);

#endif
