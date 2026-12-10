/*
 * a3-msdc1-pinmux - put the microSD pins into MSDC1 alternate function.
 *
 * The SD controller on this board probes fine and registers as mmc1, but no card
 * is ever seen: the device tree has no standard pinctrl-0 for msdc@11240000, only
 * the vendor-format "pinctl = <0x16>" phandles that mainline cannot consume, and
 * mainline has no driver for "mediatek,mt6771-pinctrl". Android never uses the
 * TF slot, so the bootloader never muxed these pins either - they are still GPIO
 * mode, which leaves CLK/CMD/DAT disconnected and makes card polling time out
 * silently.
 *
 * ---------------------------------------------------------------------------
 * WHY THE PREVIOUS VERSION OF THIS TOOL COULD NOT WORK
 * ---------------------------------------------------------------------------
 * It used  mode_reg = 0x300 + pin * 0x10, i.e. 0x4D0 for GPIO29 and 0x520 for
 * GPIO34. That is not where the mode of those pins lives, and the addresses are
 * not even inside the implemented mode register block (pins 0..192 occupy
 * 0x300..0x48F), so the reads returned 0x00000000 and the writes went to a hole
 * in the peripheral address space and were dropped without an abort. "Reads
 * fine, writes silently vanish" is exactly what an undecoded address looks like.
 *
 * The vendor tables do not mean "one 32-bit register per pin", they mean "one
 * 4-bit field per pin, 8 fields per 32-bit register, 0x10 between registers":
 *
 *   drivers/pinctrl/mediatek/pinctrl-mt6771.c (android10, Winkmoon tree)
 *     mt6771_pin_mode_range[] = { PIN_FIELD(0, 192, 0x300, 0x10, 0, 4) };
 *   drivers/pinctrl/mediatek/pinctrl-mtk-common-v2.c, mtk_hw_pin_field_lookup()
 *     bits    = s_bit + (pin - s_pin) * x_bits;      -> pin * 4
 *     offset  = s_addr + x_addrs * (bits / sz_reg);  -> 0x300 + (pin/8)*0x10
 *     bitpos  = bits % sz_reg;                       -> (pin%8)*4
 *
 * The same arithmetic is used by the connectivity port for GPIO113-121 (see
 * docs/kernel-6.18.md) and by the firmware:
 *   Silicon/MediaTek/MT6765Pkg/Library/MtkGpioImplLib/MtkGpioImplLib.c
 *     .ModeOffset = 0x300, .SetOffset = 0x4, .ResetOffset = 0x8, .MaxPin = 179
 *
 * Verified against the upstream MTK driver pinctrl-mt6779.c, which spells the
 * same thing out one register group at a time, e.g.
 *   PIN_FIELD_BASE(24, 31, 0, 0x0330, 0x10, 0, 4)   -> 8 pins per 0x330.
 *
 * ---------------------------------------------------------------------------
 * HOW A FIELD IS WRITTEN
 * ---------------------------------------------------------------------------
 * MT6771's GPIO/IOCFG banks are "write-1-set / write-1-clear" register groups:
 * every 32-bit register is followed by a set alias at +0x4 and a clear alias at
 * +0x8, and MODE additionally has a write register at +0xC whose 4th bit per
 * field is a modification-enable. Evidence:
 *
 *   compat layer, drivers/pinctrl/mediatek/pinctrl-mtk-common-v2.c (vendor)
 *     #define SET_OFFSET 0x4 / CLR_OFFSET 0x8 / MWR_OFFSET 0xC
 *     mtk_hw_set_value_race_free()      -> writes offset+0x4 / offset+0x8
 *     mtk_hw_set_mode_race_free()       -> writes (0x8 | mode) << bit at +0xC
 *     mt6771_data.race_free_access = true  (pinctrl-mt6771.c)
 *   firmware GpioSetMode() in MediaTekPkg/Drivers/MtkGpioDxe/MtkGpioDxe.c
 *     writes the 3-bit mode through SetOffset/ResetOffset at the mode address.
 *   stock wmt_drv mt6771.c consys_set_if_pinmux() does a plain read-modify-write
 *     of 0x100053e0 / 0x100053f0 for GPIO113-121.
 *
 * All three are plausible on this silicon and only the board can say which one
 * the block actually honours, so --strategy picks one and the default (auto)
 * tries them in turn and verifies the readback after each. The run prints which
 * strategy stuck - that answer is worth having either way.
 *
 * ---------------------------------------------------------------------------
 * The pins (from the vendor msdc1 pin group): 29 CLK, 30 DAT3, 31 CMD, 32 DAT0,
 * 33 DAT2, 34 DAT1, all function 1. Mode lives in the GPIO bank (0x10005000);
 * pull/drive/schmitt/input-enable live in an *iocfg* bank, and which one is
 * decided by the i_base number in the vendor tables, which is an INDEX into the
 * pinctrl node's reg_bases list - not the number in the bank's name.
 *
 * ---------------------------------------------------------------------------
 * WHY THE PAD BANK IS 0x11E80000 AND NOT 0x11E70000
 * ---------------------------------------------------------------------------
 * The old version of this tool read the vendor comment at the top of
 * pinctrl-mt6771.c, saw "iocfg_2:0x11E70000", saw i_base 2 in the tables for
 * pins 13..34 and concluded that i_base 2 means the bank called iocfg_2. It does
 * not: i_base is positional. From the phone's own vendor device tree
 * (Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb, node /1000b000.pinctrl):
 *
 *   reg_bases = <&gpio>, <&iocfg_0>, <&iocfg_1>, <&iocfg_2>, <&iocfg_3>,
 *               <&iocfg_4>, <&iocfg_5>, <&iocfg_6>, <&iocfg_7>;
 *
 * expanded in order that is
 *
 *   [0] gpio     0x10005000   [3] iocfg_2  0x11E70000   [6] iocfg_5  0x11D20000
 *   [1] iocfg_0  0x11F20000   [4] iocfg_3  0x11E90000   [7] iocfg_6  0x11C50000
 *   [2] iocfg_1  0x11E80000   [5] iocfg_4  0x11D30000   [8] iocfg_7  0x11F30000
 *
 * The driver indexes that array with i_base (drivers/pinctrl/mediatek/
 * pinctrl-mtk-common-v2.c: pfd->index = c->i_base, then base[index]), and the
 * vendor tables give i_base 2 for every field of pins 29..34:
 *
 *   mt6771_pin_ies_range[]   PIN_FIELD_BASE(29, 29, 2, 0x000, 0x10, 6, 1) ...
 *   mt6771_pin_smt_range[]   PIN_FIELD_BASE(29, 29, 2, 0x010, 0x10, 6, 1) ...
 *   mt6771_pin_drv_range[]   PIN_FIELD_BASE(29, 29, 2, 0x0A0, 0x10, 24, 3) ...
 *   mt6771_pin_pupd_range[]  PIN_FIELD_BASE(29, 29, 2, 0x0C0, 0x10, 2, 1) ...
 *
 * so the SD pads are in entry [2] = **0x11E80000** (iocfg_1). Writing
 * 0x11E70000 instead (iocfg_2 = i_base 3 = pins 35..49) is why the earlier
 * --drv/--pull runs "worked" (the values read back from the wrong bank, it is a
 * normal R/W register block) and changed nothing: the real SD pads were never
 * touched, so IES stayed 0 on CMD/DAT and the controller read a dead line on
 * every response - which is exactly one MSDC_INT_RSPCRCERR per command.
 *
 * Independent confirmation of the same indexing: the eMMC pads 122..133 are
 * i_base 8 in those tables, i.e. 0x11F30000, which is what msdc_a3_emmc_pads()
 * in mtk-sd.c ioremaps and the pins that actually had to be fixed for HS400.
 *
 * Reads only unless --apply is given. Nothing here runs at boot.
 *
 *   a3-msdc1-pinmux                      dump pins 29..34 (GPIO + pad bank)
 *   a3-msdc1-pinmux --apply              mux them to MSDC1 and verify
 *   a3-msdc1-pinmux --apply --drv=3      ... and set 3/8 drive strength
 *   a3-msdc1-pinmux --apply --pull=up    ... and enable the pull-ups
 *   a3-msdc1-pinmux --apply --padfix     ... and set input-enable + schmitt
 *   a3-msdc1-pinmux --apply --padfix --drv=3 --pull=up --strategy=mwr
 *                                        ^ the one-shot bring-up for the SD slot
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define GPIO_BASE	0x10005000UL	/* "gpio" bank: MODE / DIR / DOUT / DIN */
#define GPIO_SIZE	0x1000UL

