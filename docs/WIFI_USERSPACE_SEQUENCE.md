# OPPO A3 (MT6771/MT6631) Android userspace WiFi bring-up sequence

Status: investigation document, created 2026-12-05. Source images under
`/workspace/test/android/`. All extraction was read-only (`debugfs -R "dump ..."`).
Confidence labels: **H**igh = verbatim file/string from the images or same-tree
kernel source; **M**edium = strongly indicated by binary strings plus matching
kernel code; **L**ow = inferred / needs runtime trace.

---

## 0. Executive summary

1. The boot ramdisk contains **no `.rc` files**. This is Android 10
   system-as-root: the ramdisk carries only `fstab.mt6771` and `/init`; the
   platform rc files live in `system.img` at `/init.rc`, `/init.mt6771.rc`
   (actually `/vendor/etc/init/hw/init.mt6771.rc`) and in `vendor.img` under
   `/vendor/etc/init/hw/` and `/vendor/etc/init/`. (**H**)
2. There are **two generations** of connectivity rc fragments in `vendor.img`:
   - `/vendor/etc/init/hw/init.connectivity.rc` + `/vendor/etc/init/init.wlan_drv.rc`
     + `/vendor/etc/init/init_connectivity.rc`: the **normal boot** set. Here
     `wmt_loader`/`wmt_launcher` are `class early_hal`, and the driver modules
     are loaded on `vendor.connsys.driver.ready=yes`.
   - `/vendor/etc/init/hw/factory_init.connectivity.rc` and
     `meta_init.connectivity.rc`: factory/meta mode; they define the same
     services without `class early_hal` and load modules explicitly. (**H**)
3. The userspace→kernel handshake is:
   `wmt_loader` (chip id + module init) → `wmt_launcher` (STP mode + long-lived
   `/dev/stpwmt` command responder) → `wlan_assistant` (push NVRAM) →
   `write("1")` to `/dev/wmtWifi` triggers CONSYS power-on, during which the
   kernel asks `srh_patch` and the launcher supplies **only file names and
   target addresses** via ioctls; the kernel reads the patch bytes itself. (**H**)
4. `wpa_supplicant`, `wificond`, `hostapd` and the WiFi HAL are started by
   Android framework/HAL mechanisms after `wlan0` exists; they are not part of
   the patch/MCU handshake. (**H**)
5. **Most important cross-check result:** the known-working android10 tree
   (`/workspace/test/vg3-android10`, branch `R15`) contains a series of
   connectivity commits that changed the **kernel** patch flow and reset timing.
   The 6.18 port already has the final state of the two most important ones
   (`OPT_PATCH_CHECKSUM`, normal path, single reset after all patches). Remaining
   differences are the project-specific WMT config selection and port-only
   settle/flush/retry extras around the reset. The userspace handshake itself
   is complete. Details in §7. (**H** for the tree differences; **M** for any
   causal attribution to the current blocker).

---

## 1. Boot image / ramdisk findings

`boot.img` header: `ANDROID!`, header version 2, page size 2048,
kernel size `0xad63bf`, ramdisk size `0xc8aa3`, cmdline
`bootopt=64S3,32N2,64N2 buildvariant=user`. The ramdisk is gzip+CPIO (`070701`);
parsed with a small Node script (the CPIO fields are ASCII **hex**, 8 bytes each
after the 6-byte magic; header is 110 bytes; names/data are 4-byte aligned).

Ramdisk entries: `apex/`, `debug_ramdisk/`, `dev/`, `fstab.mt6771`, `init`,
`mnt/`, `proc/`, `sys/`. **No `init.rc`, no `init.mt6771.rc`, no `*.wifi.rc`.**
Confidence: **H**.

`fstab.mt6771` (in ramdisk; identical copy also at `/vendor/etc/fstab.mt6771`):

```
/dev/block/platform/bootdevice/by-name/system  /system ext4 ro wait,,avb=boot,,first_stage_mount,avb_keys=/avb/...
/dev/block/platform/bootdevice/by-name/vendor  /vendor ext4 ro wait,,avb,,first_stage_mount,async_discard
/dev/block/platform/bootdevice/by-name/nvdata  /mnt/vendor/nvdata ext4 noatime,nosuid,nodev,noauto_da_alloc,commit=1,nodelalloc,async_discard wait,check,formattable
/dev/block/platform/bootdevice/by-name/nvcfg   /mnt/vendor/nvcfg  ...
```

So `nvdata` **is** mounted read-only at `/mnt/vendor/nvdata` by first-stage
init. Confidence: **H**.

`vendor/default.prop` sets `ro.vendor.rc=/vendor/etc/init/hw/` and
`ro.vendor.wlan.gen=gen3`; these decide which rc files `init` imports and which
WLAN module is insmodded. Confidence: **H**.

---

## 2. Verbatim init.rc service definitions and boot ordering

### 2.1 Import chain

`system.img:/init.rc` (dumped via debugfs) imports, in order:

```
import /init.environ.rc
import /init.usb.rc
import /init.${ro.hardware}.rc
import /vendor/etc/init/hw/init.${ro.hardware}.rc
import /init.usb.configfs.rc
import /init.${ro.zygote}.rc
import /init.oppo.debug.rc
import /init.oppo.rootdir.rc
```

`ro.hardware=mt6771`; the vendor file `/vendor/etc/init/hw/init.mt6771.rc`
begins:

```
# MTK platform .rc configure

import ${ro.vendor.rc}init.connectivity.rc
import ${ro.vendor.rc}init.mt6771.usb.rc
import /vendor/etc/init/hw/init.project.rc
...
```

