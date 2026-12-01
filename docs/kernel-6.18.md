# Linux 6.18.58 kernel build (A3 / MT6771)

The default kernel is now **6.18.58** (cosmo-linux618 baseline). The kernel job
in `.github/workflows/build.yml` sets `KVER=6.18.58` and `Tools/build-kernel.sh`
defaults to the same version. CI's `cancel-in-progress` is enabled and the rootfs
job runs unconditionally after a successful kernel build, so a push supersedes a
stale run and every build produces a flashable rootfs.

## Inputs

| Path | Role |
|---|---|
| `kernel/6.18/patches/*.patch` | board patches (6.12 board ports rebased to 6.18.58; includes `0001-a3-6.18-board-ports.patch`) |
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
