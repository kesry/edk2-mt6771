// SPDX-License-Identifier: GPL-2.0
/*
 * a3-pinctrl-msdc1 - put the MT6771 microSD pads into MSDC1 alternate function.
 *
 * WHY THIS EXISTS
 * ---------------
 * The SD controller is mmc1 on this board and probes fine, but no card is ever
 * detected. Android never uses the TF slot, so LK leaves GPIO29..34 in GPIO
 * mode; the board device tree carries only the vendor-format "pinctl = <0x16>"
 * phandles that mainline cannot consume, and mainline has no MT6771 pinctrl
 * driver. CLK/CMD/DAT are therefore not connected to the controller and card
 * polling times out silently.
 *
 * Userspace cannot fix this through /dev/mem: Tools/a3-msdc1-pinmux.c used
 * "0x300 + pin * 0x10" for the mode register, which is not the right address
 * (see below), so it read zeros from an undecoded hole and its writes were
 * dropped. This module owns the correct arithmetic and verifies every write
 * with a readback, so "did it take" is answered in dmesg instead of guessed.
 *
 *                                   *
 * REGISTER LAYOUT (verified against three independent sources)
 * -----------------------------------------------------------
 * The vendor tables are not "one 32-bit register per pin", they are "one 4-bit
 * field per pin, 8 fields per 32-bit register, 0x10 between registers":
 *
 *   drivers/pinctrl/mediatek/pinctrl-mt6771.c (vendor android10 tree)
 *     mt6771_pin_mode_range[] = { PIN_FIELD(0, 192, 0x300, 0x10, 0, 4) };
 *     mt6771_pin_dir_range[]  = { PIN_FIELD(0, 192, 0x0,   0x10, 0, 1) };
 *   drivers/pinctrl/mediatek/pinctrl-mtk-common-v2.c
 *     mtk_hw_pin_field_lookup():
 *       bits   = s_bit + (pin - s_pin) * x_bits;       = pin * 4
 *       offset = s_addr + x_addrs * (bits / sz_reg);   = 0x300 + (pin/8)*0x10
 *       bitpos = bits % sz_reg;                        = (pin%8)*4
 *   mainline pinctrl-mt6779.c spells the same thing out per register group:
 *     PIN_FIELD_BASE(24, 31, 0, 0x0330, 0x10, 0, 4)
 *
 * base index 0 is the GPIO bank 0x10005000: mt6771_pinctrl_data carries no
 * base_names, so the vendor core falls back to the single default name "base"
 * (pinctrl-mtk-common-v2.h: mtk_default_register_base_names[], nbase_names = 0)
 * and every PIN_FIELD/i_base=0 entry resolves to the device tree's first
 * reg_bases phandle, which is gpio@10005000. Pull/ies/smt/drive for GPIO13..42
 * sit in iocfg_2 = 0x11E70000, which is reg_bases entry 2 (i_base 2).
 *
 * HOW A FIELD IS WRITTEN
 * ----------------------
 * The bank is a write-1-set / write-1-clear register file: every 32-bit value
 * register has a set alias at +0x4 and a clear alias at +0x8, and MODE has a
 * dedicated write register at +0xC whose 4th bit per field is a modification
 * enable. This is why a naive read-modify-write of the value register can be
 * discarded without any error:
 *
 *   vendor drivers/pinctrl/mediatek/pinctrl-mtk-common-v2.c
 *     #define SET_OFFSET 0x4
 *     #define CLR_OFFSET 0x8
 *     #define MWR_OFFSET 0xC
 *     mtk_hw_set_value_race_free():   writes offset+0x4 / offset+0x8
 *     mtk_hw_set_mode_race_free():    writes (0x8 | mode) << bitpos at +0xC
 *   vendor pinctrl-mt6771.c:          .race_free_access = true
 *   firmware MediaTekPkg/Drivers/MtkGpioDxe/MtkGpioDxe.c GpioSetMode()
 *                                     writes the 3-bit mode via Set/ResetOffset
 *   firmware MT6765Pkg/Library/MtkGpioImplLib/MtkGpioImplLib.c
 *                                     .BaseAddr 0x10005000, .SetOffset 0x4,
 *                                     .ResetOffset 0x8, .ModeOffset 0x300
 *   stock wmt_drv/common_main/platform/mt6771.c consys_set_if_pinmux()
 *                                     plain RMW of 0x100053e0 / 0x100053f0
 *
 * All three write styles exist in code that runs on this silicon, so the
 * strategy is a module parameter and the default (auto) tries them in order and
 * keeps the first one whose readback verifies. dmesg then names the one that
 * worked - that is the answer to "is MODE write-protected here".
 *
 * USAGE (module only does something when told to)
 * ----------------------------------------------
 *   insmod a3-pinctrl-msdc1.ko                    # dump only, changes nothing
 *   insmod a3-pinctrl-msdc1.ko apply=1            # 6 pins -> MSDC1, verify
 *   insmod a3-pinctrl-msdc1.ko apply=1 drv=3      # + drive strength 3/8
 *   insmod a3-pinctrl-msdc1.ko apply=1 pull=1     # + pull-up (1 up, 2 down)
 *   insmod a3-pinctrl-msdc1.ko apply=1 padfix=1   # + input-enable / schmitt
 *   insmod a3-pinctrl-msdc1.ko apply=1 strategy=4 # only try MWR (+0xC)
 *   dmesg | grep a3-msdc1
 *   rmmod a3-pinctrl-msdc1
 *
 * There is no MODULE_DEVICE_TABLE and no module alias, so udev never loads it;
 * nothing runs unless someone insmods it by name.
 */
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>