With `ro.vendor.rc=/vendor/etc/init/hw/`, the imported connectivity file is
`/vendor/etc/init/hw/init.connectivity.rc`. Confidence: **H**.

### 2.2 `/vendor/etc/init/init_connectivity.rc` (normal-boot service definitions)

This file is **not** imported by `init.mt6771.rc`. It is the legacy/duplicate
copy that defines the WMT services with `class early_hal` and adds the coredump
actions. Verbatim relevant portion:

```
on post-fs-data
    mkdir /data/misc/firmware 0777 system system
    mkdir /data/misc/firmware/active 0777 system system
    mkdir /data/misc/firmware/push 0777 system system

on post-fs-data
    mkdir /data/vendor/stp_dump 0755 system system
    mkdir /data/vendor/connsyslog 0755 system system

on boot

# WMT
service wmt_loader /vendor/bin/wmt_loader
    class early_hal
    user system
    group system
    oneshot

service wmt_launcher /vendor/bin/wmt_launcher -p /vendor/firmware/ -o 1
    class early_hal
    user system
    group system

on property:ro.build.type=eng
    write /sys/kernel/debug/tracing/tracing_on 1

on property:persist.vendor.connsys.coredump.mode=1
    start stp_dump
...
service stp_dump /vendor/bin/stp_dump3
    user system
    group system sdcard_rw misc
    class core
    disabled

service wmt_check_patch /system/bin/wmt_check_patch
    user system
    group system
    class late_start
```

Exact flags: `wmt_loader`: `class early_hal`, `oneshot`, no `disabled`.
`wmt_launcher`: `class early_hal`, **no `oneshot`**, no `disabled`, args
`-p /vendor/firmware/ -o 1`. `-o 1` = power on CONSYS at launcher startup.
Confidence: **H** (verbatim file); confidence that this exact file is active in
this stock boot: **M** (no explicit `import` found; it may be a legacy copy —
see §2.4).

### 2.3 `/vendor/etc/init/hw/factory_init.connectivity.rc` (factory mode, close to the live bring-up)

```
on post-fs-data
...
# WiFi
    mkdir /data/misc/wifi 0770 wifi wifi
    mkdir /data/misc/wifi/sockets 0770 wifi wifi
    mkdir /data/misc/wpa_supplicant 0770 wifi wifi

on boot
# WMT
service wmt_loader /vendor/bin/wmt_loader
    user system
    group system
    oneshot

service wmt_launcher /vendor/bin/wmt_launcher -p /vendor/firmware/
    user system
    group system

service wlan_assistant /vendor/bin/wlan_assistant
    class main
    user wifi
    group system gps inet

# load wmt_drv
on boot
    insmod /vendor/lib/modules/wmt_drv.ko

# load bt_drv
on property:vendor.connsys.driver.ready=yes
    insmod /vendor/lib/modules/bt_drv.ko

# load wifi chrdev driver and wlan driver after wmt_loader finish
on property:vendor.connsys.driver.ready=yes
    insmod /vendor/lib/modules/wmt_chrdev_wifi.ko
    insmod /vendor/lib/modules/wlan_drv_${ro.vendor.wlan.gen}.ko
    start wlan_assistant

# load fmradio_drv
on property:vendor.connsys.driver.ready=yes
    insmod /vendor/lib/modules/fmradio_drv.ko

# load gps_drv
on property:vendor.connsys.driver.ready=yes
  insmod /vendor/lib/modules/gps_drv.ko
```

`meta_init.connectivity.rc` is nearly identical (`-p /vendor/firmware/`, no
`-o 1`). These two are explicitly imported by `factory_init.rc` /
`meta_init.rc`. Confidence: **H**.

### 2.4 `/vendor/etc/init/hw/init.connectivity.rc` (normal boot, as imported)

Contains directory creation and `wpa_supplicant`, but **no `wmt_loader` /
`wmt_launcher` / WLAN insmod**:

```
on post-fs-data
    chmod 0660 /dev/ttyMT2
    chown system system /dev/ttyMT2
    chmod 0660 /dev/ttyMT1
    chown system system /dev/ttyMT1
    mkdir /data/vendor/gps 0770 gps system
    chmod 666 /dev/gps_emi
    mkdir /data/vendor/wifi 0770 wifi wifi
    mkdir /data/vendor/wifi/wpa 0770 wifi wifi
    mkdir /data/vendor/wifi/wpa/sockets 0770 wifi wifi
    chown bluetooth bluetooth /dev/ttyGS2
    chmod 0660 /dev/ttyGS2

on boot
service mnld /vendor/bin/mnld
    class main
    user gps
    group gps inet misc sdcard_rw sdcard_r media_rw system radio wakelock
    socket mnld stream 660 gps system

service lbs_dbg /system/bin/lbs_dbg
    class main
    user system
    group gps inet misc sdcard_rw sdcard_r media_rw system radio

service wpa_supplicant /vendor/bin/hw/wpa_supplicant \
    -g@android:wpa_wlan0
    interface android.hardware.wifi.supplicant@1.0::ISupplicant default
    interface android.hardware.wifi.supplicant@1.1::ISupplicant default
    interface android.hardware.wifi.supplicant@1.2::ISupplicant default
    socket wpa_wlan0 dgram 660 wifi wifi
    class main
    disabled
    oneshot
```

`/vendor/etc/init/init.wlan_drv.rc` (separate file, not imported by the above)
has the module-load trigger:

```
# load wifi driver after wmt_loader finish
on property:vendor.connsys.driver.ready=yes
  insmod /vendor/lib/modules/wmt_chrdev_wifi.ko
  insmod /vendor/lib/modules/wlan_drv_${ro.vendor.wlan.gen}.ko
  start wlan_assistant
```

`/vendor/etc/init/init.wmt_drv.rc`:

```
on boot
    insmod /vendor/lib/modules/wmt_drv.ko
```

`/vendor/etc/init/android.hardware.wifi@1.0-service-lazy-mediatek.rc`:

```
service vendor.wifi_hal_legacy /vendor/bin/hw/android.hardware.wifi@1.0-service-lazy-mediatek
    interface android.hardware.wifi@1.0::IWifi default
    oneshot
    disabled
    class hal
    capabilities NET_ADMIN NET_RAW SYS_MODULE
    user wifi
    group wifi gps
```

`/vendor/etc/init/hostapd.android.rc`:

```
on post-fs-data
    mkdir /data/vendor/wifi 0770 wifi wifi
    mkdir /data/vendor/wifi/hostapd 0770 wifi wifi
    mkdir /data/vendor/wifi/hostapd/sockets 0770 wifi wifi

service hostapd /vendor/bin/hw/hostapd
    interface android.hardware.wifi.hostapd@1.0::IHostapd default
    interface android.hardware.wifi.hostapd@1.1::IHostapd default
    class main
    capabilities NET_ADMIN NET_RAW
    user wifi
    group wifi net_raw net_admin
    disabled
    oneshot
```

`/vendor/etc/init/wlan_assistant.rc` (duplicate of the service definition):

```
service wlan_assistant /vendor/bin/wlan_assistant
    class main
    user wifi
    group system gps inet
```

`/system/etc/init/wificond.rc`:

```
service wificond /system/bin/wificond
    class main
    user wifi
    group wifi net_raw net_admin
    capabilities NET_RAW NET_ADMIN
```

`dnsmasq`: **no** init.rc service definition found in system.img or vendor.img
(**H** for the search; Android uses `dnsmasq` only via the tethering/HAL path,
not directly in an rc file).

`system.img:/init.rc` in `on post-fs-data` creates the classic supplicant dirs:

```
    mkdir /data/misc/wifi 0770 wifi wifi
    mkdir /data/misc/wifi/sockets 0770 wifi wifi
    mkdir /data/misc/wifi/wpa_supplicant 0770 wifi wifi
    ...
    mkdir /data/misc/dhcp 0775 dhcp dhcp
    chmod 0660 /data/misc/wifi/wpa_supplicant.conf
```

Boot-time ordering summary (normal path as far as the images show, **M** on the
exact active import of the underscore file):

1. first-stage init mounts `/system`, `/vendor`, `/mnt/vendor/nvdata` (fstab).
2. `/init.rc` imports `init.mt6771.rc` → `init.connectivity.rc` (hw) which
   creates `/data/vendor/wifi/wpa/...` and defines `wpa_supplicant` (disabled).
3. `class early_hal` services from `/vendor/etc/init/init_connectivity.rc`
   start on `on boot`: `wmt_loader` (oneshot), `wmt_launcher` (persistent,
   `-p /vendor/firmware/ -o 1`).
4. `wmt_loader` sets `vendor.connsys.driver.ready=yes` after module init.
5. On that property: `insmod wmt_chrdev_wifi.ko`, `insmod wlan_drv_gen3.ko`,
   `start wlan_assistant` (and, in factory mode, bt/fm/gps modules).
6. Later, framework starts `wificond`, `vendor.wifi_hal_legacy`,
   `wpa_supplicant` (via HIDL), `hostapd` when needed.

---

## 3. Files extracted from the images and their roles

All dumps came from `vendor.img` unless noted. `wmt_loader`/`wmt_launcher` were
already extracted in `/workspace/test/android/extracted/bin/`; SHA256 confirmed
**identical** to the `vendor.img` copies (loader
`fcd27ff1706e98f360057727491a65345d2c04af1b5af8ae9746b05d189bb843`, launcher
`ab79b29490b81e2fd7129c8ed72276bbbb7969270e254363c7920f709272aef3`). Confidence: **H**.

