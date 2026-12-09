/* 32-bit bionic LD_PRELOAD shim: /dev/ion emulation over /dev/Vcodec.
 *
 * The vendor decoder stack is ELF32 ARM and calls the legacy ION API through
 * libion.so / libion_mtk.so. Mainline 6.18 has no /dev/ion and no DMABUF_HEAPS,
 * but our Vcodec driver already implements a physically-contiguous allocator
 * (VCODEC_ALLOC_NON_CACHE_BUFFER) that returns the real physical address the
 * hardware needs. This shim therefore translates the ION ioctls the vendor
 * libraries issue into the Vcodec allocator instead of dma-heap/memfd:
 *
 *   open("/dev/ion")                  -> open("/dev/Vcodec")
 *   ION_IOC_ALLOC   (0xc0144900)      -> VCODEC_ALLOC_NON_CACHE_BUFFER (0x40044d22)
 *                                        record kernel VA + physical PA per handle
 *   ION_IOC_MAP     (0xc0084902)      -> dup the owning Vcodec fd as a "map fd"
 *   ION_IOC_SHARE   (0xc0084904)      -> same (the HAL only needs an fd/handle)
 *   ION_IOC_CUSTOM  (0xc0084906)      -> GET_PHYS returns the recorded PA
 *   ION_IOC_FREE    (0xc0044901)      -> VCODEC_FREE_NON_CACHE_BUFFER (0x40044d23)
 *
 * The subtle part is mmap. The vendor's ion_mmap() does ioctl(ION_IOC_MAP) and
 * then mmap(returned_fd, offset=0). The Vcodec driver's mmap interprets
 * vm_pgoff<<12 as the *physical address*, so offset 0 would map PA 0 and fail.
 * We therefore also interpose mmap/mmap64: for one of our map fds we rewrite the
 * call to mmap(owning Vcodec fd, PA), which is exactly what a3vdec32.c proves
 * works. Every other fd (including libvcodec_utility's own real /dev/Vcodec fd)
 * is forwarded untouched.
 *
 * Compile (glibc cross-toolchain, no libc linked - runs inside bionic):
 *   arm-linux-gnueabihf-gcc -marm -O2 -shared -fPIC -nostdlib -nostartfiles \
 *     -Wl,-soname,libionshim.so -Wl,--allow-shlib-undefined -o libionshim.so ionshim.c
 */
typedef unsigned long usize;

extern long syscall(long, ...);
extern int strcmp(const char *, const char *);
extern void *memset(void *, int, usize);

#define SYS_write 4
#define SYS_close 6
#define SYS_dup 41
#define SYS_ioctl 54
#define SYS_munmap 91
#define SYS_mmap2 192
#define SYS_openat 322

#define AT_FDCWD (-100)
#define O_RDONLY 0
#define O_RDWR 2
#define O_CLOEXEC 0x80000
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define PAGE 4096

/* Legacy 32-bit ION ioctls - the exact numbers the vendor libion uses. */
#define ION_IOC_ALLOC 0xc0144900UL
#define ION_IOC_FREE 0xc0044901UL
#define ION_IOC_MAP 0xc0084902UL
#define ION_IOC_SHARE 0xc0084904UL
#define ION_IOC_CUSTOM 0xc0084906UL

/* Vcodec ioctls. Hardcoded: _IOW('M', 0x22/0x23, unsigned int). */
#define VCODEC_ALLOC_NON_CACHE_BUFFER 0x40044d22UL
#define VCODEC_FREE_NON_CACHE_BUFFER 0x40044d23UL

#define MAXH 256
#define MAXD 16
#define MAXM 512

/* Values copied from the vendor val_types_public.h enums. */
#define VAL_MEM_TYPE_FOR_HW_NONCACHEABLE 3
#define VAL_MEM_CODEC_FOR_VDEC 1
#define VAL_MEM_ALIGN_4K 0x1000

/* 32-bit layout of VAL_MEMORY_T. Must match COMPAT_VAL_MEMORY_T in the driver
 * field-for-field, in this order. Pointers are 4 bytes, which is the whole
 * reason the 32-bit compat path differs from the 64-bit one. */
