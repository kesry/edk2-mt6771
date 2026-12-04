# WMT binary reverse-engineering notes (OPPO A3 / MT6771+MT6631)

Scope: static analysis only. Binaries:

* `/workspace/test/android/extracted/bin/wmt_launcher` — 37,240 bytes, ARM64 PIE (`ET_DYN`), entry `0x3000`, `.text 0x3000..0x66b8`, `.rodata 0x1440..0x28e4`.
* `/workspace/test/android/extracted/bin/wmt_loader` — 15,792 bytes, ARM64 PIE, entry `0x1000`, `.text 0x1000..0x1b8c`, `.rodata 0x07d0..0x13b4`.

File offsets equal virtual addresses for `.rodata`, so string offsets below are also virtual addresses. Addresses in the call sequence are virtual addresses (PIE link-time addresses).

## 0. Headline result

* `wmt_launcher` implements **both** kernel command handlers:
  * `srh_patch` → normal/ROMv4 RAM patch path → `WMT_IOCTL_SET_PATCH_NUM` + `WMT_IOCTL_SET_PATCH_INFO`.
  * `srh_rom_patch` → legacy ROM patch path → `WMT_IOCTL_SET_ROM_PATCH_INFO`, with `type` = one of `WMTDRV_TYPE_BT/FM/GPS/WIFI/WMT` (0..4), validated `type < 5`.
* The exact `SET_ROM_PATCH_INFO` ioctl is present and used at `0x374c`; number `0x4008a01f` (`_IOW(0xa0,31,char*)` on arm64). Error string at `0x2696`.
* For this MT6771 target the vendor kernel (`mt6771.c`) sets `OPT_NORMAL_PATCH_DWN_2`, so the expected live request is `srh_patch`, not `srh_rom_patch`. Nevertheless the launcher is capable of both; `a3wcn` only handles `srh_patch` and has no descriptor/ioctl path for `srh_rom_patch`.
* There are **no** `nanosleep` or `clock_nanosleep` imports. All sleeps are `usleep()`. Relevant constants: ~7.564665 s property timeout/deadline, 300 ms property poll, 1 s × up to 20 power-on retries, 500 ms loader retry, ~262 ms loader open retry.
* A potentially important header-offset difference: the stock `srh_patch` code seeks to file offset `0x16` (22), reads 4 bytes there, zeroes the first address byte, and uses high/low nibbles of one byte for patch count/sequence. `a3wcn` assumes count/seq at `data[24]` and address bytes at `data[25..27]`. See §6.

## 1. Tooling / method

Environment had no binutils. I downloaded Debian `binutils`, `binutils-aarch64-linux-gnu`, and runtime libs to `/tmp`, then copied the working prefixed tools/libraries into `/workspace/test/.tools` (a new analysis support directory; no source or binary was modified). Core commands used:

* `aarch64-linux-gnu-readelf -h/-S/-Ws/-r/-x`
* `aarch64-linux-gnu-strings -a -t x`
* `aarch64-linux-gnu-objdump -d --no-show-raw-insn`

No netlink symbols/functions are imported; the command channel is `poll()`/`read()`/`write()` on `/dev/stpwmt`.

## 2. String inventory (relevant strings, categorized)

### 2.1 Kernel command / “srh_*” handshake strings

| Offset | String | Notes |
|---:|---|---|
| `0x169d` | `srh_rom_patch` | stored in `.data` pointer at `0x7230`; handler `0x34b0`. |
| `0x1e0b` | `srh_patch` | stored in `.data` pointer at `0x7220`; handler `0x3050`. |
| `0x1e15` | `update_patch_version` | stored in `.data` pointer at `0x7240`; handler `0x3e28`. |
| `0x20e1` | `check_patch` | stored in `.data` pointer at `0x7228`; handler `0x3050`. |
| `0x168e` | `dump_fwemi_log` | stored in `.data` pointer at `0x7238`; handler `0x3e28`. |
| `0x2513` | `resp_%d` | response buffer format. |
| `0x17d1` | `cmd(%s) resp(%s)` | command/response log. |
| `0x196f` | `write resp(%d) fail: len(%d), errno(%d, %s)` | failed command reply. |
| `0x1c73` | `sig_hup...(%d)` | signal handler. |
| `0x1eda` | `sig_term...(%d)` | signal handler. |