#define A3_GPIO_BASE	0x10005000UL	/* "gpio" bank: mode / dir / dout / din */
#define A3_IOCFG2_BASE	0x11E70000UL	/* pull / drive / ies / smt for GPIO13..42 */
#define A3_BANK_SIZE	0x1000UL

/* Register-group aliases inside one 0x10 window (vendor mtk-common-v2.c). */
#define SET_OFFSET	0x4
#define CLR_OFFSET	0x8
#define MWR_OFFSET	0xC

#define MODE_ENABLE	0x8	/* bit3 of a mode nibble = modification enable */
#define MODE_VALUE	0x7	/* the mode itself is 3 bits */

enum strategy {
	STRAT_AUTO = 0,
	STRAT_PLAIN,		/* read-modify-write of the value register */
	STRAT_PLAIN_EN,		/* same, with the nibble's enable bit set */
	STRAT_SETCLR,		/* write-1-set / write-1-clear aliases */
	STRAT_MWR,		/* mode write register at +0xC */
	STRAT_MAX,
};

static const char *const strategy_names[STRAT_MAX] = {
	"auto", "plain", "plain-en", "setclr", "mwr",
};

struct a3_field {
	u16 off;		/* register offset inside its bank */
	u8 bit;			/* field start bit inside that register */
	u8 width;		/* field width in bits */
};

/*
 * Per-pin layout, copied from the vendor tables rather than guessed:
 *
 *   mode  0x300 + (pin/8)*0x10,  bit (pin%8)*4
 *   dir   0x000 + (pin/32)*0x10, bit pin%32
 *   ies   iocfg_2 0x000, smt iocfg_2 0x010
 *   drv   iocfg_2 0x0A0 / 0x0B0, 3 bits
 *   pupd  iocfg_2 0x0C0, 3 bits at "bit": r0 = bit, r1 = bit+1, PUPD = bit+2
 *
 * GPIO32..34 really do share one drv field, and GPIO30/32/33/34 share one
 * ies/smt field in the vendor tables (PINS_FIELD_BASE with fixed = 1). That is
 * reproduced verbatim; the dump shows what the hardware actually reports.
 */
struct a3_pin {
	const char *name;
	unsigned int pin;
	struct a3_field mode;
	struct a3_field dir;
	struct a3_field ies;
	struct a3_field smt;
	struct a3_field drv;
	struct a3_field pupd;
};

static const struct a3_pin a3_msdc1_pins[] = {
	{ "CLK",  29, { 0x330, 20, 3 }, { 0x000, 29, 1 }, { 0x000, 6, 1 },
	  { 0x010, 6, 1 }, { 0x0A0, 24, 3 }, { 0x0C0,  0, 3 } },
	{ "DAT3", 30, { 0x330, 24, 3 }, { 0x000, 30, 1 }, { 0x000, 7, 1 },
	  { 0x010, 7, 1 }, { 0x0A0, 28, 3 }, { 0x0C0,  4, 3 } },
	{ "CMD",  31, { 0x330, 28, 3 }, { 0x000, 31, 1 }, { 0x000, 8, 1 },
	  { 0x010, 8, 1 }, { 0x0B0,  0, 3 }, { 0x0C0,  8, 3 } },
	{ "DAT0", 32, { 0x340,  0, 3 }, { 0x010,  0, 1 }, { 0x000, 7, 1 },
	  { 0x010, 7, 1 }, { 0x0A0, 28, 3 }, { 0x0C0, 12, 3 } },
	{ "DAT2", 33, { 0x340,  4, 3 }, { 0x010,  1, 1 }, { 0x000, 7, 1 },
	  { 0x010, 7, 1 }, { 0x0A0, 28, 3 }, { 0x0C0, 16, 3 } },
	{ "DAT1", 34, { 0x340,  8, 3 }, { 0x010,  2, 1 }, { 0x000, 7, 1 },
	  { 0x010, 7, 1 }, { 0x0A0, 28, 3 }, { 0x0C0, 20, 3 } },
};

