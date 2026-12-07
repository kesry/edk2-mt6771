# VPU 2.0 (MT6771) compatibility layer for mainline Linux 6.18

Vendor sources: Android 4.19 MediaTek `drivers/misc/mediatek/vpu/` (VPU 2.0 +
`mt6771/` platform glue), vendored under `kernel/6.18/vpu/vendor/vpu/`.
Goal of this layer: **compile** those six vendor objects against
`linux-6.18.58` with unmodified vendor code wherever a shadow header or a macro
can express the API change.

Build set (what the module is):

    2.0/vpu_drv.c  2.0/vpu_algo.c  2.0/vpu_dbg.c
    mt6771/vpu_hw.c  mt6771/vpu_reg.c  mt6771/vpu_profile.c

Nothing here is a rewrite of the driver: it is a shim layer for the 12 vendor
headers that no longer exist plus one `.c` file with the platform services that
mainline either does not have (ION, M4U) or provides with a different API
(dma-buf, generic IOMMU).

---

## 1. Reproduce the build

    cd /workspace/test/edk2-mt6771
    ./Tools/vendor-shim-test.sh vpu           # add --clean to start from zero

Result on this tree (`/workspace/test/edk2-mt6771`, gcc 12.2, linux-6.18.58):

    CC [M]  vendor/vpu/2.0/vpu_drv.o
    CC [M]  vendor/vpu/2.0/vpu_algo.o
    CC [M]  vendor/vpu/2.0/vpu_dbg.o
    CC [M]  vendor/vpu/mt6771/vpu_hw.o
    CC [M]  vendor/vpu/mt6771/vpu_reg.o
    CC [M]  vendor/vpu/mt6771/vpu_profile.o
    CC [M]  compat/vpu/shims/vpu_plat_compat.o
    LD [M]  a3-vpu.o a3-vpu.ko
    == vpu: all objects compiled ==          # exit 0

18 compiler warnings, all inherited from the vendor code (missing prototypes,
`++`/`--` on bools, one format-string mismatch). No warnings come from a shim.

**modpost note.** This kernel tree has no `Module.symvers` until a full
`make Image` runs, so modpost cannot resolve any kernel symbol and prints
`ERROR: modpost: "free_irq" [... a3-vpu.ko] undefined!` for ~124 core symbols.
`Tools/vendor-shim-test.sh` therefore passes `KBUILD_MODPOST_WARN=1` and success
means "every object compiled". Proof that the link is otherwise clean: run
modpost by hand against a synthetic `Module.symvers` generated from the tree's
`EXPORT_SYMBOL` lines plus the `DMA_BUF` namespace entries —

    make -C work/linux-6.18.58 ARCH=arm64 M=/workspace/vendor-build/vpu \
         KBUILD_EXTRA_SYMBOLS=/tmp/fake_symvers modules

leaves only `__arch_copy_from_user`, `__arch_copy_to_user` (exported from
`arch/arm64/lib/*.S`, missed by the `.c`-only scan) and `_dev_err` (exported
through `define_dev_printk_level()`), i.e. **no symbol is missing that a built
kernel would not provide** and no shim-level stub is missing.

---

## 2. Dependency -> shim map

Paths are relative to `kernel/6.18/vpu/compat/vpu/`. "Status" means *runtime*
status, not compile status: **real** = does what the vendor API did,
**degraded** = works but with different semantics or a narrower feature set,
**stub** = compiles, does nothing.

