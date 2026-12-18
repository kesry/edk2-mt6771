// SPDX-License-Identifier: GPL-2.0
/*
 * A3 (MT6771) scpsys clock provider: MTCMOS power gates as clocks.
 *
 * Why a clock provider and not power-domains: the vendor device tree models
 * every subsystem as a clock of the "mediatek,scpsys" node
 *
 *     vdec_gcon { clocks = <&scpsys SCP_SYS_DIS>, <&scpsys SCP_SYS_VDE>, ...
 *                 clock-names = "MT_SCP_SYS_DIS", "MT_SCP_SYS_VDE", ... }
 *
 * and the vendored drivers do devm_clk_get("MT_SCP_SYS_VDE") followed by
 * clk_prepare_enable(). So for this board "enable the clock" IS "power the
 * domain on", and the mainline power-domain model does not fit the DTS we
 * inherited from LK.
 *
 * Every register offset, mask and sequence step below is copied from the
 * vendor driver kept verbatim in ../../vendor/scpsys/clk-mt6771-pg.c; the
 * comments give the line the value came from. Nothing here is invented.
 *
 * The one deliberate deviation: the vendor waits in unbounded busy loops
 * (`while (spm_read(...) & mask) ;`) because that kernel has a watchdog. Here
 * the same waits are bounded and return -ETIMEDOUT, because a module that
 * hangs the boot would take the whole device down - see the waits below.
 *
 * Covered in this phase: DIS, VDE, VEN - what VDEC and VENC need.
 * VPU_TOP / CORE0 / CORE1 are declared in the table but intentionally not
 * registered yet: nothing consumes them until the VPU stack is brought up, and
 * an unused power sequence that nobody has reviewed is a risk with no upside.
 */

#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/pm_domain.h>
#include <linux/slab.h>

#include <dt-bindings/clock/mt6771-clk.h>

/* Power control bits - clk-mt6771-pg.c:251-255 */
#define PWR_RST_B	BIT(0)
#define PWR_ISO		BIT(1)
#define PWR_ON		BIT(2)
#define PWR_ON_2ND	BIT(3)
#define PWR_CLK_DIS	BIT(4)

/* clk-mt6771-pg.c:102-103 */
#define STA_POWER_DOWN	0
#define STA_POWER_ON	1

/* SPM registers, offset into DT reg[1] (0x10006000) - clk-mt6771-pg.c:168-178 */
#define SPM_PWR_STATUS		0x0180
#define SPM_PWR_STATUS_2ND	0x0184
#define SPM_VDE_PWR_CON		0x0300
#define SPM_VEN_PWR_CON		0x0304
#define SPM_DIS_PWR_CON		0x030C
/* MD1 - clk-mt6771-pg.c:171-182 */
#define SPM_MD1_PWR_CON		0x0320
#define SPM_MD_SRAM_ISO_CON	0x0394
#define SPM_MD_EXTRA_PWR_CON	0x0398

/* INFRA_AO registers, offset into DT reg[0] (0x10001000) - clk-mt6771-pg.c:198-208 */
#define INFRA_TOPAXI_PROTECTEN		0x0220
#define INFRA_TOPAXI_PROTECTEN_STA1	0x0228
#define INFRA_TOPAXI_PROTECTEN_1	0x0250
#define INFRA_TOPAXI_PROTECTEN_STA1_1	0x0258
#define INFRA_TOPAXI_PROTECTEN_SET	0x02A0
#define INFRA_TOPAXI_PROTECTEN_CLR	0x02A4
#define INFRA_TOPAXI_PROTECTEN_1_SET	0x02A8
#define INFRA_TOPAXI_PROTECTEN_1_CLR	0x02AC

/* SMI_COMMON registers, offset into DT reg[5] (0x14019000) - clk-mt6771-pg.c:233-235 */
#define SMI_COMMON_SMI_CLAMP		0x03C0
#define SMI_COMMON_SMI_CLAMP_SET	0x03C4
#define SMI_COMMON_SMI_CLAMP_CLR	0x03C8

/* bus protect masks - clk-mt6771-pg.c:273-284, 315, 369-370 */
#define DIS_PROT_STEP1_0_MASK	(BIT(16) | BIT(17))
#define DIS_PROT_STEP2_0_MASK	(BIT(10) | BIT(11))
#define DIS_PROT_STEP2_1_MASK	(BIT(0) | BIT(1) | BIT(2) | BIT(3) | \
				 BIT(4) | BIT(5) | BIT(6) | BIT(7))
#define VEN_PROT_STEP2_0_MASK	BIT(1)
#define VDE_PROT_STEP2_0_MASK	BIT(7)
/* clk-mt6771-pg.c:261-268 */
#define MD1_PROT_STEP1_0_MASK	BIT(7)
#define MD1_PROT_STEP2_0_MASK	(BIT(3) | BIT(4))
#define MD1_PROT_STEP2_1_MASK	BIT(6)

