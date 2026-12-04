# Kernel-side WiFi initialization sequence — MT6771 / MT6631 (CONSYS)

Scope: the **complete kernel-side** sequence that leads to a working WiFi on the
MT6771/MT6631 device, derived from the two known-working reference trees and
compared against the stuck Linux 6.18 port. All file:line citations are literal
from the files as read on 2026-12-04/05; line numbers shift if the trees are
edited.

Tree labels used below:

* **A10** = `/workspace/test/vg3-android10` @ `8a55af5` (claimed known-working, Android 10)
* **A11** = `/workspace/test/vg3` @ `a72b4e1` (Android 11)
* **P** = `/workspace/test/edk2-mt6771/kernel/6.18/connectivity` (stuck mainline 6.18 port)
* Paths are relative to the tree root unless a prefix is given.

---

## 0. Verification of the four "critical differences" already found

All four premises are **confirmed by direct source read**. Important nuance:
A10 is not an independent Android 10 driver tree. `git log` shows its
connectivity subtree is exactly the A11 `a72b4e1` tree plus eight local commits
(all authored by Winkmoon on 2026-12-03) that were derived from stock R15 logs
and stock-module disassembly. `git -C vg3-android10 show a72b4e1:<file>` matches
A11 for all four changed connectivity files. The differences are therefore
deliberate, logged fixes, not an Android-10-vs-11 upstream divergence.

| # | Claim | Verdict | Evidence |
|---|---|---|---|
| 1 | A10 resets once **after all** patches; A11 resets inside the loop; port has `A3_PER_PATCH_RESET=0` and fails | **CONFIRMED** | A10 `wmt_drv/common_main/core/wmt_ic_soc.c:1288-1307` (reset at `:1303`, outside loop); A11 same file `:1288-1302` (reset at `:1297`, inside loop); P `wmt_ic_soc.c:1305-1307` default 0, one reset at `:1430` |
| 2 | A10 has a 3× retry with 20 ms sleep for the last fragment ACK; A11 removed it | **CONFIRMED** | A10 `wmt_ic_soc.c:2876`, `:3043-3065`; A11 has no `retry` local and no loop (diff shows the 20-line block removed) |
| 3 | A10 sets `OPT_PATCH_CHECKSUM` in mt6771.c; A11 does not | **CONFIRMED** | A10 `wmt_drv/common_main/platform/mt6771.c:1044-1045`; A11 `:1044` (no flag); P `mt6771.c:1122-1134` sets it |
| 4 | A10 strips `sizeof(WMT_PATCH)=28` + checksum 2 = 30; P added `A3_ROMV4_HDR_LEN=1` to strip 48+2=50 | **CONFIRMED** | A10 `wmt_ic_soc.c:3285-3297` (`sizeof(WMT_PATCH)` then `BCNT_PATCH_BUF_CHECKSUM`); P `wmt_ic_soc.c:3519-3573` (`hdrLen = sizeof(struct wmt_rom_patch) + BCNT_PATCH_BUF_CHECKSUM` for `icId == 0x0788`) |

Provenance of #1 and #3: `git -C vg3-android10 show 2b9f136 --format=%B -s`
says verbatim:

> The stock R15 log shows normal_patch_dwn for two ROM patches
> (314092 bytes then 229304 bytes) and a single init_table_3 afterwards.
> Use the normal path with the checksum tail stripped, and move the core
> reset out of the per-patch loop.

That log evidence is the single most important fact for §1 and §5 below:
`314122 - 314092 = 30` and `229334 - 229304 = 30` for the two on-disk patch
files, i.e. the known-working kernel+userspace pair streams **file[30:]**, not
file[28:] and not file[50:].

---

## 1. Where patch files and WMT.cfg come from

### 1.1 Kernel Makefiles / Kconfig

* A10 `drivers/misc/mediatek/connectivity/Makefile:17-136` and A11
  `drivers/misc/mediatek/connectivity/Makefile` are **byte-identical** (also
  `drivers/misc/mediatek/Kconfig` is identical between the two trees). Neither
  Makefile nor Kconfig contains any reference to `ROMv4`, `a3wcn`,
  `wmt_launcher`, or a patch-file path. They only select build objects:
  `obj-y += wmt_drv/ wmt_chrdev_wifi/ bt_drv/ gps_drv/ fmradio_drv/ wlan_drv_gen3/`
  (A10 `:66-73`) and export `CONFIG_MTK_COMBO_WIFI_HIF=axi`, `MTK_ANDROID_WMT=y`,
  `ADAPTOR_OPTS=CONNAC` (`:55-62`).
* A10 `drivers/misc/mediatek/connectivity/Kconfig:1-442` only defines chip and
  feature symbols (`MTK_COMBO_CHIP_CONSYS_6771` at `:134-140`, `MTK_COMBO_CHIP`
  string default at `:223`). No patch-file configuration exists anywhere in
  the kernel tree.
* P `kernel/6.18/connectivity/Makefile:38-84` is the same shape with mainline
  include shims; `CONFIG_MTK_COMBO_CHIP="CONSYS_6771"` is pinned at `:47` and
  `MTK_PLATFORM_WMT=mt6771` / `TARGET_BOARD_PLATFORM_WMT=mt6771` at `:59-60`.
  No patch-file path in the Makefile or `Kconfig` either.

**Conclusion:** the kernel never opens a ROM patch file by a path it chooses.
Userspace supplies the *name*, and the kernel calls `request_firmware()` on it.

### 1.2 The `srh_patch` request channel

1. `mtk_wcn_soc_sw_init()` calls `mtk_wcn_soc_patch_info_prepare()` when
   `patch_num == 0 || wmt_lib_get_patch_info() == NULL`
   (A10 `wmt_ic_soc.c:1259-1269`).
2. `mtk_wcn_soc_patch_info_prepare()` (A10 `wmt_ic_soc.c:2847-2856`) issues
   `WMT_CTRL_PATCH_SEARCH`.
3. `wmt_ctrl_patch_search()` (A10 `wmt_ctrl.c:576-589`) posts the ASCII command
   **`srh_patch`** through `wmt_ctrl_ul_cmd()` to `/dev/stpwmt` and waits up to
   6 s for userspace to write `"ok"`.
