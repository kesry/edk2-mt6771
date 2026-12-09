/*
 * a3-vdec-lockhw - prove the VDEC block can be powered and read.
 *
 * Why this exists: every read of 0x16020000 on this board returned zero and a
 * write did not stick, while the gcon window at 0x16000000 was perfectly
 * readable. The reason turned out to be runtime power management, not clocks:
 * the vendored driver powers VDEC only inside vcodec_lockhw(), reached through
 * pm_runtime_get_sync() -> mt_vdec_runtime_resume() -> vdec_power_on()
 * (videocodec_kernel_driver.c:1234, :818, :540). VCODEC_INC_PWR_USER does not
 * power anything, VCODEC_INITHWLOCK is empty, and the probe-time power-up sits
 * inside a disabled #ifdef KS_POWER_WORKAROUND (:249). So a block that had never
 * been powered was being read.
 *
 * The correct way in is also what the vendor HAL does: mmap the register window
 * through the driver (vcodec_mmap() remaps vma->vm_pgoff << PAGE_SHIFT, so the
 * offset is a physical address) and issue VCODEC_LOCKHW first.
 *
 * Build:  cc -O2 -o a3-vdec-lockhw a3-vdec-lockhw.c
 * Run:    sudo ./a3-vdec-lockhw
 *
 * ioctl numbers are from libvcodec_utility.so (disassembled movw/movt):
 *   VCODEC_LOCKHW   0x40044d0d
 *   VCODEC_UNLOCKHW 0x40044d33
 * and the window bounds from videocodec_kernel_driver.c:204-205
 *   VDEC_BASE_PHY 0x16000000, VDEC_REGION 0x29000
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <sys/syscall.h>

#ifndef SYS_gettid
#define SYS_gettid __NR_gettid
#endif
static long gettid_arg(void) { return syscall(SYS_gettid); }


/*
 * Non-cache buffer round trip.
 *
 * struct VAL_MEMORY_T from val_types_public.h: enough of it to ask for a buffer and
 * read back the physical address the driver hands out. The kernel side of this was
 * an empty case until now, so this call is also how we find out whether the
 * allocator works at all.
 */
#define VCODEC_ALLOC_NON_CACHE_BUFFER 0x40044d22u
#define VCODEC_FREE_NON_CACHE_BUFFER  0x40044d23u

struct val_memory {
	uint32_t u4MemSign;
	uint32_t eMemType;
	uint64_t u4MemSize;
	uint64_t pvMemVa;
	uint64_t pvMemPa;
	uint32_t eAlignment;
	uint32_t pad0;
	uint64_t pvAlignMemVa;
	uint64_t pvAlignMemPa;
	uint32_t eMemCodec;
	uint32_t i4IonShareFd;
	uint64_t pIonBufhandle;
	uint64_t tail[6];
};

#define VCODEC_LOCKHW		0x40044d0du
#define VCODEC_UNLOCKHW		0x40044d33u

#define VDEC_BASE_PHY		0x16000000u
#define VDEC_REGION		0x29000u

/* offsets inside the mapped window */
#define SYS_O			0x00000u	/* 0x16000000 */
#define MISC_O			0x20000u	/* 0x16020000 */
#define OFF_GCON		0x00000u	/* 0x16000000 */
#define OFF_MISC		0x20000u	/* 0x16020000 */
#define OFF_VLD			0x21000u	/* 0x16021000 */
#define OFF_VLD_SW_RST		0x21108u	/* VLD + 0x108, HAL ResetHW step 3/12 */

/*
 * struct VAL_HW_LOCK_T, copied field for field from
 * vendor/videocodec/include/val_types_public.h:440. The first version of this
 * tool guessed the layout and the ioctl came back -EFAULT.
 *
 * 	void *pvHandle;             handle, converted with pmem_user_v2p_video()
 * 	unsigned int u4HandleSize;
 * 	void *pvLock;
 * 	unsigned int u4TimeoutMs;
 * 	void *pvReserved;
 * 	unsigned int u4ReservedSize;
 * 	enum VAL_DRIVER_TYPE_T eDriverType;
 * 	char bSecureInst;
 *
 * The trailing padding makes the buffer larger than any variant the kernel may
 * be built with, so copy_from_user() can never run off the end of it.
 */
struct val_hw_lock {
	void *pvHandle;
	unsigned int u4HandleSize;
	unsigned int pad0;
	void *pvLock;
	unsigned int u4TimeoutMs;
	unsigned int pad1;
	void *pvReserved;
	unsigned int u4ReservedSize;
	unsigned int eDriverType;
	char bSecureInst;
	char pad2[7];
};

