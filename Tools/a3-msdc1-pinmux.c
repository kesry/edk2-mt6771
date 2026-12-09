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
 * 33 DAT2, 34 DAT1, all function 1. Mode lives in the GPIO bank (0x10005000),
 * pull/drive/schmitt/input-enable live in iocfg_2 (0x11E70000) - the vendor
 * tables give i_base 2 for pins 13..42, and the device tree's reg_bases list has
 * iocfg_2 as entry 2.
 *
 * Reads only unless --apply is given. Nothing here runs at boot.
 *
 *   a3-msdc1-pinmux                      dump pins 29..34 (GPIO + iocfg_2)
 *   a3-msdc1-pinmux --apply              mux them to MSDC1 and verify
 *   a3-msdc1-pinmux --apply --drv=3      ... and set 3/8 drive strength
 *   a3-msdc1-pinmux --apply --pull=up    ... and enable the pull-ups
 *   a3-msdc1-pinmux --apply --padfix     ... and set input-enable + schmitt
 *   a3-msdc1-pinmux --apply --strategy=mwr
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

/* iocfg_2: pull, drive strength, schmitt and input-enable for GPIO13..42. */
#define IOCFG2_BASE	0x11E70000UL
#define IOCFG2_SIZE	0x1000UL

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
 *   ies   iocfg_2 0x000, smt iocfg_2 0x010   (per-pin, see table)
 *   drv   iocfg_2 0x0A0/0x0B0, 3 bits
 *   pupd  iocfg_2 0x0C0: r0 = bit, r1 = bit+1, pupd = bit+2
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

static volatile uint32_t *gpio, *iocfg2;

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

	printf("\n== %s (GPIO 0x%lx / iocfg_2 0x%lx)\n", when,
	       (unsigned long)GPIO_BASE, (unsigned long)IOCFG2_BASE);
	printf("%-4s %-5s %-5s %-4s %-4s %-4s %-4s %s\n",
	       "pin", "name", "mode", "dir", "ies", "smt", "drv", "pull(r1r0/pupd)");
	for (i = 0; i < NPINS; i++) {
		const struct pin_cfg *p = &pins[i];
		unsigned int shift = ((p->pupd.off & 0x3) * 8) + p->pupd.bit;
		uint32_t raw = rd(iocfg2, p->pupd.off);
		uint32_t r0  = (raw >> shift) & 1;
		uint32_t r1  = (raw >> (shift + 1)) & 1;
		uint32_t pen = (raw >> (shift + 2)) & 1;
		const char *bias;

		/*
		 * R1R0 scheme: r1r0 = 00 disables the bias, otherwise the PUPD bit
		 * is the polarity (vendor mtk_pinconf_bias_set_pupd_r1_r0: "MTK HW
		 * PUPD bit: 1 for pull-down, 0 for pull-up") and r1r0 picks the
		 * resistance.
		 */
		if (!r0 && !r1)
			bias = "off";
		else if (pen)
			bias = "pull-down";
		else
			bias = "pull-up";

		printf("%-4u %-5s 0x%x   %u    %u    %u    %u    r0=%u r1=%u en=%u %s\n",
		       p->pin, p->name,
		       field_get(gpio, &p->mode),
		       field_get(gpio, &p->dir),
		       field_get(iocfg2, &p->ies),
		       field_get(iocfg2, &p->smt),
		       field_get(iocfg2, &p->drv),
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
	unsigned long gpio_off = GPIO_BASE, iocfg_off = IOCFG2_BASE;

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

	printf("== a3-msdc1-pinmux: GPIO 0x%lx, iocfg_2 0x%lx, %s, strategy %s\n",
	       gpio_off, iocfg_off, apply ? "APPLY" : "read only",
	       strategy_names[strat]);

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
	iocfg2 = mmap(NULL, IOCFG2_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		      iocfg_off);
	if (iocfg2 == MAP_FAILED) {
		perror("mmap iocfg_2");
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
			int used = field_apply(iocfg2, &p->drv, (uint32_t)drv, strat);

			printf("  GPIO%-3u %-5s reg 0x%03x bit %2u  -> %s (readback %u)\n",
			       p->pin, p->name, p->drv.off, p->drv.bit,
			       strategy_str(used), field_get(iocfg2, &p->drv));
		}
	}

	if (have_pull) {
		/*
		 * R1R0 scheme, encoded exactly the way the vendor driver does it
		 * (mtk_pinconf_bias_set_pupd_r1_r0), 3-bit group at p->pupd.bit:
		 *   r0 = bit, r1 = bit+1, PUPD = bit+2  (PUPD 1 = pull-down)
		 *   pull-up    r0=0 r1=1 PUPD=0
		 *   pull-down  r0=1 r1=0 PUPD=1
		 *   disable    r0=0 r1=0 PUPD=1   (r1r0 = 00 is the "off" code)
		 */
		uint32_t raw;

		if (pull == 1)
			raw = (0u << 0) | (1u << 1) | (0u << 2);
		else if (pull == 2)
			raw = (1u << 0) | (0u << 1) | (1u << 2);
		else
			raw = (0u << 0) | (0u << 1) | (1u << 2);

		printf("\npull -> %s (r1r0/pupd = 0x%x):\n",
		       pull == 1 ? "up" : pull == 2 ? "down" : "off", raw);
		for (i = 0; i < NPINS; i++) {
			const struct pin_cfg *p = &pins[i];
			int used = field_apply(iocfg2, &p->pupd, raw, strat);

			printf("  GPIO%-3u %-5s reg 0x%03x bit %2u  -> %s\n",
			       p->pin, p->name, p->pupd.off, p->pupd.bit,
			       strategy_str(used));
		}
	}

	/*
	 * Input-enable and schmitt trigger are what turns a pad into a usable
	 * bidirectional line; the vendor msdc1 pin group leaves them to LK, so
	 * this only happens with --padfix.
	 */
	if (!have_padfix)
		goto after_padfix;
	printf("\ninput-enable / schmitt for the bidirectional pads:\n");
	for (i = 0; i < NPINS; i++) {
		const struct pin_cfg *p = &pins[i];

		if (!strcmp(p->name, "CLK"))
			continue;			/* CLK is output only */
		printf("  GPIO%-3u %-5s ies -> %s, smt -> %s\n", p->pin, p->name,
		       (field_apply(iocfg2, &p->ies, 1, strat) >= 0) ? "set" : "FAILED",
		       (field_apply(iocfg2, &p->smt, 1, strat) >= 0) ? "set" : "FAILED");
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

out:
	munmap((void *)iocfg2, IOCFG2_SIZE);
	munmap((void *)gpio, GPIO_SIZE);
	close(fd);
	return 0;
}
