/*
 * a3vdec32 - exercise the 32-bit codec ioctl path.
 *
 * Why a 32-bit program: the vendor decoder stack is ELF32 ARM only, so the userspace
 * phase has to run 32-bit processes, and every ioctl then goes through the driver's
 * compat handler instead of the 64-bit one. That handler is a different code path -
 * it converts each structure field by field and uses a compatibility shim for
 * compat_alloc_user_space(), which was removed from the kernel in 5.17 and is
 * restored here as a pointer into the syscall stack. None of that has ever executed.
 *
 * This program deliberately uses no vendor library: it allocates a non-cache buffer,
 * maps it by physical address, writes through it and frees it. If it works, the
 * compat path, the allocator and mmap are all sound and the vendor libraries have a
 * foundation to sit on. If it fails, the error names the layer.
 *
 * Build: arm-linux-gnueabihf-gcc -O2 -Wall -o a3vdec32 a3vdec32.c
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define MFV_IOC_MAGIC			'M'
#define VCODEC_ALLOC_NON_CACHE_BUFFER	_IOW(MFV_IOC_MAGIC, 0x22, unsigned int)
#define VCODEC_FREE_NON_CACHE_BUFFER	_IOW(MFV_IOC_MAGIC, 0x23, unsigned int)
#define VCODEC_LOCKHW			_IOW(MFV_IOC_MAGIC, 0x0d, unsigned int)
#define VCODEC_UNLOCKHW			_IOW(MFV_IOC_MAGIC, 0x33, unsigned int)
#define VCODEC_SET_THREAD_ID		_IOW(MFV_IOC_MAGIC, 0x24, unsigned int)

/*
 * 32-bit layout of VAL_MEMORY_T: the kernel's compat handler converts from this to the
 * 64-bit one, so the fields have to be where the vendor's 32-bit structure puts them.
 * Pointers are 4 bytes here, which is the whole reason the two paths differ.
 */
/*
 * Must match the driver's COMPAT_VAL_MEMORY_T field for field, in this order:
 * eMemType, u4MemSize, pvMemVa, pvMemPa, eAlignment, pvAlignMemVa, pvAlignMemPa,
 * eMemCodec, i4IonShareFd, pIonBufhandle, pvReserved, u4ReservedSize.
 *
 * The first version put a u4MemSign first and padded the tail, which shifted
 * every field: the compat handler read u4MemSize from offset 4 - where this struct
 * had eMemType (zero) - so the allocator got a zero size and returned -EINVAL.
 */
struct val_memory32 {
	uint32_t eMemType;
	uint32_t u4MemSize;
	uint32_t pvMemVa;
	uint32_t pvMemPa;
	uint32_t eAlignment;
	uint32_t pvAlignMemVa;
	uint32_t pvAlignMemPa;
	uint32_t eMemCodec;
	uint32_t i4IonShareFd;
	uint32_t pIonBufhandle;
	uint32_t pvReserved;
	uint32_t u4ReservedSize;
};

struct val_hw_lock32 {
	uint32_t pvHandle;
	uint32_t u4HandleSize;
	uint32_t pvLock;
	uint32_t u4TimeoutMs;
	uint32_t pvReserved;
	uint32_t u4ReservedSize;
	uint32_t eDriverType;
	uint8_t bSecureInst;
	uint8_t pad[3];
};

int main(void)
{
	struct val_memory32 mem;
	struct val_hw_lock32 lock;
	unsigned int tid;
	void *map;
	volatile unsigned char *p;
	int fd, ret;

	/* Banner first: a smoke test that only sees "open failed" cannot tell whether
	 * the binary started at all. */
	printf("== 32-bit process, sizeof(void*) = %zu\n", sizeof(void *));

	fd = open("/dev/Vcodec", O_RDWR);
	if (fd < 0) {
		perror("open /dev/Vcodec");
		return 1;
	}

	tid = (unsigned int)getpid();
	ret = ioctl(fd, VCODEC_SET_THREAD_ID, &tid);
	printf("== SET_THREAD_ID = %d (%s)\n", ret, ret ? strerror(errno) : "ok");

	memset(&lock, 0, sizeof(lock));
	lock.u4TimeoutMs = 1000;
	lock.eDriverType = 6;		/* VAL_DRIVER_TYPE_H264_DEC */
	ret = ioctl(fd, VCODEC_LOCKHW, &lock);
	printf("== LOCKHW = %d (%s)\n", ret, ret ? strerror(errno) : "ok");

	memset(&mem, 0, sizeof(mem));
	mem.u4MemSize = 1 << 20;
	ret = ioctl(fd, VCODEC_ALLOC_NON_CACHE_BUFFER, &mem);
	printf("== ALLOC_NON_CACHE_BUFFER(1M) = %d (%s) va=0x%x pa=0x%x\n",
	       ret, ret ? strerror(errno) : "ok", mem.pvMemVa, mem.pvMemPa);

	if (!ret && mem.pvMemPa) {
		map = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_SHARED,
			   fd, (off_t)mem.pvMemPa);
		if (map == MAP_FAILED) {
			printf("== mmap(pa=0x%x) failed: %s\n", mem.pvMemPa,
			       strerror(errno));
		} else {
			p = map;
			p[0] = 0x5a;
			p[4096] = 0xa5;
			printf("== mmap ok, wrote/read: %02x %02x %s\n", p[0], p[4096],
			       (p[0] == 0x5a && p[4096] == 0xa5) ? "(kept)" : "(lost)");
			munmap(map, 1 << 20);
		}

		ret = ioctl(fd, VCODEC_FREE_NON_CACHE_BUFFER, &mem);
		printf("== FREE_NON_CACHE_BUFFER = %d (%s)\n", ret,
		       ret ? strerror(errno) : "ok");
	}

	ioctl(fd, VCODEC_UNLOCKHW, &lock);
	close(fd);
	return 0;
}
