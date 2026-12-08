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

#define VCODEC_LOCKHW		0x40044d0du
#define VCODEC_UNLOCKHW		0x40044d33u

#define VDEC_BASE_PHY		0x16000000u
#define VDEC_REGION		0x29000u

/* offsets inside the mapped window */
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

int main(void)
{
	struct val_hw_lock arg;
	volatile uint32_t *reg;
	int fd, ret;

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
	dump("vld  ", reg + OFF_VLD / 4, 8);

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

	printf("== after LOCKHW\n");
	dump("gcon ", reg + OFF_GCON / 4, 8);
	dump("misc ", reg + OFF_MISC / 4, 8);
	dump("vld  ", reg + OFF_VLD / 4, 8);

	/* the vendor HAL's reset sequence, steps 3 and 12 */
	printf("== VLD software reset (HAL ResetHW steps 3 and 12)\n");
	reg[OFF_VLD_SW_RST / 4] = 0x101;
	printf("   wrote 0x101 -> read %08x\n", reg[OFF_VLD_SW_RST / 4]);
	reg[OFF_VLD_SW_RST / 4] = 0x0;
	printf("   wrote 0x0   -> read %08x\n", reg[OFF_VLD_SW_RST / 4]);

	/* write/readback probe on the main block: proves whether it is accessible */
	printf("== main block write/readback\n");
	reg[OFF_MISC / 4] = 0xdeadbeef;
	printf("   wrote 0xdeadbeef -> read %08x %s\n", reg[OFF_MISC / 4],
	       reg[OFF_MISC / 4] == 0xdeadbeef ? "(BUS ALIVE)" : "(write lost)");

	ioctl(fd, VCODEC_UNLOCKHW, &arg);
	munmap((void *)reg, VDEC_REGION);
	close(fd);
	return 0;
}