| Vendor dependency (4.19) | Shim file | What the shim actually uses in 6.18 | Status |
|---|---|---|---|
| `ion.h` (`ion_alloc`, `ion_import_dma_buf_fd`, `ion_map_kernel`, `ion_unmap_kernel`, `ion_free`, `ion_client_create/destroy`, `ion_kernel_ioctl`, `g_ion_device`) | `include/ion.h` + `shims/vpu_plat_compat.c` | `dma_buf_get()/put()`, `dma_buf_vmap()/vunmap()` (via `struct iosys_map`), `get_dma_buf()`, `dma_alloc_coherent()`/`dma_free_coherent()` on the VPU device | **degraded** (import/map/free real; `ion_alloc` is coherent alloc, `ion_kernel_ioctl` IOVA reservation is a no-op) |
| `mtk/mtk_ion.h` (heap-type masks) | `include/mtk/mtk_ion.h` | constants only; heap numbers kept bit-identical to the vendor header | stub-by-nature (selector, unused by 6.18 code) |
| `mtk/ion_drv.h` (`ION_CMD_*`, `struct ion_mm_data`, `struct ion_sys_data`, `ION_MM_CONFIG_BUFFER_EXT`, `ION_SYS_GET_PHYS`) | `include/mtk/ion_drv.h` | consumed by `ion_kernel_ioctl()` in the shim `.c`: config returns 0, `GET_PHYS` answers from the `dma_alloc_coherent()` bus address | **degraded** |
| `m4u.h` (`m4u_create_client`, `m4u_alloc_mva`, `m4u_dealloc_mva`, `m4u_destroy_client`, `m4u_cache_sync`, `m4u_config_port`, `M4U_PORT_VPU1`, `M4U_PROT_*`, `M4U_FLAGS_*`) | `include/m4u.h` + `shims/vpu_plat_compat.c` | `iommu_get_domain_for_dev()` on the VPU platform device + `iommu_map()`/`iommu_unmap()` with `IOMMU_READ|IOMMU_WRITE`; IOVA from a private bump allocator over the vendor window `0x7DA0_0000..0x8260_0000` | **degraded** (see §3.2 — not the M4U port/domain model) |
| `mach/mt_iommu.h` (`mtk_iommu_register_fault_callback`, `mtk_iommu_unregister_fault_callback`, `mtk_iommu_callback_ret_t`) | `include/mach/mt_iommu.h` + shim `.c` | `iommu_set_fault_handler(domain, ...)` with an 8-slot port->callback table; the generic `iommu_fault_handler_t(domain, dev, iova, flags, token)` is adapted to the vendor `(port, mva, data)` signature | **real** (per-domain, not per-port, see §3.5) |
| `sync_write.h` (`mt_reg_sync_writel/writew/writeb/writeq`) | `include/sync_write.h` | `__raw_writel()` + `mb()` — the vendor body verbatim; the vendor's MMIO is already `__iomem` | **real** |
| `helio-dvfsrc-opp.h` (`VCORE_OPP_0/1`) | `include/helio-dvfsrc-opp.h` | constants only (the file does not exist in the vendor tree at all; see `docs/vpu-port-inventory.md` §3.1). `vpu_hw.c` only needs the numbers | stub-by-nature |
| `mtk_vcorefs_manager.h` (`vcorefs_get_curr_vcore`, `vcorefs_get_curr_ddr`, `PM_QOS_VCORE_OPP`) | `include/mtk_vcorefs_manager.h` | `vcorefs_get_curr_*()` return fixed 800000 uV / level 0; `pm_qos_add_request`/`pm_qos_update_request` are neutralised macros (mainline `pm_qos` only has CPU-latency classes) | **stub** |
| `mmdvfs_mgr.h` (`mmdvfs_set_fine_step`, `MMDVFS_SCEN_VPU_KERNEL`, `MMDVFS_FINE_STEP_UNREQUEST`) | `include/mmdvfs_mgr.h` | scenario enum + `return 0`; only reachable when the vendor's own `MMDVFS` define is on (it is off in `vpu_hw.c:29`) | **stub** |
| `smi_public.h` (`smi_debug_bus_hang_detect`, `smi_bus_prepare_enable`, ...) | `include/smi_public.h` | no-op macros, identical to the vendor header's own `#else` branch; only reachable from `MTK_VPU_SMI_DEBUG_ON` (off) | **stub** |
| `mtk_devinfo.h` (`get_devinfo_with_index`) | `include/mtk_devinfo.h` | returns 0 instead of reading the mt6771 efuse word (no mainline efuse/devinfo driver for this SoC) | **stub** (see §3.4) |
| `mt-plat/met_drv.h` (`MET_PRINTK`, `met_tag_*`) | `include/mt-plat/met_drv.h` | no-ops; the actual MET tracepoints live in the vendor `met_vpusys_events.h`, which still compiles | **stub** |
| `class_create(THIS_MODULE, name)` | `include/vpu_compat_early.h` | `#define class_create(owner, name) class_create(name)` (self-non-expanding macro) | **real** |
| `wakeup_source_init(&embedded, name)`, `__pm_stay_awake`, `__pm_relax` | `include/vpu_wakeup_compat.h` + shim `.c` | mainline `wakeup_source_register()` returns a *pointer*; the shim keeps an 8-slot table "vendor's embedded struct -> registered struct" and forwards stay/relax votes to the registered one | **real** (table is fixed-size) |
| `struct timespec` + `getnstimeofday()` | `include/vpu_compat_early.h` | `#define timespec timespec64`, `getnstimeofday(ts) -> ktime_get_real_ts64(ts)` | **real** |
| `hrtimer_init()` | `include/vpu_compat_early.h` | `hrtimer_setup(timer, NULL, clock_id, mode)`; vendor assigns `.function` right after | **real** |
| `strlcpy()` | `include/vpu_compat_early.h` | `static inline` wrapper over `strscpy()` that keeps `strlcpy`'s `strlen(src)` return value | **real** |
| `kallsyms_lookup_name("tracing_mark_write")` | `include/vpu_compat_early.h` | `#define kallsyms_lookup_name(name) 0UL`; the symbol is no longer exported to modules (6.7+) | **stub** |
| `event_trace_printk()` (vendor `trace_events.h` patch, used by `vpu_trace_begin/end`) | `include/vpu_compat_early.h` | no-op macro: atrace `B|`/`E|` markers are not emitted | **stub** |
| `platform_driver.remove` returning `int`, `platform_driver.suspend/resume` | 3 edits in `vendor/vpu/2.0/vpu_drv.c`, see `VENDOR-EDITS.md` | `void remove()`; legacy suspend/resume members dropped (`driver.pm` was already set) | **real** (equivalent behaviour) |