| Path in image | Size | Role / evidence |
|---|---|---|
| `boot.img` ramdisk `fstab.mt6771` | 4692 | first-stage mounts incl. nvdata → `/mnt/vendor/nvdata`. **H** |
| `system.img:/init.rc` | 52874 | WiFi dirs, `chmod wpa_supplicant.conf`; imports `init.${ro.hardware}.rc`. **H** |
| `vendor.img:/etc/init/hw/init.mt6771.rc` | 45704 | imports `${ro.vendor.rc}init.connectivity.rc`; WMT proc chowns; WiFi debug props. **H** |
| `vendor.img:/etc/init/hw/init.connectivity.rc` | 1669 | normal-boot dirs + `wpa_supplicant` service, `mnld`, `lbs_dbg`. **H** |
| `vendor.img:/etc/init/init_connectivity.rc` | 1763 | `wmt_loader`/`wmt_launcher` (`class early_hal`, `-o 1`), stp_dump, wmt_check_patch. **H** |
| `vendor.img:/etc/init/init.wmt_drv.rc` | 50 | `on boot: insmod wmt_drv.ko`. **H** |
| `vendor.img:/etc/init/init.wlan_drv.rc` | 222 | on `vendor.connsys.driver.ready=yes`: insmod `wmt_chrdev_wifi.ko`, `wlan_drv_gen3.ko`, start `wlan_assistant`. **H** |
| `vendor.img:/etc/init/hw/factory_init.connectivity.rc` | 1943 | factory-mode full WMT/wlan service set. **H** |
| `vendor.img:/etc/init/hw/meta_init.connectivity.rc` | 1766 | meta-mode same set. **H** |
| `vendor.img:/etc/init/android.hardware.wifi@1.0-service-lazy-mediatek.rc` | 267 | vendor WiFi HAL service, `oneshot`, `disabled`, `class hal`. **H** |
| `vendor.img:/etc/init/hostapd.android.rc` | 665 | hostapd service, `disabled`, `oneshot`. **H** |
| `system.img:/system/etc/init/wificond.rc` | 135 | wificond service (`class main`). **H** |
| `system.img:/system/etc/init/wifi-events.rc` | 3577 | wifi tracing setup after boot; framework-driven. **H** |
| `vendor.img:/bin/wmt_loader` | 15792 | chip id + `COMBO_IOCTL_DO_MODULE_INIT`, sets ready property. **H** |
| `vendor.img:/bin/wmt_launcher` | 37240 | `/dev/stpwmt` poll/read/write responder; patch info ioctls. **H** |
| `vendor.img:/bin/wlan_assistant` | 15848 | NVRAM pusher: strings `WR-BUF:NVRAM`, `/mnt/vendor/nvdata/APCFG/APRDEB`, `/dev/wmtWifi`, inotify, `vendor.mtk.nvram.ready`. **H** |
| `vendor.img:/bin/hw/wpa_supplicant` | 2630280 | supplicant binary (framework-launched). **H** |
| `vendor.img:/bin/hw/hostapd` | 962608 | AP daemon (framework/HAL-launched). **H** |
| `vendor.img:/bin/wpa_cli`, `hostapd_cli` | 162064 / 82136 | CLI tools. **H** |
| `vendor.img:/lib64/libwifi-hal.so` | 96536 | HAL legacy library (per contract: `write(/dev/wmtWifi,"1")`). **M** (strings not re-dumped here) |
| `vendor.img:/lib64/vendor.mediatek.hardware.wifi.supplicant@2.{0,1}.so`, `vendor.oppo.hardware.wifi.supplicant@1.0.so` | 424160/153920/699176 | vendor supplicant HALs. **H** |
| `vendor.img:/lib64/vendor.mediatek.hardware.wifi.hostapd@2.0.so`, `vendor.oppo.hardware.wifi.hostapd@1.0.so` | 147936/93712 | vendor hostapd HALs. **H** |
| `vendor.img:/etc/wifi/wpa_supplicant.conf` | 318 | `ctrl_interface=wlan0`, `update_config=1`, `p2p_no_group_iface=1`, `driver_param=use_p2p_group_interface=1`, `hs20=1`, `pmf=1`. **H** |
| `vendor.img:/etc/wifi/p2p_supplicant_overlay.conf` | 135 | `p2p_no_group_iface=1`, `wowlan_triggers=disconnect`, `p2p_search_delay=50`. **H** |
| `vendor.img:/etc/wifi/wpa_supplicant_overlay.conf` | 127 | `p2p_disabled=1`, `bss_no_flush_when_down=1`. **H** |
| `vendor.img:/firmware/WMT_SOC.cfg` | 166 | `coex_wmt_ant_mode=1`, `co_clock_flag=1`, `bt_tssi_from_wifi=3`, `bt_tssi_target=3815`, antenna settings. **H** |
| `vendor.img:/firmware/WMT_SOC_<project>.cfg` (17174/17175/17197/18011/…) | 144–190 | per-project variants (working android10 commits load `WMT_SOC_%d.cfg` first). **H** |
| `vendor.img:/firmware/ROMv4_be_patch_1_1_hdr.bin` | 314122 | MCU ROM patch, seq 1, target `0xf0078000`. **H** |
| `vendor.img:/firmware/ROMv4_be_patch_1_0_hdr.bin` | 229334 | MCU ROM patch, seq 2, target `0x00098000`. **H** |
| `vendor.img:/firmware/WIFI_RAM_CODE_6759` | 480736 | WLAN firmware loaded by driver after MCU responds. **H** |
| `vendor.img:/firmware/MNL.bin` | 917776 | connectivity firmware. **H** |
| `vendor.img:/firmware/BT_FW.cfg` | 410 | BT coexistence config. **H** |
| `nvdata.img:/APCFG/APRDEB/WIFI` | 1026 | per-device MAC/power tables; already extracted. **H** |
| `nvdata.img:/APCFG/APRDEB/WIFI_CUSTOM` | 6 | override. **H** |

`vendor.img:/build.prop` relevant properties (**H**):

```
ro.vendor.wifi.sap.interface=ap0
ro.vendor.wlan.gen=gen3
persist.vendor.connsys.chipid=-1
persist.vendor.connsys.patch.version=-1
vendor.connsys.driver.ready=no
persist.vendor.connsys.coredump.mode=2
persist.vendor.connsys.fm_chipid=mt6631
```

---

## 4. Numbered runtime sequence (userspace commands and kernel interactions)

The following is the stock sequence reconstructed from the rc files, binary
strings, and the matching kernel ioctl/command code in the two reference trees.
Confidence per step is given.

