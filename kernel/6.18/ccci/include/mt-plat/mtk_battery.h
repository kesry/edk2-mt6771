/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal stand-in for the MTK BSP's <mt-plat/mtk_battery.h>: ccci only ever
 * asks for the battery voltage, and the callers here already carry a __weak
 * battery_get_bat_voltage() of their own.
 */
#ifndef __MT_PLAT_MTK_BATTERY_H__
#define __MT_PLAT_MTK_BATTERY_H__

extern signed int battery_get_bat_voltage(void);

#endif