/*
 * Pad bank for GPIO29..34: reg_bases entry [2] = iocfg_1 (see the header
 * comment). Everything below (ies/smt at 0x000/0x010, drv at 0x0A0/0x0B0,
 * pull at 0x0C0) is an offset *inside* this bank, taken verbatim from the
 * vendor "i_base 2" rows.
 */
#define IOCFG_BASE	0x11E80000UL	/* iocfg_1, reg_bases[2] */
#define IOCFG_SIZE	0x1000UL

/* Register-group aliases inside one 0x10 window (vendor mtk-common-v2.c). */
#define SET_OFFSET	0x4
#define CLR_OFFSET	0x8
#define MWR_OFFSET	0xC

#define MODE_ENABLE_BIT	0x8	/* bit3 of a mode nibble = modification enable */
#define MODE_VALUE_MASK	0x7	/* mode itself is 3 bits */

enum strategy {
	STRAT_AUTO = 0,
	STRAT_PLAIN,		/* plain read-modify-write of the value register */
	STRAT_PLAIN_EN,		/* same, with the mode nibble's enable bit set */
	STRAT_SETCLR,		/* write-1-set / write-1-clear aliases */
	STRAT_MWR,		/* mode write register at +0xC (enable bit required) */
};

static const char *const strategy_names[] = {
	"auto", "plain", "plain-en", "setclr", "mwr",
};