/* power status masks - clk-mt6771-pg.c:376, 387, 396 */
#define DIS_PWR_STA_MASK	BIT(3)
#define VEN_PWR_STA_MASK	BIT(21)
#define VDE_PWR_STA_MASK	BIT(31)
#define MD1_PWR_STA_MASK	BIT(0)	/* clk-mt6771-pg.c:373 */

/* SRAM power-down bits - clk-mt6771-pg.c:422-424, 444-449, 482-484 */
#define DIS_SRAM_PDN		BIT(8)
#define DIS_SRAM_PDN_ACK	BIT(12)
#define DIS_SRAM_PDN_ACK_BIT0	BIT(12)
#define VEN_SRAM_PDN		(0xF << 8)
#define VEN_SRAM_PDN_ACK	(0xF << 12)
#define VEN_SRAM_PDN_ACK_BIT0	BIT(12)
#define VEN_SRAM_PDN_ACK_BIT1	BIT(13)
#define VEN_SRAM_PDN_ACK_BIT2	BIT(14)
#define VEN_SRAM_PDN_ACK_BIT3	BIT(15)
#define VDE_SRAM_PDN		BIT(8)
#define VDE_SRAM_PDN_ACK	BIT(12)
#define VDE_SRAM_PDN_ACK_BIT0	BIT(12)
#define MD1_SRAM_PDN		BIT(8)	/* clk-mt6771-pg.c:413 */

/* Upper bound for one wait. The vendor loops forever; this does not. */
#define A3_PG_WAIT_US		100
#define A3_PG_WAIT_MAX_US	(5 * USEC_PER_MSEC)

struct a3_scpsys {
	struct device *dev;
	struct clk_hw_onecell_data *onecell;
	void __iomem *infra;	/* reg[0] 0x10001000 */
	void __iomem *spm;	/* reg[1] 0x10006000 */
	void __iomem *smi;	/* reg[5] 0x14019000 */
	struct mutex lock;
};

struct a3_pg {
	struct clk_hw hw;
	struct a3_scpsys *sys;
	int (*ctrl)(struct a3_scpsys *sys, int state);
};

static struct a3_scpsys *a3_sys;

/*
 * Bring DIS/VEN/VDE up at probe time. Off by default - a driver that powers the
 * video hardware just by loading is not something to ship - but it is the only
 * way to prove the copied MTCMOS sequences before the codec driver can run,
 * because nothing else enables these clocks yet:
 *
 *     insmod a3-scpsys.ko power_on_at_probe=1
 *     busybox devmem 0x16020000 32      # must become non-zero
 */
/*
 * Boot-time hardware writes are refused unless this is set.
 *
 * Everything below writes registers that only behave once the block has power and
 * clocks: a3-gcon's gate enables and the vendor VDEC reset sequence, a3-scpsys'
 * MTCMOS power-on, a3-smi's bus test. Putting those switches in /etc/modprobe.d -
 * which is exactly what happened - makes every boot poke hardware in its
 * unpowered state, and an unpowered VDEC window stalls the bus: watchdog reset,
 * boot loop.
 *
 * So the switches stay, but they only take effect when this guard is also set.
 *
 *     insmod a3-gcon.ko vdec_reset=1 allow_boot_writes=1
 */
static bool allow_boot_writes;
module_param_named(allow_boot_writes, allow_boot_writes, bool, 0444);
MODULE_PARM_DESC(allow_boot_writes, "permit hardware writes at module init (default: off)");

static bool power_on_at_probe;
module_param(power_on_at_probe, bool, 0444);
MODULE_PARM_DESC(power_on_at_probe,
		 "power on DIS/VEN/VDE during probe, for hardware validation");

static inline u32 reg_read(void __iomem *base, u32 off)
{
	return readl(base + off);
}

static inline void reg_write(void __iomem *base, u32 off, u32 val)
{
	writel(val, base + off);
}

/*
 * Bounded versions of the vendor's open-coded busy waits.
 *
 * Vendor: `while ((spm_read(REG) & MASK) != MASK) ;`  (clk-mt6771-pg.c:3134 etc)
 * Here: the same condition with a timeout, so a domain that refuses to change
 * state shows up as a failed probe instead of a hung CPU.
 */
#define WAIT_SET(base, off, mask)					\
	do {								\
		unsigned int _us = 0;					\
		while ((reg_read(base, off) & (mask)) != (mask)) {	\
			if (_us >= A3_PG_WAIT_MAX_US)			\
				return -ETIMEDOUT;			\
			udelay(A3_PG_WAIT_US);				\
			_us += A3_PG_WAIT_US;				\
		}							\
	} while (0)

#define WAIT_CLR(base, off, mask)					\
	do {								\
		unsigned int _us = 0;					\
		while (reg_read(base, off) & (mask)) {			\
			if (_us >= A3_PG_WAIT_MAX_US)			\
				return -ETIMEDOUT;			\
			udelay(A3_PG_WAIT_US);				\
			_us += A3_PG_WAIT_US;				\
		}							\
	} while (0)