#define A3_NPINS ARRAY_SIZE(a3_msdc1_pins)

/* Set to 1 only when the parameter says so; 0 = dump, touch nothing. */
static unsigned int apply;
static unsigned int mode = 1;
static int drv = -1;			/* -1 = leave alone */
static int pull = -1;			/* -1 = leave, 1 = up, 2 = down, 3 = off */
static unsigned int padfix;		/* 1 = also set ies/smt on CMD/DAT */
static unsigned int strategy = STRAT_AUTO;
static unsigned int map_size = A3_BANK_SIZE;

module_param(apply, uint, 0444);
module_param(mode, uint, 0444);
module_param(drv, int, 0444);
module_param(pull, int, 0444);
module_param(padfix, uint, 0444);
module_param(strategy, uint, 0444);
module_param(map_size, uint, 0444);
MODULE_PARM_DESC(apply, "1 = write the registers (default 0: dump only)");
MODULE_PARM_DESC(mode, "MSDC1 pin function number to program (default 1)");
MODULE_PARM_DESC(drv, "drive strength raw field value 0..7 (-1 = leave alone)");
MODULE_PARM_DESC(pull, "bias for CLK/CMD/DAT: 1 up, 2 down, 3 off (-1 = leave)");
MODULE_PARM_DESC(padfix, "1 = also set input-enable and schmitt on CMD/DAT");
MODULE_PARM_DESC(strategy, "0 auto, 1 plain, 2 plain-en, 3 setclr, 4 mwr");
MODULE_PARM_DESC(map_size, "bytes to map per bank (default 0x1000)");

#define PREFIX "a3-pinctrl-msdc1: "

static u32 a3_rd(void __iomem *base, u32 off)
{
	return readl(base + (off & ~0x3U));
}

static void a3_wr(void __iomem *base, u32 off, u32 val)
{
	writel(val, base + off);
}

static u32 a3_field_get(void __iomem *base, const struct a3_field *f)
{
	unsigned int shift = (f->off & 0x3) * 8 + f->bit;
	u32 v = a3_rd(base, f->off);

	if (!f->width)
		return 0;
	return (v >> shift) & ((1U << f->width) - 1U);
}

/*
 * Write one field. Returns 0 when the readback shows the wanted value, -1 when
 * the hardware kept the old one (which is the interesting case for MODE).
 */
static int a3_field_set(void __iomem *base, const struct a3_field *f,
			u32 val, enum strategy strat)
{
	unsigned int shift = (f->off & 0x3) * 8 + f->bit;
	u32 reg = f->off & ~0x3U;
	u32 mask = ((1U << f->width) - 1U) << shift;
	u32 nib;

	if (!f->width)
		return -1;

	switch (strat) {
	case STRAT_PLAIN:
		a3_wr(base, reg, (a3_rd(base, reg) & ~mask) | ((val << shift) & mask));
		break;
	case STRAT_PLAIN_EN:
		/* value register, but the nibble carries the enable bit too */
		if (f->width != 3)
			return -1;
		mask = 0xFU << shift;
		nib = ((val & MODE_VALUE) | MODE_ENABLE) << shift;
		a3_wr(base, reg, (a3_rd(base, reg) & ~mask) | (nib & mask));
		break;
	case STRAT_SETCLR:
		/* firmware GpioSetMode() path: set alias, then clear alias */
		a3_wr(base, reg + SET_OFFSET, (val << shift) & mask);
		a3_wr(base, reg + CLR_OFFSET, ((~val) << shift) & mask);
		break;
	case STRAT_MWR:
		/* vendor mtk_hw_set_mode_race_free() path */
		if (f->width != 3)
			return -1;
		nib = ((val & MODE_VALUE) | MODE_ENABLE) << shift;
		a3_wr(base, reg + MWR_OFFSET, nib & (0xFU << shift));
		break;
	default:
		return -1;
	}

	return a3_field_get(base, f) == val ? 0 : -1;
}