struct field {
	unsigned int off;	/* register offset inside its bank */
	unsigned int bit;	/* field start bit inside that register */
	unsigned int width;	/* field width in bits */
};

/*
 * Per-pin layout, straight from the vendor tables:
 *
 *   mode  0x300 + (pin/8)*0x10, bit (pin%8)*4, 3 bits
 *   dir   0x000 + (pin/32)*0x10, bit pin%32, 1 bit
 *   ies   iocfg_1 0x000, smt iocfg_1 0x010   (per-pin, see table)
 *   drv   iocfg_1 0x0A0/0x0B0, 3 bits
 *   pupd  iocfg_1 0x0C0: r0 = bit, r1 = bit+1, pupd = bit+2
 *
 * GPIO32..34 share one drv field and GPIO30/32/33/34 share one ies/smt field in
 * the vendor tables (PINS_FIELD_BASE with fixed=1); that is reproduced verbatim
 * rather than guessed, and the IOCFG_2 dump prints what is actually there.
 */
struct pin_cfg {
	const char *name;
	unsigned int pin;
	struct field mode;
	struct field dir;
	struct field ies;
	struct field smt;
	struct field drv;
	struct field pupd;	/* bit is the r0 bit; r1 = +1, pupd-en = +2 */
};

static const struct pin_cfg pins[] = {
	{ "CLK",  29, { 0x330, 20, 3 }, { 0x000, 29, 1 }, { 0x000, 6, 1 }, { 0x010, 6, 1 }, { 0x0A0, 24, 3 }, { 0x0C0,  0, 3 } },
	{ "DAT3", 30, { 0x330, 24, 3 }, { 0x000, 30, 1 }, { 0x000, 7, 1 }, { 0x010, 7, 1 }, { 0x0A0, 28, 3 }, { 0x0C0,  4, 3 } },
	{ "CMD",  31, { 0x330, 28, 3 }, { 0x000, 31, 1 }, { 0x000, 8, 1 }, { 0x010, 8, 1 }, { 0x0B0,  0, 3 }, { 0x0C0,  8, 3 } },
	{ "DAT0", 32, { 0x340,  0, 3 }, { 0x010,  0, 1 }, { 0x000, 7, 1 }, { 0x010, 7, 1 }, { 0x0A0, 28, 3 }, { 0x0C0, 12, 3 } },
	{ "DAT2", 33, { 0x340,  4, 3 }, { 0x010,  1, 1 }, { 0x000, 7, 1 }, { 0x010, 7, 1 }, { 0x0A0, 28, 3 }, { 0x0C0, 16, 3 } },
	{ "DAT1", 34, { 0x340,  8, 3 }, { 0x010,  2, 1 }, { 0x000, 7, 1 }, { 0x010, 7, 1 }, { 0x0A0, 28, 3 }, { 0x0C0, 20, 3 } },
};

