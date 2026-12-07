# Vendor source edits — videocodec (VDEC/VENC) stack

Bounded, mechanical edits to `kernel/6.18/vpu/vendor/videocodec/**`. Everything
else is handled by a shim in `kernel/6.18/vpu/compat/videocodec/`.

Rule applied: an edit is only acceptable when no header/macro shim can express
the change. Both edits below change a *type* that the C language makes
unshimmable (a function's own definition vs. its declared prototype, and a
struct field's function-pointer type).

Baseline for "what the vendor tree had": `/workspace/test/ref-a10/drivers/misc/mediatek/videocodec/`
(the vendored copy is byte-identical to it apart from these two edits:
`diff -rq` clean before the edits).

---

## 1. `mt6771/common/hal/src/hal.c:16-28` — HAL prototypes now match `hal_api.h`

What changed (3 definitions, 4 lines):

```diff
-VAL_RESULT_T eHalInit(void **a_phHalHandle)
+VAL_RESULT_T eHalInit(unsigned long *a_phHalHandle,
+			HAL_CODEC_TYPE_T a_eHalCodecType)
...
-VAL_RESULT_T eHalDeInit(void **a_phHalHandle)
+VAL_RESULT_T eHalDeInit(unsigned long *a_phHalHandle)
...
-VAL_RESULT_T eHalCmdProc(void **a_hHalHandle,
+VAL_RESULT_T eHalCmdProc(unsigned long *a_hHalHandle,
```

Why it cannot be a shim: the vendor tree declares these three functions in
`videocodec/include/kernel/hal_api.h` with `unsigned long *` handles and an
extra `HAL_CODEC_TYPE_T` argument for `eHalInit`, then *defines* them in hal.c
with `void **` and a different arity. C rejects that mismatch
("conflicting types for 'eHalInit'"), and a macro cannot change the definition
of a function that already has a declaration in the same TU without also
breaking the declaration. No vendor caller exists (grep: only hal.c and
hal_api.h mention them; the driver never calls eHalInit/eHalDeInit/eHalCmdProc),
so aligning the definitions with the header changes no behaviour — hal.c is a
stub in the vendor tree itself (each function just returns
`VAL_RESULT_NO_ERROR`).

## 2. `mt6771/videocodec_kernel_driver.c:3375` — `vcodec_remove()` returns void

```diff
-static int vcodec_remove(struct platform_device *pDev)
+static void vcodec_remove(struct platform_device *pDev)
 {
 	pr_debug("%s\n", __func__);
-	return 0;
 }
```

Why it cannot be a shim: `struct platform_driver.remove` changed from
`int (*)(struct platform_device *)` to `void (*)(...)` (5.18). The type lives in
the struct definition in a mainline header — a macro cannot rewrite a struct
member's type — and the function body must stop returning a value. This is the
standard mechanical 5.18 port of every platform driver.

---

## Not edited, on purpose

* `videocodec_kernel_driver.c` `#if 0` blocks, the stale `mmsys_cg_check` /
  `smi_debug_bus_hanging_detect_ext2` externs in `videocodec_kernel_driver.h`
  (only referenced from comments — no undefined symbols result), and the
  vendor's `VCODEC_DEBUG`/`KS_POWER_WORKAROUND` knobs are left exactly as-is.
* The `vcodec_venc_pmqos(enc_cur_job)` call at line 1400 sits outside the
  `#ifdef VCODEC_DVFS_V2` that declares `enc_cur_job` — a vendor bug that only
  shows without `CONFIG_MTK_QOS_SUPPORT`. Not edited: `-DVCODEC_DVFS_V2` in
  `compat/videocodec/ccflags.inc` restores the vendor's build configuration
  (they always defined it through `CONFIG_MTK_QOS_SUPPORT`) and needs no source
  change.