/*
 * Apply a field, cascading through the write styles when strategy = auto.
 * Returns the style that stuck, STRAT_MAX when the value was already right, or
 * -1 when nothing stuck.
 */
static int a3_field_apply(void __iomem *base, const struct a3_field *f,
			  u32 val, const char *pin_name, const char *what)
{
	static const enum strategy cascade[] = {
		STRAT_PLAIN_EN, STRAT_PLAIN, STRAT_SETCLR, STRAT_MWR,
	};
	unsigned int i;

	if (!f->width)
		return -1;

	if (a3_field_get(base, f) == val) {
		pr_info(PREFIX "%s %s already 0x%x\n", pin_name, what, val);
		return STRAT_MAX;
	}

	if (strategy != STRAT_AUTO) {
		if (strategy >= STRAT_MAX) {
			pr_err(PREFIX "illegal strategy %u\n", strategy);
			return -1;
		}
		if (a3_field_set(base, f, val, (enum strategy)strategy) == 0)
			return (int)strategy;
		pr_err(PREFIX "%s %s (reg 0x%03x bit %u) did NOT take with "
		       "strategy %s, readback 0x%x\n",
		       pin_name, what, f->off, f->bit, strategy_names[strategy],
		       a3_field_get(base, f));
		return -1;
	}

	for (i = 0; i < ARRAY_SIZE(cascade); i++) {
		if (a3_field_set(base, f, val, cascade[i]) == 0) {
			pr_info(PREFIX "%s %s (reg 0x%03x bit %u) = 0x%x via %s\n",
				pin_name, what, f->off, f->bit, val,
				strategy_names[cascade[i]]);
			return (int)cascade[i];
		}
	}

	pr_err(PREFIX "%s %s (reg 0x%03x bit %u) stuck at 0x%x - no write "
	       "style worked; the field is not writable from the AP\n",
	       pin_name, what, f->off, f->bit, a3_field_get(base, f));
	return -1;
}

static void a3_dump(void __iomem *gpio, void __iomem *iocfg2, const char *when)
{
	unsigned int i;

	pr_info(PREFIX "%s: GPIO 0x%lx / iocfg_2 0x%lx\n", when,
		(unsigned long)A3_GPIO_BASE, (unsigned long)A3_IOCFG2_BASE);
	pr_info(PREFIX "pin  name  mode dir ies smt drv  pull\n");
	for (i = 0; i < A3_NPINS; i++) {
		const struct a3_pin *p = &a3_msdc1_pins[i];
		unsigned int shift = (p->pupd.off & 0x3) * 8 + p->pupd.bit;
		u32 raw = a3_rd(iocfg2, p->pupd.off);
		u32 r0 = (raw >> shift) & 1;
		u32 r1 = (raw >> (shift + 1)) & 1;
		u32 pen = (raw >> (shift + 2)) & 1;
		const char *bias;

		/* r1r0 = 00 disables the bias; else PUPD is the polarity
		 * (vendor: "MTK HW PUPD bit: 1 for pull-down, 0 for pull-up").
		 */
		if (!r0 && !r1)
			bias = "off";
		else if (pen)
			bias = "down";
		else
			bias = "up";

		pr_info(PREFIX "%-4u %-5s %u   %u   %u   %u   %u    %s (r0=%u r1=%u)\n",
			p->pin, p->name,
			a3_field_get(gpio, &p->mode),
			a3_field_get(gpio, &p->dir),
			a3_field_get(iocfg2, &p->ies),
			a3_field_get(iocfg2, &p->smt),
			a3_field_get(iocfg2, &p->drv),
			bias, r0, r1);
	}
}