Kernel cross-reference (`vg3` and `vg3-android10` identical here): `wmt_ctrl.c:582` emits `srh_patch`; `wmt_ctrl.c:648` emits `srh_rom_patch`; `wmt_ctrl.c:684` emits `update_patch_version`. `wmt_ctrl_ul_cmd()` stores the ASCII command in `gDevWmt.cCmd`, triggers `cmdReq`, waits 6000 ms on `cmdResp`; userspace `read()` gets the command and `write()` of `ok` signals success.

### 2.2 Ioctls / device nodes / config paths

| Offset | String | Notes |
|---:|---|---|
| `0x2696` | `ioctl WMT_IOCTL_SET_ROM_PATCH_INFO error (0x%x)` | Confirms ROM patch ioctl path. |
| `0x2579` | `/dev/stpwmt` | main WMT command device. |
| `0x27d2` | `/system/vendor/firmware/WMT.cfg` | config file opened by launcher. |
| `0x1f37` | `/vendor/firmware` | default firmware directory string. |
| `0x2310` | `/system/etc/firmware` | fallback/documented firmware directory. |
| `0x1ea6` | `MCU patch path not config,use /system/etc/firmware` | default path message. |
| `0x23ad` | `%s/%s` | directory + filename composition. |
| `0x1a59` | `chip_id from kernel by ioctl:0x%04x` | `WMT_IOCTL_GET_CHIP_INFO`. |
| `0x2428` | `set chip_id(0x%x) to driver` | `WMT_IOCTL_WMT_TELL_CHIPID`. |
| `0x162f` | `ioctl error: err msg: %s` | generic ioctl failure. |
| `0x1a33` | `Can't open device node(%s) error:%d` | device open error. |

`wmt_loader` strings:

| Offset | String | Notes |
|---:|---|---|
| `0x7e7` | `/proc/driver/wmt_aee` | chown target. |
| `0x7ff` | `/dev/wmtdetect` | detect device. |
| `0x863` | `GetOppoPcbVer` | property. |
| `0x984` | `/proc/driver/wmt_dbg` | chown target. |
| `0x9bf` | `/proc/oppoVersion/prjVersion` | project version file. |
| `0xbae` | `/proc/oppoVersion/prjName` | project name file. |
| `0xcff` | `/proc/oppoVersion/pcbVersion` | PCB version file. |
| `0xaae` / `0xaec` | `vendor.connsys.driver.ready` / `persist.vendor.connsys.chipid` | loader properties. |

### 2.3 Patch file/format strings

| Offset | String | Notes |
|---:|---|---|
| `0x16ab` | `ROMv4_be` | ROM patch prefix candidate. |
| `0x199c` | `ROMv4` | normal patch prefix. |
| `0x1bb2` | `ROMv2_lm` | older patch prefix. |
| `0x1d2f` | `ROMv2` | older patch prefix. |
| `0x1d35` | `ROMv3` | older patch prefix. |
| `0x21be` | `ROMv1` | older ROM patch prefix. |
| `0x16b4` | `patch` | suffix component. |
| `0x16ba` | `_ram` | suffix component. |
| `0x251b` | `_patch` | suffix component. |
| `0x1c4`, `0x265d` | `ram_bt` / `ram_wifi` | RAM patch suffixes. |
| `0x1b0d` | `rom patch type = [%d]` | ROM patch struct type log. |
| `0x1ab2` | `patch info:0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x,0x%02x` | 8-byte ROM header log. |
| `0x23b3` | `read patch info:0x%02x,0x%02x,0x%02x,0x%02x` | normal patch 4-byte header log. |
| `0x181f` | `patch num = [%d]` | SET_PATCH_NUM log. |
| `0x184b` | `patch seq = [%d]` | SET_PATCH_INFO sequence log. |
| `0x1a9f` | `fw_version:0x%04x` | firmware version log. |
| `0x2522` / `0x2547` | `fw Ver in patch: 0x%04x` / `0x%08x` | patch header version logs. |
| `0x2043` / `0x208d` | `wifi patch name pre-fix:%s` / `patch name pre-fix:%s` | prefix derivation logs. |
| `0x185d` | `version info(%s) found` | config file parsing. |
| `0x1768` | `key:(%s)-value:(%s),chip_id:0x%04x` | config key/value log. |
| `0x16bf` | `fingerprint not found, spos:%d, epos:%d` | WMT.cfg parse. |
| `0x1c83` | `read patch_info failed!` | normal patch header read failure. |
| `0x17e3` | `read patch_ver failed!` | patch version read failure. |
| `0x1d5f` | `read patch_build_ver failed!` | build version read failure. |
| `0x1c9c` | `open patch file(%s) failed` | patch file open failure. |
| `0x24f7` | `patch path cannot be opened` | directory failure. |
| `0x25d8` | `patch path:%s` | patch directory log. |
| `0x1cb8` | `open %s failed, errid:%d, err msg:%s` | generic open failure. |
| `0x1f67` | nested firmware path example. |
| `0x15eb`, `0x26c7`, `0x2112` | usage examples with patch paths. |