struct val_memory32 {
	unsigned int eMemType;
	unsigned int u4MemSize;
	unsigned int pvMemVa;
	unsigned int pvMemPa;
	unsigned int eAlignment;
	unsigned int pvAlignMemVa;
	unsigned int pvAlignMemPa;
	unsigned int eMemCodec;
	unsigned int i4IonShareFd;
	unsigned int pIonBufhandle;
	unsigned int pvReserved;
	unsigned int u4ReservedSize;
};

/* Legacy 32-bit ION ABI structures (see the t1100 shim). */
struct ion_alloc_data {
	unsigned int len;
	unsigned int align;
	unsigned int mask;
	unsigned int flags;
	unsigned int handle;
};
struct ion_fd_data {
	unsigned int handle;
	unsigned int fd;
};
struct ion_handle_data {
	unsigned int handle;
};

/* ABI guards: a broken struct size silently corrupts the ioctl. */
typedef char _chk_alloc20[(sizeof(struct ion_alloc_data) == 20) ? 1 : -1];
typedef char _chk_fd8[(sizeof(struct ion_fd_data) == 8) ? 1 : -1];
typedef char _chk_handle4[(sizeof(struct ion_handle_data) == 4) ? 1 : -1];
typedef char _chk_mem48[(sizeof(struct val_memory32) == 48) ? 1 : -1];

/* ---------------- state ---------------- */
static int g_dev[MAXD];          /* /dev/Vcodec fds created by open("/dev/ion") */
static int g_devn;

static int g_huse[MAXH];         /* handle slot in use */
static int g_hdev[MAXH];         /* owning /dev/Vcodec fd */
static unsigned int g_hva[MAXH]; /* kernel VA returned by the allocator */
static unsigned int g_hpa[MAXH]; /* physical address returned by the allocator */
static unsigned int g_hlen[MAXH];

static int g_mfd[MAXM];          /* map fd handed back by MAP/SHARE */
static int g_mslot[MAXM];        /* slot that map fd refers to */
static int g_mn;

static int g_logged;

/* ---------------- tiny stderr logger (no libc) ---------------- */
static void lstr(const char *s)
{
	usize n = 0;
	while (s[n])
		n++;
	syscall(SYS_write, 2, s, n);
}
static void lhex(unsigned long v)
{
	char b[20];
	b[0] = '0';
	b[1] = 'x';
	for (int i = 2; i < 18; i++)
		b[i] = "0123456789abcdef"[(v >> ((17 - i) * 4)) & 0xf];
	b[18] = 0;
	syscall(SYS_write, 2, b, 18);
}
static void lnum(unsigned long v)
{
	char b[24];
	int i = 22;
	b[23] = 0;
	if (!v)
		b[i--] = '0';
	while (v) {
		b[i--] = '0' + (v % 10);
		v /= 10;
	}
	syscall(SYS_write, 2, b + i + 1, 22 - i);
}

/* ---------------- state helpers ---------------- */
static int is_dev(int fd)
{
	for (int i = 0; i < g_devn; i++)
		if (g_dev[i] == fd)
			return 1;
	return 0;
}
static int new_slot(int dev, unsigned int len, unsigned int va, unsigned int pa)
{
	for (int i = 0; i < MAXH; i++) {
		if (!g_huse[i]) {
			g_huse[i] = 1;
			g_hdev[i] = dev;
			g_hlen[i] = len;
			g_hva[i] = va;
			g_hpa[i] = pa;
			return i;
		}
	}
	return -1;
}
static int add_map(int fd, int slot)
{
	if (g_mn >= MAXM)
		return -1;
	g_mfd[g_mn] = fd;
	g_mslot[g_mn] = slot;
	g_mn++;
	return 0;
}
static int map_slot(int fd)
{
	for (int i = 0; i < g_mn; i++)
		if (g_mfd[i] == fd)
			return g_mslot[i];
	return -1;
}
static void remove_map_fd(int fd)
{
	for (int i = 0; i < g_mn; i++) {
		if (g_mfd[i] == fd) {
			g_mfd[i] = g_mfd[g_mn - 1];
			g_mslot[i] = g_mslot[g_mn - 1];
			g_mn--;
			return;
		}
	}
}
static void drop_map_slot(int slot)
{
	/* close every map fd that referred to slot */
	for (int i = 0; i < g_mn;) {
		if (g_mslot[i] == slot) {
			syscall(SYS_close, g_mfd[i]);
			g_mfd[i] = g_mfd[g_mn - 1];
			g_mslot[i] = g_mslot[g_mn - 1];
			g_mn--;
			continue;
		}
		i++;
	}
}
static int path_open(const char *path)
{
	return (int)syscall(SYS_openat, AT_FDCWD, path, O_RDWR | O_CLOEXEC);
}