/* ------------------------------------------------------------------ VDE ---
 * Copied from spm_mtcmos_ctrl_vde(), clk-mt6771-pg.c:3124.
 */
static int a3_mtcmos_vde(struct a3_scpsys *s, int state)
{
	u32 v;

	if (state == STA_POWER_DOWN) {
		reg_write(s->smi, SMI_COMMON_SMI_CLAMP_SET, VDE_PROT_STEP2_0_MASK);
		WAIT_SET(s->smi, SMI_COMMON_SMI_CLAMP, VDE_PROT_STEP2_0_MASK);

		reg_write(s->spm, SPM_VDE_PWR_CON,
			  reg_read(s->spm, SPM_VDE_PWR_CON) | VDE_SRAM_PDN);
		WAIT_SET(s->spm, SPM_VDE_PWR_CON, VDE_SRAM_PDN_ACK);

		v = reg_read(s->spm, SPM_VDE_PWR_CON);
		v |= PWR_ISO;
		v |= PWR_CLK_DIS;
		v &= ~PWR_RST_B;
		v &= ~PWR_ON;
		v &= ~PWR_ON_2ND;
		reg_write(s->spm, SPM_VDE_PWR_CON, v);

		WAIT_CLR(s->spm, SPM_PWR_STATUS, VDE_PWR_STA_MASK);
		WAIT_CLR(s->spm, SPM_PWR_STATUS_2ND, VDE_PWR_STA_MASK);
	} else {
		v = reg_read(s->spm, SPM_VDE_PWR_CON);
		v |= PWR_ON;
		v |= PWR_ON_2ND;
		reg_write(s->spm, SPM_VDE_PWR_CON, v);

		WAIT_SET(s->spm, SPM_PWR_STATUS, VDE_PWR_STA_MASK);
		WAIT_SET(s->spm, SPM_PWR_STATUS_2ND, VDE_PWR_STA_MASK);

		v = reg_read(s->spm, SPM_VDE_PWR_CON);
		v &= ~PWR_CLK_DIS;
		v &= ~PWR_ISO;
		v |= PWR_RST_B;
		v &= ~BIT(8);
		reg_write(s->spm, SPM_VDE_PWR_CON, v);

		WAIT_CLR(s->spm, SPM_VDE_PWR_CON, VDE_SRAM_PDN_ACK_BIT0);
		reg_write(s->smi, SMI_COMMON_SMI_CLAMP_CLR, VDE_PROT_STEP2_0_MASK);
	}
	return 0;
}

/* ------------------------------------------------------------------ VEN ---
 * Copied from spm_mtcmos_ctrl_ven(), clk-mt6771-pg.c:1468.
 * The vendor releases the four SRAM banks one at a time, each followed by its
 * own ack wait; the order is kept.
 */
static int a3_mtcmos_ven(struct a3_scpsys *s, int state)
{
	u32 v;

	if (state == STA_POWER_DOWN) {
		reg_write(s->smi, SMI_COMMON_SMI_CLAMP_SET, VEN_PROT_STEP2_0_MASK);
		WAIT_SET(s->smi, SMI_COMMON_SMI_CLAMP, VEN_PROT_STEP2_0_MASK);

		reg_write(s->spm, SPM_VEN_PWR_CON,
			  reg_read(s->spm, SPM_VEN_PWR_CON) | VEN_SRAM_PDN);
		WAIT_SET(s->spm, SPM_VEN_PWR_CON, VEN_SRAM_PDN_ACK);

		v = reg_read(s->spm, SPM_VEN_PWR_CON);
		v |= PWR_ISO;
		v |= PWR_CLK_DIS;
		v &= ~PWR_RST_B;
		v &= ~PWR_ON;
		v &= ~PWR_ON_2ND;
		reg_write(s->spm, SPM_VEN_PWR_CON, v);

		WAIT_CLR(s->spm, SPM_PWR_STATUS, VEN_PWR_STA_MASK);
		WAIT_CLR(s->spm, SPM_PWR_STATUS_2ND, VEN_PWR_STA_MASK);
	} else {
		v = reg_read(s->spm, SPM_VEN_PWR_CON);
		v |= PWR_ON;
		v |= PWR_ON_2ND;
		reg_write(s->spm, SPM_VEN_PWR_CON, v);

		WAIT_SET(s->spm, SPM_PWR_STATUS, VEN_PWR_STA_MASK);
		WAIT_SET(s->spm, SPM_PWR_STATUS_2ND, VEN_PWR_STA_MASK);

		v = reg_read(s->spm, SPM_VEN_PWR_CON);
		v &= ~PWR_CLK_DIS;
		v &= ~PWR_ISO;
		v |= PWR_RST_B;
		reg_write(s->spm, SPM_VEN_PWR_CON, v);

		/* one bank at a time, ack after each - clk-mt6771-pg.c:1534-1565 */
		v = reg_read(s->spm, SPM_VEN_PWR_CON) & ~BIT(8);
		reg_write(s->spm, SPM_VEN_PWR_CON, v);
		WAIT_CLR(s->spm, SPM_VEN_PWR_CON, VEN_SRAM_PDN_ACK_BIT0);

		v = reg_read(s->spm, SPM_VEN_PWR_CON) & ~BIT(9);
		reg_write(s->spm, SPM_VEN_PWR_CON, v);
		WAIT_CLR(s->spm, SPM_VEN_PWR_CON, VEN_SRAM_PDN_ACK_BIT1);

		v = reg_read(s->spm, SPM_VEN_PWR_CON) & ~BIT(10);
		reg_write(s->spm, SPM_VEN_PWR_CON, v);
		WAIT_CLR(s->spm, SPM_VEN_PWR_CON, VEN_SRAM_PDN_ACK_BIT2);

		v = reg_read(s->spm, SPM_VEN_PWR_CON) & ~BIT(11);
		reg_write(s->spm, SPM_VEN_PWR_CON, v);
		WAIT_CLR(s->spm, SPM_VEN_PWR_CON, VEN_SRAM_PDN_ACK_BIT3);

		reg_write(s->smi, SMI_COMMON_SMI_CLAMP_CLR, VEN_PROT_STEP2_0_MASK);
	}
	return 0;
}

