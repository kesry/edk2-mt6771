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

## 3. `videocodec_kernel.c:41-85` — user VA to PA without a page-table walk

The vendor `pmem_user_v2p_video()` walked `current->mm` itself
(`pgd_offset` / `pud_offset` / `pmd_offset` / `pte_offset_map`, then
`pte_val()`). On 6.18 `pte_offset_map()` is a macro that expands to
`___pte_offset_map()`, which is not exported to modules, so the whole module
fails to link:

```
ERROR: modpost: "___pte_offset_map" [a3-videocodec.ko] undefined!
```

Observed on the first real CI build of this branch (#952), and it is the only
symbol in the entire port that could not be resolved against 6.18's exports.

```diff
-	pgd = pgd_offset(current->mm, va);
-	...
-	pte = pte_offset_map(pmd, va);
-	if (pte_present(*pte)) {
-		pa = (pte_val(*pte) & PHYS_MASK & (PAGE_MASK)) | pageOffset;
-		pte_unmap(pte);
-		return pa;
-	}
+	if (get_user_pages_fast(va & PAGE_MASK, 1, 0, &page) != 1)
+		return 0;
+	pa = page_to_phys(page) | pageOffset;
+	put_page(page);
+	return pa;
```

Why it cannot be a shim: the walk is the body of a function defined in vendor
code, and no macro can turn an unexported internal (`___pte_offset_map`) into an
exported one. `get_user_pages_fast()` is `EXPORT_SYMBOL_GPL` and this module is
GPL, so the replacement is a supported call.

Behavioural difference: the page is pinned only for the duration of the call,
whereas the vendor's walk never pinned anything at all. The caller programmes
VDEC/VENC with the physical address and relies on userspace keeping the buffer
mapped for the lifetime of the job, which is what the vendor code assumed too.
`EXPORT_SYMBOL(pmem_user_v2p_video)` is kept: the vendor exports it for its own
out-of-tree users.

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

## 4. `mt6771/videocodec_kernel_driver.c` — 让 probe 幂等

**位置**：`vcodec_probe()`，`vcodec_class = class_create(THIS_MODULE, VCODEC_DEVNAME);` 之前。

**问题（真机 2026-12-07 观测）**：

```
sysfs: cannot create duplicate filename '/class/Vcodec'
kobject: kobject_add_internal failed for Vcodec with -EEXIST
Vcodec 16000000.vdec_gcon: probe with driver Vcodec failed with error -17
```

第一次 probe 建好 class 与 `/dev/Vcodec`、`/dev/Vcodec2` 之后，在后面的
`devm_clk_get("MT_CG_VDEC")` 处拿不到时钟返回 `-EPROBE_DEFER`（那个时钟目前没有
provider，见 `docs/vpu-port.md` Phase 2）；内核随后重试 probe，第二次执行
`class_create("Vcodec")` 必然 `-EEXIST`，于是驱动**永久失败**而不是继续重试。

**改法**（机械改动，语义不变）：

```c
if (vcodec_class) {
        pr_debug("[VCODEC] device nodes already created, skipping\n");
        return 0;
}
```

**为什么不做成兼容层**：这是 probe 内部的控制流，没有 API 形状变化可以拦截；改的是厂商
代码本身，所以记录在此。等 Phase 2 把 `MT_CG_VDEC` 等时钟补齐后，这段保护不再被触发，
届时可以选择回退。