4. Userspace (`wmt_launcher`) answers with `SET_PATCH_NUM` and one
   `SET_PATCH_INFO` per patch. A10 `wmt_dev.c:1099-1117` (`WMT_IOCTL_SET_PATCH_NUM`)
   and `:1119-1153` (`WMT_IOCTL_SET_PATCH_INFO`); the published structure is
   `WMT_PATCH_INFO { UINT32 dowloadSeq; UINT8 addRess[4]; UINT8 patchName[256]; }`
   (`wmt_lib.h:169-173`, 264 bytes).
5. The kernel reads the file via `wmt_ctrl_get_patch()` → `wmt_dev_patch_get()`
   → `request_firmware()` (`A10 wmt_ctrl.c:895-920`, `A10 wmt_dev.c:391-419`).
   Name + 4 address bytes are copied out in `wmt_ctrl_get_patch_info()`
   (`A10 wmt_ctrl.c:601-620`).

The stock binary `/workspace/test/android/extracted/bin/wmt_launcher` and the
copies in `a3-wifi-lab/userspace/bin_wmt_launcher` are the same 37240-byte
file; `grep -a` confirms the strings `srh_patch`, `srh_rom_patch`, `ROMv4`,
`ROMv4_be`, `_patch`, `WMT_SOC.cfg`, `/system/vendor/firmware/WMT.cfg`,
`patch info:0x%02x`, `patch num = [%d]`, `patch seq = [%d]`,
`fw Ver in patch: 0x%08x`. Android init script
(`a3-wifi-lab/userspace/etc_init_hw_factory_init.connectivity.rc`, `on boot`)
runs `wmt_loader` then `wmt_launcher -p /vendor/firmware/` with
`-o 1` on the stock device (documented in `a3-wifi-lab/USERSPACE-CONTRACT.md:392-408`).
The firmware directory contains exactly `ROMv4_be_patch_1_0_hdr.bin` (229334 B)
and `ROMv4_be_patch_1_1_hdr.bin` (314122 B), plus `WMT_SOC.cfg`.

### 1.3 WMT.cfg

* Defaults: `CUST_CFG_WMT "WMT.cfg"`, `CUST_CFG_WMT_SOC "WMT_SOC.cfg"`, and
  A10-only `CUST_CFG_WMT_SOC_PROJECT "WMT_SOC_%d.cfg"`
  (`A10 wmt_drv/common_main/core/include/wmt_conf.h:33-35`; A11 removes the
  project macro).
* A10 `wmt_conf.c:598-640` tries `WMT_SOC_<project>.cfg` first using
  `get_project()`, then falls back to `WMT_SOC.cfg` (`:624-632`); A11 and P only
  use `WMT_SOC.cfg` (`P wmt_conf.c:597-622`).
* `wmt_conf_read_file()` is called from `wmt_lib_init()` on the SOC path
  (`A10 wmt_lib.c:302`) and from `wmt_core_stp_init()` when chip type is COMBO
  (`A10 wmt_core.c:788-789`). For this board `SET_CHIP_ID(0x6771)` selects
  `WMT_CHIP_TYPE_SOC` (`A10 wmt_detect.c:257-273`), so `WMT_SOC.cfg` is the
  operative file. The extracted `WMT_SOC.cfg` (166 bytes) sets
  `coex_wmt_ant_mode=1`, `co_clock_flag=1`, `bt_tssi_from_wifi=3`,
  `bt_tssi_target=3815`, `wifi_ant_swap_mode=0`, etc.

### 1.4 Which strip is correct with the original launcher

**30 bytes (28-byte `WMT_PATCH` + 2-byte checksum) is the strip used by the
known-working kernel with the original launcher.** Evidence, in descending
strength:

1. The A10 stock-log-derived commit (`2b9f136`) records body sizes
   **314092** and **229304** bytes = file sizes − 30. This is a direct
   observation of `normal_patch_dwn` on the working device.
2. A10 source sets `OPT_PATCH_CHECKSUM` (`mt6771.c:1045`) and strips
   `sizeof(WMT_PATCH)` + `BCNT_PATCH_BUF_CHECKSUM` (`wmt_ic_soc.c:3285-3297`,
   `wmt_core.h:430-436`, `:68`). That is exactly 30.
3. The fragment counts with strip 30 are 315 and 230 (`ceil(314092/1000)`
   and `ceil(229304/1000)`), matching the port's own observation of "315
   fragments ending at 72 bytes, 230 ending at 284" only if the port had used
   30; with strip 50 the last fragments are 72 and 284 because
   `314122-50=314072` (last 72) and `229334-50=229284` (last 284). So the
   *fragment counts* do not distinguish 30 from 50, but the **stock log's
   body sizes** do.
4. The launcher binary never parses a 48-byte header for this path: it uses
   `WMT_IOCTL_SET_PATCH_INFO` with a 264-byte descriptor, and its own patch
   reads are only for version checking (`"fw Ver in patch"` strings). The
   kernel, not the launcher, decides how many header bytes to skip.

Therefore **P's `A3_ROMV4_HDR_LEN=1` (50-byte strip) is not consistent with the
known-working kernel/userspace pair**; it was introduced from a measurement
interpretation, not from the vendor flow. See §5 for what the 30-byte body
actually contains and why it can still boot.

---

## 2. Exact boot-time initcall / module-init order

### 2.1 Compile-time reality

Both A10 and P set `-D MTK_WCN_REMOVE_KERNEL_MODULE` and
`-D MTK_WCN_BUILT_IN_DRIVER` (A10 `connectivity/Makefile:64-65`; P
`kernel/6.18/connectivity/Makefile:75-76`) and build everything with `obj-y`.
Consequences:

* The nominal `module_init(...)` sites in `wmt_chrdev_wifi` and
  `wlan_drv_gen3` are compiled out by `#ifdef MTK_WCN_BUILT_IN_DRIVER`; the
  functions are exported instead:
  * `mtk_wcn_wmt_wifi_init()` — A10 `wmt_chrdev_wifi/wmt_cdev_wifi.c:790-796`
    (the dead `module_init(WIFI_init)` is at `:806`); P `:792-796`, dead
    `module_init` at `:806`.
  * `mtk_wcn_wlan_gen3_init()` — A10
    `wlan_drv_gen3/os/linux/gl_init.c:2977-2983` (dead `module_init(initWlan)`
    at `:2993`); P `:3004-3008`, dead `module_init` at `:3018`.