/* val_types_public.h:91-97: NONE=0, MP4_ENC, MP4_DEC, H263_ENC, H263_DEC,
 * H264_ENC, H264_DEC -> the decoder is 6, not 2. */
#define VAL_DRIVER_TYPE_H264_DEC	6

#define VCODEC_INITHWLOCK	0x40044d20u
#define VCODEC_SET_THREAD_ID	0x40044d24u

static void dump(const char *tag, volatile uint32_t *p, int n)
{
	int i;

	printf("%s:", tag);
	for (i = 0; i < n; i++)
		printf(" [%02x]=%08x", i * 4, p[i]);
	printf("\n");
}

/*
 * H264_HAL_ResetHW, copied from the vendor userspace library.
 *
 * Recovered by disassembling libvcodecdrv.so out of vendor.img: symbol
 * H264_HAL_ResetHW at 0x3d99c, called by H264_HAL_InitVDecHW at 0x3d948, which
 * follows it with one extra write of 0x0065ff10 to MISC+0x160. The write
 * primitives there are plain "*(base + off) = val" followed by dsb sy, and the
 * handle holds the window bases: +4 SYS (0x16000000), +8 MISC (0x16020000),
 * +12 VLD (0x16021000), +16 PP, +20 MC.
 *
 * This is the sequence that actually takes the decoder out of reset. Earlier
 * attempts wrote steps 3 and 12 in isolation, which is why they did nothing.
 */
static void hal_reset_hw(volatile uint32_t *reg, int verbose)
{
	const int SYS = 0x00000 / 4;	/* 0x16000000 */
	const int MISC = 0x20000 / 4;	/* 0x16020000 */
	const int VLD = 0x21000 / 4;	/* 0x16021000 */
	int i;

#define W_RD(base, off) reg[(base) + (off) / 4]
#define W_WR(base, off, val) do { \
		W_RD(base, off) = (val); \
		__sync_synchronize(); \
	} while (0)

	/* 1: SYS level hold */
	W_WR(SYS, 0x000, 0x1);

	/* 2: the vendor polls VLD+0xf4 bit15 up to 50000 times */
	for (i = 0; i < 50000; i++) {
		if (W_RD(VLD, 0xf4) & (1u << 15))
			break;
	}
	if (verbose)
		printf("   reset: vld+f4 after %d polls = %08x\n", i, W_RD(VLD, 0xf4));

	/* 3-11 */
	W_WR(VLD, 0x108, 0x101);
	W_WR(MISC, 0x084, 0x00000002);
	reg[MISC] = (reg[MISC] & 0xff401ff0u) | 0x00800000u;
	__sync_synchronize();
	W_WR(MISC, 0x0c8, 0x000001f7);
	W_WR(MISC, 0x0cc, 0x13e3180);
	W_WR(MISC, 0x178, 0xffffffe1);
	W_WR(MISC, 0x0f4, 0x00000000);
	W_WR(MISC, 0x084, 0x00000002);

	/* 12-14 */
	W_WR(VLD, 0x108, 0x0);
	W_WR(SYS, 0x018, 0x1);
	W_WR(MISC, 0x0ec, 0x1);

	/* H264_HAL_InitVDecHW adds this after ResetHW */
	W_WR(MISC, 0x160, 0x0065ff10);

	/* 15 */
	W_WR(MISC, 0x004, 0x00000010);

#undef W_WR
#undef W_RD
}

/*
 * Print the interrupt lines that mention the codec.
 *
 * The driver requests its IRQ from the device tree and enables it while the hardware
 * is locked, and the T1100 project found the count stayed at zero even when the IRQ
 * was registered - so the count is the evidence that separates 'the decoder never
 * raised an interrupt' from 'the interrupt went somewhere else'. Reading it here means
 * one command produces the whole picture.
 */
static void dump_codec_irqs(void)
{
	FILE *f;
	char line[512];
	int printed = 0;

	f = fopen("/proc/interrupts", "r");
	if (!f) {
		printf("== /proc/interrupts unavailable\n");
		return;
	}

	printf("== codec interrupt lines\n");
	while (fgets(line, sizeof(line), f)) {
		if (strstr(line, "vdec") || strstr(line, "VCODEC") ||
		    strstr(line, "vcodec") || strstr(line, "venc")) {
			printf("   %s", line);
			printed++;
		}
	}
	fclose(f);

	if (!printed)
		printf("   (none: the driver never registered its IRQ)\n");
}

