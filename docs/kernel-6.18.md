# Linux 6.18.58 kernel build (A3 / MT6771)

The default kernel is now **6.18.58** (cosmo-linux618 baseline). The kernel job
in `.github/workflows/build.yml` sets `KVER=6.18.58` and `Tools/build-kernel.sh`
defaults to the same version. CI's `cancel-in-progress` is enabled and the rootfs
job runs unconditionally after a successful kernel build, so a push supersedes a
stale run and every build produces a flashable rootfs.

## Inputs

| Path | Role |
|---|---|
| `kernel/6.18/patches/*.patch` | board patches (6.12 board ports rebased to 6.18.58; includes `0001-a3-6.18-board-ports.patch`). `0005-a3-mainline-dts.patch` adds the mainline-ized board tree `mt6771-oppo-a3-padt00.dts`, which `Tools/build-kernel.sh` ships as `boot/a3-padt00.dtb` (GRUB entry A1) - it is a separate file so that `boot/a3.dtb` and the `Tools/fdt_merge.js` path stay untouched |
| `kernel/6.18/connectivity/` | vendored cosmo-linux618 connectivity stack (CONSYS/WMT/STP/ROM patch/BTIF/EMI/MT6631 WLAN/BT/GPS) |
| `kernel/6.18/config.fragment` | extra defconfig options, appended after the board patch |

`Tools/build-kernel.sh` no longer calls `Tools/fetch-vendor-wireless.sh` and no
longer sets `WIFI_VENDOR`, `WIFI_SOURCE`, `WIFI_MAKE_VARS`, `CONFIG_MTK_PLATFORM`
or `CONFIG_MTK_COMBO_CHIP`. Instead, for `KVER=6.18.58` it copies
`kernel/6.18/connectivity/` into `drivers/misc/mediatek-connectivity/` after
applying the board patch (the patch already adds the Kconfig/Makefile hooks).

The old gen3/vendor wiring (including the `A3_CONSYS_PWR` hack) is gone from the
6.18 port: non-connectivity board changes keep the 6.12 patch set; connectivity
uses the cosmo implementation.

## Config alignment checklist

The final `.config` (board patch plus fragment) must keep the A3 board options
and use the cosmo names for connectivity.

A3 board options (from the 6.12 board patch, rebased to 6.18; several are
repeated or added by `config.fragment`):

- `CONFIG_MMC_MTK=y` (with the A3 no-pinctrl / slow-MMC handling)
- `CONFIG_USB_MTU3=y` (USB 3.0 / OTG gadget)
- `CONFIG_DRM_PANEL_A3_NT36672=y` (A3 panel)
- `CONFIG_A3_TOUCH_TIMELINE=y` (touch bring-up timeline)
- `CONFIG_MTK_SCP=y` / `CONFIG_MTK_SCPSYS=y` / `CONFIG_MTK_SCPSYS_PM_DOMAINS=y`
- `CONFIG_PSTORE=y` / `CONFIG_PSTORE_RAM=y`
- `CONFIG_TASKSTATS=y`, `CONFIG_TASK_XACCT=y`, `CONFIG_TASK_IO_ACCOUNTING=y`
- `CONFIG_CRYPTO_LZ4=y`, `CONFIG_CRYPTO_LZ4HC=y`, `CONFIG_LZ4_COMPRESS=y`,
  `CONFIG_ZRAM_BACKEND_LZ4=y`, `CONFIG_ZRAM_DEF_COMP_LZ4=y`
- `CONFIG_FAT_FS=y`, `CONFIG_VFAT_FS=y`, `CONFIG_MSDOS_FS=y`

Connectivity options (cosmo 6.18, not the old vendor symbols):

- `CONFIG_CFG80211=m`
- `CONFIG_NL80211_TESTMODE=y`
- `# CONFIG_CFG80211_WEXT is not set`
- `CONFIG_MTK_WCN_CONSYS=m`
- `CONFIG_MTK_WCN_GEN3=m`
- `CONFIG_MTK_WCN_BT_HCI=m`
- `CONFIG_BT=m`
- `CONFIG_BT_LE=y`
- `# CONFIG_MTK_PLATFORM is not set` / `CONFIG_MTK_COMBO*` old vendor symbols absent
- `# CONFIG_MT6771_CONSYS is not set`
- `CONFIG_CMDLINE_FORCE` cleared and `CONFIG_ZFS` cleared by `build-kernel.sh`

The connectivity Kconfig names come from `kernel/6.18/connectivity/Kconfig`; do
not reintroduce the 6.12 vendor names (`MTK_COMBO`, `MTK_COMBO_CHIP_*`,
`WLAN_DRV_BUILD_IN`, `MTK_BTIF`) in the 6.18 fragment.