/* ---------------- ION_IOC_CUSTOM (GET_PHYS) ---------------- */
static int do_custom(void *arg)
{
	unsigned int *c = (unsigned int *)arg;
	int cmd;
	unsigned int *p;

	if (!c)
		return 0;
	cmd = (int)c[0];
	p = (unsigned int *)c[1];
	if (cmd != 0 || !p)
		return 0; /* multimedia buffer config / cache ops: accept */

	if ((int)p[0] == 1) { /* ION_CMD_SYSTEM sys_cmd=1 GET_PHYS */
		for (int i = 1; i <= 3; i++) {
			int h = (int)p[i];
			int s = h - 1;
			if (s >= 0 && s < MAXH && g_huse[s]) {
				p[i + 1] = g_hpa[s];
				lstr("ion-shim: GET_PHYS h=");
				lnum((unsigned long)h);
				lstr(" pa=");
				lhex(g_hpa[s]);
				lstr(" vcodec\n");
				return 0;
			}
		}
	}
	/* set_client_name, cache sync, unknown: success */
	return 0;
}

/* ---------------- ioctl interposer ---------------- */
int ioctl(int fd, unsigned long req, void *arg)
{
	if (is_dev(fd)) {
		switch (req) {
		case ION_IOC_ALLOC: {
			struct ion_alloc_data *a = (struct ion_alloc_data *)arg;
			struct val_memory32 mem;
			unsigned int len = a->len;
			int s;

			memset(&mem, 0, sizeof(mem));
			if (len < PAGE)
				len = PAGE;
			mem.eMemType = VAL_MEM_TYPE_FOR_HW_NONCACHEABLE;
			mem.u4MemSize = len;
			mem.eAlignment = a->align ? a->align : VAL_MEM_ALIGN_4K;
			mem.eMemCodec = VAL_MEM_CODEC_FOR_VDEC;

			if (syscall(SYS_ioctl, fd, VCODEC_ALLOC_NON_CACHE_BUFFER, &mem) < 0)
				return -1;

			s = new_slot(fd, len, mem.pvMemVa, mem.pvMemPa);
			if (s < 0) {
				syscall(SYS_ioctl, fd, VCODEC_FREE_NON_CACHE_BUFFER, &mem);
				return -1;
			}
			a->handle = (unsigned int)(s + 1);
			if (a->align > PAGE) {
				lstr("ion-shim: warn align=");
				lhex(a->align);
				lstr(" > 4K, allocator returns page-aligned\n");
			}
			lstr("ion-shim: ALLOC h=");
			lnum((unsigned long)a->handle);
			lstr(" len=");
			lnum(len);
			lstr(" va=");
			lhex(mem.pvMemVa);
			lstr(" pa=");
			lhex(mem.pvMemPa);
			lstr("\n");
			return 0;
		}
		case ION_IOC_MAP:
		case ION_IOC_SHARE: {
			struct ion_fd_data *d = (struct ion_fd_data *)arg;
			int h = (int)d->handle;
			int s = h - 1;
			long n;

			if (s < 0 || s >= MAXH || !g_huse[s])
				return -1;
			n = syscall(SYS_dup, g_hdev[s]);
			if (n < 0)
				return -1;
			if (add_map((int)n, s) < 0) {
				syscall(SYS_close, (int)n);
				return -1;
			}
			d->fd = (unsigned int)n;
			return 0;
		}
		case ION_IOC_FREE: {
			struct ion_handle_data *d = (struct ion_handle_data *)arg;
			struct val_memory32 mem;
			int h = (int)d->handle;
			int s = h - 1;

			if (h == 0)
				return 0; /* legacy heap probe */
			if (s < 0 || s >= MAXH || !g_huse[s])
				return 0; /* already freed / unknown: tolerate */

			memset(&mem, 0, sizeof(mem));
			mem.pvMemVa = g_hva[s];
			mem.pvMemPa = g_hpa[s];
			mem.u4MemSize = g_hlen[s];

			drop_map_slot(s);
			syscall(SYS_ioctl, g_hdev[s], VCODEC_FREE_NON_CACHE_BUFFER, &mem);
			g_huse[s] = 0;
			lstr("ion-shim: FREE h=");
			lnum((unsigned long)h);
			lstr("\n");
			return 0;
		}
		case ION_IOC_CUSTOM:
			return do_custom(arg);
		default:
			/* passthrough (ION_IOC_IMPORT and anything else -> -ENOTTY) */
			return (int)syscall(SYS_ioctl, fd, req, arg);
		}
	}
	/* not our device (real /dev/Vcodec, DRM, ...): pass through */
	return (int)syscall(SYS_ioctl, fd, req, arg);
}