/* ------------------------------------------------------------------ DIS ---
 * Copied from spm_mtcmos_ctrl_dis(), clk-mt6771-pg.c:881.
 * DIS is the parent of VEN and VDE; it is the only one that also uses the
 * INFRA_TOPAXI protect registers.
 */
static int a3_mtcmos_dis(struct a3_scpsys *s, int state)
{
	u32 v;

	if (state == STA_POWER_DOWN) {
		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_1_SET,
			  DIS_PROT_STEP1_0_MASK);
		WAIT_SET(s->infra, INFRA_TOPAXI_PROTECTEN_STA1_1,
			 DIS_PROT_STEP1_0_MASK);

		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_SET,
			  DIS_PROT_STEP2_0_MASK);
		WAIT_SET(s->infra, INFRA_TOPAXI_PROTECTEN_STA1,
			 DIS_PROT_STEP2_0_MASK);

		reg_write(s->smi, SMI_COMMON_SMI_CLAMP_SET,
			  DIS_PROT_STEP2_1_MASK);
		WAIT_SET(s->smi, SMI_COMMON_SMI_CLAMP, DIS_PROT_STEP2_1_MASK);

		reg_write(s->spm, SPM_DIS_PWR_CON,
			  reg_read(s->spm, SPM_DIS_PWR_CON) | DIS_SRAM_PDN);
		WAIT_SET(s->spm, SPM_DIS_PWR_CON, DIS_SRAM_PDN_ACK);

		v = reg_read(s->spm, SPM_DIS_PWR_CON);
		v |= PWR_ISO;
		v |= PWR_CLK_DIS;
		v &= ~PWR_RST_B;
		v &= ~PWR_ON;
		v &= ~PWR_ON_2ND;
		reg_write(s->spm, SPM_DIS_PWR_CON, v);

		WAIT_CLR(s->spm, SPM_PWR_STATUS, DIS_PWR_STA_MASK);
		WAIT_CLR(s->spm, SPM_PWR_STATUS_2ND, DIS_PWR_STA_MASK);
	} else {
		v = reg_read(s->spm, SPM_DIS_PWR_CON);
		v |= PWR_ON;
		v |= PWR_ON_2ND;
		reg_write(s->spm, SPM_DIS_PWR_CON, v);

		WAIT_SET(s->spm, SPM_PWR_STATUS, DIS_PWR_STA_MASK);
		WAIT_SET(s->spm, SPM_PWR_STATUS_2ND, DIS_PWR_STA_MASK);

		v = reg_read(s->spm, SPM_DIS_PWR_CON);
		v &= ~PWR_CLK_DIS;
		v &= ~PWR_ISO;
		v |= PWR_RST_B;
		reg_write(s->spm, SPM_DIS_PWR_CON, v);

		v = reg_read(s->spm, SPM_DIS_PWR_CON) & ~BIT(8);
		reg_write(s->spm, SPM_DIS_PWR_CON, v);
		WAIT_CLR(s->spm, SPM_DIS_PWR_CON, DIS_SRAM_PDN_ACK_BIT0);

		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_CLR,
			  DIS_PROT_STEP2_0_MASK);
		reg_write(s->smi, SMI_COMMON_SMI_CLAMP_CLR,
			  DIS_PROT_STEP2_1_MASK);
		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_1_CLR,
			  DIS_PROT_STEP1_0_MASK);
	}
	return 0;
}

