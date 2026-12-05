# WiFi 完整驱动顺序与主线 6.18 修正（2026-12-05）

本文回答三件事：

1. 从备份分区和已知可用源码中挖出的 **完整 WiFi 驱动顺序**（内核侧 + 用户态）。
2. 当前主线 6.18 移植与原厂顺序的 **差异**。
3. 为让 WiFi 正常工作，已经对 6.18 源码做的 **stock-alignment 修正**。

主要证据来源：

- 已知可用内核：`/workspace/test/vg3`（Winkmoon `android_kernel_xinran_oppo_mt6771`, `android11`）与
  `/workspace/test/vg3-android10`（同仓库 `android10`，分支差异见下）。
- 备份分区：`/workspace/test/android/system.img`, `vendor.img`, `nvdata.img`, `boot.img`。
- 逆向二进制：`/workspace/test/android/extracted/bin/wmt_launcher`, `wmt_loader`。
- 详细子报告：
  - `docs/WIFI_KERNEL_SEQUENCE.md`
  - `docs/WIFI_USERSPACE_SEQUENCE.md`
  - `a3-wifi-lab/experiments.md`
  - `a3-wifi-lab/USERSPACE-CONTRACT.md`

---

## 结论摘要（先看这里）

这台机器是 **MT6771 SoC 内置 CONNSYS + MT6631 A-die**，不是独立 SDIO/USB 网卡。
完整启动链是：

```
Android init
  → wmt_loader (/dev/wmtdetect: chip-id / module-init)
  → wmt_launcher -p /vendor/firmware/ -o 1
  → kernel wmt_drv: CONNSYS 上电、STP/BTIF 建链
  → kernel 请求 srh_patch
  → wmt_launcher 回 SET_PATCH_NUM + 2× SET_PATCH_INFO
  → kernel request_firmware() 读两个 ROM patch，按 1000 字节分片下发
  → 全部 patch 下发完 → WMT RESET（init_table_3）
  → set_chipid / coex / calibration / ...
  → vendor.connsys.driver.ready=yes
  → insmod wmt_chrdev_wifi + wlan_drv_gen3
  → NVRAM 经 /dev/wmtWifi 写入（1026 B）
  → echo 1 > /dev/wmtWifi（wlanOn）
  → gen3 驱动 request_firmware("WIFI_RAM_CODE_6759")
  → 分段下载固件到 MT6631
  → wlan0 出现，wpa_supplicant/wificond 扫描关联
```

主线 6.18 之前的卡点：

- ROM patch 能下发完成，但之后的 WMT reset / set_chipid 不再被应答，导致固件下载从未开始。
- 根因不是单一问题，而是多次实验叠加的几条**移植自造偏差**：
  1. `A3_ROMV4_HDR_LEN=1` 把 patch 头按 50 字节剥离；stock 是 **30 字节**（android10，带 `OPT_PATCH_CHECKSUM`）或 **28 字节**（android11，无校验选项）。
  2. `A3_SKIP_MCUCLK_TABLE_4=1` 跳过 stock 必发的 `set_mcuclk_table_4`，该表实际负责关 MCU 时钟/比率，跳过或失败都会破坏后续状态。
  3. `A3_PATCH_SETTLE_MS=150` / `A3_STP_RESYNC_AFTER_PATCH=1` 是主线调试时加入的延迟和 STP flush；`experiments.md` E13 证明 `mtk_wcn_stp_flush_context()` 会把主机 STP 序列号清 0，而 MCU 已数到 545+，之后所有帧被 MCU 丢弃。
  4. `A3_PATCH_BEST_EFFORT=1` / `A3_RESET_BEST_EFFORT=1` / `A3_SW_INIT_BEST_EFFORT=1` 掩盖失败，让内核在链路已坏时继续跑，产生大量误导性超时。
  5. 最后一片 ACK 缺失时主线强行 `continue` 当成功，stock 会直接失败；这掩盖了固件实际拒绝/未响应的判据。
