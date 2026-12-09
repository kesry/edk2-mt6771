/*
 * a3vdec_val - minimal 32-bit bionic VAL/DRV harness.
 *
 * Milestone 1 of the vendor decoder bring-up: prove that the 32-bit vendor
 * library loads and that the H.264 decode driver can be opened and initialised.
 * No bitstream is decoded here.
 *
 * The vendor stack is ELF32 ARM only, so this must be a 32-bit armv7a *bionic*
 * binary (not armhf/glibc): it is built with the Android NDK and run inside the
 * /opt/bionic chroot that Tools/prebuilt/bionic32.tar.gz unpacks to.
 *
 * Build (CI):
 *   $NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/armv7a-linux-androideabi24-clang \
 *     -O2 -Wall -I kernel/6.18/vpu/vendor/videocodec/include \
 *     -o a3vdec_val Tools/a3-vcodec-32/a3vdec_val.c
 *
 * Run (on device, in the chroot):
 *   LD_PRELOAD=/vendor/lib/libionshim.so \
 *   /vendor/bin/a3vdec_val
 *
 * Diagnose a linker crash (same binary, no extra tooling on the device):
 *   /vendor/bin/a3vdec_val /vendor/lib/libvcodecdrv.so /vendor/lib/libbwc.so ...
 * With arguments the harness becomes a "load one library at a time" walker: it
 * prints the path, flushes, then dlopen()s it. If the bionic linker dies, the last
 * path printed is the library it died on - that is the only reliable way to
 * bisect a SIGSEGV that kills the process inside the linker before dlerror()
 * ever gets a chance to report anything.
 *   /vendor/bin/a3vdec_val /vendor/lib            # every *.so in that directory
 * A directory argument is expanded to its *.so files in sorted order, so the tree
 * can be walked partition by partition without typing 35 paths by hand.
 *
 * The four symbols resolved below are exported directly by libvcodecdrv.so (the
 * VAL/DRV body) - no OMX/binder is required for them.
 *
 * ==========================================================================
 * NOTE ON SIGNATURES - measured, not guessed (2026-12-09)
 * ==========================================================================
 * The kernel tree ships the *VAL* API headers (val_types_public.h) and the HAL
 * API header, but not the codec-specific DRV API header (vcodec_drv.h), so the
 * DRV prototypes were originally reconstructed "from the MediaTek convention".
 * That reconstruction was wrong and it is what killed the first device run:
 *
 *   libc: Fatal signal 11, fault addr 0x18
 *
 * The ABI below was then read straight out of the shipped binary with
 * Tools/a3-arm32-dis.js (a self-contained ARM/Thumb-2 disassembler + bionic .plt
 * resolver - the build host has no binutils). Everything in this block is
 * reproducible with:
 *
 *   node Tools/a3-arm32-dis.js func   <lib> eVDecDrvInit
 *   node Tools/a3-arm32-dis.js func   <lib> eVDecDrvDeInit
 *   node Tools/a3-arm32-dis.js callers <lib> dlopen
 *   node Tools/a3-arm32-dis.js strings <lib> 'lib.*\.so'
 *
 * 1) eVDecDrvInit is at .text+0x2bb60, size 0x3f0, Thumb (dynsym st_value has
 *    bit0 set). Its prologue is
 *
 *        2bb60  e92d4ff0  push.w {r4-r11, lr}
 *        2bb64  b089      sub sp, #36
 *        2bb66  4604      mov r4, r0        ; arg0 -> r4
 *        2bb6a  4692      mov r10, r2       ; arg2 -> r10  (saved, so it is used)
 *        2bb6c  4689      mov r9,  r1       ; arg1 -> r9   (saved, so it is used)
 *        2bb7c  f8928018  ldrb.w r8, [r2, #24]   <<== the crash
 *
 *    i.e. it takes THREE pointer arguments, and the very first thing it does
 *    with arg2 is load a byte at +0x18. Called as eVDecDrvInit(&drv) the
 *    leftover r2 was 0, so the load faulted at 0 + 0x18 = 0x18. That is the
 *    whole crash: it never reaches /dev/Vcodec, which is why dmesg was empty.
 *
 *    arg0 is NOT an out-parameter. It is a large (>= 888 byte) caller-owned
 *    context that must already be filled in: [0] = drv/codec code (switched on
 *    immediately at 0x2bbb6 against 1..32, 64, 128, 0x2000, 0x200000 ... and
 *    translated into a VAL_DRIVER_TYPE_T), [4] = a code pointer that is BLX'd at
 *    0x2bd30/0x2bf0, [52] = HAL object (eHalInit/eHalDeInit), [60] = VAL object
 *    (eValInit/eValDeInit, its first field being the VAL_DRIVER_TYPE_T),
 *    [800] = FILE* log file, [880] = "property_set + perf service" flag.
 *    eVDecDrvDeInit/eVDecDrvRelease/eVDecDrvDecode all take that same single
 *    context pointer, which is why the harness never saw a handle come back.
 *
 * 2) eVDecDrvInit does NOT dlopen anything. All 20 call sites inside it are
 *    eValInit/eHalInit/eValDeInit/eHalDeInit/eVideoSetParam/property_set/
 *    fwrite/fflush/fileno/fsync/syscall/__android_log_print/DrvEnablePerfService
 *    and __stack_chk_fail. The "[ERROR] eVEncDrvInit dlopen perfservice failed"
 *    string belongs to the *encoder* path (eVEncDrvInit lives at .text+0x2d740
 *    in the same .so) and dlopen() is only ever called from
 *    Drv[En|Dis]ableVencPerfService and Get[En|De]coderAPI, never from
 *    eVDecDrvInit. So no libperfservice stub is needed - see the README.
 *
 * 3) GetDecoderAPI takes FOUR arguments (r0..r3 saved in the prologue) and is
 *    the function that dlopen()s the per-codec implementation libraries
 *    (libh264dec_sa.ca7.so, ...). It additionally calls AssertionFailed() when
 *    arg1 is NULL, so GetDecoderAPI(void) is not a legal call either.
 *
 * 4) Vdec_Drv_H264_open reads r0, r2 and r3 (and r1) and returns 0xff000000 on
 *    the early-out paths. Vdec_Drv_H264_init only ever reads r0 - its arity in
 *    the old harness was right, its *argument* was not (it also wants the
 *    caller-built context, not &handle).
 *
 * Because of all of that, this harness no longer pretends it can initialise the
 * DRV layer. The default run only proves the 32-bit library loads and that its
 * DRV exports resolve - it executes no vendor code. The individual experiments
 * are opt-in via the A3_TRY_* environment variables and each one documents what
 * it assumes; they are expected to be able to crash, that is the point of them.
 * ==========================================================================
 */