Shim-only files: `ccflags.inc` (`-DMTK_VPU_CORE=2 -DMTK_VPU_DVT` and `-include
vpu_compat_early.h`, applied per object through `CFLAGS_<obj> +=` so they do not leak
into the a3-videocodec module built from the same directory), `objs.inc` (adds
`compat/vpu/shims/vpu_plat_compat.o` to `a3-vpu-y`; both `kernel/6.18/vpu/Makefile`
and the generated out-of-tree Kbuild include it),
`include/vpu_wakeup_compat.h`, `shims/vpu_plat_compat.c` (~670 lines, contains
the ION / M4U / fault-callback / wakeup implementations).

Vendor edits: exactly 3, all in `2.0/vpu_drv.c` (see `VENDOR-EDITS.md`).
`mt6771/*` is byte-identical to the reference tree.

---

## 3. Functional gaps — what compiles but will NOT work

Ordered by how much it blocks a working VPU.

### 3.1 There is no ION, so userspace cannot get buffer MVAs (blocker)

The vendor userspace (`libvpu` + camera algos) allocates buffers through the
MediaTek ION driver (`/dev/ion`, `ION_MM_CONFIG_BUFFER_EXT` to reserve an IOVA
range in M4U, `ION_MM_GET_IOVA` to read it back) and hands the VPU driver the
resulting IOVA in `struct vpu_plane.ptr`. The kernel driver only *imports* the
dma-buf fd to keep the buffer alive (`vpu_drv.c:306`) and **never maps user
buffers into the IOMMU itself** — that mapping is entirely ION's job.

Mainline has no Android ION and this shim does not recreate it:
* `ion_import_dma_buf_fd()` is real (`dma_buf_get`), but the handle carries no
  IOVA, and `ion_kernel_ioctl(ION_CMD_MULTIMEDIA, ION_MM_CONFIG_BUFFER_EXT)`
  returns 0 without reserving anything.
* `ION_SYS_GET_PHYS` answers with a `dma_alloc_coherent()` bus address, which
  is only meaningful for the kernel-internal buffers that
  `vpu_alloc_shared_memory()` allocates.

