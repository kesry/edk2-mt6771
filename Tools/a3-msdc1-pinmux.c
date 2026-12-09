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
 * MT6771's pin controller sits at 0x10005000 (the "gpio" syscon bank):
 *     GPIO_MODE[pin] = base + pin * 0x10, bits [2:0] = mux function
 * so putting a pin into peripheral function is a read-modify-write of the low
 * bits. Pull and drive strength live in the iocfg banks and are left alone: the
 * defaults are adequate for card detection, and guessing that mapping is exactly
 * the kind of guess this port does not make.
 *
 * The pins (from the vendor msdc1 pin group): 29 CLK, 30 DAT3, 31 CMD, 32 DAT0,
 * 33 DAT2, 34 DAT1, all function 1.
 *
 * Reads only unless --apply is given. Nothing here runs at boot.
 *
 *   a3-msdc1-pinmux            dump the current mode of pins 29..34
 *   a3-msdc1-pinmux --apply    mux them to MSDC1 and dump the result
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define GPIO_BASE 0x10005000UL
#define GPIO_MAP_SIZE 0x1000UL
#define PIN_STRIDE 0x10UL

/*
 * Register offsets come from the vendor pin controller, not from inspection.
 * drivers/pinctrl/mediatek/pinctrl-mt6771.c (android10 branch of
 * Winkmoon/android_kernel_xinran_oppo_mt6771) says:
 *
 *     mt6771_pin_mode_range[] = { PIN_FIELD(0, 192, 0x300, 0x10, 0, 4) };
 *     mt6771_pin_dir_range[]  = { PIN_FIELD(0, 192, 0x0,   0x10, 0, 1) };
 *
 * so MODE lives at 0x300 + pin*0x10 and is four bits wide, while 0x0 + pin*0x10
 * is the direction register. The first version of this tool used 0x0 and a
 * three-bit mask: it read DIR values (which is where the misleading 5 and 6 came
 * from) and its writes never touched the mux at all.
 */
#define MODE_OFFSET 0x300UL
#define MODE_MASK 0x0FU

static const unsigned pins[] = { 29, 30, 31, 32, 33, 34 };
static const char *const pin_names[] = {
	"CLK", "DAT3", "CMD", "DAT0", "DAT2", "DAT1"
};

int main(int argc, char **argv)
{
	int apply = 0, i, fd;
	volatile uint32_t *base;
	unsigned long off;

	if (argc > 1) {
		if (!strcmp(argv[1], "--apply"))
			apply = 1;
		else {
			printf("usage: %s [--apply]\n", argv[0]);
			return 2;
		}
	}

	printf("== a3-msdc1-pinmux: GPIO base 0x%lx, %s\n", GPIO_BASE,
	       apply ? "APPLY" : "read only");

	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) {
		perror("open /dev/mem");
		return 1;
	}
	base = mmap(NULL, GPIO_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		    GPIO_BASE);
	if (base == MAP_FAILED) {
		perror("mmap GPIO");
		close(fd);
		return 1;
	}

	printf("\n%-4s %-6s %-6s %s\n", "pin", "name", "mode", "before");
	for (i = 0; i < (int)(sizeof(pins) / sizeof(pins[0])); i++)
		printf("%-4u %-6s 0x%02x   %s\n", pins[i], pin_names[i],
		       base[(MODE_OFFSET + pins[i] * PIN_STRIDE) / 4] & MODE_MASK,
		       (base[(MODE_OFFSET + pins[i] * PIN_STRIDE) / 4] & MODE_MASK) == 1 ? "already MSDC1"
								    : "not muxed");

	if (!apply) {
		printf("\nread only - pass --apply to set function 1 (MSDC1)\n");
		munmap((void *)base, GPIO_MAP_SIZE);
		close(fd);
		return 0;
	}

	for (i = 0; i < (int)(sizeof(pins) / sizeof(pins[0])); i++) {
		off = MODE_OFFSET + pins[i] * PIN_STRIDE;
		/*
		 * Word access on purpose: the first version used a byte store and the
		 * write silently did not take - the tool read back the old mode. These
		 * are 32-bit GPIO_MODE registers and this bus ignores byte writes.
		 */
		base[off / 4] = (base[off / 4] & ~MODE_MASK) | 1;
	}

	printf("\n%-4s %-6s %s\n", "pin", "name", "after");
	for (i = 0; i < (int)(sizeof(pins) / sizeof(pins[0])); i++)
		printf("%-4u %-6s 0x%02x\n", pins[i], pin_names[i],
		       base[(MODE_OFFSET + pins[i] * PIN_STRIDE) / 4] & MODE_MASK);

	munmap((void *)base, GPIO_MAP_SIZE);
	close(fd);

	/*
	 * No rescan needed: the node carries broken-cd, so the MMC core polls the
	 * bus about once a second. Just wait and look.
	 */
	printf("\nbroken-cd polls every ~1s, so wait a moment and check:\n");
	printf("  sleep 3 && dmesg | grep -i mmc1\n");
	printf("  lsblk | grep mmcblk1\n");
	return 0;
}