1. **[H] `on boot`: `wmt_loader` starts** (`class early_hal`, `user system`,
   `group system`, `oneshot`). It opens `/dev/wmtdetect` (created by `wmt_drv.ko`
   module init) and performs, in order:
   `COMBO_IOCTL_GET_SOC_CHIP_ID` → expects `0x6771` (`PLATFORM_SOC_CHIP`),
   `COMBO_IOCTL_SET_CHIP_ID(0x6771)` → selects `WMT_CHIP_TYPE_SOC` (so
   `WMT_SOC.cfg` is read), `COMBO_IOCTL_MODULE_CLEANUP(0x6771)` → optional,
   `COMBO_IOCTL_DO_MODULE_INIT(0x6771)` → creates `/dev/stpwmt`,
   `/dev/wmtWifi`, `/dev/stpbt`, … and runs `WMT_init()`/`WIFI_init()`,
   `GET_ADIE_CHIP_ID` → liveness check. Binary strings confirm:
   `chip_id(0x%x) detected`, `do kernel module init succeed`,
   `WMT driver has been ready.`, `set property(%s) to %s succeed`,
   `vendor.connsys.driver.ready`. Kernel side confirmed in
   `wmt_detect.c` (`COMBO_IOCTL_DO_MODULE_INIT`). **H**.
2. **[H] `wmt_loader` sets `vendor.connsys.driver.ready=yes`**; this triggers
   `on property:vendor.connsys.driver.ready=yes` actions: `insmod wmt_chrdev_wifi.ko`,
   `insmod wlan_drv_gen3.ko`, `start wlan_assistant`. **H**.
3. **[H] `wmt_launcher` starts** (`class early_hal`, args
   `-p /vendor/firmware/ -o 1`). It opens `/dev/stpwmt`, calls
   `WMT_IOCTL_SET_STP_MODE(0x23)` (BTIF full + FM common; binary has
   `Stp Mode is not set... use default: BTIF Mode` / `SDIO Mode`), and then
   **polls `/dev/stpwmt`** for kernel commands (`poll error`, `POLLIN(%d) but read fail`,
   `cmd(%s) resp(%s)` strings). `-o 1` also triggers an early CONSYS power-on
   from the launcher (`enter power on connsys flow`, `pwr_on_conn`,
   `-o (Power on MTK WCN chip while boot up, option)`). **H** for the strings
   and ioctl; **M** on `-o 1` being required in normal boot.
4. **[H] `wlan_assistant` starts** on the ready property. Its strings show it
   reads `/mnt/vendor/nvdata/APCFG/APRDEB/` (the `WIFI` file), checks
   `/dev/wmtWifi` is a char device, issues
   `write(/dev/wmtWifi, "WR-BUF:NVRAM" + 1026 bytes)`, logs
   `nvram size = %d`, `mac[%d] = %x`, `MAC ADDR = %s`, then sets
   `vendor.mtk.nvram.ready` and watches `/data/vendor/nvramwifi` /
   `/data/vendor/macwifi` with inotify. Kernel side: `wmt_cdev_wifi.c` copies
   exactly `sizeof(g_aucNvram)` = 1026 bytes from the `"WR-BUF:NVRAM"` write
   into the driver buffer; the WLAN driver's `kalCfgDataRead16()` copies from
   that buffer, not from a file. **H**.
5. **[H] WiFi power-on**: `libwifi-hal.so` (or `a3wcn` on the port) does
   `write(/dev/wmtWifi, "1")` → `mtk_wcn_wmt_func_on(WMTDRV_TYPE_WIFI)`. This
   is a **blocking** call spanning CONSYS power-up, patch download and WLAN
   probe. Kernel also performs a temporary SDIO handoff for MT6631 WiFi HIF
   while in BTIF mode. **H** for the contract; **M** for the SDIO detail (from
   kernel source).
6. **[H] Kernel asks for patch info**: inside `wmt_core` power-on,
   `wmt_ctrl_patch_search()` sends the ASCII command `"srh_patch"` via
   `wmt_ctrl_ul_cmd()`: it sets `cCmd`, signals `cmdReq` (making `poll()` on
   `/dev/stpwmt` report `POLLIN`), and waits up to **6000 ms** for a response.
   Source: `wmt_ctrl.c:575` (`osal_snprintf(cmdStr, NAME_MAX, "srh_patch")`),
   `wmt_ctrl_ul_cmd()` at line 433. **H**.
7. **[H] Launcher responds**: `wmt_launcher` sees `POLLIN`, `read()`s
   `"srh_patch"` from `/dev/stpwmt`, parses the patch files in
   `/vendor/firmware/`, and sends three ioctls to `/dev/stpwmt`:
   - `WMT_IOCTL_SET_PATCH_NUM` (nr 14, `0x4004a00e`) with `n=2`;
   - `WMT_IOCTL_SET_PATCH_INFO` (nr 15, `0x4008a00f`) with
     `struct {UINT32 dowloadSeq; UINT8 addRess[4]; UINT8 patchName[256];}`
     for each patch (`"ROMv4_be_patch_1_1_hdr.bin"`, `"ROMv4_be_patch_1_0_hdr.bin"`);
   - `write(/dev/stpwmt, "ok", 2)` → kernel `WMT_write()` does
     `strncasecmp(buf,"ok")==0` → `wmt_lib_trigger_cmd_signal(0)` → unblocks
     `wmt_ctrl_ul_cmd()`.

   Binary strings confirming: `patch num = [%d]`, `patch seq = [%d]`,
   `patch info:0x%02x ×8`, `read patch info:0x%02x ×4`, `set %s to %s [done]`,
   `write resp(%d) fail`, `srh_patch`, `cmd(%s) resp(%s)`. Kernel ioctl handlers
   in `wmt_dev.c:1099/1119` and struct in `wmt_lib.h:170` confirm the layout.
   **H**.
   *Note:* the kernel itself reads the patch bytes via `request_firmware()`;
   userspace supplies only **names + 4 address bytes**. **H**.
