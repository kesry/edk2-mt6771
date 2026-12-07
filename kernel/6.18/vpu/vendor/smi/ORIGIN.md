# Provenance

Copied verbatim from `Winkmoon/android_kernel_xinran_oppo_mt6771`, branch `android10`,
`drivers/misc/mediatek/smi/`:

| file | vendor path | size |
|---|---|---|
| `smi_drv.c` | `smi_drv.c` | 42 441 |
| `smi_public.h` | `smi_public.h` | 1 507 |
| `smi_reg.h` | `smi_reg.h` | 5 027 |
| `mt6771/smi_conf.h` | `mt6771/smi_conf.h` | 12 061 |
| `mt6771/smi_hw.h` | `mt6771/smi_hw.h` | 1 053 |
| `mt6771/smi_port.h` | `mt6771/smi_port.h` | 1 183 |

Not compiled: `smi_drv.c` is written against the vendor SMI/IOMMU stack (its own
`smi_dev[]` device model, `mtk_iommu` variants, MMPROFILE, MMDVFS hooks) and does
not build on 6.18 without a large shim layer. It is kept as the reference for the
two things the compatibility layer actually needs:

* `smi_bus_prepare_enable()` / `smi_bus_disable_unprepare()` - what "enable the
  LARB" means (smi_drv.c:189, 391): `clk_prepare_enable()` the LARB's clocks and
  run the per-LARB configuration writes.
* the per-LARB register values: `mt6771/smi_conf.h` (e.g. LARB1:
  `SMI_LARB_CMD_THRT_CON` 0x24 = 0x300246, `SMI_LARB_SW_FLAG` 0x40 = 0x1) and the
  subsystem-to-LARB mapping in `mt6771/smi_hw.h` (SYS_DIS -> LARB0+common,
  SYS_VDE -> LARB1, SYS_VEN -> LARB4).