## Build and artifacts

```
KVER=6.18.58 OUT=$PWD/out-kernel sh Tools/build-kernel.sh
```

Outputs: `out-kernel/a3-kernel-boot.tar.gz` containing `boot/Image`,
`boot/a3.dtb`, `boot/config-6.18.58`, `boot/System.map-6.18.58`,
`lib/modules/6.18.58/...`, optional `fnnas/trim_acl_shim.ko` and
`tools/a3_peek.ko`, and `install.sh`. CI uploads this bundle as
`kernel-boot-<run>` and builds a flashable fnOS rootfs image from it.

## Device tree

`arch/arm64/boot/dts/mediatek/mt6771-oppo-a3.dts` is compiled by the kernel
(`make dtbs`), not taken from the vendor blob. `Tools/build-kernel.sh` builds
`dtbs` after `Image` and stages the result as `boot/a3.dtb`; the DTB in the
bundle must therefore carry the 6.18 board description:

- `/consys@18070000` with `memory-region`, `resets = <&watchdog 12>`,
  `reset-names = "mcu"` and `vcn18/vcn28/vcn33-supply`
- `/toprgu@10007000` compatible `mediatek,mt8183-wdt` and `#reset-cells = <1>`

Quick check on a bundle:

```
node -e 'const b=require("fs").readFileSync("boot/a3.dtb");
for (const s of ["mediatek,mt8183-wdt","mediatek,mt6771-consys","vcn18-supply","consys-reserve-memory"])
  console.log(s, b.includes(Buffer.from(s)))'
```

The vendor blob (`Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb`) is only an
input for `Tools/patch-bundle-dtb.sh`'s LK overlay merge, never the kernel DTB.

## microSD (MSDC1) enumeration fixes

MSDC1 (`msdc@11240000`, the microSD slot) failed to enumerate on 6.18: every
command that waits for a response came back `host->error = 0x1` (REQ_CMD_EIO,
whose only source is MSDC_INT_RSPCRCERR). Two vendor behaviours were missing:

1. **Clear `SDC_ADV_CFG0` INDEX_CHECK/ENDBIT_CHECK** — `0006-a3-msdc1-check-endbit.patch`.
   The vendor driver clears both bits for MSDC1 during init
   (`msdc_set_check_endbit(host, 0)` for `host->id == 1` in `ComboA/sd.c`; bits 15/14
   of offset `0x64` per `ComboA/msdc_reg.h`). Mainline `mtk-sd.c` never touches either
   bit, so the controller rejects the response as a CRC error. The patch keys the clear
   on `msdc_is_sd_host()` — the MT6771 host whose second register window is
   `msdc1_top@11e10000`, i.e. `top_base_is_emmc == false` from patch 0004.

2. **`no-mmc; no-sdio;` on `msdc@11240000`** — `Tools/fdt_merge.js` `wireMsdc1Sd()`.
   The vendor `cust_mt6771_msdc.dtsi` marks the slot SD-only. Without these the MMC
   core also walks the SDIO (CMD5) and MMC (CMD1) probe sequences, which surfaces as
   "Card stuck being busy! __mmc_poll_for_busy" between every real SD attempt; the SD
   path (CMD8, ACMD41) is unchanged.

## Wireless scaffolding

The abandoned vendor gen3/gen4m glue is gone: the A3_* diagnostic drivers
(`a3-consys.c`, `a3-wmt-bridge.c`, `a3-wmac.c`, `a3-wmt-stubs.c`) and their
Kconfig/Makefile entries were removed. Only two headers stay under
`drivers/net/wireless/mediatek/` because the cosmo stack includes them by bare
name: `mtk_wcn_cmb_stub.h` and `wmt_build_in_adapter.h`.

## A3 adaptations inside the vendored connectivity stack

`kernel/6.18/connectivity/` is cosmo's delta, copied verbatim except for the
changes below. Each one is marked `[A3]` in the source so a future cosmo update
can be diffed against them.

1. `common/common_main/platform/mt6771.c`, `consys_read_reg_from_dts()`:
   the DT `pinctrl-names = "on","off"` states are no longer mandatory. Cosmo's
   board file supplies them because its device tree sits on `mt8183.dtsi` with
   the mainline MT8183 pin controller. This port has no pinctrl *provider* for
   MT6771 (`drivers/pinctrl/mediatek/pinctrl-a3.c` registers a gpio_chip and
   debugfs only), so `devm_pinctrl_get()` cannot resolve the states and the old
   `return -1` aborted the whole CONSYS probe.