/* ------------------------------------------------------------------ MD1 ---
 * Copied from spm_mtcmos_ctrl_md1(), clk-mt6771-pg.c:704.
 *
 * This one is not for the video hardware: it is what the CCCI driver turns on.
 * Its clk_table[0] is "scp-sys-md1-main" (SCP_SYS_MD1), and
 * clk_prepare_enable() on that clock is the MD1 MTCMOS power-on in
 * md_cd_power_on(). With the domain off every MD1 register reads back 0, and
 * md1_pll_init() waits for a non-zero PLL version register in a loop with no
 * timeout - so the FSM thread never returns to its HS1 wait, the modem never
 * handshakes, and nothing is logged. That is exactly the state the port was
 * stuck in.
 */
static int a3_mtcmos_md1(struct a3_scpsys *s, int state)
{
	u32 v;

	if (state == STA_POWER_DOWN) {
		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_SET,
			  MD1_PROT_STEP1_0_MASK);
		WAIT_SET(s->infra, INFRA_TOPAXI_PROTECTEN_STA1,
			 MD1_PROT_STEP1_0_MASK);

		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_SET,
			  MD1_PROT_STEP2_0_MASK);
		WAIT_SET(s->infra, INFRA_TOPAXI_PROTECTEN_STA1,
			 MD1_PROT_STEP2_0_MASK);

		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_1_SET,
			  MD1_PROT_STEP2_1_MASK);
		WAIT_SET(s->infra, INFRA_TOPAXI_PROTECTEN_STA1_1,
			 MD1_PROT_STEP2_1_MASK);

		reg_write(s->spm, SPM_MD_EXTRA_PWR_CON,
			  reg_read(s->spm, SPM_MD_EXTRA_PWR_CON) | BIT(0));

		v = reg_read(s->spm, SPM_MD1_PWR_CON) | PWR_CLK_DIS;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);
		v = reg_read(s->spm, SPM_MD1_PWR_CON) | PWR_ISO;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);
		reg_write(s->spm, SPM_MD_SRAM_ISO_CON,
			  reg_read(s->spm, SPM_MD_SRAM_ISO_CON) & ~BIT(0));
		v = reg_read(s->spm, SPM_MD1_PWR_CON) | MD1_SRAM_PDN;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);

		v = reg_read(s->spm, SPM_MD1_PWR_CON) & ~PWR_ON;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);
		v = reg_read(s->spm, SPM_MD1_PWR_CON) & ~PWR_ON_2ND;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);

		WAIT_CLR(s->spm, SPM_PWR_STATUS, MD1_PWR_STA_MASK);
		WAIT_CLR(s->spm, SPM_PWR_STATUS_2ND, MD1_PWR_STA_MASK);
	} else {
		v = reg_read(s->spm, SPM_MD1_PWR_CON) & ~PWR_RST_B;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);
		v = reg_read(s->spm, SPM_MD1_PWR_CON) | PWR_ON;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);
		v = reg_read(s->spm, SPM_MD1_PWR_CON) | PWR_ON_2ND;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);

		WAIT_SET(s->spm, SPM_PWR_STATUS, MD1_PWR_STA_MASK);
		WAIT_SET(s->spm, SPM_PWR_STATUS_2ND, MD1_PWR_STA_MASK);

		v = reg_read(s->spm, SPM_MD1_PWR_CON) & ~MD1_SRAM_PDN;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);

		reg_write(s->spm, SPM_MD_SRAM_ISO_CON,
			  reg_read(s->spm, SPM_MD_SRAM_ISO_CON) | BIT(0));

		v = reg_read(s->spm, SPM_MD1_PWR_CON) & ~PWR_ISO;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);
		v = reg_read(s->spm, SPM_MD1_PWR_CON) & ~PWR_CLK_DIS;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);
		v = reg_read(s->spm, SPM_MD1_PWR_CON) | PWR_RST_B;
		reg_write(s->spm, SPM_MD1_PWR_CON, v);

		reg_write(s->spm, SPM_MD_EXTRA_PWR_CON,
			  reg_read(s->spm, SPM_MD_EXTRA_PWR_CON) & ~BIT(0));

		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_CLR,
			  MD1_PROT_STEP2_0_MASK);
		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_1_CLR,
			  MD1_PROT_STEP2_1_MASK);
		reg_write(s->infra, INFRA_TOPAXI_PROTECTEN_CLR,
			  MD1_PROT_STEP1_0_MASK);
	}
	return 0;
}

/* -------------------------------------------------------------- clk ops --- */

static int a3_pg_enable(struct clk_hw *hw)
{
	struct a3_pg *pg = container_of(hw, struct a3_pg, hw);
	struct a3_scpsys *s = pg->sys;
	int ret;

	mutex_lock(&s->lock);
	ret = pg->ctrl(s, STA_POWER_ON);
	mutex_unlock(&s->lock);

	if (ret)
		dev_err(s->dev, "%s: power on failed %d\n",
			clk_hw_get_name(hw), ret);
	return ret;
}