### 2.4 Properties set/read by launcher

| Offset | Property | Operation |
|---:|---|---|
| `0x261c` | `persist.vendor.connsys.wifi_fw_ver` | set from patch/wifi version. |
| `0x2675` | `persist.vendor.connsys.bt_fw_ver` | set from patch/wifi version. |
| `0x21cd` | `persist.vendor.connsys.chipid` | get/set chip id. |
| `0x280f` | `persist.vendor.connsys.patch.version` | set patch version. |
| `0x1f4b` | `vendor.connsys.driver.ready` | set driver ready. |
| `0x27f2` | `vendor.connsys.formeta.ready` | set formeta ready. |
| `0x2774` | `persist.vendor.connsys.dynamic.dump` | get dynamic dump config. |
| `0x19f2` | `persist.vendor.connsys.fwlog.status` | get firmware log status. |
| `0x1eeb` | `get property (%s) is %s` | generic get log. |
| `0x1e8e` | `get property(%s) failed ret:%d` | generic get failure. |
| `0x1f04` | `get property(%s) failed iRet:%d or property is %s` | generic get failure. |
| `0x180b` | `set %s to %s [done]` | set success. |
| `0x2276` | `set %s to %s [fail]:%d` | set failure. |

### 2.5 Timing / delays

Launcher imports `usleep` at PLT `0x68b0`; no `nanosleep` or `clock_nanosleep`.

| Address | Constant | Value | Use |
|---:|---:|---:|---|
| `0x3e80`/`0x3e94` | `0x00736579` | 7,564,665 µs ≈ 7.565 s | long timeout/deadline in property wait loop. |
| `0x3e90`/`0x3eb8` | `0x000493e0` | 300,000 µs = 300 ms | property poll sleep. |
| `0x6214`/`0x6224` | `0x000f4240` | 1,000,000 µs = 1 s | power-on retry thread, loop `0x14` = 20 iterations (20 s max). |
| `0x50cc` | `0x7d0` | 2000 ms | `poll()` timeout in command loop. |

Loader imports `usleep` at PLT `0x1bf0`:

| Address | Constant | Value | Use |
|---:|---:|---:|---|
| `0x1108` | `0x00040004` | 262,180 µs ≈ 262 ms | `/proc/oppoVersion/pcbVersion` open retry. |
| `0x13ec` / `0x15c0` | `0x0007a120` | 500,000 µs = 500 ms | chip-id detect retry loop. |

## 3. Recovered call/ioctl sequence

### 3.1 ioctl numbers decoded

All numbers match `_IOC(dir,0xa0,nr,size)` with arm64 pointer size 8:

| Value | Name | Source |
|---:|---|---|
| `0x8004a00c` | `WMT_IOCTL_GET_CHIP_INFO` | launcher `0x30d8`, `0x3538`, `0x6378` helper. |
| `0x4004a005` | `WMT_IOCTL_SET_STP_MODE` | launcher `0x43b0` (`w25` base + `0x0`); derived prefix `w25 + 0x12` is `0x4004a017`. |
| `0x4004a00d` | `WMT_IOCTL_SET_LAUNCHER_KILL` | launcher signal/exit path. |
| `0x4004a00e` | `WMT_IOCTL_SET_PATCH_NUM` | launcher `0x33b4` (`srh_patch`). |
| `0x4008a00f` | `WMT_IOCTL_SET_PATCH_INFO` | launcher `0x3414` (`srh_patch`). |
| `0x4004a017` | `WMT_IOCTL_WMT_TELL_CHIPID` | launcher `0x43b0`, global fd at `.bss+600`. |
| `0x4004a01d` | `WMT_IOCTL_FW_DBGLOG_CTRL`-like (binary header: write 4) | launcher `0x62fc`. |
| `0x8008a01e` | `WMT_IOCTL_DYNAMIC_DUMP_CTRL` | launcher `0x4f3c`. |
| `0x4008a01f` | `WMT_IOCTL_SET_ROM_PATCH_INFO` | launcher `0x3414`, error string `0x2696`. |
| `0x4004a023` | `WMT_IOCTL_GET_VENDOR_PATCH_NUM` | launcher `0x638c` helper. |
| `0x8008a024` | `WMT_IOCTL_GET_VENDOR_PATCH_VERSION` | launcher `0x5d04`. |
| `0x4008a025` | `WMT_IOCTL_SET_VENDOR_PATCH_VERSION` | launcher `0x5394`. |
| `0x8008a029` | `WMT_IOCTL_GET_ACTIVE_PATCH_VERSION` | launcher `0x5c20`, `0x5d2c`. |

### 3.2 launcher startup / config / command loop

Recovered high-level order (confidence noted):

1. Open `/dev/stpwmt`; obtain chip info with `WMT_IOCTL_GET_CHIP_INFO(arg=0)` (`0x30d8`). High confidence.
2. Convert chip id to patch prefix via helper `0x5628`; log `chip_id:0x%04x` / `for ... chipid convert`. High confidence. For `0x0788`, the branch at `0x56e8` logs `for sylvia chipid convert` and selects `ROMv4_be` as the ROM patch prefix (medium confidence; branch target `0x5880`).
3. Read chip info arg=2 (`0x3138`) and store low byte for header validation. Medium confidence.
4. Open `/system/vendor/firmware/WMT.cfg` (string `0x27d2`, open at `0x43d8`), parse `key=value` entries into 272-byte records at `.bss+0` (stride `0x110`); selects a record by chip id via binary search at `0x46d0..0x4768`. High confidence.
5. Set STP mode. `0x43b0` issues `0x4004a017`? The function `0x4b4c` calls chip-id converter and `0x5f80` (ROM prefix) and creates the power-on thread. Exact STP ioctl call site for nr5 is ambiguous from static reading; the presence of `WMT_IOCTL_SET_STP_MODE` is implied by kernel contract and by `0x4004a005` base at `0x439c`. Medium confidence.
6. Tell chip id to driver (`WMT_IOCTL_WMT_TELL_CHIPID`, `0x43b0` path, log `set chip_id(0x%x) to driver`). High confidence.
7. Answer `srh_patch` by scanning the patch directory and calling SET_PATCH_NUM/SET_PATCH_INFO. High confidence.
8. On `update_patch_version`, call version ioctls (`GET/SET_VENDOR_PATCH_VERSION`, `GET_ACTIVE_PATCH_VERSION`) and answer `ok`. Medium confidence.
9. Main command loop: `poll(fd, POLLIN, 2000ms)` at `0x50c0`; `read()` at `0x512c`; dispatch by comparing command string to handler names in `.data` table (`0x7220..0x7248`); `write()` response at `0x4db8`. High confidence.

### 3.3 `srh_patch` handler (`0x3050`)

Confirmed operations:

* `0x30d8`: `WMT_IOCTL_GET_CHIP_INFO(arg=0)`.
* `0x30f0`: derive patch prefix via `0x5628`; output pointer at `sp+0x28`.
* `0x3138`: `WMT_IOCTL_GET_CHIP_INFO(arg=2)`; low byte saved (`w22 & 0xff`).
* Builds `<patchdir>/<filename>` and opens it (`0x327c`), logs `patch path:%s`.
* `0x3298`: `lseek(fd, 0x16, SEEK_SET)`.
* `0x32b4`: helper `0x59f8` reads two bytes from offsets 22/23; one is compared to `chip_id & 0xff` (`0x3328..0x3330`).
* `0x333c`: reads 4 bytes at that offset into `sp+0x18..0x1b` (`__read_chk(...,4,8)`).
* `0x3354`: logs the 4 bytes with `read patch info:0x%02x,0x%02x,0x%02x,0x%02x`.
* `0x3384`: `patchNum = byte >> 4`; `0x33b4`: `WMT_IOCTL_SET_PATCH_NUM(patchNum)` with `0x4004a00e`.
* `0x33b8`: `seq = byte & 0xf`; log `patch seq = [%d]`.
* `0x33d8`: builds `WMT_PATCH_INFO` at `sp+0x1b0`:
  * `+0x00` (`sp+432`) = sequence (word).
  * `+0x04` (`sp+436`) = 32-bit word of 4 header bytes with byte 0 forced to zero (`strb wzr` at `0x33f8`).
  * `+0x10` (`sp+448`) = patch filename copied from `d_name+19`, max 255, NUL-terminated at `sp+695`.
* `0x340c`: `WMT_IOCTL_SET_PATCH_INFO(ptr)` with `0x4008a00f`.

Kernel expectation (`wmt_dev.c:1119..1155`): `copy_from_user(WMT_PATCH_INFO)`, `dowloadSeq` must be 1..`pAtchNum`, static counter publishes the array with `wmt_lib_set_patch_info()` only after all `pAtchNum` descriptors arrive. `wmt_ctrl_get_patch_info()` then serves `srh_patch` by copying `patchName[256]` and `addRess[4]` into `mtk_wcn_soc_patch_dwn()` buffers.

### 3.4 `srh_rom_patch` handler (`0x34b0`)

Confirmed operations:

* `0x3538`: `WMT_IOCTL_GET_CHIP_INFO(arg=0)`; derive ROM patch prefix with helper `0x5f80` (output at `sp+0x68`). For chip `0x0788`, helper selects `ROMv4_be` (medium confidence).
* `0x3598`: `WMT_IOCTL_GET_CHIP_INFO(arg=2)`; low byte saved.
* Iterates patch directory with prefixes from `0x5f80` and suffix `patch`/`_ram`.
* `0x3678`: reads 8 bytes from the patch file into `sp+0x58..0x5f`.
* `0x3698`: validates: byte at `sp+0x5b` has non-zero high nibble; byte at `sp+0x5f` (`type`) <= 5. Logs `patch info:0x%02x ×8` and `rom patch type = [%d]`.
* `0x3714`: builds `struct wmt_rom_patch_info` at `sp+0x230`:
  * `+0x00` (`sp+560`) = `type` (byte at file header offset 7 in this read).
  * `+0x04` (`sp+564`) = 32-bit header word with byte 0 zeroed.
  * `+0x10` (`sp+0x240`) = filename, max 255.
* `0x374c`: `WMT_IOCTL_SET_ROM_PATCH_INFO(ptr)` with `0x4008a01f`; on failure logs `ioctl WMT_IOCTL_SET_ROM_PATCH_INFO error (0x%x)` and `launcher_set_rom_patch_info fail`.

Kernel expectation (`wmt_dev.c:1280..1302`): copies exactly `sizeof(struct wmt_rom_patch_info)` (264 bytes), rejects `type >= WMTDRV_TYPE_ANT` (5), calls `wmt_lib_set_rom_patch_info(&info, info.type)`. `WMT_CTRL_GET_ROM_PATCH_INFO` in `wmt_ctrl.c:631` emits `srh_rom_patch` if `pWmtRomPatchInfo[WMTDRV_TYPE_WMT]` is unset, then iterates types `BT..WMT` in `mtk_wcn_soc_rom_patch_dwn()`.

### 3.5 `wmt_loader` sequence

From disassembly and strings (high confidence for ioctl order):