- 另一个历史致命 bug：BTIF 传输驱动缺失，`mtk_wcn_consys_stp_btif_tx()` 是 `__weak` 空实现，STP TX “成功”但一个字节都没发出。该问题已经在 E22 修复，当前 6.18 有真实 `btif/` 和 `stp_btif.o`。

**本次修正**：把 6.18 的 WMT 上电序列恢复为 stock（android10）行为；见“已应用的修正”一节。

---

## 1. 内核侧完整顺序

### 1.1 模块初始化与设备节点

来自已知可用树 `vg3-android10` 与主线 6.18 导入树：

1. `wmt_detect` 是唯一真实的 `module_init`（`wmt_drv/common_detect/wmt_detect.c:401`）。它注册 `/dev/wmtdetect`，用户态 `wmt_loader` 通过 ioctl 驱动后续初始化。
2. `WMT_init()` 本身不在开机 initcall 里跑；它由 `/dev/wmtdetect` 上的 `COMBO_IOCTL_DO_MODULE_INIT` 触发：
   - `wmt_detect.c:126-135` → `do_connectivity_driver_init()`
   - `conn_drv_init.c:29` → `do_common_drv_init()`
   - `do_wlan_drv_init()` → `mtk_wcn_wmt_wifi_init()` + `mtk_wcn_wlan_gen3_init()`
3. `WMT_init()` 初始化全局 WMT 状态，打开 STP/BTIF 通道，创建：
   - `/dev/stpwmt`（WMT 命令/响应字符设备）
   - `/dev/wmtWifi`（WiFi 功能/NVRAM 通道）
   - `/dev/wmtdetect`（detect/loader 通道，先于上述两者出现）

### 1.2 CONNSYS 上电与 WMT 软件初始化

`mtk_wcn_soc_sw_init()`（`wmt_ic_soc.c:1184`）是核心。stock android10 的顺序（文件行号基于 `vg3-android10/.../wmt_ic_soc.c`）：

| # | 阶段 | 函数/脚本 | 关键点 |
|---|---|---|---|
| 1 | CONNSYS 硬件上电 | `consys_hw_power_ctrl()` / `mtk_wcn_consys_hw_pwr_on()` | SPM 写 `CONN_PWR_CON`，解除 clock gate，等 PWR_ACK |
| 2 | EMI  remap | `consys_emi_set_remapping_reg()` | 建立 0xf0000000 EMI 窗口，patch 落点可见 |
| 3 | patch info 准备 | `mtk_wcn_soc_patch_info_prepare()` | `wmt_ctrl_ul_cmd("srh_patch")` 请求用户态提交 patch 表 |
| 4 | patch 数量 | `mtk_wcn_soc_get_patch_num()` | 用户态经 `WMT_IOCTL_SET_PATCH_NUM` 填入 2 |
| 5 | patch 地址 | `WMT_IOCTL_SET_PATCH_INFO` | `1_1 @ 0xf0078000`, `1_0 @ 0x00098000` |
| 6 | MCU 时钟准备 | `set_mcuclk_table_3` | `CFG_WMT_PATCH_DL_OPTM=1`，`OPT_SET_MCUCLK_TABLE_3_4` |
| 7 | 下发 patch 0 | `mtk_wcn_soc_patch_dwn(0)` | `ROMv4_be_patch_1_1_hdr.bin` → 314094 B payload → 315 片 |
| 8 | 下发 patch 1 | `mtk_wcn_soc_patch_dwn(1)` | `ROMv4_be_patch_1_0_hdr.bin` → 229306 B payload → 230 片 |
| 9 | **WMT RESET** | `init_table_3`（`01 07 01 00 04` → `02 07 01 00 00`） | **stock android10：所有 patch 下发完后只 reset 一次** |
| 10 | MCU 时钟切换 | `set_mcuclk_table_4` | 必须执行；三条命令：disable mcu hclk / ratio set / clk set |
| 11 | 设置 chip id | `set_chipid_script` | `01 02 05 00 11 71 67 00 00`（MT6771=0x6771） |
| 12 | WiFi 配置 | `wmt_init_wifi_config()`, coex, calibration | `WMT_SOC.cfg` 参数 |
| 13 | STP ready | STP mode 0x23 等 | 就绪后 `vendor.connsys.driver.ready=yes` |

