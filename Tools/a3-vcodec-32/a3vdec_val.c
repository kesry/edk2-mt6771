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
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>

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

int main(void)
{
	void *lib;
	void *sym_open, *sym_init, *sym_decode, *sym_api;
	VCODEC_DRV_HANDLE_T h = 0;
	VCODEC_DRV_ERRNO_T r;

	printf("== a3vdec_val: 32-bit process, sizeof(void*) = %u\n",
	       (unsigned int)sizeof(void *));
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

	/* GetDecoderAPI() takes no arguments and returns the codec API table. */
	if (sym_api) {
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

	r = ((vdec_h264_open_fn)sym_open)(&h);
	printf("== Vdec_Drv_H264_open(handle*) = %d, handle = 0x%lx\n", r, h);
	if (r != 0 || !h) {
		printf("   (VAL_RESULT_T: 0 = no error; nonzero = error)\n");
		g_fail = 1;
	}

	if (sym_init && r == 0 && h) {
		r = ((vdec_h264_init_fn)sym_init)(h);
		printf("== Vdec_Drv_H264_init(handle) = %d\n", r);
		if (r != 0)
			g_fail = 1;
	}

	printf("== %s\n", g_fail ? "RESULT: FAIL" : "RESULT: OK");
	return g_fail ? 1 : 0;
}