#define NPINS (sizeof(pins) / sizeof(pins[0]))

static volatile uint32_t *gpio, *iocfg;

static uint32_t rd(volatile uint32_t *base, unsigned int off)
{
	return base[(off & ~0x3U) / 4];
}

static void wr(volatile uint32_t *base, unsigned int off, uint32_t val)
{
	base[(off & ~0x3U) / 4] = val;
}

static uint32_t field_get(volatile uint32_t *base, const struct field *f)
{
	uint32_t v = rd(base, f->off);
	unsigned int shift = (f->off & 0x3) * 8 + f->bit;

	if (!f->width)
		return 0;
	return (v >> shift) & ((1U << f->width) - 1U);
}

/*
 * Write one field. Returns 0 if the readback matches, -1 if the hardware kept
 * its old value (which is the interesting case for MODE on this board).
 */
static int field_set(volatile uint32_t *base, const struct field *f,
		     uint32_t val, enum strategy strat)
{
	unsigned int shift = (f->off & 0x3) * 8 + f->bit;
	unsigned int reg = f->off & ~0x3U;
	uint32_t expect = val;			/* what the value register must show */
	uint32_t mask = ((1U << f->width) - 1U) << shift;
	uint32_t v;

	if (!f->width)
		return -1;

	switch (strat) {
	case STRAT_PLAIN:
		wr(base, reg, (rd(base, reg) & ~mask) | ((val << shift) & mask));
		break;
	case STRAT_PLAIN_EN:
		/* mode nibble: bits[2:0] = mode, bit3 = modification enable */
		if (f->width != 3)
			return -1;
		mask = 0xFU << shift;
		v = ((val & MODE_VALUE_MASK) | MODE_ENABLE_BIT) << shift;
		wr(base, reg, (rd(base, reg) & ~mask) | (v & mask));
		break;
	case STRAT_SETCLR:
		wr(base, reg + SET_OFFSET, (val << shift) & mask);
		wr(base, reg + CLR_OFFSET, ((~val) << shift) & mask);
		break;
	case STRAT_MWR:
		if (f->width != 3)
			return -1;
		v = ((val & MODE_VALUE_MASK) | MODE_ENABLE_BIT) << shift;
		wr(base, reg + MWR_OFFSET, v & (0xFU << shift));
		break;
	default:
		return -1;
	}

	/* Readback through the value register: the only thing that counts. */
	return field_get(base, f) == expect ? 0 : -1;
}

/*
 * Apply a field, cascading through the strategies when asked to. Returns the
 * strategy that stuck, or -1 when none did.
 */
static int field_apply(volatile uint32_t *base, const struct field *f,
		       uint32_t val, enum strategy strat)
{
	static const enum strategy auto_cascade[] = {
		STRAT_PLAIN_EN, STRAT_PLAIN, STRAT_SETCLR, STRAT_MWR,
	};
	unsigned int i;

	if (!f->width)
		return -1;
	if (field_get(base, f) == val)
		return STRAT_AUTO;	/* already right, nothing written */

	if (strat != STRAT_AUTO)
		return field_set(base, f, val, strat) == 0 ? (int)strat : -1;

	for (i = 0; i < sizeof(auto_cascade) / sizeof(auto_cascade[0]); i++)
		if (field_set(base, f, val, auto_cascade[i]) == 0)
			return (int)auto_cascade[i];
	return -1;
}

static const char *strategy_str(int s)
{
	if (s == STRAT_AUTO)
		return "unchanged";
	if (s < 0 || s > STRAT_MWR)
		return "FAILED";
	return strategy_names[s];
}

