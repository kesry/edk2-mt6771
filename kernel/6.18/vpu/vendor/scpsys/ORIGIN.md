# Provenance

Copied verbatim from `Winkmoon/android_kernel_xinran_oppo_mt6771`, branch
`android10`:

| file | vendor path |
|---|---|
| `clk-mt6771-pg.c` | `drivers/clk/mediatek/clk-mt6771-pg.c` (142 910 bytes) |
| `clk-mt6771-pg.h` | `drivers/clk/mediatek/clk-mt6771-pg.h` (1 930 bytes) |

They are **not compiled**: the vendor file is built against the vendor clock
framework (`clk-mtk-v1.h`, `mt_clk_register_power_gate()`, `__clk_lookup()`) and
against OPPO-private headers (`soc/oplus/system/oppo_project.h`), none of which
exist in mainline 6.18. They are kept here as the authoritative reference for
every register value the compatibility layer uses: each constant and each power
sequence in `compat/scpsys/a3-scpsys.c` carries a `clk-mt6771-pg.c:LINE` comment
pointing back into these files.

The DT binding header `include/dt-bindings/clock/mt6771-clk.h` is copied into
`compat/scpsys/include/dt-bindings/clock/` because the clock ids the vendored
DTS uses (`SCP_SYS_DIS` = 3, `SCP_SYS_VEN` = 6, `SCP_SYS_VDE` = 13, ...) must be
the same numbers as the provider registers.
