/*
 * powerhalwrap-stub.c - no-op stand-in for the vendor libpowerhalwrap_vendor.so.
 *
 * WHY THIS EXISTS
 * ---------------
 * The vendor decoder stack only uses libpowerhalwrap_vendor.so as a PMQoS
 * ("scenario") hint wrapper: it registers a scenario handle and then wraps the
 * actual decode work in scnEnable/scnDisable so the SoC can raise VDEC clocks
 * and voltage. None of that is required for the codec to function, but the real
 * .so has DT_NEEDED on the whole MediaTek HIDL power chain
 * (android.hardware.power@1.0/1.1/1.2, vendor.mediatek.hardware.power@2.0/2.1,
 * vendor.mediatek.hardware.mtkpower@1.0, libhidlbase, libhidltransport,
 * libhwbinder, ...), which drags ~10 further system libraries into the
 * /opt/bionic chroot for a hint API we do not want to call anyway.
 *
 * Replacing it with these five no-op exports removes that whole chain: the
 * remaining DT_NEEDED closure is bionic core + the codec libraries itself.
 *
 * THE FIVE SYMBOLS (and why exactly these)
 * ----------------------------------------
 * Derived from the binaries, not guessed:
 *
 *   node Tools/a3-elf32-dyn.js provided-by \
 *        bionic32/vendor/lib/libvcodecdrv.so \
 *        bionic32/vendor/lib/libpowerhalwrap_vendor.so
 *     -> PowerHal_Wrap_scnConfig  GLOBAL FUNC
 *        PowerHal_Wrap_scnDisable GLOBAL FUNC
 *        PowerHal_Wrap_scnEnable  GLOBAL FUNC
 *        PowerHal_Wrap_scnReg     GLOBAL FUNC
 *        PowerHal_Wrap_scnUnreg   GLOBAL FUNC
 *        (5 of 178 undefined symbols; the other 173 come from bionic and the
 *         other vendor codec libs)
 *
 * libHEVCdec_sa.ca7.android.so asks for the same five, so one stub serves both
 * users. All five are versym index 1 (unversioned / base version) in both
 * consumers, so no symbol-version script is needed here.
 *
 * SIGNATURES
 * ----------
 * No header for powerhal_wrap.h ships in this tree, so the prototypes below were
 * reconstructed from the call sites in libvcodecdrv.so (Thumb-2 BLX into the PLT
 * stubs; .plt entry -> .got.plt slot from .rel.plt gives the exact symbol):
 *
 *   0x2b054  scnReg    -> return value is stored at [this+0x318] and later
 *                          tested with "cmp r0,#1; blt <skip>", i.e. it is a
 *                          handle, and <=0 means "not registered".
 *                          -> void *PowerHal_Wrap_scnReg(void)
 *   0x2b1f6  scnEnable: ldr r0,[r4,#0x318]; cmp r0,#1; blt skip; movs r1,#0
 *                          -> int PowerHal_Wrap_scnEnable(int handle, int timeout)
 *   0x2b2e0  scnDisable: ldr r0,[r4,#0x318]; cmp r0,#1; blt skip
 *                          -> int PowerHal_Wrap_scnDisable(int handle)
 *   0x2b2ec  scnUnreg:   same handle in r0, then the handle field is zeroed
 *                          -> int PowerHal_Wrap_scnUnreg(int handle)
 *   0x2b104  scnConfig:  ldr.w r0,[r4,#0x318]; movs r1,#0xc; movw/movt r2,#...
 *                        movs r3,#0; strd r6,r6,[sp]  (r6 = 0)
 *                          -> four register args plus two stack words, i.e.
 *                          int PowerHal_Wrap_scnConfig(int handle, int cmd,
 *                                                     int param, int a3,
 *                                                     int a4, int a5)
 *
 * The parameter lists above are documentation, not a contract: every function
 * ignores its arguments. That is ABI-safe on AArch32 AAPCS regardless of the
 * real prototype, because callers put arguments in r0-r3 and on the stack and
 * the *caller* pops the stack words. Declaring them (unused) keeps the source
 * self-documenting; the compiler emits no argument handling at all.
 *
 * RETURN VALUES
 * -------------
 * scnReg returns NULL. The callers only pass the handle back to these same five
 * functions (never dereferencing it, never free()ing it - checked at all 19 call
 * sites), and every one of them is guarded by "handle >= 1", so NULL makes the
 * decoder skip the power-hint path entirely. That is the intent: no HIDL power
 * service exists in the chroot. Returning a fake non-NULL pointer would instead
 * risk a free()/dereference of something that lives in this .so's .bss.
 *
 * Everything else returns 0 (PowerHAL "no error"), so a caller that does not
 * test the handle still sees success.
 *
 * BUILD
 * -----
 *   arm-linux-gnueabihf-gcc -marm -O2 -shared -fPIC -nostdlib -nostartfiles \
 *     -Wl,-soname,libpowerhalwrap_vendor.so -Wl,--allow-shlib-undefined \
 *     -o out-tools/libpowerhalwrap_vendor.so \
 *     Tools/a3-vcodec-32/powerhalwrap-stub.c
 *
 * -nostdlib/-nostartfiles: the file must not pull a libc DT_NEEDED, because its
 * consumers are bionic libraries loaded by the bionic linker inside the chroot.
 * Only raw integer code is emitted, no relocations against libc.
 *
 * The file is installed as /vendor/lib/libpowerhalwrap_vendor.so in the chroot,
 * which is the path libvcodecdrv.so both DT_NEEDEDs and mentions in its
 * dlopen() string table.
 */

/* Keep -Wall quiet without <stddef.h>: we only need "nothing yet". */
#define UNUSED(x) (void)(x)

/* Marker the CI smoke test can grep for, and a breadcrumb for anyone who finds
 * this .so on a device and wonders where it came from. */
__asm__(".pushsection .rodata\n"
        ".globl a3_powerhalwrap_stub_id\n"
        "a3_powerhalwrap_stub_id:\n"
        ".asciz \"a3-vcodec-32 powerhalwrap no-op stub\"\n"
        ".popsection\n"
        ".pushsection .note.GNU-stack,\"\",%progbits\n"
        ".popsection\n");

#define A3_EXPORT __attribute__((visibility("default"), used))

/*
 * Scenario registration. The real implementation opens the MediaTek power HIDL
 * service and registers a scenario, returning a positive handle. NULL tells the
 * caller "no power service", which is exactly right in the chroot.
 */
A3_EXPORT void *PowerHal_Wrap_scnReg(void)
{
	return 0;
}

A3_EXPORT int PowerHal_Wrap_scnUnreg(int handle)
{
	UNUSED(handle);
	return 0;
}

A3_EXPORT int PowerHal_Wrap_scnEnable(int handle, int timeout)
{
	UNUSED(handle);
	UNUSED(timeout);
	return 0;
}

A3_EXPORT int PowerHal_Wrap_scnDisable(int handle)
{
	UNUSED(handle);
	return 0;
}

A3_EXPORT int PowerHal_Wrap_scnConfig(int handle, int cmd, int param,
                                      int a3, int a4, int a5)
{
	UNUSED(handle);
	UNUSED(cmd);
	UNUSED(param);
	UNUSED(a3);
	UNUSED(a4);
	UNUSED(a5);
	return 0;
}