static void dump(const char *when)
{
	unsigned int i;

	printf("\n== %s (GPIO 0x%lx / iocfg_1 0x%lx)\n", when,
	       (unsigned long)GPIO_BASE, (unsigned long)IOCFG_BASE);
	printf("%-4s %-5s %-5s %-4s %-4s %-4s %-4s %s\n",
	       "pin", "name", "mode", "dir", "ies", "smt", "drv", "pull(r1r0/pupd)");
	for (i = 0; i < NPINS; i++) {
		const struct pin_cfg *p = &pins[i];
		unsigned int shift = ((p->pupd.off & 0x3) * 8) + p->pupd.bit;
		uint32_t raw = rd(iocfg, p->pupd.off);
		uint32_t r0  = (raw >> shift) & 1;
		uint32_t r1  = (raw >> (shift + 1)) & 1;
		uint32_t pen = (raw >> (shift + 2)) & 1;
		const char *bias;

		/*
		 * R1R0/PUPD scheme, one 3-bit group per pin (bit = R0, bit+1 = R1,
		 * bit+2 = PUPD). Vendor comment (msdc_cust.c, MSDC0/1 pin config):
		 *
		 *   PUPD/R1/R0
		 *   0/0/0: High-Z              1/0/0: High-Z
		 *   0/1/0: Pull-up   50K       1/1/0: Pull-down 50K
		 *   0/0/1: Pull-up   10K       1/0/1: Pull-down 10K
		 *   0/1/1: Pull-up   8K        1/1/1: Pull-down 8K
		 *
		 * i.e. R1 = 50K switch, R0 = 10K switch, PUPD = polarity
		 * (1 = pull-down, 0 = pull-up); R1R0 = 00 disables the bias.
		 * This matches mtk_pinconf_bias_set_pupd_r1_r0() in the vendor
		 * pinctrl driver ("MTK HW PUPD bit: 1 for pull-down, 0 for pull-up").
		 */
		if (!r0 && !r1)
			bias = "off (High-Z)";
		else if (pen)
			bias = (r0 && r1) ? "pull-down 8K" :
			       r1 ? "pull-down 50K" : "pull-down 10K";
		else
			bias = (r0 && r1) ? "pull-up 8K" :
			       r1 ? "pull-up 50K" : "pull-up 10K";

		printf("%-4u %-5s 0x%x   %u    %u    %u    %u    r0=%u r1=%u en=%u %s\n",
		       p->pin, p->name,
		       field_get(gpio, &p->mode),
		       field_get(gpio, &p->dir),
		       field_get(iocfg, &p->ies),
		       field_get(iocfg, &p->smt),
		       field_get(iocfg, &p->drv),
		       r0, r1, pen, bias);
	}
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"usage: %s [--apply] [--strategy=auto|plain|plain-en|setclr|mwr]\n"
		"          [--mode=0..7] [--drv=0..7] [--pull=up|down|off] [--padfix]\n"
		"\n"
		"  --apply      actually write (default: dump only)\n"
		"  --mode       MSDC1 function number to program (default 1)\n"
		"  --drv        drive strength raw field value 0..7 (default: leave)\n"
		"  --pull       R1R0 bias for CLK/CMD/DAT (default: leave)\n"
		"  --padfix     also set input-enable + schmitt on CMD/DAT\n",
		prog);
}

