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
 * NOTE ON SIGNATURES: the kernel tree ships the *VAL* API headers
 * (val_api_public.h / val_types_public.h) and the HAL API header, but not the
 * codec-specific DRV API header (vcodec_drv.h). The DRV entry points below are
 * therefore reconstructed from the MediaTek vcodec_drv.h convention:
 *
 *   VCODEC_DRV_ERRNO_T Vdec_Drv_H264_open(VCODEC_DRV_HANDLE_T *a_phDrvHandle);
 *   VCODEC_DRV_ERRNO_T Vdec_Drv_H264_init(VCODEC_DRV_HANDLE_T  a_hDrvHandle);
 *   void               *GetDecoderAPI(void);
 *
 * VCODEC_DRV_ERRNO_T is a 32-bit enum (VAL_RESULT_T-compatible); the handle is
 * unsigned long. These are the same calling conventions the OMX glue uses for
 * eVDecDrvInit(void **) / eVDecDrvDeInit(void *). If a device run shows a crash
 * or a nonsense return, the signatures are the first thing to re-check - the
 * harness prints enough to confirm which symbol was reached.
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

/* Reconstructed MediaTek DRV layer ABI (see note above). */
typedef unsigned long VCODEC_DRV_HANDLE_T;
typedef int VCODEC_DRV_ERRNO_T;

typedef VCODEC_DRV_ERRNO_T (*vdec_h264_open_fn)(VCODEC_DRV_HANDLE_T *ph);
typedef VCODEC_DRV_ERRNO_T (*vdec_h264_init_fn)(VCODEC_DRV_HANDLE_T h);
typedef void *(*get_decoder_api_fn)(void);

static int g_fail;

static void report(const char *what, const void *p)
{
	printf("  %-28s %p%s\n", what, p, p ? "" : "  <MISSING>");
	if (!p)
		g_fail = 1;
}

int a3_load_each(int argc, char **argv);

typedef int (*evdec_init_fn)(void **);
typedef int (*evdec_deinit_fn)(void *);

int main(int argc, char **argv)
{
	void *lib;
	void *sym_open, *sym_init, *sym_decode, *sym_api;
	VCODEC_DRV_HANDLE_T h = 0;
	VCODEC_DRV_ERRNO_T r;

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
	 * GetDecoderAPI() takes no arguments and returns the codec API table.
	 *
	 * Only call it with A3_TRY_GETAPI set. Its signature is reconstructed -
	 * nothing in the shipped headers declares it - and it is the first vendor
	 * instruction this program runs, so on 2026-12-09 the harness died here with
	 * SIGSEGV before printing any result. It is informational only and is not
	 * needed to open the decoder.
	 */
	if (sym_api && getenv("A3_TRY_GETAPI")) {
		printf("== calling GetDecoderAPI() ...\n");
		fflush(stdout);
		void *api = ((get_decoder_api_fn)sym_api)();
		printf("== GetDecoderAPI() -> %p%s\n", api,
		       api ? "" : "  <NULL>");
		if (!api)
			g_fail = 1;
	}

	/*
	 * Open + init the H.264 decoder. This is the first code that actually
	 * runs vendor instructions, so a clean 0 return here is the milestone.
	 */
	if (!sym_open) {
		printf("== skip open/init: Vdec_Drv_H264_open missing\n");
		return g_fail ? 2 : 0;
	}

	/*
	 * The DRV layer has to be initialised before any per-codec entry point.
	 * libvcodecdrv.so exports eVDecDrvInit for that, and it is the call that
	 * actually opens /dev/Vcodec - calling Vdec_Drv_H264_open cold returns -1
	 * without touching the driver, which is exactly what the device showed
	 * (no [VCODEC] ioctl lines in dmesg at all).
	 */
	{
		void *drv = NULL;
		evdec_init_fn drv_init = (evdec_init_fn)dlsym(lib, "eVDecDrvInit");

		report("eVDecDrvInit", drv_init);
		if (drv_init) {
			int ir;
			printf("== calling eVDecDrvInit(&drv) ...\n");
			fflush(stdout);
			ir = drv_init(&drv);
			printf("== eVDecDrvInit = %d, drv = %p\n", ir, drv);
			fflush(stdout);
			if (ir != 0) {
				printf("== RESULT: FAIL (DRV layer did not initialise)\n");
				return 1;
			}
		}
	}

	printf("== calling Vdec_Drv_H264_open(&handle) ...\n");
	fflush(stdout);
	r = ((vdec_h264_open_fn)sym_open)(&h);
	printf("== Vdec_Drv_H264_open(handle*) = %d, handle = 0x%lx\n", r, h);
	if (r != 0 || !h) {
		printf("   (VAL_RESULT_T: 0 = no error; nonzero = error)\n");
		g_fail = 1;
	}

	if (sym_init && r == 0 && h) {
		printf("== calling Vdec_Drv_H264_init(handle) ...\n");
		fflush(stdout);
		r = ((vdec_h264_init_fn)sym_init)(h);
		printf("== Vdec_Drv_H264_init(handle) = %d\n", r);
		if (r != 0)
			g_fail = 1;
	}

	printf("== %s\n", g_fail ? "RESULT: FAIL" : "RESULT: OK");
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