注意分支差异：

- `vg3-android10`（已知可用）第 9 步是在 patch 循环**之后**只 reset 一次；`vg3-android11` 把 reset 放进了循环里，每片后 reset。
- `a3-wifi-lab/experiments.md` 的历史结论曾误用 android11 分支，导致“per-patch reset”方向反复失败；正确对照必须以 **android10** 为准。

### 1.3 ROM patch 下发细节

两个文件的头布局（`od` 实测，与 `USERSPACE-CONTRACT.md` §4 一致）：

```
offset 0..15   "20200623094326a\n"
offset 16..19  "1803"
offset 20..23  HwVer/SwVer 0x008a
offset 24..27  u4PatchVer/address
   1_1: 21 80 07 f0 → 目标 0xf0078000（低字节 0x21 实为 count<<4|seq）
   1_0: 22 80 09 00 → 目标 0x00098000
offset 28..29  checksum 7f ff（android10 选项 OPT_PATCH_CHECKSUM 会跳过）
offset 30..    真正 payload（android10 发送起点）
```

分片：

- `DEFAULT_PATCH_FRAG_SIZE = 1000`
- `1_1`: (314122 - 30) = 314092 B → 315 片
- `1_0`: (229334 - 30) = 229304 B → 230 片
- 每片命令：`01 01 <len_lo> <len_hi> <flag>`，末片 `flag=0x3`；每片等待 5 字节 EVT `02 01 01 00 00`。

Stock android10 对最后一片有 **3 次 ×20 ms 的 ACK 重试**（`wmt_ic_soc.c:3034-3060`），但重试后仍无 ACK 就直接失败。

### 1.4 固件下载与 wlan0 注册

这是 gen3 驱动，不是 gen4m/connac：

1. `wlan_drv_gen3` 通过 `WLAN_CHIP_ID=MT6631` 和 AHB/AXI HIF 初始化。
2. `wlanOn()` → `wlanAdapterStart()` → `wlanDownloadFW()`（`wlan_lib.c:438/760`）。
3. `kalFirmwareOpen()`（`gl_kal.c`）：芯片路径把 0x6771 映射到 0x6759，拼出文件名 `WIFI_RAM_CODE_6759`；搜索路径包含 `/lib/firmware/`。
4. 固件头 magic `MTKE`（`FIRMWARE_DIVIDED_DOWNLOAD_T`），4 个 section；下载到 MT6631。
5. `wlanCreateWirelessDevice()` 注册 `wlan0`（在 `gl_init.c:2580` 附近）。
6. 用户态 `wpa_supplicant` / `wificond` 接 cfg80211/netlink 扫描关联。

---

## 2. 用户态完整顺序（从 Android 备份挖出）

### 2.1 init.rc 服务

从 `system.img` 中 `/vendor/etc/init/init_connectivity.rc` 提取的原文：

```
on post-fs-data
    mkdir /data/misc/firmware 0777 system system
    mkdir /data/misc/firmware/active 0777 system system
    mkdir /data/misc/firmware/push 0777 system system

on boot
service wmt_loader /vendor/bin/wmt_loader
    class early_hal
    user system
    group system
    oneshot

service wmt_launcher /vendor/bin/wmt_launcher -p /vendor/firmware/ -o 1
    class early_hal
    user system
    group system
```

`vendor.img` 里的服务：

- `wmt_loader`, `wmt_launcher`, `stp_dump3`, `wpa_cli`
- `lib64/libwifi-hal.so`, `vendor.mediatek.hardware.wifi.supplicant@2.0.so`, `vendor.oppo.hardware.wifi.supplicant@1.0.so`
- `/firmware/WIFI_RAM_CODE_6759`, `ROMv4_be_patch_1_0/1_1_hdr.bin`, `WMT_SOC*.cfg`