int main(int argc, char **argv)
{
	int apply = 0, i, fd, have_drv = 0, have_pull = 0, have_padfix = 0;
	int mode = 1, drv = 0, pull = 0;	/* pull: 1 up, 2 down, 3 off */
	enum strategy strat = STRAT_AUTO;
	unsigned long gpio_off = GPIO_BASE, iocfg_off = IOCFG_BASE;

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (!strcmp(a, "--apply")) {
			apply = 1;
		} else if (!strncmp(a, "--strategy=", 11)) {
			const char *s = a + 11;
			int k, found = 0;

			for (k = 0; k <= STRAT_MWR; k++)
				if (!strcmp(s, strategy_names[k])) {
					strat = (enum strategy)k;
					found = 1;
				}
			if (!found) {
				fprintf(stderr, "unknown strategy '%s'\n", s);
				return 2;
			}
		} else if (!strncmp(a, "--mode=", 7)) {
			mode = (int)strtol(a + 7, NULL, 0);
		} else if (!strncmp(a, "--drv=", 6)) {
			drv = (int)strtol(a + 6, NULL, 0);
			have_drv = 1;
		} else if (!strcmp(a, "--padfix")) {
			have_padfix = 1;
		} else if (!strncmp(a, "--pull=", 7)) {
			const char *s = a + 7;

			if (!strcmp(s, "up"))
				pull = 1;
			else if (!strcmp(s, "down"))
				pull = 2;
			else if (!strcmp(s, "off"))
				pull = 3;
			else {
				fprintf(stderr, "unknown pull '%s'\n", s);
				return 2;
			}
			have_pull = 1;
		} else {
			usage(argv[0]);
			return 2;
		}
	}
	if (mode < 0 || mode > 7 || drv < 0 || drv > 7) {
		usage(argv[0]);
		return 2;
	}

	printf("== a3-msdc1-pinmux: GPIO 0x%lx, iocfg_1 0x%lx, %s, strategy %s\n",
	       gpio_off, iocfg_off, apply ? "APPLY" : "read only",
	       strategy_names[strat]);
	printf("   pads GPIO29..34 are reg_bases[2] = iocfg_1 0x11E80000; earlier\n"
	       "   versions of this tool programmed 0x11E70000 (i_base 3, pins 35..49)\n"
	       "   and therefore never touched them. A reboot clears those stray writes.\n");

	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		perror("open /dev/mem");
		return 1;
	}
	gpio = mmap(NULL, GPIO_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, gpio_off);
	if (gpio == MAP_FAILED) {
		perror("mmap GPIO");
		close(fd);
		return 1;
	}
	iocfg = mmap(NULL, IOCFG_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		      iocfg_off);
	if (iocfg == MAP_FAILED) {
		perror("mmap iocfg_1");
		munmap((void *)gpio, GPIO_SIZE);
		close(fd);
		return 1;
	}

	dump("before");

	if (!apply) {
		printf("\nread only - pass --apply to program function %d (MSDC1)\n", mode);
		goto out;
	}

	printf("\nmode -> MSDC1 (function %d) at 0x300 + (pin/8)*0x10, bit (pin%%8)*4:\n",
	       mode);
	for (i = 0; i < NPINS; i++) {
		const struct pin_cfg *p = &pins[i];
		int used = field_apply(gpio, &p->mode, (uint32_t)mode, strat);

		printf("  GPIO%-3u %-5s reg 0x%03x bit %2u  -> %s (readback 0x%x)\n",
		       p->pin, p->name, p->mode.off, p->mode.bit,
		       strategy_str(used), field_get(gpio, &p->mode));
	}

	if (have_drv) {
		printf("\ndrive strength -> %d:\n", drv);
		for (i = 0; i < NPINS; i++) {
			const struct pin_cfg *p = &pins[i];
			int used = field_apply(iocfg, &p->drv, (uint32_t)drv, strat);

			printf("  GPIO%-3u %-5s reg 0x%03x bit %2u  -> %s (readback %u)\n",
			       p->pin, p->name, p->drv.off, p->drv.bit,
			       strategy_str(used), field_get(iocfg, &p->drv));
		}
	}

	if (have_pull) {
		/*
		 * R1R0/PUPD scheme, 3-bit group at p->pupd.bit (bit = R0, bit+1 = R1,
		 * bit+2 = PUPD). Vendor mt6771 msdc_pin_config_by_id(1, ...) programs
		 * the whole MSDC1_PUPD0 register (0x11E80000 + 0xC0) in one shot
		 * (msdc_cust.c:1036-1079, msdc_cust.h MSDC1_PU_*/PD_*):
		 *
		 *   PULL_UP   -> 0x222226: CLK = 50K pull-DOWN (6), CMD/DAT* = 50K pull-UP (2)
		 *   PULL_DOWN -> 0x666666: all six pads = 50K pull-DOWN (6)
		 *   PULL_NONE -> 0x000000: all High-Z (0)
		 *
		 * The old --pull applied a single value to every pad, so CLK was pulled
		 * up where the vendor pulls it down, and pull-down used the 10K code.
		 * The polarity itself was already right: PUPD=0 is pull-up.
		 */
		static const uint32_t PU_50K = 2, PD_50K = 6, OFF = 0;

		printf("\npull -> %s (vendor MSDC1_PUPD0: CLK = %u, CMD/DAT = %u):\n",
		       pull == 1 ? "up" : pull == 2 ? "down" : "off",
		       (pull == 1) ? PD_50K : (pull == 2) ? PD_50K : OFF,
		       (pull == 1) ? PU_50K : (pull == 2) ? PD_50K : OFF);
		for (i = 0; i < NPINS; i++) {
			const struct pin_cfg *p = &pins[i];
			uint32_t raw;

			if (pull == 1 && p->pin == 29)
				raw = PD_50K;	/* CLK: keep it low when idle */
			else if (pull == 1)
				raw = PU_50K;	/* CMD/DAT: 50K pull-up */
			else if (pull == 2)
				raw = PD_50K;
			else
				raw = OFF;

			printf("  GPIO%-3u %-5s reg 0x%03x bit %2u  -> %s (0x%x)\n",
			       p->pin, p->name, p->pupd.off, p->pupd.bit,
			       strategy_str(field_apply(iocfg, &p->pupd, raw, strat)),
			       raw);
		}
	}

	/*
	 * Input-enable and schmitt trigger are what turns a pad into a usable
	 * bidirectional line.
	 *
	 * IES is the one that cannot be left out here: with IES = 0 the pad's
	 * input buffer is off, the controller reads a constant level on CMD/DAT
	 * instead of the card's answer, and MSDC reports one
	 * MSDC_INT_RSPCRCERR per command (mtk-sd.c turns that into
	 * REQ_CMD_EIO, "host->error=0x1"). CMD0, which has no response, is the
	 * only command that then succeeds - which is the signature we saw.
	 *
	 * CLK is driven by the host, so its IES does not matter for the response
	 * path, but the vendor runs msdc_set_smt(host, 1) over the whole group,
	 * so set both here for all six pins.
	 */
	if (!have_padfix)
		goto after_padfix;
	printf("\ninput-enable (IES) / schmitt trigger (SMT) -> 1:\n");
	for (i = 0; i < NPINS; i++) {
		const struct pin_cfg *p = &pins[i];

		printf("  GPIO%-3u %-5s ies -> %s, smt -> %s\n", p->pin, p->name,
		       (field_apply(iocfg, &p->ies, 1, strat) >= 0) ? "set" : "FAILED",
		       (field_apply(iocfg, &p->smt, 1, strat) >= 0) ? "set" : "FAILED");
	}

