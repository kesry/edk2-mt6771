# compat/videocodec — shim layer for the MediaTek VDEC/VENC char driver

Ports the vendor Android-10 VDEC/VENC stack
(`vendor/videocodec/` = `ref-a10/drivers/misc/mediatek/videocodec/`) to compile
against mainline Linux 6.18 for the OPPO A3 (MT6771).

Compiled units (from `Tools/vendor-shim-test.sh`):

    videocodec_kernel.c                       (user VA->PA helper, exported)
    mt6771/videocodec_kernel_driver.c         (3673 lines: char dev /dev/Vcodec, power, IRQ, ioctl)
    mt6771/common/drv/src/drv_base.c          (mutex/semaphore wrappers)
    mt6771/common/drv/src/dvfs_v2.c           (codec-history frequency estimator)
    mt6771/common/hal/src/hal.c               (stub in the vendor tree itself)
    mt6771/common/val/src/val.c               (OSAL trace/memcmp/time shims)

It is **not** an IOMMU/M4U/ION port: this driver has no M4U, no ION, no
firmware, no MET/CMDQ. Buffers are allocated by userspace and handed in as
physical addresses; the driver only mmaps them (`remap_pfn_range`) and turns
a user VA into a PA with `get_user_pages_fast()` + `page_to_phys()`
(`videocodec_kernel.c: pmem_user_v2p_video()`; the vendor version walked
`current->mm` itself, which a module cannot do on 6.18 - VENDOR-EDITS.md #3).

## Reproducing

    cd /workspace/test/edk2-mt6771 && ./Tools/vendor-shim-test.sh videocodec

Result (2026-12-07, after the script gained `KBUILD_MODPOST_WARN=1`):

    CC [M]  vendor/videocodec/videocodec_kernel.o
    CC [M]  vendor/videocodec/mt6771/videocodec_kernel_driver.o
    CC [M]  vendor/videocodec/mt6771/common/drv/src/drv_base.o
    CC [M]  vendor/videocodec/mt6771/common/drv/src/dvfs_v2.o
    CC [M]  vendor/videocodec/mt6771/common/hal/src/hal.o
    CC [M]  vendor/videocodec/mt6771/common/val/src/val.o
    LD [M]  a3-videocodec.o / a3-videocodec.ko
    == videocodec: all objects compiled ==
    exit 0

0 errors; the only warnings are `-Wmissing-prototypes` (39), `-Wempty-body`
(19, from `if (x) pr_debug(...)` where the vendor `#undef pr_debug`s it to
nothing) and `-Wunused-variable` (3 clock pointers under
`#ifndef CONFIG_MTK_SMI_EXT`). All 48 undefined symbols of the linked
`a3-videocodec.o` are `EXPORT_SYMBOL`ed by the 6.18 tree (checked with
`nm -u` + `EXPORT_SYMBOL` grep), so nothing needs a fake kernel stub — the
`modpost: ... undefined!` noise is only the missing `Module.symvers` of a
not-yet-built tree.

## Dependency map

`status` — **real**: works on 6.18, same semantics as the vendor kernel;
**degraded**: compiles and is called, but silently does less than the vendor
one; **stub**: compiles into a no-op, feature is gone.

| Vendored dependency (include name) | Shim file | What the shim really uses in 6.18 | status |
|---|---|---|---|
| `<linux/clk.h>` + `mach/mt_clkmgr.h` (`videocodec_kernel_driver.c:3301-3325`) | `include/mach/mt_clkmgr.h` (+ mainline `linux/clk.h`) | The driver already asks the mainline CCF by DT name: `devm_clk_get(dev, "MT_CG_VDEC"/"MT_CG_VENC"/"MT_SCP_SYS_VDE"/"MT_SCP_SYS_VEN"/"MT_SCP_SYS_DIS")`, `clk_prepare_enable()`, `clk_disable_unprepare()`. `mt_clkmgr.h` is only reached when `CONFIG_MTK_CLKMGR` is set, which we do not set; the shim just falls back to `<linux/clk.h>` so a globally-defined `CONFIG_MTK_CLKMGR` from another stack cannot break this one. | real |
| `"mt-plat/sync_write.h"` (`mt_reg_sync_writel`, 1 call site via `VDO_HW_WRITE`) | `include/mt-plat/sync_write.h` | `writel()`/`writew()`/`writeb()`/`writeq()` + `wmb()`; `mt_reg_sync_readl` -> `readl()`. The vendor version was `__raw_writel()` + `mb()`. | real |
| `<mt-plat/dma.h>` | `include/mt-plat/dma.h` | Nothing: the stack uses no legacy mt65xx-GDMA symbol (`grep mt65xx_/gdma/MAX_DMA` — no hits). Header kept for `MAX_DMA_ADDRESS`/`MAX_DMA_CHANNELS`. | stub (unused) |
| `<mmdvfs_pmqos.h>` | `include/mmdvfs_pmqos.h` | `MAX_FREQ_STEP` (6, real value), `mmdvfs_qos_get_freq_steps()` -> `-ENODEV`, `pm_qos_update_request()` -> no-op macro. Mainline removed the generic `pm_qos_*request` API in 5.6 and has no MMDVFS. | stub |
| `<mmdvfs_config_util.h>` | `include/mmdvfs_config_util.h` | `MMDVFS_FINE_STEP_*` / OPP-count constants copied verbatim (they are part of the ioctl ABI), `mmdvfs_set_fine_step()` -> `-ENODEV`. | stub (constants real) |
| `<mtk_smi.h>` | `include/mtk_smi.h` | Data only, copied verbatim from ref-a10: `enum mmdvfs_voltage_enum` (`MMDVFS_VOLTAGE_LOW/HIGH`, used as `DVFS_LOW/HIGH`) and `enum MTK_SMI_BWC_SCEN`. | real (values) |
| `"smi_public.h"` (`smi_bus_prepare_enable(SMI_LARB1,"VDEC")` :567, `SMI_LARB4,"VENC"` :670, matching disable :635/:701) | `include/smi_public.h` | `SMI_LARB0..20` enum; `smi_bus_prepare_enable()`/`smi_bus_disable_unprepare()`/`smi_debug_bus_hang_detect()`/`smi_sysram_enable()`/`smi_mm_first_get()` are inline no-ops that `pr_info_once()` on first use. Vendor signatures preserved exactly (`s32 (const u32 id, const char *user)`). | stub (functional gap #2) |
| `<mtk_hibernate_dpm.h>` | `include/mtk_hibernate_dpm.h` | `mt_irq_set_sens()`/`mt_irq_set_polarity()` -> `irq_set_irq_type(IRQ_TYPE_LEVEL_LOW/HIGH)`. Only reached with `CONFIG_MTK_HIBERNATION`, which is not set. | real (unused) |
| `<mach/diso.h>` | `include/mach/diso.h` | Nothing (vendor calls nothing from it; MTK DISO is covered by mainline power domains). | stub (unused) |
| `<asm/sizes.h>` | `include/asm/sizes.h` | `#include <linux/sizes.h>` (asm/sizes.h was folded in 4.20). | real |
| `<linux/pm_qos.h>` (+ the vendor PM-QoS classes) | mainline header; `include/mmdvfs_pmqos.h` | `struct pm_qos_request` is still in 6.18, so the driver's globals stay valid objects; the four `pm_qos_add_request()` calls are inside `#ifdef CONFIG_MTK_QOS_SUPPORT` (off), the two `pm_qos_update_request()` calls inside the `VCODEC_DVFS_V2` block go through the no-op macro. Vendor classes `PM_QOS_MM_MEMORY_BANDWIDTH`/`PM_QOS_VDEC_FREQ`/`PM_QOS_VENC_FREQ` are local placeholder ids (only ever handed to our own stub). | stub |
| `<linux/pm_runtime.h>`, `<linux/of*.h>`, `<linux/suspend.h>`, `<linux/regulator/consumer.h>`, `<linux/compat.h>` | mainline | Untouched, real APIs (`pm_runtime_get_sync`, `of_iomap`, `irq_of_parse_and_map`, `pm_notifier`, `compat_ptr`/`compat_uptr_t`). | real |

### 4.19 -> 6.18 fixups force-included into every TU

`ccflags-y += -include .../include/videocodec_compat_early.h`

| Vendor usage | 6.18 replacement | where | status |
|---|---|---|---|
| `struct timeval` + `do_gettimeofday()` (`dvfs_v2.c:60`, `val.c:260`) | own `struct timeval` + `ktime_get_real_ts64()` (kept as *wall clock*: it is exported to userspace through the `eVideoGetTimeOfDay` ioctl) | early header §1 | real |
| `class_create(THIS_MODULE, name)` (`driver.c:3224,3245`) | 6.4 dropped the owner arg: `#define class_create(owner, name) class_create(name)` (self-reference is not re-expanded) | early header §2 | real |
| `pud_offset(pgd_t *, va)` (`videocodec_kernel.c:67`) | 4.11+ takes `p4d_t *`: wrapper does `pud_offset(p4d_offset((pgd_t *)pgd, va), va)` | early header §3 | real |
| `VAL_RESULT_T`, `HAL_CODEC_TYPE_T`, `HAL_CMD_T` used as plain typedefs (`include/kernel/hal_api.h`) — the vendor tree **never defines the last two** and only declares `enum VAL_RESULT_T` | forward `typedef enum VAL_RESULT_T VAL_RESULT_T;` (completed by the vendor's own `val_types_public.h`) + minimal `HAL_CODEC_TYPE_T`/`HAL_CMD_T` enums for the prototypes and the three `HAL_CMD_SET_*` cases in hal.c | early header §4 | real (compile-only; hal.c is a vendor stub) |
| `get_detect_count()`/`set_detect_count()` (`driver.c:2257-2264`) | no-op (MTK aee printk-throttle counter, no mainline counterpart, declared nowhere in the tree) | early header §5 | stub |
| `compat_alloc_user_space()` (5 sites, `driver.c:2705-2819`) | removed in 5.17; restored as "user stack below the syscall frame": `(compat_user_stack_pointer() - len) & ~15` | early header §6 | degraded (functional gap #4) |

### Compile configuration

`ccflags.inc` adds the vendor's own include dirs, `-DMTK_VIDEOCODEC_DRIVER`,
`-DVCODEC_DVFS_V2`, `-Wno-error` and the force-include.

`-DVCODEC_DVFS_V2` is required, not cosmetic: `vcodec_lockhw()` calls
`vcodec_venc_pmqos(enc_cur_job)` at line 1400 *outside* the `#ifdef
VCODEC_DVFS_V2` that declares `enc_cur_job`. The vendor always built with it on
(it is implied by `CONFIG_MTK_QOS_SUPPORT`), so this reproduces the vendor
configuration without editing the source.

Deliberately **not** defined: `CONFIG_MTK_QOS_SUPPORT`, `CONFIG_MTK_SMI_EXT`,
`CONFIG_MTK_CLKMGR`, `CONFIG_MTK_HIBERNATION`.

### In-tree build (both stacks in one module)

`kernel/6.18/vpu/Makefile` builds `a3-vpu.o` and `a3-videocodec.o` in *one*
Kbuild, so `compat/vpu/ccflags.inc` and `compat/videocodec/ccflags.inc` apply to
all objects of both stacks, and each `vpu_compat_early.h` /
`videocodec_compat_early.h` is force-included into the other stack's sources.
Verified compatible: a build with the combined flag set
(`-I compat/vpu/include -include vpu_compat_early.h -DMTK_VPU_CORE=2
-DMTK_VPU_DVT` *and* ours) compiles all videocodec units with 0 errors and 0
warnings beyond the style ones. The two early headers overlap only on
`class_create()` (identical definition, legal macro redefinition); vpu's
`timespec->timespec64`, `strlcpy`, `kallsyms_lookup_name` and `hrtimer_init`
macros are harmless for this stack. Keep it that way: this stack relies on
`CONFIG_MTK_QOS_SUPPORT`/`CONFIG_MTK_CLKMGR`/`CONFIG_MTK_SMI_EXT` staying
undefined module-wide — defining any of them enables vendor code paths
(`pm_qos_add_request()`, `.owner` on `struct pm_qos_request`) that no longer
exist in 6.18. `include/mach/mt_clkmgr.h` falls back to `<linux/clk.h>` for this
reason.

## Functional gaps — what compiles but will not work

Nothing below is fixable from the shim layer; each one is a separate piece of
work. Ordered by "how far does it get you".

**1. `vcodec_probe()` cannot succeed: there is no clock provider for the gates
it asks for.** The five `devm_clk_get(&pdev->dev, ...)` calls at
`videocodec_kernel_driver.c:3301-3325` run against the `vdec_gcon@16000000` node,
whose `clock-names` are exactly `MT_SCP_SYS_DIS MT_SCP_SYS_VDE MT_SCP_SYS_VEN
MT_CG_VDEC MT_CG_VENC` (`mt6771-oppo-a3.dts:2893-2900`) — the names match, but
nothing in 6.18 binds `compatible = "mediatek,vdec_gcon"` / `"mediatek,venc_gcon"`
as a clock driver: they are plain `syscon` clock providers (`#clock-cells = 1`,
phandles `0x48`/`0x49`) and the tree only contains `clk-mt6765-vcodec.c`, which
binds `"mediatek,mt6765-vcodecsys"` — a node the board DTS does not have. So
`of_clk_get()` returns `-EPROBE_DEFER`, `probe()` returns `PTR_ERR()` and
`/dev/Vcodec` never appears (module loads, IRQs are requested at `module_init`
time, but every power path below stays dead). Fix: write the VDEC/VENC gate
clock driver (model it on `drivers/clk/mediatek/clk-mt6765-vcodec.c`: gate
registers live in the `vdec_gcon`/`venc_gcon` MMIO windows, ids 1/2 = the
vdec/venc engine gates, plus the LARB gates used by `smi_larb1`/`smi_larb4`),
or add `*_vcodecsys` nodes with the existing compatible and re-point
`clock-names`. `MT_SCP_SYS_*` are MTCMOS power-domain bits, not clocks, in
mainline terms: the DT currently points them at topckgen ids (`0x2e 0x03/0x0d/0x06`),
and 6.18 has no MT6771 scpsys/MTCMOS driver at all, so correct power sequencing
means `power-domains` properties + a mt6771 `mtk-pm-domains` table, not
`clk_prepare_enable()`.

**2. SMI/LARB is a no-op: the VDEC/VENC masters would hang the interconnect on
first memory access.** `smi_bus_prepare_enable(SMI_LARB1, "VDEC")` /
`(SMI_LARB4, "VENC")` (`driver.c:567,670`) and their disable counterparts are
stubs, and nothing programs the LARB port routing/OSTD settings that MTK's
`clk-mt6771-vcodec`/smi stack did. Even with gap #1 fixed, the larb1/larb4
clocks stay off. Fix: bind the stack to the real larb devices
(`smi_larb1@16010000`, `smi_larb4@17010000` are in the DTS) and implement the
four `smi_public.h` entry points on `devm_clk_get()` + `clk_prepare_enable()`
with the vendor's per-user refcounting; for the register side, mainline's
`drivers/memory/mtk-smi.c` already knows how to program a larb — but only for
`"mediatek,mtNNNN-smi-larb"` compatibles, while the board DTS says
`"mediatek,smi_larb1"/"mediatek,smi_larb"` (underscore). The DT compatibles and
a `mtk_smi_larb` platform entry for MT6771 have to be added before mainline SMI
can carry this driver.

**3. MMDVFS / EMI bandwidth voting is gone.** `mmdvfs_qos_get_freq_steps()`
returns `-ENODEV` at probe, so the driver keeps its single fallback step; the
DVFS-v2 estimator in `dvfs_v2.c` still runs (it is fed by the LOCKHW/UNLOCKHW
handles) but its decisions go into no-op `pm_qos_update_request()` calls. Net
effect: VDEC/VENC run at whatever rate the clocks came up with — functionally
OK, no DVFS, no EMI-bandwidth/QoS arbitration, which is exactly the mobile
power/thermal story. Fix: none available downstream; mainline has no MMDVFS
equivalent (the closest is `devfreq` + interconnect QoS, which mt6771 does not
use yet).

**4. 32-bit userspace compat ioctls use a resurrected hack.**
`compat_alloc_user_space()` no longer exists; the shim allocates the bounce
struct *below the compat syscall frame* on the user stack, which is what the
removed upstream implementation did, but on arm64 there is no red zone and no
stack-limit check, so a 32-bit process whose stack bottom is close to the guard
page can have the kernel write below it. 64-bit userspace is unaffected (it
goes through `vcodec_unlocked_ioctl` directly). Fix: rewrite the six cases at
`driver.c:2697-2830` to `kmalloc()` a kernel buffer, run the copy helpers
against it, and give the native handler a kernel-pointer variant — the shape
`ION`/`vhost` moved to after the helper was removed.

**5. The buffer path assumes "physical address == what the HW sees".** The
driver maps user PAs straight into the VDEC/VENC command queues
(`pmem_user_v2p_video()`: one-shot GUP + `page_to_phys()`, `remap_pfn_range()` for mmap) with no
pinning, no IOMMU, no dma-buf. That is correct only on a system where LARB1/4
are *not* behind an IOMMU and the userspace buffer is physically contiguous and
never migrated: a swapped-out or COW-broken PTE yields a stale/garbage PA, and
the moment mainline attaches an IOMMU to larb1/larb4 (`mediatek,iommu` — the
board DTS has no `iommus` property yet) every one of these PAs becomes an
untranslated address and the HW faults. Fix: repin the buffer with
`pin_user_pages()` (or import it as a dma-buf) and program the IOMMU domain
instead of passing PAs, i.e. the `dma-buf + dma_map_sg` model mainline's V4L2
mtk-vcodec already uses.

**6. Register windows / IRQ plumbing are real but not resource-checked.**
`of_iomap("mediatek,vdec")` gives `0x16020000` (0x10000 long) and the driver
then uses `+0x1000` as VLD and `+0x29000`-sized offsets relative to
`VDEC_BASE_PHY 0x16000000` in the mmap/range checks and `vdec_polling_status()`
dumps; `venc` is mapped from `0x17020000` (0x1000 long) while the code also
touches `0x17020000+0x05C/0x060`, and `vdec_gcon` is mapped separately. Several
of those reads can fall outside the mapped windows. IRQs come from
`irq_of_parse_and_map()` on the same nodes (vdec 250, venc 247 in this DT) and
are `request_irq()`ed once in `module_init` (not per device, not devm), with
`IRQF_TRIGGER_LOW`; `disable_irq()` on a level IRQ follows. Before bring-up,
check every base+offset against the DTS `reg` ranges and convert the global IRQ
requests to per-device devm ones.

## This driver vs. mainline's V4L2 mtk-vcodec

The vendor driver is not a media driver: it is a raw char device (`/dev/Vcodec`,
major 160) whose ioctls (`MFV_*`, `VCODEC_*` in
`videocodec_kernel_driver.h`) let a userspace codec stack — Android's
`libvcodec`/OMX, which owns bitstream parsing and rate control — build hardware
command queues and post them. The kernel side only arbitrates HW ownership
between decoder/encoder clients, gates clocks and MTCMOS, waits for the ISR,
translates user VA to PA and mmaps register/physical windows; it has no concept
of a frame, a format, a queue or a control, and its HAL/VAL/DRV layers here are
empty trace wrappers (`hal.c` 46 lines, `val.c` 264 lines, `drv_base.c` mutex
and semaphore wrappers). Mainline's
`drivers/media/platform/mediatek/vcodec/` is instead a V4L2 mem2mem driver:
`/dev/videoN` with `v4l2_ioctl`, vb2 queues fed by dma-buf, in-kernel per-codec
decoders (`vdec_h264/vp8/vp9/hevc/av1`) that parse headers and program the same
registers, V4L2 controls instead of userspace register soup, and genpd/devm
based power; it currently supports mt8173/mt8183/mt8192/mt8195 —
**not MT6771** — so neither stack is turnkey on this board. A mainline-facing
front end would therefore be a V4L2 m2m driver that owns `/dev/videoN` and the
vb2 queues, keeps this char driver's register/power/IRQ/lock code as the
back-end (the pieces worth reusing are exactly what compiles here:
`of_iomap` bases, `mt_reg_sync_writel` register access, the ISR + HW-lock
arbitration), and translates V4L2 controls/codec parameters into the command
descriptors the vendor HAL expects — or, the cheaper route, add MT6771 support
to mainline mtk-vcodec (SoC data + `mtk_vcodec_dec_drv` compatible + DT) and
keep this vendor tree only as a register-reference document.