2. `common/common_main/platform/mt6771.c`, `consys_set_if_pinmux()`: falls back
   to programming the IOCFG mode registers directly, which is what the vendor
   kernel does. GPIO113-121 land in `0x100053e0` / `0x100053f0`: 3-bit field,
   4-bit stride, `reg = 0x300 + (pin / 8) * 0x10`, `bit = (pin % 8) * 4`.
   Power-on writes mode 1, power-off mode 0.

   Evidence for the mode value and the register layout:
   - vendor `drivers/pinctrl/mediatek/pinctrl-mtk-mt6771.h` (ALPS tree):
     GPIO113 `CONN_TOP_CLK`, 114 `CONN_TOP_DATA`, 115 `CONN_BT_CLK`,
     116 `CONN_BT_DATA`, 117-119 `CONN_WF_HB0..2`, 120 `CONN_WB_PTA`,
     121 `CONN_HRST_B` — all function **1**.
   - the stock `odmdtbo.img` overlays carry `gpio_init_default` with
     GPIO113-121 at mode 0, i.e. LK leaves them as GPIO, so Linux must mux
     them itself (this is why the fallback is needed, not cosmetic).

Everything else the driver needs is already in `mt6771-oppo-a3.dts`:
`consys@18070000` (4 register windows, 2 interrupts, `memory-region`,
`resets`/`reset-names = "mcu"`, `vcn18/vcn28/vcn33-supply`), `btif@1100c000`,
and `wifi@180f0000` (`compatible = "mediatek,wifi"`, `hardware-values =
<0x788 0xa5800 0xa5800>`, `wifi-dma` clock).

## Experimental second board file (`a3-mainline.dtb`)

`arch/arm64/boot/dts/mediatek/mt6771-oppo-a3-mainline.dts` describes the same
board on top of the upstream MT8183 SoC description (`mt8183.dtsi` +
`mt6358.dtsi`), which is the approach cosmo-linux618 uses: MT6771 is register
compatible with MT8183, so eMMC, PMIC, clocks, the pin controller and the
display pipeline come from upstream drivers instead of the vendor-shaped flat
tree.

It is **built but not installed by default**: `Tools/build-kernel.sh` stages
`boot/a3.dtb` (the flat tree) and additionally `boot/a3-mainline.dtb`. GRUB
keeps booting `a3.dtb`. To try the experimental one on hardware:

```sh
cp /boot/a3.dtb /boot/a3-vendor.dtb      # keep the working one
cp /boot/a3-mainline.dtb /boot/a3.dtb
reboot
```

What it contains: eMMC (`&mmc0`, 8-bit, fixed 3.3 V, 200 MHz cap), USB role
switch (`&ssusb`, peripheral default), DSI panel (`oppo,a3-nt36672` on
`&dsi0`), the CONSYS/BTIF/WiFi trio with real pinctrl states from
`mediatek,mt8183-pinctrl`, and the reserved-memory regions that belong to our
software stack (SSPM/SCP share, CONSYS EMI).

Touch and charger are described with facts from the OPPO A3 Android 8.1 kernel
source (`oppo-source/A3-8.1-kernel-source`, `oppo6771_18611.dts`):
`nova_nt36672@62` on `&i2c0` (0x11007000, SDA GPIO82 / SCL GPIO83) and
`bq25890h-charger@6a` on the controller at 0x11017000. Watch the labels: MT6771
calls 0x11017000 controller 5 while mt8183.dtsi calls it `i2c11` (its clocks are
still named I2C5), so the charger sits on `&i2c11`. Both drivers poll when no
interrupt is described, and the touch driver drives reset/IRQ itself on the same
pins the vendor DT lists (GPIO42 output, GPIO1 input).

Deliberately absent: the fuel-gauge/battery profile (the vendor board file
carries a per-model battery table behind an mfd cell that is not instantiated
from DT yet) and GPU/audio.

LK's own carve-outs (ATF, TEE, SPM, SCP, modem, framebuffer, ccci, vpu) are not
declared there: `Tools/patch-bundle-dtb.sh` merges them out of
`Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb` into whichever DTB the bundle carries,
and duplicating an LK no-map region hangs early boot.

## Which device tree the bundle boots

`boot/a3.dtb` is built from the **vendor blob**
(`Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb`) plus the LK reserved-memory
merge, not from `mt6771-oppo-a3.dts`. The blob is the tree the 6.12 kernel
boots with: it carries the 29 mainline compatibles and the rewritten clock
properties that the decompiled DTS lost (307 property differences in total,
including the i2c `clocks`/`clock-div`/`clock-frequency` sets).
`Tools/fdt_merge.js` additionally injects the CONSYS `vcn18/vcn28/vcn33-supply`
properties so the connectivity stack can power the chip.

`boot/a3-custom.dtb` is the DTB compiled from `mt6771-oppo-a3.dts` — kept for
comparison, not booted. `boot/a3-stock.dtb` is the same base tree without the
supply injection (pure A/B reference).