Consequence: any request that passes real image buffers will feed the firmware
addresses that are not mapped in the VPU's IOMMU domain → IOMMU fault (which
our fault handler only logs) or silent corruption. To fix: a userspace-visible
allocator that is both DMA-heap based and can mint IOVAs in one IOMMU domain
(dma-heap + `iommu_map` in a VPU-owned domain, or a small `/dev/vpu-dma` node in
this driver), plus porting the MTK ION ioctl surface (`ION_MM_CONFIG_BUFFER`,
`ION_MM_GET_IOVA`) onto it, plus a matching `libvpu` change. This is the single
largest piece of work left and it is *outside* this driver.

### 3.2 `m4u_alloc_mva()` is `iommu_map()`, not M4U — IOVA model differs

The vendor's M4U allocator owns *one* page table per port, keeps
`M4U_FLAGS_START_FROM`/`M4U_FLAGS_FIX_MVA` reservations from ION, and guarantees
the layout the firmware expects (`VPU_MVA_RESET_VECTOR = 0x7DA0_0000`,
`VPU_MVA_MAIN_PROGRAM = 0x7DB0_0000`, `VPU_MVA_RESERVED_END = 0x8260_0000`).
The shim:
* uses the VPU device's **DMA/IOMMU domain** (`iommu_get_domain_for_dev`) —
  the same domain dma-iommu uses for `dma_map_*`, so its IOVAs and ours share
  the address space but not the allocator;
* keeps a per-client bump pointer over `0x7DA0_0000..0x8260_0000`. By luck
  this *does* reproduce the vendor layout for the firmware image, because the
  first two vendor allocations are the 1 MiB reset vector and the 3 MiB main
  program (`VPU_SIZE_RESET_VECTOR = 0x100000`) — so reset vector lands exactly
  at `0x7DA0_0000` and main program at `0x7DB0_0000`;
* ignores the `prot`-implied mapping attributes beyond read/write (no MTK
  `M4U_PROT_CACHE`/`SHARE`/`SEC` semantics → no CCI/coherency hints);
* has a 32-entry map table per client (`VPU_COMPAT_MAX_MAPS`) and only maps
  `sg[0]` (`sg_dma_address()`, falling back to `sg_phys()`); multi-entry sg
  tables would be mapped wrongly (the vendor only ever passes 1-entry tables).

To make it faithful: allocate the VPU's IOVAs through
`iommu_alloc_iova`-style bookkeeping in a dedicated (non-DMA) domain attached
with `IOMMU_DOMAIN_UNMANAGED`, or reserve the vendor window via
`iommu_map` at probe and hand out sub-ranges; then implement the cache-sync ops
with `dma_sync_sgtable_for_device()`.

### 3.3 No DVFS: fixed clock/voltage, and the clock tree may not exist

`vcorefs_*` return a constant 800 mV, `mmdvfs_*` are no-ops, and the vendor
PM-QoS classes (`PM_QOS_VCORE_OPP`, `PM_QOS_MM_MEMORY_BANDWIDTH`) do not exist
in mainline, so all vcore/bandwidth votes are dropped. The driver still calls
`clk_set_parent()` on 30+ named clocks from DT (`clk_top_mmpll_d6`, ...,
`mtcmos_vpu_*`); if the upstream mt6771 clock driver does not expose those
names, `devm_clk_get()` fails, probe continues (the vendor logs and returns
-ENOENT per clock but keeps going) and the VPU will run with unclocked/unpowered
hardware. To fix: upstream-style `devm_clk_bulk_get`/`dev_pm_domain` and an
OPP table (`dev_pm_opp`) for the DSP/vcore rails instead of the MTK DVFS APIs.

### 3.4 `get_devinfo_with_index(3)` returns 0 — core count is fabricated

`vpu_hw.c:2884` derives the number of VPU cores from efuse word 3
(`(get_devinfo_with_index(3) & 0xC00) >> 10`). The shim returns 0, i.e. "the
fuse says one core". On a 2-core MT6771 this makes the driver bring up only
core 0 and leave core 1 (second DSP, `0x1920_0000`) untouched. To fix: read the
real efuse — either an upstream nvmem cell for the MTK efuse controller, or
hard-code the value observed on this board.

### 3.5 IOMMU fault callback is per-domain, vendor's was per-port