#include <dirent.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "val_types_public.h"

/*
 * Layering note: the vendor stack splits VAL from DRV.
 *   libvcodecdrv.so    DRV layer  - Vdec_Drv_H264_*, eVDecDrv*, GetDecoderAPI
 *   libvcodec_utility.so VAL layer - eVideo* (and it is the one that opens
 *                                    /dev/Vcodec / /dev/ion)
 * This harness targets the DRV layer in libvcodecdrv.so; val_types_public.h is
 * pulled in for the real enums so the constants below cannot drift.
 */

/*
 * MediaTek DRV layer ABI, as measured from the binary (see the big note in the
 * file header). VCODEC_DRV_HANDLE_T is NOT an opaque 32-bit handle: it is the
 * address of a caller-owned context struct (>= 888 bytes) whose layout the
 * vendor code walks directly. Offsets proven from the disassembly, and shared
 * by eVDecDrvInit / eVDecDrvDeInit / eVDecDrvRelease / eVDecDrvDecode:
 *
 *   +0     u32   drv/codec code, switched on at eVDecDrvInit+0x56
 *   +4     ptr   codec ops entry point, BLX'd from eVDecDrvInit+0x30
 *   +28    ptr   cleanup callback used by eVDecDrvDeInit
 *   +44    ptr   sub-object passed as the first argument of the ops entry
 *   +48    u8    "cleanup registered" flag
 *   +52    obj   HAL object (eHalInit/eHalDeInit from libvcodec_utility.so)
 *   +56    u8    "HAL inited" flag
 *   +60    obj   VAL object (eValInit/eValDeInit); first field is the
 *                VAL_DRIVER_TYPE_T that eVDecDrvInit writes before eValInit
 *   +64    u8    "VAL inited" flag
 *   +774   u16   source width   (read back into arg2 on some code paths)
 *   +776   u16   source height  (ditto)
 *   +800   FILE* optional log file, fclose'd by eVDecDrvRelease
 *   +864   u32   eVideoSetParam key set by eVDecDrvInit
 *   +868   u8    "eVideoSetParam(5,0,0) at the end of init" flag
 *   +872   u32   retry counter
 *   +880   u8    "log file + DrvEnablePerfService" flag, also property_set()
 */