1. Open `/dev/wmtdetect`; retry open with ~262 ms delay (`0x1134`).
2. `COMBO_IOCTL_GET_SOC_CHIP_ID` / property `persist.vendor.connsys.chipid`; validate against a 38-entry table at `0xd1c` (log `chipid vaild check`).
3. `COMBO_IOCTL_MODULE_CLEANUP` (`0x1238`), then `COMBO_IOCTL_SET_CHIP_ID` (`0x12b0`), then `COMBO_IOCTL_DO_MODULE_INIT` (`0x1528`).
4. Retry detect loop up to 9 times with 500 ms sleeps (`0x14c8..0x15d0`).
5. Set properties `vendor.connsys.driver.ready`, `persist.vendor.connsys.chipid`.
6. Chown `/proc/driver/wmt_dbg` and `/proc/driver/wmt_aee`.
7. Read `/proc/oppoVersion/{pcbVersion,prjVersion,prjName}`.

## 4. Struct layouts inferred

```c
/* vendor wmt_lib.h:169; used by WMT_IOCTL_SET_PATCH_INFO */
typedef struct {
    uint32_t dowloadSeq;   /* 1-based */
    uint8_t  addRess[4];
    uint8_t  patchName[256];
} WMT_PATCH_INFO;          /* 264 bytes */

/* vendor wmt_lib.h:175; used by WMT_IOCTL_SET_ROM_PATCH_INFO */
struct wmt_rom_patch_info {
    uint32_t type;         /* WMTDRV_TYPE_BT=0 .. WMTDRV_TYPE_WMT=4 */
    uint8_t  addRess[4];
    uint8_t  patchName[256];
};                         /* 264 bytes */
```

Both stock handlers zero the first address byte before filling `addRess`. Confidence high for layout; medium for exact header byte offsets that feed `addRess`.

Kernel struct definitions confirmed in:

* `/workspace/test/vg3/drivers/misc/mediatek/connectivity/wmt_drv/common_main/core/include/wmt_lib.h:169`
* `/workspace/test/vg3-android10/.../wmt_lib.h` (same layout)
* `wmt_dev.c` `SET_PATCH_INFO` handler and `SET_ROM_PATCH_INFO` handler.

## 5. Kernel cross-reference (vg3 android11 and vg3-android10)

The ioctl table is identical in both trees:

* `WMT_IOC_MAGIC = 0xa0`
* `SET_PATCH_NAME=nr4`, `SET_STP_MODE=5`, `FUNC_ONOFF_CTRL=6`, `LPBK_POWER_CTRL=7`, `LPBK_TEST=8`, `GET_CHIP_INFO=12`, `SET_LAUNCHER_KILL=13`, `SET_PATCH_NUM=14`, `SET_PATCH_INFO=15`, `PORT_NAME=20`, `WMT_CFG_NAME=21`, `QUERY_CHIPID=22`, `TELL_CHIPID=23`, `COREDUMP_CTRL=24`, `SEND_BGW_DS_CMD=25`, `ADIE_LPBK_TEST=26`, `STP_ASSERT_CTRL=27`, `FW_DBGLOG_CTRL=29`, `DYNAMIC_DUMP_CTRL=30`, `SET_ROM_PATCH_INFO=31`, `GET_EMI_PHY_SIZE=33`, `FW_PATCH_UPDATE_RST=34`, vendor patch version 35/36/37, check patch 38/39, active patch 40/41.

Important difference is platform option, not ioctl definitions:

* `mt6771.c:1044` sets `OPT_NORMAL_PATCH_DWN_2`.
* `wmt_ic_soc.c:2907` uses `OPT_NORMAL_PATCH_DWN_2` in `mtk_wcn_soc_patch_dwn()` (normal ROMv4 RAM path).
* `mtk_wcn_soc_rom_patch_dwn()` (ROM header path, `struct wmt_rom_patch`, 48-byte header) is a separate path and is the one that uses `srh_rom_patch`/`SET_ROM_PATCH_INFO`.

## 6. Precise diff vs `a3wcn`

Files reviewed: `/workspace/test/edk2-mt6771/Tools/a3wcn/wmt/wmt.go` and `main.go`.