* The only real initcall in the connectivity stack is
  `module_init(wmt_detect_driver_init)` at A10
  `wmt_drv/common_detect/wmt_detect.c:401` (P `:408`). There are no
  `late_initcall`/`subsys_initcall`/`device_initcall` in these subtrees.
  Other `module_init` sites (`bt_drv/stp_chrdev_bt.c:872`,
  `gps_drv/stp_chrdev_gps.c:1345`, `gps_drv/gps_emi.c:500`,
  `fmradio_drv/core/fm_module.c:1686`) are also compiled out by the same
  flag; their init functions are called from the common chain instead.

### 2.2 Ordered chain (A10; P line numbers in parentheses)

| # | Stage | Function | File:line (A10) | P equivalent |
|---|---|---|---|---|
| 1 | initcall | `wmt_detect_driver_init()` | `wmt_drv/common_detect/wmt_detect.c:299`; registered `:401` | `:306`, `:408` |
| 1a | ├ | `sdio_detect_init()` | `wmt_detect.c:302-303` | `:309-310` |
| 1b | ├ | `platform_driver_register(&wmt_detect_driver)` ("mediatek,connectivity-combo") | `wmt_detect.c:307-311` | `:314-318` |
| 1c | └ | `register_chrdev_region` + `cdev_add` + `device_create("/dev/wmtdetect")` | `wmt_detect.c:313-337` | `:320-344` |
| 2 | userspace ioctl | `wmt_detect_unlocked_ioctl()` | `wmt_detect.c:76` | `:83` |
| 2a | ├ `COMBO_IOCTL_SET_CHIP_ID(0x6771)` | `wmt_detect_set_chip_type()` → `WMT_CHIP_TYPE_SOC` | `wmt_detect.c:91-95`, `:257-273` | `:98-102`, `:264-280` |
| 2b | └ `COMBO_IOCTL_DO_MODULE_INIT(0x6771)` | `do_connectivity_driver_init(arg)` (built-in branch) | `wmt_detect.c:126-135` | `:133-142` |
| 3 | userspace-triggered | `do_connectivity_driver_init()` — `static int init_before` guard, then common → BT → GPS → FM → **WLAN last** | `wmt_drv/common_detect/drv_init/conn_drv_init.c:29-68` | same file, same lines |
| 4 | ├ common | `do_common_drv_init()`: `wmt_detect_set_chip_type`, `mtk_wcn_hif_sdio_drv_init`, **`mtk_wcn_common_drv_init`**, `mtk_wcn_stp_uart_drv_init`, `mtk_wcn_stp_sdio_drv_init` | `drv_init/common_drv_init.c:25-57` | same |
| 5 | ├ | `mtk_wcn_common_drv_init()` → `WMT_init()` | `wmt_drv/common_main/linux/wmt_dev.c:1772-1776` → `:1568` | `:1774` → `:1570` |
| 5a | │ | `WMT_init()` registers `/dev/stpwmt`, `wmt_lib_init()`, proc/alarm/thermal, FB notifier; **no chip command yet** | `wmt_dev.c:1589-1688` | `:1591-1690` |
| 6 | ├ | `wmt_lib_init()`: `wmt_conf_read_file()` (SOC → `WMT_SOC.cfg`), `mtk_wmtd` + `mtk_wmtd_worker` threads, `wmt_core_init()`, `wmt_plat_init()` | `wmt_drv/common_main/core/wmt_lib.c:288-443` | same |
| 7 | ├ BT / GPS / FM | `do_bluetooth_drv_init` `:47`, `do_gps_drv_init` `:52`, `do_fm_drv_init` `:57` | `conn_drv_init.c:47-60` | same |
| 8 | └ WLAN | `do_wlan_drv_init(chip_id)`: `mtk_wcn_wmt_wifi_init()` first, then switch on chip id; `0x6771` → `mtk_wcn_wlan_gen3_init()` | `drv_init/wlan_drv_init.c:47-88`, gen3 case `:66-75` | same |
| 8a | ├ | `WIFI_init()` creates `/dev/wmtWifi`, starts `mtk_wland_thread` | `wmt_chrdev_wifi/wmt_cdev_wifi.c:690-806` | `:690-806` |
| 8b | └ | `initWlan()` creates wiphy, `glRegisterBus(wlanProbe, wlanRemove)`, AHB "mediatek,wifi" probe registers `wlan_probe_cb` | `wlan_drv_gen3/os/linux/gl_init.c:2897-2993`; `hif/ahb_sdioLike/ahb.c:197-217`, `:1283-1291` | `gl_init.c:2922-3018`; `ahb.c:203-219` |

### 2.3 Platform driver registration (inside step 6/5a)

`mtk_wcn_consys_hw_init()` (A10
`wmt_drv/common_main/platform/mtk_wcn_consys_hw.c:940-961`; P `:979-1000`)
gets `wmt_consys_ic_ops = mtk_wcn_get_consys_ic_ops()` (which for
`MTK_PLATFORM_WMT=mt6771` is `consys_ic_ops` from
`platform/mt6771.c:159-...`, returned by `mtk_wcn_get_consys_ic_ops()` at
`mt6771.c:955`), registers `platform_driver mtk_wmt_dev_drv`
(`mtk_wcn_consys_hw.c:142-152`, `.name = "mtk_wmt"`, `.of_match_table =
apwmt_of_ids`), then polls `atomic_read(&g_probe_called)` up to 100×50 ms
(`:951-955`). `mtk_wmt_probe()` (`:297-...`) allocates/zeros CONSYS EMI,
registers thermal zone, reads DT regs/clocks, clears EMI, calls the
power-off then power-on sequence (`:400-421`), and sets
`consys_ic_set_dl_rom_patch_flag(1)` (`:389`).

### 2.4 Runtime path that reaches `mtk_wcn_soc_sw_init()`

Commands are only issued when userspace writes `"1"` to `/dev/wmtWifi`:

```
write(/dev/wmtWifi, "1")
  → wmt_lib_func_on(WMTDRV_TYPE_WIFI)
  → opfunc_func_on()                 A10 wmt_core.c:1277; P :1296
      → opfunc_pwr_on()              A10 wmt_core.c:1161; P :1180
          → WMT_CTRL_HW_PWR_ON (SPM power sequence)
          → wmt_core_stp_init()      A10 wmt_core.c:779; P :779
              → WMT_CTRL_STP_OPEN, disable EN/RDY, set BTIF MAND mode, enable EN
              → wmt_core_hw_check()  A10 wmt_core.c:1017; P :1036
                  → reads HW code (GEN_HCR), selects wmt_ic_ops_soc for 0x0788
                  → wmt_ic_ops_soc.icId = chipid (0x0788), .options = consys_get_options()
                    A10 wmt_core.c:1124-1127
              → (p_ic_ops->co_clock_ctrl)(co_clock_flag) :892-894
              → (p_ic_ops->sw_init)(&wmtHifConf) = mtk_wcn_soc_sw_init()
                  A10 wmt_core.c:899-901; P wmt_core.c:899-901
              → opfunc_utc_time_sync(), WMT_STP_CONF_RDY=1  :911-917
      → queues WMT_OPID_WLAN_PROBE for WiFi  A10 wmt_core.c:1343-1353
```

