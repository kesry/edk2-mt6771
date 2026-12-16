/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal stand-in for the MTK BSP's <mt-plat/env.h>. The vendor tree stores
 * small boot-time strings in a "meta" environment; this board has no META mode,
 * so the setter is a no-op (see ccci_platform_stubs.c).
 */
#ifndef __MT_PLAT_ENV_H__
#define __MT_PLAT_ENV_H__

extern int set_env(char *name, char *value);

#endif