8. **[H/M] Alternative command `srh_rom_patch`**: the launcher also contains
   `srh_rom_patch`, `rom patch type = [%d]`, and
   `WMT_IOCTL_SET_ROM_PATCH_INFO` handler (kernel `wmt_dev.c:1280`, struct
   `{UINT32 type; UINT8 addRess[4]; UINT8 patchName[256];}`,
   `wmt_ctrl.c:648` `wmt_ctrl_get_rom_patch_info()`). For MT6771 the port's
   `OPT_*` flags and the android10 commit history show the **normal/PDA RAM
   patch path** is used, so `srh_rom_patch` should not be requested in stock
   boot. Confidence: **H** that the code exists; **M** that it is dormant on
   this chip.
9. **[H] Kernel downloads patches**: for each of the 2 patches it
   `request_firmware()`s the named file, strips the 28-byte `WMT_PATCH` header
   (and, when `OPT_PATCH_CHECKSUM` is set, 2 more bytes), then sends the body
   in fragments. Target address bytes come from header bytes 24..27 with the
   low byte cleared: `1_1 → 0xf0078000`, `1_0 → 0x00098000`. The patch files
   and byte layout were verified. **H**.
10. **[H] Reset/start patched firmware**: vendor kernel uses a single
    `init_table_3` (WMT reset) **after all patches**, then `set_mcuclk_table_4`,
    coex/calibration scripts, then WLAN firmware download
    (`WIFI_RAM_CODE_6759`) and probe → `wlan0`. The known-working android10
    tree has an explicit commit for this ordering. **H** for the working tree;
    see §7 for the port's divergence.
11. **[H] Upper layers**: after `wlan0` appears, framework starts
    `wificond`, `vendor.wifi_hal_legacy` (HIDL `android.hardware.wifi@1.0`),
    and `wpa_supplicant` (`-g@android:wpa_wlan0`, `disabled` in rc, started on
    demand). `hostapd` is started for AP mode. These do **not** participate in
    the MCU patch handshake. **H**.

### Property/daemon interaction map

| Property | Setter | Effect |
|---|---|---|
| `vendor.connsys.driver.ready` | `wmt_loader` after `DO_MODULE_INIT` | insmod `wmt_chrdev_wifi`, `wlan_drv_gen3`, `start wlan_assistant`; coredump debug writes. **H** |
| `vendor.mtk.nvram.ready` | `wlan_assistant` after NVRAM write | framework knows NVRAM is loaded. **M** |
| `persist.vendor.connsys.chipid`, `persist.vendor.connsys.patch.version`, `persist.vendor.connsys.wifi_fw_ver`, `persist.vendor.connsys.bt_fw_ver` | `wmt_loader`/`wmt_launcher` | cached chip/fw versions; launcher logs `fw Ver in patch`. **H** |
| `persist.vendor.connsys.coredump.mode` | build.prop / OPPO debug | `start/stop stp_dump`, `write /proc/driver/wmt_dbg "0x15 ..."`. **H** |
| `oppo.wifi.dump.mode` | OPPO debug | → `persist.vendor.connsys.coredump.mode` via `init.oppo.connectivity.rc`. **H** |
| `debug.wifi.prdebug` | debug | dynamic debug for `wlan_gen3`. **H** |

---

## 5. Cross-check: current mainline port userspace

### 5.1 What the port implements

`/workspace/test/edk2-mt6771/Tools/a3wcn/` (Go) replaces the three Android
binaries with one static binary plus a systemd unit
`Tools/wifi-userspace/a3-wifi.service`. Mapped steps (**H** from source):

| Stock | Port | Notes |
|---|---|---|
| `wmt_loader` | `a3wcn load` | `GET_SOC_CHIP_ID` → `SET_CHIP_ID(0x6771)` → `MODULE_CLEANUP` → `DO_MODULE_INIT` → `GET_ADIE_CHIP_ID`. Matches stock order. |
| `wmt_launcher` | `a3wcn serve` | `SET_STP_MODE(0x23)`, `SET_LAUNCHER_KILL(1)`, `SET_WMT_CFG_NAME("WMT_SOC.cfg")`, then `poll(/dev/stpwmt)` + `read` + answer `ok`/fail. |
| `srh_patch` answer | `servePatch()` | `SET_PATCH_NUM(2)` → two `SET_PATCH_INFO(seq, addr, name)` → `AnswerCommand(true)`. **Matches stock ioctl contract.** |
| `srh_rom_patch` answer | **not implemented** | `main.go:246-248`: comment says MT6771 issues only `srh_patch`. Consistent with stock for this chip (**M**). |
| `wlan_assistant` | `doNvram()` in `bringup` | writes `WR-BUF:NVRAM` + 1026 bytes from `-n /lib/firmware/APRDEB_WIFI` before `write("1")`. **Matches stock.** |
| `write(/dev/wmtWifi,"1")` | `doPower(true)` | blocking, 150 s timeout in service. **Matches.** |
| WiFi HAL / wpa_supplicant / hostapd | not implemented in package | intentionally left to distro; correct for bring-up (**H**). |

Service `a3-wifi.service` runs `timeout 180 a3wcn bringup -f /lib/firmware -t 150`
before `sysinit.target` and notes that the `srh_patch` answerer must be
listening first.Confidence: **H**.

### 5.2 Gaps vs stock that matter for "MCU not responding after patch"

