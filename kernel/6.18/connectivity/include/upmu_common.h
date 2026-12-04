/* SPDX-License-Identifier: GPL-2.0 */
/*
 * [port 6.18] Shim for the vendor PMIC (upmu) API used by mt6771.c.
 *
 * mt6771.c compiles the VCN33/PMIC control block because mt6771.h sets CONSYS_PMIC_CTRL_ENABLE=1, and
 * that block names MT6358/MT6351 register constants and calls hwPowerOn()/hwPowerDown()/
 * mt6351_upmu_set_rg_vcn33_on_ctrl(). Those live in the stock PMIC driver, which mainline does not
 * have for this platform.
 *
 * The calls become no-ops with the same shape, so the file compiles and the logic is unchanged where
 * it matters (counters, ordering); the rail itself is not switched by the WMT layer on this port.
 * Replace with real regulator plumbing (mt6358-regulator plus a DTS supply) when VCN33 control is
 * actually needed.
 */
#ifndef _UPMU_COMMON_PORT_H
#define _UPMU_COMMON_PORT_H

#include <linux/types.h>

/* Register identifiers passed through KERNEL_upmu_set_reg_value(). */
#define MT6358_LDO_VCN18_OP_EN		0x1a9a
#define MT6358_LDO_VCN33_OP_EN		0x1a9b

/* VCN28/VCN33 hardware-control register ids used with KERNEL_upmu_set_reg_value(). */
#define PMIC_RG_LDO_VCN28_HW0_OP_EN	0x1a80
#define PMIC_RG_LDO_VCN28_HW0_OP_CFG	0x1a81
#define PMIC_RG_LDO_VCN33_HW0_OP_EN	0x1a82
#define PMIC_RG_LDO_VCN33_HW0_OP_CFG	0x1a83
#define PMIC_WRAP			0x1a00

/* Regulator ids for the legacy hwPowerOn()/hwPowerDown() API. */
#define MT6351_POWER_LDO_VCN33_BT	23
#define MT6351_POWER_LDO_VCN33_WIFI	24

/* Voltages in microvolts, as the legacy API expects. */
#define VOL_3300			3300
#define VOL_3400			3400
#define VOL_3500			3500
#define VOL_3600			3600

static inline int hwPowerOn(int powerId, unsigned int voltage, char *mode)
{
	(void)powerId; (void)voltage; (void)mode;
	return 0;
}

static inline int hwPowerDown(int powerId, char *mode)
{
	(void)powerId; (void)mode;
	return 0;
}

static inline void mt6351_upmu_set_rg_vcn33_on_ctrl(unsigned int val)
{
	(void)val;
}

static inline void upmu_set_reg_value(unsigned int reg, unsigned int val)
{
	(void)reg; (void)val;
}

static inline unsigned short upmu_get_reg_value(unsigned int reg)
{
	(void)reg;
	return 0;
}

#endif /* _UPMU_COMMON_PORT_H */