The `0x0788` value in `.icId` comes from the runtime `wmt_plat_get_soc_chipid()`
(`A10 wmt_plat_alps.c:1795-1801` → `mtk_wcn_consys_soc_chipid()`
`mtk_wcn_consys_hw.c:742-750` → `consys_soc_chipid_get()` `mt6771.c:945-948`
returning `PLATFORM_SOC_CHIP 0x6771`); the 0x0788 is the CONSYS HW code read in
`wmt_core_hw_check()` (`wmt_core.c:1024-1038`). This matters for P's
`if (wmt_ic_ops_soc.icId == 0x0788)` header-strip condition.

---

## 3. Exact WMT command sequence in A10 `mtk_wcn_soc_sw_init()`

Function: A10 `wmt_ic_soc.c:1184-1766` (returns at `:1766`). Script tables are
at `:791-872`, `:878-996`; raw command arrays at `:139-189`, `:237-277`,
`:506-508`, `:544-628`, `:633-775`. Expected event arrays are given where they
disambiguate a command.

**Conventions for the hex arrays:** WMT frames are
`[direction=0x01 | 0x02, opcode, length_lo, length_hi, payload...]`. For the
patch-fragment command the length field is `1 + fragSize` (flag byte + body).
"Conditional" means the A10 config for this board (options from
`mt6771.c:1032-1046`, `WMT_SOC.cfg`) decides whether it is actually sent.

### 3.1 Patch-info preparation (before any command)

| Step | Call | Effect | File:line |
|---|---|---|---|
| A | `mtk_wcn_soc_get_patch_num()` / `mtk_wcn_soc_patch_info_prepare()` | `WMT_CTRL_PATCH_SEARCH` → posts **ASCII `srh_patch`** to `/dev/stpwmt`; launcher answers `SET_PATCH_NUM`+`SET_PATCH_INFO` | `wmt_ic_soc.c:1259-1269`, `:2847-2856`; `wmt_ctrl.c:576-589`; `wmt_dev.c:1099-1153` |
| B | `wmt_ctrl_get_patch_info()` for index 0,1 | supplies `gFullPatchName` and 4 address bytes from `WMT_PATCH_INFO.addRess` | `wmt_ctrl.c:601-620`; `wmt_ic_soc.c:3217-3230` |
| C | `wmt_ctrl_get_patch()` → `request_firmware(name)` | loads the whole file | `wmt_ctrl.c:895-920`; `wmt_dev.c:391-419` |
| D | strip 28 + 2 = **30** | `pPatchBuf = file+30`, `patchSize = size-30` | `wmt_ic_soc.c:3278-3297` |

Header layout actually on disk (verified by `od` on `vfw/ROMv4_be_patch_1_*.bin`,
identical MD5 to the copies under `a3-wifi-lab/userspace/firmware` and
`edk2-mt6771/Platform/OPPO/A3Pkg/Firmware`):

```
 0..15  "20200623094326a\n"   ucDateTime[16]   (WMT_PATCH[0..15])
16..19  "1803"                 ucPLat[4]        (WMT_PATCH[16..19])
20..21  8a 00                  u2HwVer          (WMT_PATCH[20..21])
22..23  8a 00                  u2SwVer          (WMT_PATCH[22..23])
24..27  21 80 07 f0 / 22 80 09 00   u4PatchVer == u4PatchAddr; low nibble is seq, high nibble count
28..31  cc 81 00 00 / 94 ed ff ff   u4PatchType          <- body under 28-byte strip
32..47  u4CRC[4]                                          <- body under 28-byte strip
48..49  7f ff / 00 00           checksum                  <- body under 28-byte strip
50..    real payload (1_1 starts 96 00 50 60 80 08 5c f0 ...  = 0x60500096)
```

`struct wmt_rom_patch` is `wmt_core.h:438-446`; `WMT_PATCH` is `:430-436`.

### 3.2 Pre-download MCU clock raise — `set_mcuclk_table_3`, A10 `wmt_ic_soc.c:862-867, :1280-1283`

All four share expected event `02 08 04 00 00 00 00 01`.

| Script entry | Command bytes | Source line |
|---|---|---|
| `WMT_SET_MCU_CLK_EN_6797` ("enable set mcu clk") | `01 08 10 00 01 01 00 01 10 11 02 81 00 00 00 10 00 00 00 10` | `:582-586` |
| `WMT_SET_MCU_RATIO_SET_6797` ("mcu ratio set") | `01 08 10 00 01 01 00 01 0c 01 00 80 40 00 00 00 c0 00 00 00` | `:588-592` |
| `WMT_SET_MCU_DIV_SET_6797` ("mcu div set") | `01 08 10 00 01 01 00 01 18 11 02 80 07 00 00 00 3f 00 00 00` | `:594-598` |
| `WMT_SET_MCU_HCLK_SET_6797` ("set mcu clk to hclk") | `01 08 10 00 01 01 00 01 00 11 02 81 04 00 00 00 07 00 00 00` | `:600-604` |

These run inside `if (patch_num != 0)` before the loop, only because
`OPT_SET_MCUCLK_TABLE_3_4` is set (`mt6771.c:1035`).

### 3.3 Optional pre-patch table — `wmt_power_on_dlm_table`, A10 `:986-990, :1246-1252`

`OPT_POWER_ON_DLM_TABLE` is bit 0 and is set (`mt6771.c:1034`,
`mtk_wcn_consys_hw.h:95`). Expected event `02 08 04 00 00 00 00 01`.

| Script entry | Command bytes | Line |
|---|---|---|
| `WMT_POWER_CTRL_DLM_CMD1` | `01 08 10 00 01 01 00 01 60 00 10 80 00 00 00 00 00 0f 00 00` | `:748-754` |
| `WMT_POWER_CTRL_DLM_CMD2` | `01 08 10 00 01 01 00 01 60 00 10 80 00 00 00 00 f0 00 00 00` | `:756-762` |
| `WMT_POWER_CTRL_DLM_CMD3` | `01 08 10 00 01 01 00 01 60 00 10 80 00 00 00 00 08 00 00 00` | `:764-770` |