`boot.img` 是 Android 10 system-as-root，没有独立的 `.rc`；`fstab.mt6771` 把 nvdata 挂到 `/mnt/vendor/nvdata`。

### 2.2 运行时顺序

1. **`wmt_loader`**：打开 `/dev/wmtdetect`，读取 chip id，ioctl `COMBO_IOCTL_SET_CHIP_ID(0x6771)`、`COMBO_IOCTL_DO_MODULE_INIT` 触发 WMT + wlan 模块 init；完成后设置 `vendor.connsys.driver.ready=yes` 并退出。
2. **`wmt_launcher -p /vendor/firmware/ -o 1`**：
   - `-o 1` = boot 时主动 power on CONNSYS。
   - 打开 `/dev/stpwmt`，设置 STP mode（0x23=BTIF full mode）。
   - 轮询 `/dev/stpwmt` 上的 kernel 请求。
3. **kernel 发 `srh_patch`**：`wmt_ctrl_ul_cmd("srh_patch")`，`WMT_read()` 读命令，用户态回 `WMT_write("ok")`。
4. **用户态提交 patch 表**：
   - `WMT_IOCTL_SET_PATCH_NUM(2)`
   - `WMT_IOCTL_SET_PATCH_INFO` ×2，结构体是 264 字节 `{seq, addRess[4], patchName[256]}`
   - 文件名由 `ROMv4_be` 前缀和 chip/fw 版本拼出；地址来自 patch 头字节 24..27，低字节清零。
5. **kernel 下载 patch 与后续 WMT 命令**：见第 1.2/1.3 节。`wmt_launcher` 同时支持 `srh_rom_patch` 和 `WMT_IOCTL_SET_ROM_PATCH_INFO`，但本机 0x0788 这条路走 `srh_patch`，不走 ROM patch 接口。
6. **`vendor.connsys.driver.ready=yes`** 触发 `insmod wmt_chrdev_wifi.ko`、`insmod wlan_drv_gen3.ko`、`start wlan_assistant`。
7. **NVRAM**：`wlan_assistant` 从 `/mnt/vendor/nvdata/APCFG/APRDEB/WIFI` 读 1026 字节，通过 `/dev/wmtWifi` 的 `WR-BUF:NVRAM` 写入驱动。
8. **开 WiFi**：`echo 1 > /dev/wmtWifi` → `wlanOn()` → 固件下载 → wlan0。
9. **`wpa_supplicant` / `wificond`**：启动 HAL、扫描、关联。

`wmt_launcher` 二进制字符串进一步确认：

- `srh_patch`, `srh_rom_patch`, `ROMv4_be`, `ROMv4`, `patch seq = [%d]`
- `ioctl WMT_IOCTL_SET_ROM_PATCH_INFO error (0x%x)`（定义了但本机不用）
- `/system/vendor/firmware/WMT.cfg`
- `usleep`, `power on %x failed, retrying, retry counter:%d`
- `/dev/stpwmt`, `wmt_launcher`, `vendor.connsys.driver.ready`

---

## 3. 6.18 当前代码与 stock 的差异

| 项目 | stock android10（本机可用） | 6.18 修正前 | 本次修正后 |
|---|---|---|---|
| patch header strip | 30 (28+checksum) | 50 (`A3_ROMV4_HDR_LEN=1`) + checksum | 30 |
| `OPT_PATCH_CHECKSUM` | 设置 | 设置 | 保留设置 |
| patch ACK 缺失 | 直接失败 | 强行当成功继续 | 直接失败 |
| patch reset | 全部 patch 后一次 `init_table_3` | 一次，但 best-effort 继续 | 一次，失败即返回 |
| `set_mcuclk_table_4` | 执行 | `A3_SKIP_MCUCLK_TABLE_4=1` 跳过 | 执行 |
| STP flush after patch | 不执行 | `A3_STP_RESYNC_AFTER_PATCH=1` 执行 | 不执行 |
| settle delay | 无 | 150 ms | 0 |
| best-effort | 无 | patch/reset/sw_init 都继续 | 关闭 patch/reset 的 best-effort |