1. **Port uses a WMT config file name of `WMT_SOC.cfg`; stock vendor and the
   working android10 branch load a project-specific `WMT_SOC_<id>.cfg` first**
   (commit `3f7eaa1`, `wmt_conf.c`: `CUST_CFG_WMT_SOC_PROJECT "WMT_SOC_%d.cfg"`
   and fallback). The port's `a3wcn serve` calls `SET_WMT_CFG_NAME("WMT_SOC.cfg")`
   and the 6.18 kernel has no project-config fallback. `vendor.img` contains
   `WMT_SOC_17174/17175/17197/18011/...`. Stock `/vendor/firmware/WMT_SOC.cfg`
   was byte-identical to the port's `/lib/firmware/WMT_SOC.cfg` per the blocker
   doc §7, so this is probably not fatal by itself — but it is a real
   divergence. Confidence: **H** for divergence; **L** for causality.
2. **Kernel patch config/timing extras — see §7.** The port already matches the
   working branch's final `OPT_PATCH_CHECKSUM` + single-reset-after-all-patches
   ordering. The remaining differences are the missing project-specific WMT
   config load and the port-only settle/STP-flush/reset-retry/best-effort code
   around the reset; these are worth A/B testing, but the userspace handshake
   itself is complete. Confidence: **H** for divergence; **L/M** for causality.
3. `a3wcn` does not implement `srh_rom_patch`/`SET_ROM_PATCH_INFO`. Stock
   launcher does. If the port ever switches to the ROM-patch kernel path
   (blocker doc §6), userspace must be extended. Confidence: **H**.
4. `wmt_launcher` in stock is started with `-o 1` in the early_hal variant;
   the port starts power-on from `a3wcn bringup` instead. This is a deliberate,
   documented change and should be fine (one power-on instead of two).
   Confidence: **H** for divergence; **L** for harm.
5. NVRAM: stock `wlan_assistant` watches for later NVRAM changes; port writes
   once at boot. Irrelevant to the first patch handshake. Confidence: **H**.

---

## 6. The `srh_patch` / `srh_rom_patch` handshake in detail

Kernel side (both reference trees, identical):

| Function | File:line | Command string |
|---|---|---|
| `wmt_ctrl_patch_search()` | `wmt_ctrl.c:575` | `"srh_patch"` |
| `wmt_ctrl_get_rom_patch_info()` | `wmt_ctrl.c:648` | `"srh_rom_patch"` (only if `pWmtRomPatchInfo[WMTDRV_TYPE_WMT]` is NULL) |
| `wmt_ctrl_update_patch_version()` | `wmt_ctrl.c:684` | `"update_patch_version"` |
| `open_stp` / `close_stp` / `baud_%d_%d` | `wmt_ctrl.c:505/539` | UART-only |

`wmt_ctrl_ul_cmd()` (`wmt_ctrl.c:433`):

```c
osal_test_and_set_bit(WMT_STAT_CMD, &pWmtDev->state);
osal_strncpy(pWmtDev->cCmd, pCmdStr, NAME_MAX);
osal_trigger_event(&pWmtDev->cmdReq);
waitRet = osal_wait_for_signal_timeout(pCmdSignal, NULL);   /* 6000 ms */
```

`/dev/stpwmt` user interface (`wmt_dev.c`):

```c
WMT_read()  -> wmt_lib_get_cmd(); copy_to_user(cmd); return len  (non-blocking)
WMT_write() -> if strncasecmp(buf,"ok",2)==0: wmt_lib_trigger_cmd_signal(0)
              else: wmt_lib_trigger_cmd_signal(-1)
WMT_poll()  -> POLLIN when wmt_lib_get_cmd_status() == TRUE
```

Therefore a correct userspace responder must **poll first**, then `read`, then
the ioctls, then `write("ok")`. A plain blocking `read()` returns 0 immediately
when no command is pending and would spin. Confidence: **H**.

Structures and ioctls (arm64):

```
WMT_IOCTL_SET_PATCH_NUM     = _IOW(0xa0, 14, int)        = 0x4004a00e
WMT_IOCTL_SET_PATCH_INFO    = _IOW(0xa0, 15, char*)      = 0x4008a00f
WMT_IOCTL_SET_ROM_PATCH_INFO= _IOW(0xa0, 31, char*)      = 0x4008a01f

typedef struct { UINT32 dowloadSeq; UINT8 addRess[4]; UINT8 patchName[256]; } WMT_PATCH_INFO;      // 264 bytes
struct wmt_rom_patch_info { UINT32 type; UINT8 addRess[4]; UINT8 patchName[256]; };               // 264 bytes
```

```c
/* wmt_dev.c:1119 */  copy_from_user(&wMtPatchInfo, arg, sizeof(WMT_PATCH_INFO));
                     if (seq > pAtchNum || seq==0) reject;
                     memcpy(pPatchInfo + seq - 1, &info, sizeof(info));
                     if (++counter == pAtchNum) wmt_lib_set_patch_info(pPatchInfo);
```

Confidence: **H**.

---

## 7. Critical cross-reference: known-working android10 vs the 6.18 port

`/workspace/test/vg3-android10` is the Winkmoon android10 branch documented as
WiFi-working. Its git history contains a deliberate series of connectivity
fixes (all authored by Winkmoon, 2026-12-03) that are **absent from the android11
tree and from the 6.18 port**. Commit subjects and messages (**H**):

