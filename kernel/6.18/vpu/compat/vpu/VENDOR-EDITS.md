# Vendor source edits (VPU 2.0 / MT6771 stack)

Policy: a vendor `.c`/`.h` is edited only when no header/macro shim can express
the 4.19 -> 6.18 change. Each edit below is mechanical (type/arity/first-arg),
not a refactor, and is the minimum needed for the file to parse.

Reference for "vendor tree had": `/workspace/test/ref-a10/drivers/misc/mediatek/vpu/`.
Verify the whole delta with:

    diff -ru /workspace/test/ref-a10/drivers/misc/mediatek/vpu/2.0 \
            kernel/6.18/vpu/vendor/vpu/2.0

## 1. `vendor/vpu/2.0/vpu_drv.c:69` — `vpu_remove()` forward declaration

* Changed: `static int vpu_remove(struct platform_device *dev);`
  -> `static void vpu_remove(struct platform_device *dev);`
* Why not a shim: the return type is part of the function's own definition and
  of the `struct platform_driver.remove` member type. A macro cannot change a
  declared return type, and casting the initialiser (`.remove = (void *)...`)
  would silently hide a genuine prototype mismatch in every later use.
* Vendor tree had: `int` (4.19 `platform_driver.remove` returned int).

## 2. `vendor/vpu/2.0/vpu_drv.c:130-133` — `struct platform_driver` initialiser

* Changed: dropped the two lines
  `.suspend = vpu_suspend,` and `.resume  = vpu_resume,`.
* Why not a shim: `struct platform_driver` no longer has `suspend`/`resume`
  members (they were removed in 5.0 in favour of `struct dev_pm_ops`). A
  designated initialiser for a nonexistent member cannot be macro-mapped
  without also renaming the member.
* Equivalent functionality preserved: the driver already supplies
  `driver.pm = &vpu_pm_ops` (unchanged, `vpu_pm_ops` calls the same
  `vpu_suspend()`/`vpu_resume()`), so system sleep/resume behaviour is
  identical. The legacy callbacks were redundant in 4.19 as well.
* Vendor tree had: all four members (`.probe/.remove/.suspend/.resume`).

## 3. `vendor/vpu/2.0/vpu_drv.c:1596` — `vpu_remove()` definition

* Changed: `static int vpu_remove(struct platform_device *pDev)`
  -> `static void vpu_remove(struct platform_device *pDev)`, and its trailing
  `return 0;` deleted.
* Why not a shim: same reason as (1).
* Vendor tree had: `int` return, `return 0;` at the end.

Nothing else in `vendor/vpu/**` was touched. In particular `mt6771/*` is
byte-identical to the reference tree.