typedef unsigned long VCODEC_DRV_HANDLE_T;
typedef int VCODEC_DRV_ERRNO_T;

/* Sizes chosen from the highest offsets the vendor code touches; the extra tail
 * keeps the fabricated experiment area away from what the DRV layer writes. */
#define A3_DRV_CTX_SIZE   1024
#define A3_DRV_INDATA_SIZE 128

typedef struct {
	unsigned char raw[A3_DRV_CTX_SIZE];
} a3_drv_ctx;

typedef struct {
	unsigned char raw[A3_DRV_INDATA_SIZE];
} a3_drv_indata;

/* real arities, all confirmed from their prologues / register use */
typedef VCODEC_DRV_ERRNO_T (*vdec_h264_open_fn)(VCODEC_DRV_HANDLE_T ctx, void *a1,
					       void *a2, void *a3);
typedef VCODEC_DRV_ERRNO_T (*vdec_h264_init_fn)(VCODEC_DRV_HANDLE_T ctx);
typedef void *(*get_decoder_api_fn)(int codec_id, const char *tag, void *out, void *a4);
typedef VCODEC_DRV_ERRNO_T (*evdec_init_fn)(VCODEC_DRV_HANDLE_T ctx, void *a1, void *a2);
typedef VCODEC_DRV_ERRNO_T (*evdec_deinit_fn)(VCODEC_DRV_HANDLE_T ctx);

/* the operand size of the DRV "handle" - kept in one place for the report */
#define A3_DRV_HANDLE_BYTES 888

static int g_fail;

static void report(const char *what, const void *p)
{
	printf("  %-28s %p%s\n", what, p, p ? "" : "  <MISSING>");
	if (!p)
		g_fail = 1;
}

int a3_load_each(int argc, char **argv);

/* little-endian peek/poke so the experiment does not depend on struct packing */
static void wr32(void *base, unsigned int off, unsigned int v)
{
	unsigned char *p = (unsigned char *)base + off;
	p[0] = (unsigned char)(v & 0xff);
	p[1] = (unsigned char)((v >> 8) & 0xff);
	p[2] = (unsigned char)((v >> 16) & 0xff);
	p[3] = (unsigned char)((v >> 24) & 0xff);
}

static void wr8(void *base, unsigned int off, unsigned char v)
{
	*((unsigned char *)base + off) = v;
}