/* ---------------- mmap interposer ----------------
 * The vendor libs call mmap/mmap64 on the fd returned by ION_IOC_MAP. For those
 * fds we remap to (owning Vcodec fd, PA). Linux returns -errno directly from the
 * raw syscall, so normalise errors to (void *)-1 (MAP_FAILED) for the callers. */
static void *do_mmap(void *addr, usize len, int prot, int flags, int fd,
		     unsigned long long offset)
{
	int s = map_slot(fd);
	long r;

	if (s >= 0)
		r = syscall(SYS_mmap2, (usize)addr, len, prot, flags,
			    g_hdev[s], (usize)(g_hpa[s] >> 12));
	else
		r = syscall(SYS_mmap2, (usize)addr, len, prot, flags, fd,
			    (usize)(offset >> 12));

	if (r < 0 && r > -4096)
		return (void *)-1;
	return (void *)r;
}
void *mmap(void *addr, usize len, int prot, int flags, int fd,
	   unsigned long offset)
{
	return do_mmap(addr, len, prot, flags, fd, (unsigned long long)offset);
}
void *mmap64(void *addr, usize len, int prot, int flags, int fd,
	     unsigned long long offset)
{
	return do_mmap(addr, len, prot, flags, fd, offset);
}

/* ---------------- open/close ---------------- */
static int shim_open(const char *path)
{
	if (path && !strcmp(path, "/dev/ion")) {
		int fd = path_open("/dev/Vcodec");

		if (fd >= 0 && g_devn < MAXD)
			g_dev[g_devn++] = fd;
		if (!g_logged) {
			g_logged = 1;
			lstr("ion-shim: /dev/ion -> /dev/Vcodec");
			if (fd < 0) {
				lstr(" FAILED\n");
			} else {
				lstr(" fd=");
				lnum((unsigned long)fd);
				lstr("\n");
			}
		}
		return fd;
	}
	return -2;
}
int __open_2(const char *path, int flags)
{
	int f = shim_open(path);
	if (f != -2)
		return f;
	return (int)syscall(SYS_openat, AT_FDCWD, path, flags);
}
int open(const char *path, int flags, ...)
{
	int f = shim_open(path);
	if (f != -2)
		return f;
	return (int)syscall(SYS_openat, AT_FDCWD, path, flags, 0);
}
int close(int fd)
{
	for (int i = 0; i < g_devn; i++) {
		if (g_dev[i] == fd) {
			g_dev[i] = g_dev[--g_devn];
			break;
		}
	}
	/* A closed Vcodec fd invalidates the handles it owns. */
	for (int i = 0; i < MAXH; i++) {
		if (g_huse[i] && g_hdev[i] == fd) {
			g_huse[i] = 0;
			drop_map_slot(i);
		}
	}
	/* A closed map fd is no longer usable. */
	remove_map_fd(fd);
	return (int)syscall(SYS_close, fd);
}