| Commit | Change | Relevance to the blocker |
|---|---|---|
| `3f7eaa1` | load `WMT_SOC_%d.cfg` before `WMT_SOC.cfg`; retry final patch event | config + last-fragment ACK timing |
| `5a7681b` | tolerate missing final WMT patch event (first attempt) | E1 firmware ACK timing |
| `75fd33b` | temporarily switched to the PDA patch path (`pda_dl_patch_flag = 1`) | intermediate experiment, **later reverted** by `2b9f136` |
| `859355e` → `9bb24b1` → `3c45174` → `79ccfd8` | iteratively refined/cancelled the PDA address command; final state: no PDA address command, `OPT_PATCH_CHECKSUM` cleared | intermediate experiments on the PDA path, later reverted |
| `2b9f136` | **return to the normal patch path** (removes `pda_dl_patch_flag`), keep `OPT_PATCH_CHECKSUM` (strip 28+2), and **move `init_table_3` (WMT reset) out of the per-patch loop** to after all patches | commit message: *"The stock R15 log shows normal_patch_dwn for two ROM patches ... and a single init_table_3 afterwards. Running init_table_3 after each patch leaves the second patch unloaded and the core unresponsive."* |

Final android10 state:

```c
/* platform/mt6771.c consys_get_options() */
OPT_NORMAL_PATCH_DWN_2 | OPT_PATCH_CHECKSUM;   /* checksum set again in 2b9f136 */

/* wmt_ic_soc.c mtk_wcn_soc_sw_init() */
for (patch_index = 0; patch_index < patch_num; patch_index++) {
    mtk_wcn_soc_patch_dwn(patch_index);
    ...
}                                   /* NO reset inside loop */
iRet = wmt_core_init_script(init_table_3, ...);   /* single reset after all patches */
```

...while the 6.18 port (`kernel/6.18/.../wmt_ic_soc.c`) still has:

```c
#if A3_PER_PATCH_RESET
    if (1) { /* reset already ran after every patch above */ } else
#endif
    iRet = wmt_core_init_script(init_table_3, ...);
    /* plus A3_PATCH_SETTLE_MS=150, STP flush, retry once, A3_RESET_BEST_EFFORT=1 */
```

and `platform/mt6771.c` has **no `pda_dl_patch_flag = 1`** (normal patch path,
matching the working branch's final state), while its `consys_get_options()`
**does** include `OPT_PATCH_CHECKSUM`. Crucially, the port's
`A3_PER_PATCH_RESET=0` default means its loop structure is the **same single
reset after all patches** as the working branch. So the port has already
applied the two final and most important android10 changes (checksum strip and
post-patch reset placement). Confidence: **H** for all code facts.

**Assessment (M):** the blocker doc's symptom looks like the one described by
commit `2b9f136`, but the port already has that fix in its default
configuration. What remains different is: (a) the working branch loads a
project-specific `WMT_SOC_<id>.cfg` before the generic one; (b) the port adds
`A3_PATCH_SETTLE_MS=150`, an STP context flush, a reset retry, and
`A3_RESET_BEST_EFFORT=1` around the reset — none of which exist in the working
branch; (c) the working branch contains an earlier "retry final patch event"
change that the port does not have. The userspace side, by contrast, matches
the stock ioctl/poll/write contract well. A useful next experiment is therefore
to A/B test those remaining kernel differences (especially disabling the
settle/flush/retry extras and testing the project WMT config) rather than to
add more userspace features. No source was modified as part of this
investigation.

Note: port `main.go` and the blocker doc treat the 50-byte
`struct wmt_rom_patch` header as evidence for a ROM-patch route. The android10
working branch demonstrates the **normal/PDA** route works with the 28+2 byte
header handling; the launcher string `srh_rom_patch` proves the ROM interface
exists in the binary but not that this chip uses it. Confidence: **H** for
evidence; **M** for interpretation.

---

## 8. Confidence summary

| Finding | Confidence |
|---|---|
| Boot ramdisk contains no `.rc` files; rc files are in system/vendor images | **H** |
| Verbatim service definitions and property triggers in §2 | **H** |
| Which exact rc file activates `wmt_loader`/`wmt_launcher` in normal boot | **M** (legacy duplicate vs imported hw copy; the service definitions themselves are **H**) |
| `wmt_loader` ioctl order and `vendor.connsys.driver.ready` property | **H** |
| `wmt_launcher` `SET_STP_MODE(0x23)` + poll/read/ioctl/write("ok") patch handshake | **H** |
| `wlan_assistant` NVRAM `WR-BUF:NVRAM` push before `write("1")` | **H** |
| HAL/wpa_supplicant/wificond/hostapd are not part of the MCU handshake | **H** |
| Port's `a3wcn` implements the stock three-daemon contract, minus `srh_rom_patch` and project WMT config | **H** |
| Userspace handshake is complete; remaining suspect differences are in the kernel patch/config path, not missing userspace steps | **M** (strong, not proven by a runtime trace) |

---

## 9. Evidence locations (all read-only dumps made under /tmp)

- `/tmp/a3boot/ramdisk.cpio`, `/tmp/a3boot/root2/fstab.mt6771` — boot ramdisk.
- `/tmp/a3wifi/rc/*` — dumps from `vendor.img:/etc/init/*`.
- `/tmp/a3wifi/hwrc/*` — dumps from `vendor.img:/etc/init/hw/*`.
- `/tmp/a3wifi/files/*` — config/firmware/binary dumps from `vendor.img`,
  `build.prop`, and `system.img:/system/etc/init/*`.
- Existing per-device NVRAM: `/workspace/test/android/extracted/APCFG/APRDEB/WIFI`.
- Kernel cross-reference: `/workspace/test/vg3-android10` (working) and
  `/workspace/test/vg3` (android11), files listed in §6–§7.
- Port userspace: `/workspace/test/edk2-mt6771/Tools/a3wcn/`,
  `Tools/wifi-userspace/`, `/workspace/test/a3-wifi-lab/USERSPACE-CONTRACT.md`.

No source code or images were modified. Only this document was created.