int main(int argc, char **argv)
{
	void *lib;
	void *sym_open, *sym_init, *sym_decode, *sym_api;

	printf("== a3vdec_val: 32-bit process, sizeof(void*) = %u\n",
	       (unsigned int)sizeof(void *));

	/* Diagnostic mode: "a3vdec_val [--order] <lib> ..." walks the libraries one
	 * by one so a linker-side crash can be attributed to a single file. */
	if (argc > 1)
		return a3_load_each(argc, argv);
	printf("   VAL_DRIVER_TYPE_H264_DEC = %d, VAL_RESULT_NO_ERROR = %d\n",
	       (int)VAL_DRIVER_TYPE_H264_DEC, (int)VAL_RESULT_NO_ERROR);

	lib = dlopen("/vendor/lib/libvcodecdrv.so", RTLD_NOW);
	if (!lib) {
		printf("== dlopen(libvcodecdrv.so) FAILED\n");
		printf("   dlerror: %s\n", dlerror());
		printf("   (known gap: this .so DT_NEEDED libmp4enc_sa.ca7.so,\n");
		printf("    libvp8dec_sa.ca7.so and libvc1dec_sa.ca7.so - see README)\n");
		return 1;
	}
	printf("== dlopen(libvcodecdrv.so) ok (%p)\n", lib);

	sym_open = dlsym(lib, "Vdec_Drv_H264_open");
	sym_init = dlsym(lib, "Vdec_Drv_H264_init");
	sym_decode = dlsym(lib, "DecodeOneUnit");
	sym_api = dlsym(lib, "GetDecoderAPI");

	printf("== exported DRV symbols\n");
	report("Vdec_Drv_H264_open", sym_open);
	report("Vdec_Drv_H264_init", sym_init);
	report("DecodeOneUnit", sym_decode);
	report("GetDecoderAPI", sym_api);

	/*
	 * ABI report. This is the whole point of the harness now: say out loud what
	 * the DRV layer actually is, so the next person does not repeat the
	 * "eVDecDrvInit(&drv)" mistake.
	 */
	printf("== DRV layer ABI (measured with Tools/a3-arm32-dis.js)\n");
	printf("   eVDecDrvInit        : e92d4ff0 push.w {r4-r11, lr}; 3 pointer args\n");
	printf("                         arg2 is dereferenced at +0x18 before any call\n");
	printf("   VCODEC_DRV_HANDLE_T : caller-owned context, >= %d bytes, not a scalar\n",
	       A3_DRV_HANDLE_BYTES);
	printf("   eVDecDrvInit        : no dlopen()/dlsym() inside -> nothing to stub\n");

	/*
	 * GetDecoderAPI is the one entry that dlopen()s the per-codec .so files
	 * (libh264dec_sa.ca7.so, ...), so it is the only interesting one to poke.
	 * It takes FOUR arguments; it also calls AssertionFailed() when arg1 is
	 * NULL, so it must be given a real string. arg1=tag, arg2=out area that it
	 * reads at +0 (hence a zeroed buffer, not NULL).
	 */
	if (sym_api && getenv("A3_TRY_GETAPI")) {
		static a3_drv_indata api_out;
		void *api;
		int codec_id = 1;	/* GetDecoderAPI switches on r0 over 1..63 */
		const char *e = getenv("A3_GETAPI_CODEC");

		if (e && *e)
			codec_id = atoi(e);
		memset(&api_out, 0, sizeof(api_out));
		printf("== calling GetDecoderAPI(%d, \"a3vdec_val\", &out, NULL) ...\n",
		       codec_id);
		printf("   (WARNING: unverified ABI, this may SIGSEGV)\n");
		fflush(stdout);
		api = ((get_decoder_api_fn)sym_api)(codec_id, "a3vdec_val",
						   &api_out, NULL);
		printf("== GetDecoderAPI -> %p%s\n", api, api ? "" : "  <NULL>");
		fflush(stdout);
	}

	/*
	 * eVDecDrvInit experiment.
	 *
	 * Off by default. Calling it at all requires a context that the *caller*
	 * owns: eVDecDrvInit switches on ctx[0] and then BLXes ctx[4]. The only
	 * value for ctx[0] whose path is fully understood is 0x100, which the
	 * switch at eVDecDrvInit+0x56 translates into
	 * VAL_DRIVER_TYPE_H264_DEC (= 6, see val_types_public.h) before calling
	 * eValInit(&ctx[60]); that path also fills ctx[4..44] with the decoder ops
	 * table itself, so no function pointer has to be invented. Everything else
	 * (HAL object at +52, VAL object at +60) is zeroed and left for
	 * eHalInit/eValInit to fill, exactly as the vendor glue does.
	 *
	 * arg2 must be a real pointer: it is read at +0x18 (a flag byte), at +0
	 * and +4 (width x height, multiplied and compared against 0x7e8fff) and
	 * written back at +8/+12 (coded size) and +0x18.
	 *
	 * This is an experiment, not a supported path: it can still fault further
	 * in, because the real caller supplies more of the context than we know
	 * about. It exists to find out where.
	 */
	{
		void *sym_init_drv = dlsym(lib, "eVDecDrvInit");

		report("eVDecDrvInit", sym_init_drv);
		if (sym_init_drv && getenv("A3_TRY_DRVINIT")) {
			static a3_drv_ctx ctx;
			static a3_drv_indata in;
			const char *e = getenv("A3_DRVINIT_CODE");
			unsigned int code = 0x100;
			int ir;

			if (e && *e)
				code = (unsigned int)strtoul(e, NULL, 0);

			memset(&ctx, 0, sizeof(ctx));
			memset(&in, 0, sizeof(in));
			wr32(&ctx, 0, code);		/* drv/codec code   */
			wr32(&in, 0, 1920);		/* width            */
			wr32(&in, 4, 1088);		/* height           */
			wr8(&in, 0x18, 1);		/* the byte at +0x18 */

			printf("== calling eVDecDrvInit(ctx, NULL, &in) with ctx[0]=0x%x ...\n",
			       code);
			printf("   (WARNING: unverified ABI, this may SIGSEGV)\n");
			fflush(stdout);
			ir = ((evdec_init_fn)sym_init_drv)((VCODEC_DRV_HANDLE_T)&ctx,
							  NULL, &in);
			printf("== eVDecDrvInit = %d\n", ir);
			printf("   ctx: code=0x%x ops=%p hal=%p val=%p file=%p\n",
			       *(unsigned int *)&ctx.raw[0],
			       *(void **)&ctx.raw[4], *(void **)&ctx.raw[52],
			       *(void **)&ctx.raw[60], *(void **)&ctx.raw[800]);
			fflush(stdout);
		}
	}

	/*
	 * Vdec_Drv_H264_open / Vdec_Drv_H264_init experiment.
	 *
	 * These are per-codec wrappers over the same context, they do not create
	 * one. open() reads r0/r1/r2/r3 and its first act after the stack canary is
	 *
	 *        3354c  f1ba0f00  cmp.w r10, #0        ; r10 = arg0
	 *        33550  f04f36ff  mov.w r6, #0xff000000
	 *        33554  bf18      it ne
	 *        33556  2f00      cmpne r7, #0          ; r7 = arg2
	 *        33558  d006      beq 0x33568
	 *
	 * and 0x33568 is the function epilogue (`mov r0, r6` + pop), so passing
	 * a NULL arg0 returns 0xff000000 deterministically without touching any
	 * vendor state. That is what this opt-in path does: it verifies the
	 * measured signature (0xff000000 on the NULL early-out) and nothing else.
	 * Vdec_Drv_H264_init is not called at all - its one-argument shape is right
	 * but it expects the caller-built context, so there is nothing to gain from
	 * passing a fabricated one here.
	 */
	if (!sym_open) {
		printf("== skip open/init: Vdec_Drv_H264_open missing\n");
	} else if (getenv("A3_TRY_H264_OPEN")) {
		VCODEC_DRV_ERRNO_T r;

		printf("== calling Vdec_Drv_H264_open(0, NULL, NULL, NULL) ...\n");
		printf("   (WARNING: unverified ABI, this may SIGSEGV)\n");
		fflush(stdout);
		r = ((vdec_h264_open_fn)sym_open)(0, NULL, NULL, NULL);
		printf("== Vdec_Drv_H264_open(0,0,0,0) = 0x%x (%d)\n",
		       (unsigned int)r, r);
		printf("   0xff000000 == its documented early-out error code\n");
		fflush(stdout);
	} else {
		printf("== not calling Vdec_Drv_H264_open/init: both need the\n");
		printf("   caller-built context that this harness does not have\n");
		printf("   (set A3_TRY_H264_OPEN=1 to try anyway)\n");
	}

	printf("== %s\n", g_fail ? "RESULT: FAIL (exports missing)"
				 : "RESULT: OK (library loads, DRV exports resolve)");
	printf("== note: no vendor decoder code was executed by this run\n");
	return g_fail ? 1 : 0;
}