static void a3_pg_disable(struct clk_hw *hw)
{
	struct a3_pg *pg = container_of(hw, struct a3_pg, hw);
	struct a3_scpsys *s = pg->sys;
	int ret;

	mutex_lock(&s->lock);
	ret = pg->ctrl(s, STA_POWER_DOWN);
	mutex_unlock(&s->lock);

	if (ret)
		dev_err(s->dev, "%s: power off failed %d\n",
			clk_hw_get_name(hw), ret);
}

/*
 * Report "enabled" from the hardware status register rather than from a
 * software flag: the whole point of this provider is to tell the drivers
 * whether the domain is really up.
 */
static int a3_pg_is_enabled(struct clk_hw *hw)
{
	struct a3_pg *pg = container_of(hw, struct a3_pg, hw);
	struct a3_scpsys *s = pg->sys;
	u32 mask;

	if (pg->ctrl == a3_mtcmos_dis)
		mask = DIS_PWR_STA_MASK;
	else if (pg->ctrl == a3_mtcmos_ven)
		mask = VEN_PWR_STA_MASK;
	else
		mask = VDE_PWR_STA_MASK;

	return !!(reg_read(s->spm, SPM_PWR_STATUS) & mask);
}

static const struct clk_ops a3_pg_ops = {
	.enable = a3_pg_enable,
	.disable = a3_pg_disable,
	.is_enabled = a3_pg_is_enabled,
};

struct a3_pg_desc {
	int id;			/* DT binding id, see mt6771-clk.h */
	const char *name;
	const char *parent;
	int (*ctrl)(struct a3_scpsys *sys, int state);
};

/*
 * DIS/VEN/VDE are what the video codecs need; MD1 is what the modem driver
 * needs (its clk_table[0], "scp-sys-md1-main"). The vendor table
 * (clk-mt6771-pg.c:3897) also has VPU_TOP and the two VPU cores, plus MFG, ISP,
 * CAM, AUDIO and CONN; those are left out on purpose - see the file header.
 */
static const struct a3_pg_desc a3_pg_descs[] = {
	{ SCP_SYS_DIS, "pg_dis", NULL, a3_mtcmos_dis },
	{ SCP_SYS_MD1, "pg_md1", NULL, a3_mtcmos_md1 },
	/*
	 * VEN and VDE must NOT list pg_dis as their parent. If they did, enabling the
	 * codec clock would walk the CCF parent chain and enable pg_dis, which runs
	 * a3_mtcmos_dis(ON) - the DIS MTCMOS sequence that disturbs the already-on
	 * display domain and turns the panel black. DIS is powered by the display/LK
	 * path at boot and stays on; the codec only manages its own VEN/VDE domains,
	 * which are physically powered independently of DIS in the SPM.
	 */
	{ SCP_SYS_VEN, "pg_ven", NULL, a3_mtcmos_ven },
	{ SCP_SYS_VDE, "pg_vde", NULL, a3_mtcmos_vde },
};

#define A3_PG_NUM ARRAY_SIZE(a3_pg_descs)


/*
 * Map a DT reg window without claiming it.
 *
 * devm_platform_ioremap_resource() is the right call for a driver that owns its
 * registers, but this one does not: reg[0] (0x10001000) belongs to the mainline
 * infracfg_ao driver, and reg[5] (0x14019000) to the SMI driver, so requesting
 * the regions fails the probe with -EBUSY - which is exactly what the device
 * reported on 2026-12-07:
 *
 *     a3-scpsys 10001000.scpsys: error -EBUSY: can't request region for
 *         resource [mem 0x10001000-0x10001fff]
 *
 * The vendor driver maps these windows with of_iomap(), which does not request
 * the region either, so this keeps the vendor semantics. The consequence is
 * real and is accepted deliberately: we write a few MTCMOS and bus-protect
 * registers inside windows that another driver maps too. Every write is
 * confined to the offsets listed above, none of which the mainline drivers use
 * for anything else on this SoC.
 */
static void __iomem *a3_map_reg(struct platform_device *pdev, int idx,
				const char *what)
{
	struct resource *res;

	res = platform_get_resource(pdev, IORESOURCE_MEM, idx);
	if (!res) {
		dev_err(&pdev->dev, "reg[%d] %s missing from DT\n", idx, what);
		return ERR_PTR(-ENODEV);
	}

	return devm_ioremap(&pdev->dev, res->start, resource_size(res));
}

/* ---------------------------------------------------------------- genpd ---
 *
 * VDEC/VENC as power domains.
 *
 * The vendored T1100 driver powers the decoder with dev_pm_domain_attach() and
 * pm_runtime_get_sync() on the VDEC device (vcodec_vdec_genpd_get), which is the
 * mainline model: the device tree names a power domain and the provider runs the
 * power-on sequence. We modelled these subsystems as clocks, which served our own
 * bring-up but leaves nothing for that path to attach to.
 *
 * Both interfaces are registered. The clocks stay because a3-apmixed's mux and the
 * existing tools depend on them; the domains are added for the driver. The MTCMOS
 * sequences are the same, copied from the vendor clk-mt6771-pg.c.
 *
 * Indices match the vendor subsys_id order used for the clocks: 0 DIS, 1 VDE, 2 VEN.
 */