after_padfix:

	dump("after");

	/*
	 * No rescan needed: the node carries broken-cd, so the MMC core polls the
	 * bus about once a second. Just wait and look.
	 */
	printf("\nbroken-cd polls every ~1s, so wait a moment and check:\n");
	printf("  sleep 3 && dmesg | grep -iE 'mmc1|mmcblk1'\n");
	printf("  lsblk | grep mmcblk1\n");
	printf("\nread-only MSDC1 controller state (mtk-sd.c register offsets):\n");
	printf("  busybox devmem 0x11240000 32   # MSDC_CFG  bit7 CKSTB=1, bit1 CKPDN\n"
	       "                                 #   bits21:20 CKMOD, bits19:8 CKDIV\n"
	       "  busybox devmem 0x11240008 32   # MSDC_PS   bit24 CMD, bits23:16 DAT7..0\n"
	       "  busybox devmem 0x1124000c 32   # MSDC_INT  bit10 RSPCRCERR, bit8 CMDRDY\n"
	       "  busybox devmem 0x11240004 32   # MSDC_IOCON (response sample edge)\n"
	       "  busybox devmem 0x112400f0 32   # MSDC_PAD_TUNE0\n");
	printf("With the card idle CMD (bit24) and the DAT lines should read 1 through\n"
	       "the pad pull-ups - a 0 there means the pad input path is still off.\n");

out:
	munmap((void *)iocfg, IOCFG_SIZE);
	munmap((void *)gpio, GPIO_SIZE);
	close(fd);
	return 0;
}