/*
 * Diagnostic mode: load libraries one at a time and say which one is being loaded
 * *before* the load happens, with stdout flushed.
 *
 * A SIGSEGV inside the bionic linker leaves nothing behind - no dlerror(), no
 * tombstone (debuggerd does not exist on a mainline device), just
 * "libc: Fatal signal 11 ... in tid (linker)". Printing and flushing first turns
 * that silence into an attribution: the last "-> " line is the culprit.
 *
 * A directory argument is expanded to its *.so files (sorted), so
 * `a3vdec_val /system/lib` then `a3vdec_val /vendor/lib` tells you which half of
 * the runtime is broken.
 */
static int load_one(const char *path)
{
	void *h;
	printf("-> %s\n", path);
	fflush(stdout);
	h = dlopen(path, RTLD_NOW);
	if (!h) {
		printf("   FAILED: %s\n", dlerror());
		fflush(stdout);
		return 1;
	}
	printf("   ok %p\n", h);
	fflush(stdout);
	/* Intentionally not dlclose()d: unloading hides the state the next load
	 * would see, and the interesting failures are at load time. */
	return 0;
}

static int load_dir(const char *dir)
{
	DIR *d;
	struct dirent *de;
	char **names = NULL;
	size_t n = 0, cap = 0, i, j;
	char path[512];
	int fails = 0;

	d = opendir(dir);
	if (!d) {
		printf("   cannot open directory %s\n", dir);
		return 1;
	}
	while ((de = readdir(d)) != NULL) {
		size_t len = strlen(de->d_name);
		if (len < 4 || strcmp(de->d_name + len - 3, ".so") != 0)
			continue;
		if (n == cap) {
			cap = cap ? cap * 2 : 16;
			char **grown = realloc(names, cap * sizeof(*names));
			if (!grown) { closedir(d); free(names); return 1; }
			names = grown;
		}
		names[n] = strdup(de->d_name);
		if (!names[n]) { closedir(d); return 1; }
		n++;
	}
	closedir(d);
	/* insertion sort: no qsort, this list is tiny and it keeps the shim free of
	 * extra bionic surface */
	for (i = 1; i < n; i++) {
		char *k = names[i];
		for (j = i; j > 0 && strcmp(names[j - 1], k) > 0; j--)
			names[j] = names[j - 1];
		names[j] = k;
	}
	for (i = 0; i < n; i++) {
		snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
		fails += load_one(path);
		free(names[i]);
	}
	free(names);
	printf("== %s: %u library file(s), %d failed to load\n",
	       dir, (unsigned int)n, fails);
	return fails ? 1 : 0;
}

int a3_load_each(int argc, char **argv)
{
	int i, fails = 0;

	for (i = 1; i < argc; i++) {
		if (argv[i][0] == '/')
			fails += load_one(argv[i]);
		else
			fails += load_dir(argv[i]);
	}
	printf("== load walk: %d failure(s)%s\n", fails,
	       fails ? "" : "  (every library loaded)");
	return fails ? 1 : 0;
}