`mtk_iommu_register_fault_callback(port, ...)` becomes
`iommu_set_fault_handler(domain, ...)` and the port is only remembered to
reconstruct the vendor callback arguments. All ports of the domain share one
handler; a fault on another port of the same IOMMU would be reported to the VPU
callback as if it were a VPU fault. `vpu_m4u_fault_callback()` only logs, so the
practical damage is a wrong log line, not a wrong recovery.
The signal itself is not guaranteed either: mainline `mtk-iommu` may consume the
fault internally (`report_iommu_fault()` is only reached if the driver calls
it). Verify on hardware; if it does not fire, the vendor's "dump VPU state on
IOMMU fault" debug path is dead.

### 3.6 Everything MET/atrace is gone

`event_trace_printk()` (vendor-patched `trace_events.h`) is a no-op and
`kallsyms_lookup_name()` is forced to 0, so `vpu_trace_begin/end()` — the
atrace markers SysTrace used to collect VPU firmware timeline — emit nothing.
`vpu_profile.c`'s own `met_vpusys_events.h` tracepoints still compile and fire
if the MET tracepoint module ever exists, but the MET driver itself
(`met_tag_*`, `met_mode`) is a no-op. Debug impact only, no functional impact.

### 3.7 Wakelock table is fixed-size and pointer-keyed

The 8-slot "embedded struct -> registered wakeup source" table is sized for the
vendor's usage (1 + 2 wakelocks). If a future code path calls
`wakeup_source_init()` more often, the 9th call returns `-ENOMEM` (ignored by
the vendor) and that wakelock silently does not exist. Keys are the address of
the vendor's embedded struct, which is stable in this driver (globals), but the
table is never shrunk on module unload (the module has no such path).

### 3.8 Probe needs DT nodes and properties that upstream mt6771 DTS may lack

The vendor probe requires `compatible = "mediatek,vpu_core0..2"` nodes with
`reg` (DSP registers), an interrupt, **and the custom properties
`bin-phy-addr` / `bin-size`** pointing at the 44 MiB firmware image that LK
pre-loads. Without those, probe returns `-ENODEV` before any shim is exercised.
The shims also *find the device by those same compatible strings*, so they go
hand in hand: no DT node ⇒ `m4u_create_client()`/`ion_alloc()` fail with
-ENODEV and log once.

### 3.9 DMA mask / coherent allocation assumptions

`ion_alloc()` uses `dma_alloc_coherent()` on the VPU device. The vendor driver
never calls `dma_set_mask*()`; for DT platform devices the default coherent
mask is 32-bit, so an allocation above 4 GiB cannot happen — fine for MT6771
(4 GB DRAM) but worth knowing before blaming the shim if `ion_alloc` returns
NULL on a different board.

---

## 4. Files

    compat/vpu/
      README.md                 this file
      VENDOR-EDITS.md           the 3 vendor-source edits, with justification
      ccflags.inc               -D's for the vendor config + -include early header
      objs.inc                  a3-vpu-y += compat/vpu/shims/vpu_plat_compat.o
      include/
        vpu_compat_early.h      forced-include: strlcpy, timespec, class_create,
                                hrtimer_init, kallsyms, event_trace_printk
        vpu_wakeup_compat.h     wakeup_source_init/__pm_stay_awake/__pm_relax
        ion.h                   ION API on dma-buf
        mtk/mtk_ion.h           heap masks
        mtk/ion_drv.h           ION ioctl ABI structs/enums
        m4u.h                   M4U API on the generic IOMMU, M4U_PORT_VPU1
        mach/mt_iommu.h         mtk_iommu fault callbacks
        sync_write.h            mt_reg_sync_write*
        smi_public.h            no-op SMI helpers
        mtk_devinfo.h           get_devinfo_with_index()
        mt-plat/met_drv.h       MET no-ops
        mmdvfs_mgr.h            mmdvfs no-op
        mtk_vcorefs_manager.h   vcorefs constants + pm_qos neutralisation
        helio-dvfsrc-opp.h      VCORE_OPP_* numbers
      shims/
        vpu_plat_compat.c       implementations: ION, M4U, fault cb, wakeup