static int __init a3_msdc1_init(void)
{
	void __iomem *gpio, *iocfg2;
	unsigned int i, changed = 0, failed = 0;

	if (mode > MODE_VALUE) {
		pr_err(PREFIX "mode=%u is not a 3-bit function number\n", mode);
		return -EINVAL;
	}
	if (drv > MODE_VALUE || pull > 3) {
		pr_err(PREFIX "drv=%d / pull=%d out of range\n", drv, pull);
		return -EINVAL;
	}
	if (map_size < 0x1000)
		map_size = 0x1000;

	gpio = ioremap(A3_GPIO_BASE, map_size);
	if (!gpio) {
		pr_err(PREFIX "cannot map GPIO bank 0x%lx\n",
		       (unsigned long)A3_GPIO_BASE);
		return -ENOMEM;
	}
	iocfg2 = ioremap(A3_IOCFG2_BASE, map_size);
	if (!iocfg2) {
		pr_err(PREFIX "cannot map iocfg_2 0x%lx\n",
		       (unsigned long)A3_IOCFG2_BASE);
		iounmap(gpio);
		return -ENOMEM;
	}

	pr_info(PREFIX "MT6771 GPIO 0x%lx, iocfg_2 0x%lx, %s, strategy %s\n",
		(unsigned long)A3_GPIO_BASE, (unsigned long)A3_IOCFG2_BASE,
		apply ? "APPLY" : "dump only",
		strategy < STRAT_MAX ? strategy_names[strategy] : "?");

	a3_dump(gpio, iocfg2, "before");

	if (apply) {
		for (i = 0; i < A3_NPINS; i++) {
			const struct a3_pin *p = &a3_msdc1_pins[i];
			int r = a3_field_apply(gpio, &p->mode, mode,
					       p->name, "mode");

			if (r < 0)
				failed++;
			else if (r != STRAT_MAX)	/* STRAT_MAX = already right */
				changed++;
		}

		if (drv >= 0)
			for (i = 0; i < A3_NPINS; i++) {
				const struct a3_pin *p = &a3_msdc1_pins[i];

				if (a3_field_apply(iocfg2, &p->drv, (u32)drv,
						   p->name, "drive") < 0)
					failed++;
			}

		/*
		 * R1R0 bias, encoded the way the vendor driver does it
		 * (mtk_pinconf_bias_set_pupd_r1_r0): pull-up r0=0 r1=1 PUPD=0,
		 * pull-down r0=1 r1=0 PUPD=1, off r0=0 r1=0 PUPD=1.
		 */
		if (pull >= 1 && pull <= 3) {
			u32 raw;

			if (pull == 1)
				raw = BIT(1);			/* 0b010 */
			else if (pull == 2)
				raw = BIT(0) | BIT(2);		/* 0b101 */
			else
				raw = BIT(2);			/* 0b100 */

			for (i = 0; i < A3_NPINS; i++) {
				const struct a3_pin *p = &a3_msdc1_pins[i];

				if (a3_field_apply(iocfg2, &p->pupd, raw,
						   p->name, "pull") < 0)
					failed++;
			}
		}

		/*
		 * A peripheral pad needs its input path enabled; the vendor msdc1
		 * pin group leaves IES/SMT to LK, so only touch them on request.
		 * CLK is output only and is left out.
		 */
		if (padfix)
			for (i = 0; i < A3_NPINS; i++) {
				const struct a3_pin *p = &a3_msdc1_pins[i];

				if (!strcmp(p->name, "CLK"))
					continue;
				if (a3_field_apply(iocfg2, &p->ies, 1,
						   p->name, "ies") < 0)
					failed++;
				if (a3_field_apply(iocfg2, &p->smt, 1,
						   p->name, "smt") < 0)
					failed++;
			}

		a3_dump(gpio, iocfg2, "after");

		pr_info(PREFIX "%u writes done, %u failed\n", changed, failed);
		pr_info(PREFIX "the node carries broken-cd, so mmc1 polls about "
			"once a second - look for the card in dmesg now\n");
	} else {
		pr_info(PREFIX "read only: nothing was written "
			"(apply=1 does the muxing)\n");
	}

	/*
	 * Nothing is cached across the module's life: pinctrl-a3's gpiochip owns
	 * the same registers, so an insmod with different parameters must start
	 * from what the hardware actually says, not from a saved copy.
	 */
	iounmap(iocfg2);
	iounmap(gpio);
	return 0;
}

static void __exit a3_msdc1_exit(void)
{
	/*
	 * No un-mux on unload on purpose: MSDC1 mode is what the SD controller
	 * needs to stay usable, and reverting it would break a mounted card. Use
	 * mode=0 with apply=1 to put the pads back to GPIO, or just rmmod.
	 */
	pr_info(PREFIX "unloaded (pads left as they are)\n");
}

module_init(a3_msdc1_init);
module_exit(a3_msdc1_exit);

MODULE_DESCRIPTION("OPPO A3 (MT6771) MSDC1 pad muxing with readback verification");
MODULE_LICENSE("GPL");
MODULE_AUTHOR("OPPO A3 mainline port");