其中最有证据的因果是：

- **STP flush**：E13 证明主机侧把 seq 清 0 而 MCU 已计到 545+，之后所有 WMT 帧被丢。
- **header strip=50**：E05 和 `USERSPACE-CONTRACT.md` §4.4 证明是误判；stock 载荷从 offset 30 开始。
- **set_mcuclk_table_4**：stock 必发；历史 E08 中它在错误载荷/时钟状态下失败并导致 MCU 留在不可服务状态，但不能因此永久跳过。

---

## 4. 已应用的修正（代码）

修改文件：

- `kernel/6.18/connectivity/wmt_drv/common_main/core/wmt_ic_soc.c`
- `kernel/6.18/connectivity/wmt_drv/common_main/platform/mt6771.c`

具体改动：

```c
/* wmt_ic_soc.c */
#define A3_PATCH_SETTLE_MS 0
#define A3_PATCH_BEST_EFFORT 0
#define A3_STP_RESYNC_AFTER_PATCH 0
#define A3_RESET_BEST_EFFORT 0
#define A3_SKIP_MCUCLK_TABLE_4 0
#define A3_ROMV4_HDR_LEN 0
```

```c
/* wmt_core.c */
#define A3_SW_INIT_BEST_EFFORT 0
```

并删除“最后一片 ACK 丢失也继续”的 bypass，恢复 stock 的严格 ACK 失败路径。

```c
/* mt6771.c */
options = ... | OPT_NORMAL_PATCH_DWN_2 | OPT_PATCH_CHECKSUM;
```

加上注释说明：stock android10 用 30 字节剥离；50 字节头是误判，已禁用。

---

## 5. 真机验证步骤（下一轮）

每次实验前必须重启（驱动把 patch 表缓存到内核态）。

```sh
systemctl disable --now a3-wifi.service

dmesg -C
timeout 200 a3wcn bringup -f /lib/firmware -t 150s > /tmp/b.log 2>&1; echo "exit=$?"

journalctl -k -b 0 --no-pager | grep -iE \
  "srh_patch|patch num|patch seq|ROMv4|patch dwn|init_table_3|set_mcuclk_table_4|set_chipid|wlanAdapterStart|WIFI_RAM_CODE|download" \
  | tail -60

ip link show wlan0
iw dev wlan0 scan | head
```

通过判据：

1. patch 两片都下发，最后一片 ACK 有应答（不再出现 `last fragment ack missing`）。
2. `init_table_3` 后 `set_mcuclk_table_4` 成功。
3. `set_chipid_script` 成功。
4. 出现 `WIFI_RAM_CODE_6759` 请求和固件下载日志。
5. `wlan0` 出现并能扫描。

失败时优先看：

- `patch dwn fail` / `read WMT_PATCH_EVT` → 仍与 patch 载荷/地址/ACK 有关。
- `init_table_3 fail` → reset 无应答；不要再加 best-effort 掩过去。
- `set_mcuclk_table_4 fail` → MCU 时钟/电源状态问题。
- `wlan0` 存在但扫描失败 → 固件或 NVRAM/HIF 问题，WMT 上电链已经通过。

---

## 6. 风险与边界

- 本机只有 Android 备份镜像，**没有 Winkmoon 真机运行日志**；以上结论来自源码逐行核对、二进制字符串和反向实验，不能替代真机验证。
- 本次修正没有改固件文件、用户态工具或设备树；只改 WMT 上电参数，风险可控且可回滚。
- 如果真机仍失败，优先恢复 stock 对照能力：抓取 `wmt_launcher` 与内核的 `/dev/stpwmt` 交互（strace/日志），以及 patch 下载完成后第一条超时命令的具体名字。

<!-- retrigger CI after cancellation caused by cancel-in-progress -->