### 3.4 Per-patch download — `mtk_wcn_soc_patch_dwn(index)`, A10 `:3204-3336`

`OPT_NORMAL_PATCH_DWN_2` is set (`mt6771.c:1044`), `pda_dl_patch_flag` is
**not** set (no `.pda_dl_patch_flag` in `mt6771.c`'s `mtk_wcn_emi_addr_info`,
`:148-157`), so `mtk_wcn_soc_normal_patch_dwn()` is used (`:3287-3288`).

Commands per patch, in order:

1. **Address command** `WMT_PATCH_ADDRESS_CMD_NEW`
   `01 01 05 00 04 00 00 00 00` (`:187`, template), with bytes `[5..8]`
   overwritten by `addressByte[0..3]` (`:2923-2926`). With the launcher's
   address (header bytes 24..27 with low byte cleared):
   * patch 1 (`ROMv4_be_patch_1_1_hdr.bin`) → `01 01 05 00 04 00 80 07 f0`
   * patch 2 (`ROMv4_be_patch_1_0_hdr.bin`) → `01 01 05 00 04 00 80 09 00`
   Expected event `02 01 01 00 00` (`:189`, `:2939`).
   The legacy `WMT_PATCH_ADDRESS_CMD` / `WMT_PATCH_P_ADDRESS_CMD` paths
   (`:160-176`, `:2898-3002`) are **not** taken because
   `OPT_NORMAL_PATCH_DWN_3` is not set.
2. **Fragment commands** `WMT_PATCH_CMD`, template `01 01 00 00 00` (`:142`).
   For each fragment, `[2..3] = 1+fragSize` little-endian and `[4]` is
   `WMT_PATCH_FRAG_1ST=0x1`, `WMT_PATCH_FRAG_MID=0x2`, or
   `WMT_PATCH_FRAG_LAST=0x3` (`:54-56`, `:3010-3022`). With
   `DEFAULT_PATCH_FRAG_SIZE=1000` (`:53`) and the 30-byte strip:
   * first fragment: `01 01 e9 03 01` (cmdLen 1001 = 0x03e9)
   * middle fragments: `01 01 e9 03 02`
   * last fragment of patch 1 (92 body bytes): `01 01 5d 00 03` (cmdLen 93)
   * last fragment of patch 2 (304 body bytes): `01 01 31 01 03` (cmdLen 305)
   Expected event after every fragment: `02 01 01 00 00`
   (`WMT_PATCH_EVT`, `:143`, `:3042`).
3. **Last-fragment ACK retry** (A10-only): `wmt_core_rx()` is repeated up to 3
   times with `osal_sleep_ms(20)` between attempts (`:3043-3065`). There is
   **no extra address command after the body** (`:3193-3196`).

Download order is determined by header byte 24 (`0x21` = seq 1 of 2 for
`1_1`, `0x22` = seq 2 of 2 for `1_0`), so `1_1` is downloaded first.

### 3.5 The single reset — `init_table_3`, A10 `:801-806, :1303-1307`

| Script entry | Command bytes | Expected event | Line |
|---|---|---|---|
| `WMT_RESET_CMD` ("wmt reset") | `01 07 01 00 04` | `02 07 01 00 00` | cmd `:144`, evt `:145` |

`CFG_WMT_BT_PORT2=0` (`:62`), so the conditional `WMT_BTP2_CMD`
`01 10 03 00 01 03 01` (`:151-152`) is **not** sent. This reset runs **once,
after both patches**, in A10; the step trigger
`STEP_TRIGGER_POINT_POWER_ON_BEFORE_CONNSYS_RESET` fires on the last patch
iteration (`:1294-1295`).

### 3.6 Post-reset clock restore — `set_mcuclk_table_4`, A10 `:868-872, :1315-1318`

Expected event `02 08 04 00 00 00 00 01`.

| Script entry | Command bytes | Line |
|---|---|---|
| `WMT_SET_MCU_HCLK_DIS_6797` | `01 08 10 00 01 01 00 01 00 11 02 81 00 00 00 00 07 00 00 00` | `:608-612` |
| `WMT_SET_MCU_RATIO_DIS_6797` | `01 08 10 00 01 01 00 01 0c 01 00 80 00 00 00 00 c0 00 00 00` | `:614-618` |
| `WMT_SET_MCU_CLK_DIS_6797` | `01 08 10 00 01 01 00 01 10 11 02 81 00 00 00 00 00 00 00 10` | `:620-624` |

A10 sends all three unconditionally when `patch_num != 0`.

### 3.7 Post-reset commands up to the end of `sw_init`