Because the base tree has no reset provider for CONSYS (its `toprgu` keeps the
vendor compatible), `consys_hw_reset_bit_set()` and `consys_set_if_pinmux()`
write TOPRGU / IOCFG themselves, exactly like stock: `0x10007018`, bit 12,
key `0x88000000` (the sequence mainline `mtk_wdt.c` uses).

## Config parity with the 6.12 build

`kernel/6.18/config.fragment` carries everything the 6.12 build had that the
6.18 defconfig does not, each block with the reason and the source it came
from. The list below is the audit trail; the fragment is the source of truth.

| Block | Why | Source |
|---|---|---|
| EFI stub (`EFI`, `EFI_STUB`, `EFI_GENERIC_STUB`, `EFI_ARMSTUB_DTB_LOADER`, `EFI_PARAMS_FROM_FDT`, `EFI_ESRT`, `EFI_EARLYCON`, `EFI_VARS_PSTORE`, `EFIVAR_FS`) | GRUB refuses a kernel without a PE/COFF header; it is also what `CONFIG_DMI` needs on arm64 | GRUB `loader/efi/linux.c:106`, `kernel/6.12.115/patches/0006` |
| `PCI`, `PCI_MSI`, `DMI_SYSFS`, `FW_CFG_SYSFS*` | fnOS identifies the machine through SMBIOS/DMI; without it sysinfo crashes and the Web API answers 502 | `0006` |
| `SCSI`, `BLK_DEV_SD`, `MD`, `BLK_DEV_DM`, `DM_*`, `TARGET_CORE`, `BTRFS_FS`, `QUOTA`, `QFMT_*`, ext4 ACL/security | fnOS storage stack | `0007` |
| legacy iptables NAT/filter/mangle | 6.18 moved them behind `NETFILTER_XTABLES_LEGACY` / `IP_NF_IPTABLES_LEGACY`; nftables NAT alone is not parity with 6.12 | `net/ipv4/netfilter/Kconfig:14-22` |
| `SYSFB`, `SYSFB_SIMPLEFB`, `DRM_SIMPLEDRM` | without an fbdev driver nothing can be printed to the panel, so a booting kernel looks like a hang | the flat DT's `simple-framebuffer` node |
| `NVMEM_MTK_EFUSE` | the MT8183 DSI PHY reads calibration from efuse | `mt8183.dtsi` `mipi_tx0` |
| `RTC_DRV_MT6397` | `wmt_detect_pwr.c` takes a vendor-only `mtk_rtc.h` path unless this is `=y` | cosmo's own config |

Deliberate differences from 6.12, with the reason:

- `MTK_COMBO`, `MTK_COMBO_CHIP_CONSYS_6771`, `WLAN_DRV_BUILD_IN`, `MTK_BTIF`,
  `A3_CONSYS_PWR`: the abandoned vendor gen3 glue; the 6.18 port uses cosmo's
  `MTK_WCN_CONSYS`/`MTK_WCN_GEN3`/`MTK_WCN_BT_HCI`.
- `CFG80211_WEXT` / `WEXT_CORE` / `WEXT_PROC`: cosmo ships the stack with WEXT
  off (the vendored `gl_init.c` / `gl_cfg80211_compat.c` have both paths
  guarded); enabling it compiles code paths cosmo never tested.
- `CRC32_SLICEBY8`, `LIBCRC32C`, `CRC64_ROCKSOFT`, `GENERIC_VDSO_TIME_NS`,
  `RODATA_FULL_DEFAULT_ENABLED`: symbols removed or renamed in 6.18. `CRC32`
  now provides crc32c as well (`lib/crc/Kconfig:56`).
- `PROC_PID_CPUSET`, `SYSFS_SYSCALL`: deprecated; `CPUSETS_V1` is off and
  `SYSFS_SYSCALL` defaults to n.

## Device trees in the bundle

| File | Contents |
|---|---|
| `a3.dtb` | **booted by GRUB.** The vendor blob (`a3-v186-tgpio.dtb`) + LK reserved-memory merge + the three CONSYS supplies |
| `a3-stock.dtb` | the same base tree **without** the supply injection - the byte-for-byte tree the 6.12 kernel boots with (`bb45ac3e…`), for A/B |
| `a3-custom.dtb` | compiled from `mt6771-oppo-a3.dts`, kept for comparison only |
| `a3-otg.dtb`, `a3-host.dtb` | `a3.dtb` with `dr_mode` switched |
| `a3-mainline.dtb` | the experimental `mt8183.dtsi` board file |

The invariant `a3.dtb` = `a3-stock.dtb` + exactly the three supply properties is
checked by the verifier after every build.