/*
 * Preflight: what the system looks like before this tool does anything.
 *
 * When the driver did not probe, the register dump and every ioctl below are
 * meaningless and there is nothing to read from dmesg either, because pr_debug is
 * compiled out. These few reads answer the first question instead: is there a
 * /dev/Vcodec at all, which driver owns the node, and does the device tree even
 * carry the properties the driver needs.
 */
static void preflight(void)
{
	static const char *const paths[] = {
		"/sys/bus/platform/drivers/mediatek-vdec",
		"/sys/bus/platform/drivers/vcodec",
	};
	char buf[256];
	FILE *f;
	size_t i;

	printf("== preflight\n");

	f = fopen("/proc/version", "r");
	if (f) {
		if (fgets(buf, sizeof(buf), f))
			printf("   kernel: %s", buf);
		fclose(f);
	}

	if (access("/dev/Vcodec", F_OK) == 0)
		printf("   /dev/Vcodec present\n");
	else
		printf("   /dev/Vcodec MISSING - the driver did not create it\n");

	for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		if (access(paths[i], F_OK) == 0)
			printf("   driver bound at %s\n", paths[i]);
	}

	f = fopen("/proc/device-tree/vdec_gcon@16000000/clock-names", "r");
	if (f) {
		int n = (int)fread(buf, 1, sizeof(buf) - 1, f);
		int j;

		fclose(f);
		buf[n > 0 ? n : 0] = 0;
		for (j = 0; j < n; j++)
			if (!buf[j])
				buf[j] = '|';
		printf("   dt clock-names: %s\n", buf);
	} else {
		printf("   dt node vdec_gcon@16000000 not found\n");
	}

	if (access("/proc/device-tree/vdec_gcon@16000000/interrupts", F_OK) == 0)
		printf("   dt interrupts: present\n");
	else
		printf("   dt interrupts: MISSING - request_irq cannot work\n");
}
int main(void)
{
	struct val_hw_lock arg;
	volatile uint32_t *reg;
	int fd, ret;
	int locked = 0;

	preflight();

	fd = open("/dev/Vcodec", O_RDWR);
	if (fd < 0) {
		perror("open /dev/Vcodec");
		return 1;
	}

	reg = mmap(NULL, VDEC_REGION, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		   VDEC_BASE_PHY);
	if (reg == MAP_FAILED) {
		perror("mmap VDEC window");
		close(fd);
		return 1;
	}

	printf("== before LOCKHW (block is expected to be unpowered)\n");
	dump("gcon ", reg + OFF_GCON / 4, 8);
	dump("misc ", reg + OFF_MISC / 4, 8);
	/*
	 * The VLD window is deliberately NOT read here. It is the window that stalled
	 * the bus and reset the board once before: while the block has no clock, a read
	 * there can hang the interconnect, and in kernel context that is a dead machine.
	 * Nothing below needs it before the hardware is locked and powered.
	 */

	/* this is what powers the block: pm_runtime_get_sync() inside the driver */
	/*
	 * The vendor HAL tells the driver which thread owns the hardware before it
	 * locks it: libvcodec_utility.so calls VCODEC_SET_THREAD_ID from
	 * eVideoVcodecSetThreadID, and vcodec_lockhw() serialises on a wait queue
	 * whose wake-up depends on that bookkeeping.
	 */
	{
		unsigned int tid = (unsigned int)gettid_arg();
		ret = ioctl(fd, VCODEC_SET_THREAD_ID, &tid);
		printf("== ioctl(VCODEC_SET_THREAD_ID) = %d (%s)\n", ret,
		       ret ? strerror(errno) : "ok");
	}

	/* the vendor HAL initialises the HW lock first (libvcodec_utility.so) */
	ret = ioctl(fd, VCODEC_INITHWLOCK, &arg);
	printf("== ioctl(VCODEC_INITHWLOCK) = %d (%s)\n", ret,
	       ret ? strerror(errno) : "ok");

	memset(&arg, 0, sizeof(arg));
	arg.pvHandle = (void *)reg;	/* user VA of the mapped window */
	arg.u4HandleSize = VDEC_REGION;
	arg.u4TimeoutMs = 1000;
	arg.eDriverType = VAL_DRIVER_TYPE_H264_DEC;
	arg.bSecureInst = 0;
	ret = ioctl(fd, VCODEC_LOCKHW, &arg);
	/*
	 * The driver returns enum VAL_RESULT_T values, not -errno: 255 is
	 * VAL_RESULT_INVALID_ISR, which eVideoWaitEvent() produces on a timeout
	 * (val.c), so a 255 here means the HW lock wait timed out and the block was
	 * never powered - not that the call was malformed.
	 */
	printf("== ioctl(VCODEC_LOCKHW) = %d%s\n", ret,
	       ret == 0 ? " (ok)" :
	       ret == 255 ? " (VAL_RESULT_INVALID_ISR: wait timed out, block not powered)" :
	       " (unexpected)");

	/*
	 * Everything below writes registers, so it may only run when the lock actually
	 * succeeded: LOCKHW is the only path that powers the block, and writing to an
	 * unpowered window stalls the bus. If it failed, stop here - no dumps, no reset
	 * sequence, and no UNLOCKHW either, because the power-off path polls VDEC
	 * registers that are just as unresponsive.
	 */
	if (ret != 0) {
		printf("== LOCKHW failed, skipping every register access\n");
		munmap((void *)reg, VDEC_REGION);
		close(fd);
		return 2;
	}

	locked = 1;

	printf("== after LOCKHW\n");
	dump("gcon ", reg + OFF_GCON / 4, 8);
	dump("misc ", reg + OFF_MISC / 4, 8);

	/* the vendor HAL's reset sequence, steps 3 and 12 */
	printf("== VLD software reset (HAL ResetHW steps 3 and 12)\n");
	reg[OFF_VLD_SW_RST / 4] = 0x101;
	printf("   wrote 0x101 -> read %08x\n", reg[OFF_VLD_SW_RST / 4]);
	reg[OFF_VLD_SW_RST / 4] = 0x0;
	printf("   wrote 0x0   -> read %08x\n", reg[OFF_VLD_SW_RST / 4]);

	/* the vendor HAL's full reset sequence, then look at the block again */
	printf("== H264_HAL_ResetHW (vendor sequence)\n");
	hal_reset_hw(reg, 1);
	dump("misc after reset", reg + OFF_MISC / 4, 8);

	/*
	 * Non-destructive probe.
	 *
	 * An earlier version wrote 0xdeadbeef to MISC+0x000 to test accessibility. After
	 * H264_HAL_ResetHW that register is live (the device shows 0xde801ee0: clock
	 * enables, reset release and inter-module wiring), so scribbling over it wedged
	 * the block and the watchdog reset the board. Accessibility is proven just as
	 * well by re-reading the values the sequence itself wrote, and by toggling a
	 * documented field: SYS+0x018 and MISC+0x0ec were set to 1 by steps 13 and 14,
	 * and MISC+0x004 took 0x10 in step 15.
	 */
	printf("== readback of what the sequence wrote (non-destructive)\n");
	printf("   SYS+0x018   = %08x (step 13 wrote 0x1)\n", reg[(SYS_O + 0x018) / 4]);
	printf("   MISC+0x0ec  = %08x (step 14 wrote 0x1)\n", reg[(MISC_O + 0x0ec) / 4]);
	printf("   MISC+0x004  = %08x (step 15 wrote 0x10)\n", reg[(MISC_O + 0x004) / 4]);
	printf("   MISC+0x000  = %08x (step 5 masked/rebuilt this)\n", reg[MISC_O / 4]);
	{
		uint32_t v = reg[(MISC_O + 0x004) / 4];
		int alive = (v & 0x10) == 0x10;

		printf("== verdict: %s\n", alive ?
		       "BUS ALIVE - the block accepted and kept the writes" :
		       "write did not survive");
	}


	/* ask the driver for a non-cache buffer and read back its physical address */
	{
		struct val_memory mem;

		memset(&mem, 0, sizeof(mem));
		mem.u4MemSize = 1 << 20;
		ret = ioctl(fd, VCODEC_ALLOC_NON_CACHE_BUFFER, &mem);
		printf("== ioctl(ALLOC_NON_CACHE_BUFFER 1 MiB) = %d", ret);
		if (!ret)
			printf(" va=%llx pa=%llx",
			       (unsigned long long)mem.pvMemVa,
			       (unsigned long long)mem.pvMemPa);
		printf("\n");

		if (!ret) {
			ret = ioctl(fd, VCODEC_FREE_NON_CACHE_BUFFER, &mem);
			printf("== ioctl(FREE_NON_CACHE_BUFFER) = %d\n", ret);
		}
	}

	dump_codec_irqs();

	if (locked)
		ioctl(fd, VCODEC_UNLOCKHW, &arg);
	munmap((void *)reg, VDEC_REGION);
	close(fd);
	return 0;
}