| Item | Stock wmt_launcher | a3wcn | Verdict |
|---|---|---|---|
| `WMT_IOCTL_SET_PATCH_INFO` struct | `{seq, addRess[4], patchName[256]}` | identical `PatchInfo` | OK |
| `srh_patch` handler | scans dir, SET_PATCH_NUM, SET_PATCH_INFO per file, answers `ok` | `servePatch()` does same | OK structurally |
| `WMT_IOCTL_SET_ROM_PATCH_INFO` | implemented, ioctl `0x4008a01f`, struct `{type,addRess[4],patchName[256]}` | constant/struct exist but **no method and no call** | **Missing** |
| `srh_rom_patch` handler | implemented; accepts `type` 0..4 and fills ROM struct | no case; default answer is failure | **Missing** |
| ROM prefix derivation | chip-id switch; `0x0788` maps toward `ROMv4_be` (medium confidence) | hard-coded `ROMv4*patch*.bin`, fallback `*_hdr.bin` | Different |
| Patch header offset/address | `lseek(0x16)`, reads 4 bytes, zeroes first address byte; high/low nibble from one byte | `HeaderByte24() = data[24]`; address `data[25..27]`, first zeroed | **Potential critical mismatch** (medium confidence) |
| Firmware dir | `/vendor/firmware` string used by launcher; `/system/vendor/firmware/WMT.cfg` config | default `/lib/firmware`, writes `WMT_SOC.cfg` name | Different but expected for mainline |
| Config parsing | full WMT.cfg key/value table keyed by chip id | `SetWMTCfgName("WMT_SOC.cfg")` only | Simplified |
| Version ioctls | GET/SET_VENDOR_PATCH_VERSION, GET_ACTIVE_PATCH_VERSION, `update_patch_version` handler | only `checkPatchFwVer()` via `ChipInfo(FwVer)` | Missing/partial |
| Property writes | `vendor.connsys.driver.ready`, `vendor.connsys.formeta.ready`, `persist.vendor.connsys.*` | none | Missing |
| Delays | loader 262 ms/500 ms; launcher 300 ms/7.565 s/1 s×20 | arbitrary 500 ms in bringup, 1 s poll, 200 ms wlan poll | Different |

Most likely cause of “MCU stops after ROM patch download” is **not** absence of the ROM patch ioctl in this exact MT6771 configuration, because the vendor platform selects the normal patch path. The more actionable static differences are the patch header/address interpretation and the missing config/version/property choreography. `a3wcn` does declare `RomPatchInfo`, but it is dead code; if the kernel ever emits `srh_rom_patch`, a3wcn will answer failure and the kernel will time out.

## 7. Confidence and unknowns

High confidence:

* Both command strings exist in `.data` pointer table and have distinct handlers.
* `SET_ROM_PATCH_INFO` ioctl value and struct layout.
* `SET_PATCH_INFO` ioctl value and struct layout.
* Kernel handler behavior in both trees.
* Sleep constants and absence of nanosleep imports.
* a3wcn has no `srh_rom_patch` handler/call.

Medium confidence:

* Exact mapping of 0x0788 to `ROMv4_be` prefix (branch-heavy).
* Which byte of the normal patch header supplies count/seq and address. Disassembly clearly shows `lseek(0x16)` and 4-byte read; mapping to on-disk `struct wmt_rom_patch` fields requires runtime header confirmation.
* Whether the binary’s STP-mode ioctl is exactly nr5 at `0x43b0` (the code computes from a base register; kernel contract strongly supports nr5).

Unknowns from static analysis:

* Runtime values of properties and WMT.cfg entries.
* Exact contents of `/system/vendor/firmware/WMT.cfg` on this device beyond the already-confirmed byte-identical copy noted in `wifi-6.18-blocker.md`.
* Which patch files exist in the extracted Android firmware image; no dynamic run was performed.
* Whether the long ~7.565 s constant is a deadline or a capped per-iteration sleep; control flow suggests a timeout/deadline in property waits.
* The exact payload written to `/dev/wmtWifi` by stock userspace (not in these two binaries).