#define A3_PD_DIS 0
#define A3_PD_VDE 1
#define A3_PD_VEN 2
#define A3_PD_NR  3

struct a3_pd {
	struct generic_pm_domain genpd;
	struct a3_scpsys *sys;
	int (*on)(struct a3_scpsys *sys, int state);
};

static int a3_pd_power_on(struct generic_pm_domain *d)
{
	struct a3_pd *pd = container_of(d, struct a3_pd, genpd);
	int ret;

	mutex_lock(&pd->sys->lock);
	ret = pd->on(pd->sys, STA_POWER_ON);
	mutex_unlock(&pd->sys->lock);

	pr_info("a3-scpsys: %s on -> %d\n", pd->genpd.name, ret);
	return ret ? -EIO : 0;
}

static int a3_pd_power_off(struct generic_pm_domain *d)
{
	struct a3_pd *pd = container_of(d, struct a3_pd, genpd);
	int ret;

	mutex_lock(&pd->sys->lock);
	ret = pd->on(pd->sys, STA_POWER_DOWN);
	mutex_unlock(&pd->sys->lock);

	return ret ? -EIO : 0;
}

static struct a3_pd a3_pds[A3_PD_NR] = {
	[A3_PD_DIS] = { .genpd = { .name = "a3-scpsys-dis" }, .on = a3_mtcmos_dis },
	[A3_PD_VDE] = { .genpd = { .name = "a3-scpsys-vde" }, .on = a3_mtcmos_vde },
	[A3_PD_VEN] = { .genpd = { .name = "a3-scpsys-ven" }, .on = a3_mtcmos_ven },
};

static struct genpd_onecell_data a3_pd_onecell = { .num_domains = A3_PD_NR };

static int a3_register_genpds(struct a3_scpsys *s)
{
	struct generic_pm_domain **domains;
	int i, ret;

	if (!of_find_property(s->dev->of_node, "#power-domain-cells", NULL)) {
		dev_info(s->dev, "no #power-domain-cells in DT, genpds skipped\n");
		return 0;
	}

	domains = devm_kcalloc(s->dev, A3_PD_NR, sizeof(*domains), GFP_KERNEL);
	if (!domains)
		return -ENOMEM;

	for (i = 0; i < A3_PD_NR; i++) {
		a3_pds[i].sys = s;
		a3_pds[i].genpd.power_on = a3_pd_power_on;
		a3_pds[i].genpd.power_off = a3_pd_power_off;
		domains[i] = &a3_pds[i].genpd;
	}

	/* 6.18 pm_genpd_init() takes a governor, not a parent domain: the second
	 * argument is struct dev_power_governor *, so passing a domain here is a type
	 * error. Parent/child linkage goes through pm_genpd_add_subdomain() after
	 * initialisation, which is also the only supported way to do it.
	 */
	pm_genpd_init(domains[A3_PD_DIS], NULL, false);
	pm_genpd_init(domains[A3_PD_VDE], NULL, false);
	pm_genpd_init(domains[A3_PD_VEN], NULL, false);

	/* VDE and VEN sit inside DIS */
	pm_genpd_add_subdomain(domains[A3_PD_DIS], domains[A3_PD_VDE]);
	pm_genpd_add_subdomain(domains[A3_PD_DIS], domains[A3_PD_VEN]);

	a3_pd_onecell.domains = domains;
	ret = of_genpd_add_provider_onecell(s->dev->of_node, &a3_pd_onecell);
	if (ret)
		return ret;

	dev_info(s->dev, "registered %d power domains (DIS, VDE, VEN)\n", A3_PD_NR);
	return 0;
}