| Order | Script / function | Command bytes (with this board's config applied) | Conditional? | File:line |
|---|---|---|---|---|
| 1 | `_wmt_soc_mode_ctrl(MTKSTP_BTIF_FULL_MODE)` | platform control, no WMT opcode on non-PDA path | `pda_dl_patch_flag` false → not taken | `:1342-1348` |
| 2 | `set_chipid_script` → `WMT_SET_CHIP_ID_CMD` | template `01 02 05 00 11 00 00 00 00`; `[5..6]` overwritten with `chipid & 0xff`, `(chipid>>8)&0xff`. `chipid = wmt_plat_get_soc_chipid() = 0x6771` → **`01 02 05 00 11 71 67 00 00`**. Expected event `02 02 01 00 00` | always | script `:808-810`, cmd `:147-148`, set `:1350-1355` |
| 3 | `get_a_die_script` → `WMT_QUERY_A_DIE_CMD` | `01 02 01 00 12` | `OPT_QUERY_ADIE` not set in `mt6771.c:1034-1045` → **skipped** | script `:827-829`, cmd `:155-156`, call `:1357-1369` |
| 4 | `wmt_init_wifi_config()` | dynamic `01 02 <len_lo> <len_hi> 03 <...>` built from `WMT_SOC.cfg` `wifi_config` blob | no `wifi_config` key in the shipped cfg → **skipped** | function `:2606-...`, call `:1371-1375` |
| 5 | `get_efuse_vcn33_script` | `01 12 02 00 04 00` | `CFG_WMT_READ_EFUSE_VCN33` undefined → **skipped** | script `:822-824`, cmd `:506-507`, call `:1377-1396` |
| 6 | `set_wifi_ext_component_table` → `WMT_COEX_EXT_COMPONENT_CMD` | `01 10 03 00 0d 00 00`, `[5]` overwritten by `coex_wmt_ext_component` if set | `OPT_SET_WIFI_EXT_COMPONENT` set (`:1036`); cfg has no `coex_wmt_ext_component` → default `01 10 03 00 0d 00 00` | cmd `:876`, script `:878-880`, call `:1398-1409` |
| 7 | `wmt_stp_wifi_lte_coex()` → `set_wifi_lte_coex_table_2` | first command `WMT_COEX_FILTER_SPEC_CMD_TEST` = `01 10 45 00 11 00 00 01 00 11 11 16 00 00 00 00 00 63 63 63 00 39 43 63 63 02 02 03 00 01 01 01 01 0e 0e 0e 00 0a 0c 0e 0e 00 00 00 00 00 00 00 09 59 0a 8b 0a` (`:644-652`), plus 3 more coex commands (`:889-894`) | `CFG_WMT_FILTER_MODE_SETTING=0` because `WMT_IDC_SUPPORT=0` (`stp_exp.h:38-43`, `wmt_ic_soc.c:85-89`) → **skipped** despite `OPT_WIFI_LTE_COEX` | function `:2080-2134`, call `:1412-1415` |
| 8 | `get_tdm_req_antsel_num_table` | `01 10 02 00 14 00` | `OPT_COEX_TDM_REQ_ANTSEL_NUM` not set → **skipped** | cmd `:643`, script `:912-914`, call `:1416-1428` |
| 9 | `bt_tssi_from_wifi_table` → `WMT_BT_TSSI_FROM_WIFI_CONFIG_CMD` | `01 02 04 00 0d 01 1e 00` base (`:655-657`); A10 sets `[4]=0x10` (`OPT_BT_TSSI_FROM_WIFI_CONFIG_NEW_OPID`, `:1433-1435`), `[5]=3`, `[6]=0xe7`, `[7]=0x0e` (cfg `bt_tssi_from_wifi=3`, `bt_tssi_target=3815=0x0ee7`) → **`01 02 04 00 10 03 e7 0e`**. Expected event `02 02 01 00 00` | `bt_tssi_from_wifi` nonzero → **sent** | script `:917-919`, call `:1430-1442` |
| 10 | `wmt_stp_init_epa()` → `epa_table` | `01 02 02 00 0e 00` (`[5]=coex_wmt_ant_mode_ex`) | cfg has `coex_wmt_ant_mode=1` but not `coex_wmt_ant_mode_ex` → function returns early (`:2371-2376`) → **skipped** | cmd `:237`, script `:963-965`, function `:2313-2347`, call `:1446-1451` |
| 11 | `wmt_stp_init_epa_elna()` | dynamic `01 10 <len_lo> <len_hi> 1d <data>` from `coex_wmt_epa_elna` | key absent → **skipped** (`:2378-2379`) | function `:2349-2420`, call `:1454-1459` |
| 12 | `wmt_stp_init_epa_elna_invert_cr()` | dynamic register writes from `coex_wmt_antsel_invert_support` | key absent → **skipped** (`:2459-2461`) | function `:2422-...`, call `:1461-1465` |
| 13 | `wmt_stp_init_coex()` → `coex_table` (4 commands, `CFG_SUBSYS_COEX_NEED=0`) | `WMT_COEX_SETTING_CONFIG_CMD` `01 10 02 00 01 00` → `[4]=6`, `[5]=cfg coex_wmt_ant_mode=1` ⇒ **`01 10 02 00 06 01`**; `WMT_COEX_WIFI_PATH_CMD` `01 10 03 00 1a 0f 00`; `WMT_COEX_EXT_ELAN_GAIN_P1_CMD` `01 10 12 00 1b 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00`; `WMT_COEX_EXT_EPA_MODE_CMD` `01 10 02 00 1d 00` | `OPT_INIT_COEX_AFTER_RF_CALIBRATION` set (`:1039`) → **sent after calibration** (step 16) | cmd `:193-194`, `:224-234`, script `:947-961`, adjust `:2207-2208`, `:2308`, call `:1496-1503` |
| 14 | `wmt_stp_init_wifi_ant_swap()` → `wifi_ant_swap_table` | `01 14 04 00 07 02 00 00`, expected event `02 14 02 00 00 07` | cfg `wifi_ant_swap_mode=0` → computed mode 0 → no command sent (function returns after building mode) | cmd `:774-775`, script `:994-996`, function `:2551-...`, call `:1477-1482` |
| 15 | `mtk_wcn_soc_calibration()` → `calibration_table` | `WMT_CORE_START_RF_CALIBRATION_CMD` `01 14 01 00 01`, expected event `02 14 01 00 00` | always | cmd `:277`, script `:847-849`, call `:1485-1489` |
| 16 | (see 13 — coex after RF calibration) | as above | — | `:1496-1503` |
| 17 | `coex_config_addjust_table` | `WMT_COEX_CONFIG_BT_CTRL_CMD` `01 10 04 00 1a 00 00 00`; `WMT_COEX_CONFIG_ADDJUST_OPP_TIME_RATIO_CMD` `01 10 04 00 1b 00 00 00`; `WMT_COEX_CONFIG_ADDJUST_BLE_SCAN_TIME_RATIO_CMD` `01 10 04 00 1c 00 00 00` (all cfg values absent → zeros) | `OPT_COEX_CONFIG_ADJUST` set (`:1038`) → **sent** | cmd `:633-638`, script `:921-926`, call `:1505-1550` |
| 18 | `osc_type_table` | `WMT_CORE_CO_CLOCK_CMD` `01 0a 02 00 08 03` | `co_clock_flag=1` and `OPT_SET_OSC_TYPE` set (`:1041`) → **sent** | cmd `:274`, script `:967-969`, call `:1560-1572` |
| 19 | `init_table_5_1` (FM strap) | `WMT_STRAP_CONF_CMD_FM_COMM` `01 05 02 00 02 02`; `[5]` and evt `[5]` overwritten with `pWmtHifConf->au4StrapConf[0]` (set from launcher `SET_STP_MODE` FM=2 → **`01 05 02 00 02 02`**) | always | cmd `:245`, script `:839-841`, call `:1581-1589` |
| 20 | `set_registers` | `CFG_SET_OPT_REG=0` → empty | **skipped** | `:64`, `:928-945`, `:1591-1597` |
| 21 | `init_table_6` (core dump level) | `01 0f 07 00 04 00 00 00 00 00 00` | `CFG_WMT_COREDUMP_ENABLE=0` (`:72`) so the flag is never raised by this code; `OPT_SET_COREDUMP_LEVEL` is set (`:1042`) but only runs `if (mtk_wcn_stp_coredump_flag_get() != 0)` → **normally skipped** | cmd `:271`, script `:843-845`, call `:1599-1614` |
| 22 | 5G / A-die PMIC block | `WMT_GET_SOC_ADIE_CHIPID_CMD`, `WMT_GET_SOC_6625_L_CMD` etc. | `OPT_WIFI_5G_PALDO` not set in `mt6771.c:1034-1045` → **skipped** | `:1616-1704` |
| 23 | `WMT_CTRL_SET_STP_DBG_INFO` | control op (not a wire opcode) | always | `:1710-1720` |
| 24 | power-save enable/disable based on `gp_soc_info->bPsmSupport` | control only | depends on IC info | `:1722-1733` |
| 25 | `STEP_TRIGGER_POINT_POWER_ON_END`, `return 0` | — | — | `:1765-1766` |

After `sw_init()` returns, `wmt_core_stp_init()` sends UTC time sync and sets
`WMT_STP_CONF_RDY=1` (`wmt_core.c:911-917`), then the worker queues
`WMT_OPID_WLAN_PROBE` (`:1343-1353`) which downloads `WIFI_RAM_CODE_6759`
and brings up wlan0.

---

## 4. Differences between P and A10 beyond the four known ones

All differences below are in `P kernel/6.18/connectivity/wmt_drv/common_main/core/wmt_ic_soc.c`
unless another path is given. They are **experimental bypasses/additions in P**;
A10 has none of them.

### 4.1 Inside `mtk_wcn_soc_sw_init()`

| # | P construct | P lines | A10 behaviour | Effect |
|---|---|---|---|---|
| a | `A3_PATCH_SETTLE_MS=150` + `osal_sleep_ms()` before reset, and again before the reset retry | `:1301-1303`, `:1387-1390`, `:1433` | no sleep | Changes timing of the first post-patch command |
| b | `A3_SKIP_PATCH_DOWNLOAD=0` switch that can zero `patch_num` | `:1313-1320` | absent | Diagnostic-only at default 0 |
| c | `A3_PATCH_BEST_EFFORT=1`: a failed download breaks instead of `return -7`; for `patch_index==0` and flag 0 it can still return | `:1326-1341` | `return -7` at `:1292` | P continues after a failed first patch |
| d | `A3_PER_PATCH_RESET=0`: optional reset inside loop with 150 ms settle, warning-only on failure | `:1345-1364` | no reset inside loop | Default off, so currently equivalent to A10 |
| e | `A3_STP_RESYNC_AFTER_PATCH=1`: `mtk_wcn_stp_flush_context()` after the patch set when `!A3_PER_PATCH_RESET` | `:1410-1423` | absent | **Actively active in the current config** (because `A3_PER_PATCH_RESET=0`). Flushes STP txseq/txack/rxack after the last fragment. This is a real protocol divergence from A10 and is a strong suspect for "MCU stops answering" — the MCU is still counting fragments while the host restarts at 0. |
| f | `init_table_3` executed twice on failure (retry), with `A3_RESET_BEST_EFFORT=1` continuing on failure | `:1430-1450` | one attempt, hard `return -8` | P can proceed with a dead MCU |
| g | `A3_SKIP_MCUCLK_TABLE_4=1`: skips all three post-patch clock-disable commands | `:1452-1489` | A10 sends `set_mcuclk_table_4` (`:1315-1318`) | **Actively active.** P never restores 26 MHz after the patch; vendor does. |
| h | `set_mcuclk_table_2`/`set_mcuclk_table_4` marked `__maybe_unused` | `:857`, `:869` | plain static | cosmetic build fix |

### 4.2 Inside the patch downloader

| # | P construct | P lines | A10 behaviour | Effect |
|---|---|---|---|---|
| i | `a3_patch_set_state[2]` global and `A3_HOLD_DOWNLOAD_WINDOW=0` | `:3041-3071`; set at `:3582-3585` | absent | At default 0, every patch's last fragment is still `FLAG_LAST` (`0x3`), same as A10 `:3013` |
| j | last-fragment ACK missing → `iRet=0; offset += ...; ++fragSeq; continue` after 3 retries | `:3255-3294` | A10 fails the download with `-1` at `:3066-3071` | **Actively active.** P reports success even when the MCU never ACKed the final fragment. |
| k | `#if CFG_CHECK_WMT_RESULT` extra memcmp of `WMT_PATCH_EVT` | `:3303-...` (also in A10) | same | not a difference |
| l | `A3_ROMV4_HDR_LEN=1` strip 50 for `icId==0x0788` | `:3519-3573` | A10 strips 30 | Known difference #4; see §5 |

### 4.3 Outside `wmt_ic_soc.c`

| File | P change | A10 behaviour |
|---|---|---|
| `platform/mt6771.c:367-380` | `clk_scp_conn_main` failure downgraded from `return PTR_ERR()` to warn + NULL | A10 returns the error (`mt6771.c:367-369`) |
| `platform/mt6771.c:388-420` | regulator names fall back from `vcn33_bt`/`vcn33_wifi` to `vcn33`; `IS_ERR()` used | A10 checks `!reg_VCN*` (wrong for ERR_PTR) |
| `platform/mt6771.c:504-...` | bounded SPM power-ack polls (`CONSYS_PWR_ON_ACK_POLL`, `CONSYS_TOP2_ACK_POLL`) instead of `while (value == 0)` | A10 can spin forever in `mtk_wmtd` |
| `core/wmt_conf.c:597-622` | only `WMT_SOC.cfg` | A10 tries `WMT_SOC_<project>.cfg` then falls back (`wmt_conf.c:598-632`) |
| `Makefile:13-31`, `:38-47`, `:59-60`, `:68-74` | mainline include shims, pinned `CONFIG_MTK_COMBO_CHIP`/`MTK_PLATFORM_WMT`, `-Wno-missing-*` | A10 uses vendor include paths and `MTK_PLATFORM_ID` derived from Kconfig |
| `include/wcn_compat.h:70` | `#define ioremap_nocache ioremap` | n/a (vendor 4.4 kernel has it) |

None of §4.3 explains a patch-download ACK failure, but §4.1(e)(g) and §4.2(j)
change what the MCU sees after the patches and what the host does with the
response.

### 4.4 What is *identical* (important negative result)

* All WMT command byte arrays (§3) are byte-for-byte identical between A10 and
  P (`wmt_ic_soc.c:139-189`, `:237-277`, `:506-508`, `:544-628`, `:633-775`,
  `:801-872`, `:876-996`).
* The initcall chain (§2.2), `srh_patch` flow, `WMT_PATCH_INFO` layout, and
  `WMT_SOC.cfg` parsing result are the same.
* `OPT_PATCH_CHECKSUM`, `OPT_NORMAL_PATCH_DWN_2`,
  `OPT_SET_MCUCLK_TABLE_3_4`, `OPT_SET_WIFI_EXT_COMPONENT`,
  `OPT_WIFI_LTE_COEX`, `OPT_INIT_COEX_AFTER_RF_CALIBRATION`,
  `OPT_COEX_CONFIG_ADJUST`, `OPT_SET_OSC_TYPE`, `OPT_SET_COREDUMP_LEVEL`
  are the same set (A10 `mt6771.c:1034-1045`, P `:1112-1134`).

So the remaining *behavioral* divergences that can explain a silent MCU after
patch download are: **50-byte strip (#4), STP context flush (§4.1e), skipped
`set_mcuclk_table_4` (§4.1g), missing-ACK-as-success (§4.2j), and the port's
platform clock/regulator/power changes (§4.3).** Reset placement is currently
the same as A10 (`A3_PER_PATCH_RESET=0`), so changing that switch alone cannot
reproduce the known-working flow.

---

## 5. Is the 50-byte strip consistent with the known-working kernel + userspace?

**No.** The known-working pair (A10 kernel + original `wmt_launcher`) uses a
**30-byte strip**, proven by the stock-log body sizes recorded in commit
`2b9f136` (314092 / 229304 bytes) and by the source (`wmt_ic_soc.c:3285-3297`
with `OPT_PATCH_CHECKSUM` set at `mt6771.c:1045`). The 6.18 port's
`A3_ROMV4_HDR_LEN=1` strips 48+2 = 50 bytes and therefore sends a *different
payload* from the one that is known to boot.

### 5.1 What the first 20 bytes of the "body" are when only 30 bytes are stripped

The on-disk file does carry a 48-byte `struct wmt_rom_patch` plus a 2-byte
checksum (`wmt_core.h:438-446`; `od` dump in §3.1). Stripping only
`sizeof(WMT_PATCH) + 2 = 30` leaves the **tail of that header** at the front of
the downloaded body:

```
file[30..47] = u4PatchType (last 2 bytes only, because bytes 28..29 were stripped)
               + u4CRC[0..3] (16 bytes)
file[48..49] = 2-byte checksum
file[50..]   = real payload
```

For `ROMv4_be_patch_1_1_hdr.bin` those 20 leading body bytes are:

```
00 00 00 00 00 00 3a 6f a8 bc 54 80 00 ff 50 04 7f ff
```

(32-bit words: `0x00000000`, `0x00000000`, `0xbca86f3a`, `0xff008054`,
`0xffff0450`.) For `ROMv4_be_patch_1_0_hdr.bin` they are:

```
ff ff e3 1f ff ff 00 00 10 5a 00 00 a4 21 01 00 00 00
```

### 5.2 Could the patch work anyway with those 20 bytes prepended?

They are **header metadata, not NOPs**. The first two words happen to be zero
(`0x00000000` is an ARM `andeq r0,r0,r0`, harmless in ARM state, and two
Thumb `lsls r0,r0,#0` — effectively NOPs), but words 3–5 are not valid ARM or
Thumb instructions. Executing from `file[30]` would therefore fault. So a
working chip must be doing one of two things:

1. the ROM/MCU patch loader recognises the `u4PatchType`/`u4CRC` fields and
   skips/jumps over them to the real body at `file[50]`, or
2. the patch's own first instruction is a branch placed at `file[30]` and the
   20 bytes are data consumed before the branch target.

The vendor source in A10 does **not** implement any such skip: it simply
strips 30 and streams everything. The only evidence that this works is the
stock log itself (314092 / 229304 bytes) plus the fact that A10 is reported
known-working. The 6.18 port's `0x60500096` observation is real but has been
misread: `0x60500096` is at `file[50]`, which under the **30-byte** strip is
the *21st byte of the body*, not the first word. It is not evidence for a
50-byte strip. Likewise the port's "0x000081cc at EMI+0x78000 means the header
was shipped as code" (P `wmt_ic_soc.c:3535-3540`) is simply `u4PatchType`, the
first word after a 28-byte strip — exactly what the 30-byte strip still sends
as the sixth word of the body.

**Bottom line:** the 50-byte strip is a port-specific experiment that removes
20 bytes the vendor actually downloads (type/CRC/checksum). Align P to A10
(strip 30, one reset after both patches, send `set_mcuclk_table_4`, do not
flush STP after the patch set, do not mask a missing final-fragment ACK) before
concluding that the MCU/firmware itself is broken.

---

## 6. Shortest actionable checklist

1. Set `A3_ROMV4_HDR_LEN=0` in `wmt_ic_soc.c:3542-3544` so the A10 path
   (`sizeof(WMT_PATCH)` + `BCNT_PATCH_BUF_CHECKSUM` = 30) is used.
2. Set `A3_STP_RESYNC_AFTER_PATCH=0` (`:1410-1412`) — A10 has no
   `mtk_wcn_stp_flush_context()` after the patches.
3. Set `A3_SKIP_MCUCLK_TABLE_4=0` (`:1468-1470`) and
   `A3_RESET_BEST_EFFORT=0` (`:1436-1438`), `A3_PATCH_BEST_EFFORT=0`
   (`:1309-1311`), `A3_PATCH_SETTLE_MS=0` (`:1301-1303`) to match A10 exactly.
4. Remove the missing-ACK-as-success bypass at `:3288-3294` so a real RX
   failure is visible.
5. Keep `A3_PER_PATCH_RESET=0` — A10's single reset after all patches is
   already what the port has; do not "fix" that switch based on the stale
   comment at `:1367-1373`.
6. Re-check with the stock-log byte counts: `normal patch download patch
   size(314092)` then `(229304)`, 315/230 fragments, one `wmt reset` ACK,
   three `set_mcuclk_table_4` ACKs, then `set chipid`.