static int a3_scpsys_probe(struct platform_device *pdev)
{
	struct a3_scpsys *s;
	struct clk_hw *hw;
	int i, ret;

	if (a3_sys)
		return -EBUSY;

	s = devm_kzalloc(&pdev->dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;

	s->dev = &pdev->dev;
	mutex_init(&s->lock);

	/*
	 * 6.18 made hws[] a flexible array member (it used to be a pointer), so
	 * the table has to be allocated rather than statically initialised.
	 */
	s->onecell = devm_kzalloc(&pdev->dev,
				  struct_size(s->onecell, hws, SCP_NR_SYSS),
				  GFP_KERNEL);
	if (!s->onecell)
		return -ENOMEM;
	s->onecell->num = SCP_NR_SYSS;

	/* Same reg order as the vendor node: clk-mt6771-pg.c:4085 get_reg(node, N) */
	s->infra = a3_map_reg(pdev, 0, "infracfg");
	if (IS_ERR(s->infra))
		return dev_err_probe(&pdev->dev, PTR_ERR(s->infra), "reg[0] infracfg\n");

	s->spm = a3_map_reg(pdev, 1, "spm");
	if (IS_ERR(s->spm))
		return dev_err_probe(&pdev->dev, PTR_ERR(s->spm), "reg[1] spm\n");

	s->smi = a3_map_reg(pdev, 5, "smi common");
	if (IS_ERR(s->smi))
		return dev_err_probe(&pdev->dev, PTR_ERR(s->smi), "reg[5] smi common\n");

	for (i = 0; i < A3_PG_NUM; i++) {
		const struct a3_pg_desc *d = &a3_pg_descs[i];
		struct a3_pg *pg;
		struct clk_init_data init = {};

		pg = devm_kzalloc(&pdev->dev, sizeof(*pg), GFP_KERNEL);
		if (!pg)
			return -ENOMEM;

		pg->sys = s;
		pg->ctrl = d->ctrl;

		init.name = d->name;
		init.ops = &a3_pg_ops;
		init.flags = CLK_SET_RATE_PARENT;
		init.parent_names = d->parent ? &d->parent : NULL;
		init.num_parents = d->parent ? 1 : 0;

		pg->hw.init = &init;
		hw = &pg->hw;

		ret = devm_clk_hw_register(&pdev->dev, hw);
		if (ret)
			return dev_err_probe(&pdev->dev, ret,
					     "register %s\n", d->name);

		s->onecell->hws[d->id] = hw;
	}

	/* ids we do not provide must be holes, not garbage pointers */
	for (i = 0; i < SCP_NR_SYSS; i++)
		if (!s->onecell->hws[i])
			s->onecell->hws[i] = ERR_PTR(-ENOENT);

	ret = devm_of_clk_add_hw_provider(&pdev->dev, of_clk_hw_onecell_get,
					  s->onecell);
	if (ret)
		return ret;

	a3_sys = s;
	platform_set_drvdata(pdev, s);

	ret = a3_register_genpds(s);
	if (ret)
		return ret;

	dev_info(&pdev->dev,
		 "MT6771 MTCMOS gates as clocks: DIS(id %d) VEN(%d) VDE(%d) MD1(%d)\n",
		 SCP_SYS_DIS, SCP_SYS_VEN, SCP_SYS_VDE, SCP_SYS_MD1);

	if (power_on_at_probe && !allow_boot_writes) {
		dev_info(&pdev->dev, "power_on_at_probe ignored, set allow_boot_writes=1 to permit\n");
	} else if (power_on_at_probe) {
		dev_info(&pdev->dev, "power_on_at_probe: bringing up DIS, VEN, VDE\n");
		ret = a3_mtcmos_dis(s, STA_POWER_ON);
		if (ret)
			dev_err(&pdev->dev, "power on DIS failed %d\n", ret);
		ret = a3_mtcmos_ven(s, STA_POWER_ON);
		if (ret)
			dev_err(&pdev->dev, "power on VEN failed %d\n", ret);
		ret = a3_mtcmos_vde(s, STA_POWER_ON);
		if (ret)
			dev_err(&pdev->dev, "power on VDE failed %d\n", ret);
		dev_info(&pdev->dev, "power_on_at_probe done, PWR_STATUS=%#x %#x\n",
			 reg_read(s->spm, SPM_PWR_STATUS),
			 reg_read(s->spm, SPM_PWR_STATUS_2ND));
	}
	return 0;
}

/*
 * Power DIS, VEN and VDE on demand. Exported so the video bring-up path can be
 * driven from userspace (debugfs in a3-gcon) without reloading modules.
 */
int a3_scpsys_power_on(void)
{
	struct a3_scpsys *s = a3_sys;
	int ret;

	if (!s)
		return -ENODEV;

	mutex_lock(&s->lock);
	/* DIS is the display's power domain and is already on at boot. Cycling it
	 * from the codec path - especially the power-off, but also re-running its
	 * MTCMOS sequence - is what turns the panel black after a decode tool exits.
	 * Only VEN and VDE are the codec's to manage. */
	ret = a3_mtcmos_ven(s, STA_POWER_ON);
	if (!ret)
		ret = a3_mtcmos_vde(s, STA_POWER_ON);
	mutex_unlock(&s->lock);

	return ret;
}
EXPORT_SYMBOL_GPL(a3_scpsys_power_on);

static const struct of_device_id a3_scpsys_of_match[] = {
	{ .compatible = "mediatek,scpsys" },
	{ .compatible = "mediatek,a3-scpsys" },
	{ }
};
MODULE_DEVICE_TABLE(of, a3_scpsys_of_match);

static struct platform_driver a3_scpsys_driver = {
	.probe = a3_scpsys_probe,
	.driver = {
		.name = "a3-scpsys",
		.of_match_table = a3_scpsys_of_match,
	},
};
module_platform_driver(a3_scpsys_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("MT6771 MTCMOS power gates exposed as clocks (vendor sequences)");
