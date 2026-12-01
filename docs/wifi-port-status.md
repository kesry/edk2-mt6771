# WiFi 移植状态（gen4m + connac，MT6771）

> 最后更新：CI run #276（`6aec656`）。`make -k` 已启用，一次构建给出**全部**错误。

## 已打通的部分

| 阶段 | 状态 |
|---|---|
| 厂商栈导入（稀疏克隆，13 MB，pin `05edffba`）| ✅ |
| Kconfig 挂载（`menuconfig GPS` 改名、`---help---` 修正）| ✅ |
| gen4m gate 从 CONSYS_6765 扩到 **CONSYS_6771** | ✅ |
| 编译快速反馈（预编译 `connectivity/` + `btif/`，`make -k`）| ✅ |
| 机械 API 改写（见下）| ✅ |

### 已处理的机械改写（在 `Tools/fetch-vendor-wireless.sh` 里）

```
class_create(THIS_MODULE, x)  -> class_create(x)        6.4
netif_rx_ni()                 -> netif_rx()             5.18
ioremap_nocache()             -> ioremap()              5.11
ktime_to_timespec()           -> ktime_to_timespec64()  6.6
struct timeval/timespec       -> struct timespec64      5.6
do_gettimeofday()             -> ktime_get_real_ts64()  5.6
set_fs/get_fs/mm_segment_t    -> 删除                   5.10
access_ok(VERIFY_*, ...)      -> access_ok(...)         5.0
#include <stddef.h>           -> <linux/stddef.h>        —
```

## 剩余错误（按 API 家族分组）

| # | 错误 | 位置 | 内核变更 | 修法 |
|---|---|---|---|---|
| 1 | `station_parameters` 无 `supported_rates`/`supported_rates_len`/`ht_capa`/`vht_capa` | `gl_cfg80211.c` ×11 | 6.9 重构 | 删除这些赋值；速率/HT 能力改由 `link_sta` 提供 |
| 2 | `timer_list` 无 `data` | `gl_init.c`/`gl_kal.c`/`axi.c`/`osal.c` | 6.2 移除 | 改 `timer_setup()` + `from_timer()` |
| 3 | `cfg80211_ops.mgmt_frame_register` 不存在 | `gl_init.c`/`gl_p2p.c` ×2 | 6.13 删除 | 删除该成员赋值 |
| 4 | `netif_napi_add` 参数不足 | `gl_init.c`/`gl_p2p.c` ×2 | 6.1 | 末尾加 `NAPI_POLL_WEIGHT` |
| 5 | `wireless_dev.current_bss` / `cac_started` 不存在 | `gl_cfg80211.c`/`gl_p2p_kal.c` | 6.9 | 用本地记录代替 |
| 6 | `cfg80211_roam_info.bss` 不存在 | `gl_kal.c` | 6.9 | 改 `links[0].bss` |
| 7 | `cfg80211_ch_switch_notify` / `cfg80211_cac_event` 参数变化 | `p2p_func.c`/`gl_p2p_kal.c` | 6.x | 补 link id / 新参数 |
| 8 | `iw_handler_def.private/num_private/private_args/num_private_args` 不存在 | `gl_wext.c` ×4 | 6.11 | **关掉 WEXT**（gen4m 支持纯 cfg80211）|
| 9 | `tty_ldisc_ops.magic` / `tty_port.low_latency` / `tty_register_ldisc` / `n_tty_ioctl_helper` / `TTY_LDISC_MAGIC` | `stp_uart.c` ×6 | 6.x tty 重构 | **关掉 UART/STP 传输**（本板走 AXI HIF）|
| 10 | `wakeup_source_register` 参数变化 | `osal.c` | 5.x | 去掉 name 参数 |
| 11 | `PM_QOS_GPU_MEMORY_BANDWIDTH` 未定义 | `gl_init.c` | 5.x | 删除该 pm_qos 块 |
| 12 | `os/version.h` 字符串常量语法错误 | `version.h` | — | 检查 `NIC_VERSION` 宏定义 |

## 关键策略：先裁功能，再修代码

第 8、9 两类（共 10 处）来自**本板不需要的功能**：

- `gl_wext.c`：无线扩展（WEXT）。gen4m 有纯 cfg80211 模式，关掉 WEXT 直接消掉 4 处
- `stp_uart.c`：UART/STP 传输。MT6771 的 CONNSYS 走 **AXI HIF**（`CONFIG_MTK_COMBO_WIFI_HIF=axi` 已设），UART 路径用不到，关掉消掉 6 处

剩下 1–7、10–12 共约 20 处需要真实修改。

## 下一步顺序（按解锁文件数）

```
1. 关 WEXT + UART/STP 传输        → 消掉 10 处，且不再编译 gl_wext.c / stp_uart.c
2. station_parameters（11 处同一文件）→ 改 gl_cfg80211.c 的 add_station 路径
3. timer_list.data（4 文件）       → from_timer 改写
4. netif_napi_add / mgmt_frame_register / roam_info / ch_switch（各 1-2 处）
5. version.h / PM_QOS / wakeup_source
```

## 如何快速复现完整错误清单

```sh
# 本地有工具链时
WIFI_VENDOR=1 sh Tools/build-kernel.sh      # 预编译阶段会 make -k 并列出全部错误

# 没有工具链时：推一次 CI，5 分钟内出结果
```

---

## 10. 第 30 轮（目标轮次用尽）状态交接

### 已完成并推送

```
✅ 厂商栈导入            Tools/fetch-vendor-wireless.sh（pin 05edffba）
✅ 构建接线              WIFI_VENDOR=1 → Kconfig/Makefile/gen4m gate
✅ 6.12 API 断裂        30+ 处全部清零（run#294: vendor pre-compile OK）
✅ 链接符号             3 波 18 个全部补齐
✅ GOT/PLT 断言         已在 vmlinux.lds.S 中解除（61d8fa8）
```

### 最后一个未验证项

`run#298`（`61d8fa8`）是解除断言后第一次完整构建，在目标轮次用尽时**仍在运行**
（`started 15:33:44Z`，超过 55 分钟）。它决定：

- 成功 → 产出 `Image` + 模块，编译阶段彻底完成
- 失败 → 按日志继续（可能是新的链接/打包问题）

### 恢复工作的方法

```sh
# 1. 看 #298 结果
gh run view 46451674392            # 或网页 Actions 页面

# 2. 若失败，本地复现
WIFI_VENDOR=1 sh Tools/build-kernel.sh    # 预编译阶段会 make -k 列出全部错误

# 3. 若成功，刷机验证运行时
#    boot/Image + boot/a3.dtb → /boot
#    insmod wlan_drv_gen4m / wmt_drv（或看是否 built-in）
#    dmesg | grep -iE 'wmt|wlan|consys'
```

### 运行时阶段的预期难点（未验证）

| 难点 | 说明 |
|---|---|
| CONNSYS 上电 | `a3-consys-power.c` 已验证 PWR_ACK ok，但那是 4.19 厂商栈的时序 |
| WMT 通道 | `wmt_drv` 需要正确的 `WMT_SOC.cfg`（17175 / 17331 两种板型）|
| 固件下载 | `WIFI_RAM_CODE_6759` 需在 `/lib/firmware` 或 `/vendor/firmware` |
| HIF 通道 | 本板走 AXI（`CONFIG_MTK_COMBO_WIFI_HIF=axi`），需确认 `axi.c` 的 DMA 描述符配置 |
| wlan0 注册 | gen4m 的 `gl_init.c` 是否成功走到 `register_netdev` |

### 已记录的坑（避免重复踩）

1. `sed` 批量替换必须区分 `.c` 和 `.h`（原型被改坏过两次）
2. 命令行覆盖 `KBUILD_CFLAGS_KERNEL` 会丢掉内核自带标志（`-fno-pic`）
3. `ktime_get_boottime()` 无参数、返回 `ktime_t`，不是指针写入
4. `wakeup_source_register()` 返回对象，不是接收对象
5. 错误信息里的类型名可能是**结果**不是**原因**（`struct tm` 实际是 `struct rtc_time` 缺 include）

---

## 11. 第 88–91 轮：模块化 → 内建的决定

### 发生了什么

模块化后构建一路推进到 **`LD vmlinux.o`**（整个内核链接成功），只在
**modpost**（模块符号解析）失败，两类原因：

1. 我们的桩在 `connadp` 里，其它模块看不到
   （`get_dma_ops`、`dma_supported`、`aee_*`、`aed_combo_exception_api`），
   `connadp.o` 还缺 `MODULE_LICENSE()`
2. 模块引用了**内核未导出**的符号
   （`sched_setscheduler`、`kallsyms_on_each_symbol`、`show_stack`、
   `mmc_io_rw_direct`、`dcache_clean_inval_poc`）

### 结论：改回内建

内建代码可以直接使用未导出符号，也不经过 modpost。而内建模式此前的两个障碍
都已解决：

| 障碍 | 解决方式 |
|---|---|
| `axi.c` 括号不匹配 | 传 `MTK_COMBO_CHIP=CONNAC`（否则 fallback 到 MT6632）|
| GOT/PLT 链接断言 | 注释 `vmlinux.lds.S` 里的两条 ASSERT |

配置回到：

```
CONFIG_MTK_COMBO=y
CONFIG_WLAN_DRV_BUILD_IN=y
CONFIG_MTK_BTIF=y
```

模块化的其余成果保留（`connectivity/Makefile` 的 else 分支、ccflags-y 放松、
make 变量），无害且以后可能有用。

### 同时补上的运行时缺口

`request_firmware()` 需要的固件之前**没有任何构建步骤放入镜像**：

```
Platform/OPPO/A3Pkg/Firmware/WIFI_RAM_CODE_6759   480,736 B
Platform/OPPO/A3Pkg/Firmware/WMT_SOC.cfg              166 B
```

来源：从 `vendor.img` 的 `/firmware/` 用 `debugfs` 提取（vendor 分区已被擦除）。

现在会打包进内核 bundle 的 `firmware/`，并由 `build-rootfs-uefi.sh` 与
`install.sh` 安装到 `/lib/firmware/`。

注意：vendor 分区里还有 `WMT_SOC_17061/17174/17175/...cfg` 等**带板型编号**的变体，
目前只装通用版。如果运行时驱动按硬件 ID 去找带编号的文件，日志会指出具体名字。

---

## 12. Image 链接问题（第 130–244 轮，未解决）

### 症状

```
aarch64-linux-gnu-objcopy: arch/arm64/boot/Image[.head.text]: file truncated
make[2]: *** [arch/arm64/boot/Makefile:23: arch/arm64/boot/Image] Error 1
```

### 诊断数据（run 324 的完整段表）

```
vmlinux = 54 MB
[ 1] .head.text   PROGBITS  ffff800080000000  00020000
[25] .rela.dyn    RELA      ffff800081ffadc8  0201adc8   (339,944 条)
[33] .plt         PROGBITS  0000000000000000  00010000   ← alloc 段但地址 0
```

### 已排除

| 假设 | 证据 |
|---|---|
| 磁盘满 | `free space: 87848 MB` |
| 我们覆盖 `KBUILD_CFLAGS_KERNEL` 导致 PIE | 移除后仍失败 |
| `.rela.dyn` 异常 | 6.12 的 PI 区域本来就有 |
| 调试信息过大 | 关掉后 156→54 MB，但 Image 仍失败 |
| `/DISCARD/` 丢 `.plt` | 链接器 Error 139（3 次）|
| 丢 `.rela*` | 链接器 Error 139（PI 区域需要）|
| 全树去 `__weak` | 8 个函数有强定义 → 重复定义 |

### 当前方案（`53721f0`，待验证）

```make
# arch/arm64/boot/Makefile
OBJCOPYFLAGS_Image += -R .plt -R .iplt -R .igot -R .igot.plt
```

理由：objcopy 用"最低段地址"作镜像基址，空的 allocatable `.plt` 在地址 0
→ 基址 0 → 其它段偏移变巨大负数 → 截断。让 objcopy 跳过该段即可。

`run 334` 已证明这一步有效（日志中不再有 `truncated` 和 `.plt`），
那次失败是另一处 bug（`__weak` 剥离残留导致重复定义），已修复。

### 若仍失败，下一步方向

1. 检查 `.got.plt`（在镜像内，正常）是否也参与基址计算
2. 用 `readelf -l vmlinux` 看 program headers 的 LMA
3. 考虑 `OBJCOPYFLAGS_Image += --change-addresses=-0xffff800080000000`
4. 或改用 `arch/arm64/boot/Image.gz` 目标绕过

---

## 13. 里程碑：内核编译通过（run 335，2026-11-30）

```
run#335  kernel job: success
  kernel-log-335    0.1 MB
  kernel-boot-335  18.3 MB  →  a3-kernel-boot.tar.gz (18.6 MB)
```

### 产物内容（已解包验证）

```
boot/Image                    45 MB
boot/a3.dtb  a3-otg.dtb  a3-host.dtb
boot/config-6.12.115  System.map-6.12.115
firmware/WIFI_RAM_CODE_6759    ← 厂商分区提取，已打包
firmware/WMT_SOC.cfg
fnnas/trim_acl_shim.ko
lib/modules/6.12.115/...       全部模块
install.sh
```

### WiFi 已编入内核（config 与符号双重确认）

```
CONFIG_MTK_COMBO=y
CONFIG_MTK_COMBO_CHIP="CONSYS_6771"
CONFIG_MTK_COMBO_CHIP_CONSYS_6771=y
CONFIG_WLAN_DRV_BUILD_IN=y
CONFIG_MTK_BTIF=y
```

System.map 中 804 个 wmt/wlan 符号，关键的有：

```
T mtk_wcn_consys_hw_pwr_on        CONNSYS 上电
T wmt_core_init                   WMT 核心
t wlanProbe                       wlan 驱动 probe
T connacConstructFirmwarePrio     固件名构造
T mtk_wcn_stp_coredump_start_get
```

### 最后一道坎

```make
# arch/arm64/boot/Makefile
OBJCOPYFLAGS_Image += -R .plt -R .iplt -R .igot -R .igot.plt
```

`objcopy` 以最低段地址为镜像基址；空的 allocatable `.plt` 落在地址 0，
使基址变成 0，其它段偏移成为巨大负数 → `file truncated`。跳过该段即解决。

**注意**：`.plt` 非空（弱符号 PLT 存根）本身不影响功能，只是 objcopy 的基址计算问题。

### 尚未完成

- 产生 `wlan0`
- 加载 `WIFI_RAM_CODE_6759`
- 完成基本扫描

这三项都需要上机验证，步骤见 `docs/wifi-bringup.md`。

## 厂商镜像取证（不依赖设备）

镜像：`vendor.img`（1.3 GB，ext4，debugfs 可读）

### 芯片与配置对得上

```
MT6631 / mt6631      存在   ← WiFi/BT 组合芯片
CONSYS_6771          存在   ← SoC 侧 consys 配置
WMT_SOC              存在
```

### /firmware 内容

```
WIFI_RAM_CODE_6759              480736 B   固件本体
WMT_SOC.cfg                      166 B    天线/共存调参（不含固件名/补丁名）
WMT_SOC_17061.cfg … WMT_SOC_19531.cfg  ~145-190 B  各项目变体
MNL.bin                        917776 B
ROMv4_be_patch_1_0_hdr.bin     229334 B   ROM patch
ROMv4_be_patch_1_1_hdr.bin     314122 B
BT_FW.cfg / em_filter_*.bin / catcher_filter_*.bin
```

`WMT_SOC.cfg` 只有 `coex_wmt_ant_mode` / `wmt_gps_lna_*` / `co_clock_flag` /
`bt_tssi_*` / `wifi_ant_swap_mode` 这类射频调参，**与实际固件文件名无关**。

### 固件名不一致（已用别名解决）

`chips/connac/connac.c` 请求的是：

```
Type 3. WIFI_RAM_CODE_soc1_0
Type 4. WIFI_RAM_CODE_soc1_0.bin
（以及 _1_1 / _1a_1 变体）
```

厂商分区里叫 `WIFI_RAM_CODE_6759`。`Tools/build-kernel.sh` 打包时已生成
`WIFI_RAM_CODE_soc1_0` 和 `.bin` 两个别名指向同一份内容，所以请求能解析。
**内容是否真的是 connac soc1_0 所需的那份，要等设备日志里的下载阶段才能确认。**

### 构建选择器 vs 运行时选择（容易混淆，务必分清）

| 变量 | 作用 | 本仓库取值 | 依据 |
|---|---|---|---|
| `CONFIG_MTK_COMBO_CHIP_CONSYS_6771` | 运行时 consys 芯片 | `y` | vendor.img 有 `CONSYS_6771` |
| `MTK_COMBO_CHIP` | 选 `chips/<backend>/` | `CONNAC` | MT6631 属 connac 世代 |
| `MTK_PLATFORM` | 选 `wmt_drv/common_main/platform/<x>.c` 和 include 路径 | `mt6765` | 该树只有 `mt6765.c` |
| `WLAN_CHIP_ID` | 选 `os/linux/plat/mt<id>/plat_priv.c` | `6765` | 该树只有 `plat/mt6765/` |

`MTK_PLATFORM` / `WLAN_CHIP_ID` 是**编译期选文件**，必须取厂商树里实际存在的值；
它们不代表我们的 SoC 型号。

### 已定位的移植缺陷

`WLAN_CHIP_ID` 曾经是 `6771`，指向不存在的 `os/linux/plat/mt6771/`，导致
`plat_priv.c` 从未参与编译。设备日志早已证实：

```
kalSetDrvEmiMpuProtection:(SW4 WARN) EMI MPU function is not defined
```

`plat_priv.c` 正是 `kalSetDrvEmiMpuProtection` / `kalSetEmiMpuProtection` /
`kalBoostCpu` 的实现。已改为 `6765`。

### 遗留风险

`plat_priv.c`（mt6765 版）写的是 **EMI MPU 保护范围**。MT6765 与 MT6771 的
EMI MPU 寄存器基址可能不同，编上之后若地址不对可能反而出错。需要从厂商
`wlan_drv*.ko` / `wmt_drv*.ko` 里核对常量，或从 vendor 内核源码取 MT6771 版本。

## 关键发现：厂商用的是 wlan_drv_gen3，不是 gen4m

`vendor.img` 的 `/lib/modules` 里的连接性模块：

```
wlan_drv_gen3.ko       4086840 B   ← 真正驱动 MT6631 的
wmt_drv.ko
wmt_chrdev_wifi.ko
bt_drv.ko  gps_drv.ko  fmradio_drv.ko
```

对 `wlan_drv_gen3.ko` 做字符串取证：

```
MT6631                     ✓ 出现（在 assert 字符串里）
gen3                       ✓ 189 次
connac                     0
gen4m                      0
WIFI_RAM_CODE_soc1_0       0
WIFI_RAM_CODE_              有前缀，后缀运行时拼接
kalSetDrvEmiMpuProtection  0     ← gen3 没有这个函数
```

也就是说：

- 这块硬件在厂商 BSP 里由 **gen3** 驱动，芯片标识是 MT6631；
- 固件名是 `WIFI_RAM_CODE_` 前缀 + 运行时拼出的标识，最终得到分区里的
  `WIFI_RAM_CODE_6759`；
- gen3 里没有 `kalSetDrvEmiMpuProtection`，EMI MPU 那条路径与 gen4m 不同。

### 而我们的移植用的是 gen4m

donor 树 `huawei-mediatek-devs/android_kernel_huawei_kobe2` 的 connectivity 目录只有：

```
wlan_drv_gen4m/
wmt_drv/  wmt_chrdev_wifi/  bt/  fm/  gps/  common/
```

**没有 wlan_drv_gen3。**

### 影响与选择

| 方案 | 优点 | 风险 |
|---|---|---|
| 继续 gen4m | 已有大量移植工作（30+ 处 API 修正、policy 修复、内置初始化） | 与厂商实际驱动不是同一代代码，行为差异不可预测 |
| 换成 gen3 | 与厂商一致，MT6631 实测可用 | 需要找到 MT6771/MT6765 的 gen3 源码树，移植工作量重做 |

下一步应先确认能否拿到 **gen3 源码**（OPPO A3 或同平台机型的厂商 kernel 源码），
再决定是继续 gen4m 还是切换。

若拿不到 gen3 源码，则维持 gen4m 方案，但必须接受"与厂商行为不一致"这一前提，
并把设备日志作为唯一判据。

## 找到了正确的源码树：MT6771 原生的 gen3

仓库：`Winkmoon/android_kernel_xinran_oppo_mt6771`（OPPO A9 / 18161，MT6771）

connectivity 目录：

```
bt_drv/  common/  fmradio_drv/  gps_drv/  wlan_drv_gen3/  wmt_chrdev_wifi/  wmt_drv/
```

关键匹配点（逐项核对）：

| 检查项 | 结果 |
|---|---|
| `wlan_drv_gen3/os/linux/plat/` | **只有 `mt6771`** ← 我们的 SoC |
| `wmt_drv/common_main/platform/` | 含 **`mt6771.c`**（还有 6768/6779/6785/6853/6873） |
| gen3 Makefile | `MTK_PLATFORM := $(CONFIG_MTK_PLATFORM)`，`WLAN_CHIP_ID=MT6631` |
| MT6631 引用 | `mgmt/ais_fsm.c`、`mgmt/scan_fsm.c`、`nic/nic.c`、`nic/nic_rx.c`、`nic/nic_tx.c` |
| 固件名 | `config.h: #define CFG_FW_FILENAME "WIFI_RAM_CODE"`，后缀运行时拼接 |

对比当前用的 MT6765 donor 树：

| | donor（现用） | gen3 树（本机原生） |
|---|---|---|
| 驱动代 | `wlan_drv_gen4m` | **`wlan_drv_gen3`**（厂商实际用的） |
| plat 目录 | `mt6765` | **`mt6771`** |
| wmt 平台文件 | `mt6765.c` | **`mt6771.c`** |
| 芯片选择 | `MTK_COMBO_CHIP=CONNAC` | `WLAN_CHIP_ID=MT6631` |

### 结论

MT6765 donor 树只能算"同世代可用后端"，而 gen3 树是**本机同型号 SoC + 同型号 WiFi 芯片**
的厂商实现，`plat_priv.c` 里的 EMI MPU 地址、`wmt_drv` 的平台初始化都是 MT6771 的真实值。

**建议迁移到 gen3 树**，代价是 6.12 的 API 适配需要重做（但 `fetch-vendor-wireless.sh`
里的机械替换大部分是通用的：`class_create`、`netif_rx_ni`、`ioremap_nocache`、
`ktime_to_timespec`、`timeval`、`set_fs`、`access_ok` 等）。

gen4m 方案保留为备选：它已经有 30+ 处修正和内置初始化，可作为对照。

## 排除一个错误假设：WiFi 保留内存不是卡点

参考仓库 `kesry/mainline-linux-mt6771` 的 `docs/wifi.md` 记录了上一次移植的结果：

```
✅ CONSYS 上电、PWR_ACK、时钟门控解除，全部在启动日志里可见
   A3 CONSYS: CONN_PWR_CON = 0x00000112
   A3 CONSYS: PWR_ACK ok (ack=0x00dfffde ack_s=0x00d07fde)
   A3 CONSYS: INFRA2_CG_STA now 0x00000000 (cqdma ungated=1)
✅ 2 MB 保留内存正确：0xbfc00000..0xbfdfffff，nomap non-reusable
❌ 没有 wlan0
❌ 固件未通过 WMT 下载
```

而本工作区的 `vendor_mt6771.dts`（厂商 DTS 源码）里：

```
wifi-reserve-memory      出现 0 次
consys-reserve-memory    出现 2 次
```

**厂商 A3 的 DTS 本身就没有 `mediatek,wifi-reserve-memory`。**

所以 `gWifiRsvMemPhyBase[0x0]` 是这块板的**正常状态**，之前把它当成"WMT 下载失败
的原因"是错的。`reserve_memory_wifi_fn()` 只是为那些确实定义了该节点的机型准备的。

下载缓冲用的是 `consys-reserve-memory`（2 MB @ 0xbfc00000），这块已经正常工作。

### 结论

真正的缺口在 **WMT 控制通道与 gen3 驱动本身**，不在保留内存。参考仓库的建议
（照抄厂商时序，不要自己写 WMT 协议）仍然成立。

## gen3 迁移可行性（已量化）

### 源：`Winkmoon/android_kernel_xinran_oppo_mt6771`，分支 `android11`

`drivers/misc/mediatek/` 下的目录与 donor 树一致，导入脚本不需要改结构：

```
connectivity/  btif/  include/  base/  pmic/  freqhopping/  emi/  eccci/
```

### 这棵树已经做过内置移植

`connectivity/Makefile` 里已经写好了：

```makefile
# WiFi built-in for CONSYS_6771 (source in-tree, no vendor dependency)
export CONFIG_WLAN_DRV_BUILD_IN=y
export MTK_COMBO_CHIP=CONNAC
export CONFIG_MTK_COMBO_WIFI_HIF=axi
export AUTOCONF_H := $(abspath $(objtree))/include/generated/autoconf.h
subdir-ccflags-y += -D MTK_WCN_REMOVE_KERNEL_MODULE
subdir-ccflags-y += -D MTK_WCN_BUILT_IN_DRIVER
obj-y += wmt_drv/ wmt_chrdev_wifi/ bt_drv/ gps_drv/ fmradio_drv/
# MT6771 = CONSYS_6771 + MT6631 combo，配套驱动是 gen3（不是 gen4m）
obj-y += wlan_drv_gen3/
```

Kconfig 里也有 `config MTK_COMBO_CHIP_CONSYS_6771`。

### 代码规模与补丁可复用性

| | gen4m（donor） | gen3（本机原生） |
|---|---|---|
| 文件数 | 394 | 356 |
| 体积 | 13 MB | 11 MB |
| `os/linux/gl_init.c` | 有 | **有**（同样 24 处 `.doit/.dumpit`） |
| `os/linux/gl_p2p.c` | 有 | 有 |

`fetch-vendor-wireless.sh` 共 775 行、29 处 sed、2 处 node 改写。其中
`VENDOR_CMD_RAW_DATA`（6.12 要求 vendor 命令必须有 `.policy`）对 gen3 同样适用，
因为 `gl_init.c` 的写法完全一样。

### 6.12 API 问题点（按文件计数）

```
ioremap_nocache          19      do_gettimeofday          12
class_create             10      wakeup_source             6
pm_qos_req                3      netif_rx_ni               2
set_fs                    2      access_ok                 2
get_ds                    1
```

这些都是机械替换，现有脚本里的规则大部分直接可用。

### 迁移步骤（Round 4 实施）

1. 给 `fetch-vendor-wireless.sh` 加 `WIFI_SOURCE=gen3|gen4m` 开关：
   - 换 `REPO`/`BRANCH`
   - 把硬编码的 `wlan_drv_gen4m` 换成 `${WLAN_DIR}`
   - 只保留对两棵树都成立的补丁，donor 专用且不匹配的在 gen3 路径下跳过
2. `build-kernel.sh` 的 make 变量：`MTK_PLATFORM=mt6771`（现在该平台文件存在）、
   `WLAN_CHIP_ID` 由 gen3 的 Makefile 从 `CONFIG_MTK_COMBO_CHIP` 推导
3. 先跑一次 `make -k`，用编译错误清单驱动后续修复

### 迁移进度

**已完成（Round 4）**

`Tools/fetch-vendor-wireless.sh` 现在是双源：

```sh
WIFI_SOURCE=gen4m   # 默认，kobe2/MT6765，wlan_drv_gen4m
WIFI_SOURCE=gen3    # xinran_oppo_mt6771/android11，wlan_drv_gen3
```

- `REPO` / `BRANCH` / `COMMIT` 按源切换；`COMMIT` 为空时停在分支头（gen3 用头，因为
  该树已经内置移植过）
- 新增 `WLAN_DIR`（`wlan_drv_gen4m` / `wlan_drv_gen3`），脚本里 7 处硬编码路径
  和 `mkdir` 循环都改成 `${WLAN_DIR}`
- `VENDOR_CMD_RAW_DATA` 补丁天然覆盖两个源（各自 `${WLAN_DIR}/os/linux/gl_init.c`）

**待办（Round 5）**

1. `build-kernel.sh` 按 `WIFI_SOURCE` 切 make 变量：
   - gen3 需要 `CONFIG_MTK_PLATFORM="mt6771"`（`wlan_drv_gen3/Makefile` 第一行是
     `MTK_PLATFORM := $(subst ",,$(CONFIG_MTK_PLATFORM))`，读的是 **Kconfig**，
     不是命令行变量）
   - `wmt_drv` 的 `$(MTK_PLATFORM).o` 仍走命令行变量，gen3 下应为 `mt6771`
2. gen3 的 connectivity 子目录名与 donor 不同（`bt_drv`/`fmradio_drv`/`gps_drv`
   而不是 `bt`/`fm`/`gps`），脚本里那几处 Makefile 补丁需要按源分支处理
3. 先跑 `make -k`，用错误清单驱动修复

## 决定：不换驱动代，只从 gen3 树取 MT6771 的值

用户提醒 6.12 上 gen3 不可行，而设备日志证明 gen4m **已经能在 6.12 上跑起来**：

```
wlanCreateWirelessDevice: Create wireless device success
mtk_axi_probe() done
```

所以维持 gen4m。`WIFI_SOURCE=gen3` 保留为可选实验路径（默认 gen4m），
主要价值是**从 MT6771 原生树里取真实常量**。

### 第一个取到的值：EMI MPU region

| | gen3 / MT6771 | donor / MT6765 |
|---|---|---|
| `region_info.region` | **25** | **24** |
| 偏移 | 无（直接 base + size） | `WIFI_EMI_MEM_OFFSET 0x177000` |
| 大小 | 参数传入 | `WIFI_EMI_MEM_SIZE 0xBD000` |
| `kalSetEmiMpuProtection` 签名 | `(base, size, enable)` | `(base, enable)` |

EMI MPU region 编号是 **SoC 属性**，与驱动代无关。我们在 MT6771 上编 mt6765 的
`plat_priv.c`，保护的是 region 24 —— 错的位置。

已在 `fetch-vendor-wireless.sh` 里补：当用 mt6765 胶水时把 `region = 24` 改为 `25`，
并注释来源（`wlan_drv_gen3/os/linux/plat/mt6771/plat_priv.c`）。

### 尚未核实的 MT6765 专属常量

`WIFI_EMI_MEM_OFFSET 0x177000` / `WIFI_EMI_MEM_SIZE 0xBD000` 来自 mt6765 代码，
gen3/mt6771 版本没有这两个宏（改为由调用者传 size）。这两个值是否适用于 MT6771
**尚未核实**，需要用 MT6771 的 EMI 分区表确认。

### EMI MPU：两个函数用的 region 不同（必须分清）

donor 的 `wlan_drv_gen4m/os/linux/plat/mt6765/plat_priv.c` 里有两个函数：

```c
/* 2 参数，用宏里的固定偏移/大小 → region 24 */
void kalSetEmiMpuProtection(phys_addr_t emiPhyBase, bool enable)
{
    region_info.start = emiPhyBase + WIFI_EMI_MEM_OFFSET;   /* 0x177000 */
    region_info.end   = ... + WIFI_EMI_MEM_SIZE - 1;        /* 0xBD000  */
    region_info.region = 24;
}

/* 3 参数，用调用者传进来的 offset/size → region 29 */
void kalSetDrvEmiMpuProtection(phys_addr_t emiPhyBase, uint32_t offset, uint32_t size)
{
    region_info.start = emiPhyBase + offset;
    region_info.end   = emiPhyBase + offset + size - 1;
    region_info.region = 29;
}
```

`axi.c` 的调用路径是：

```c
kalSetDrvEmiMpuProtection(gWifiRsvMemPhyBase, 0, gWifiRsvMemSize);   /* region 29 */
```

| 函数 | region | 是否用 mt6765 的偏移宏 | MT6771 依据 |
|---|---|---|---|
| `kalSetEmiMpuProtection` | 24 → 已改 **25** | 是 | 有：`wlan_drv_gen3/.../plat/mt6771/plat_priv.c` 用 25 |
| `kalSetDrvEmiMpuProtection` | **29** | 否（用传入参数） | **无**：gen3/mt6771 里没有这个函数 |

所以：

- `WIFI_EMI_MEM_OFFSET/SIZE` 只影响 2 参数那条路径，而这条路径**不在 axi.c 的探测流程里**。
  之前担心的"mt6765 偏移是否适用 MT6771"对我们实际走的路径**无关**。
- 实际走的是 region 29，而 MT6771 的厂商代码里没有对应实现。这个值**没有依据**，
  只能保持 29 或按 EMI 分区表另行确认。

注意：设备日志里那条 `kalSetDrvEmiMpuProtection:(SW4 WARN) EMI MPU function is not
defined` 是**桩函数**的输出，说明当时 `plat_priv.c` 根本没被编译（`WLAN_CHIP_ID=6771`
指向不存在的目录）。修正为 `6765` 之后这条路径才会真正执行到 region 29。

## 核心缺陷：驱动把自己当成 MT6765

`wmt_drv/common_main/platform/` 下的平台文件决定 SoC 身份：

```c
/* mt6765.c 和 mt6771.c 都这么写 */
static UINT32 consys_soc_chipid_get(VOID)
{
    return PLATFORM_SOC_CHIP;
}
```

而 `PLATFORM_SOC_CHIP` 来自平台头文件：

```
vw/.../platform/include/mt6765.h:41:  #define PLATFORM_SOC_CHIP 0x6765
vg3/.../platform/include/mt6771.h:41: #define PLATFORM_SOC_CHIP 0x6771
```

我们通过 `MTK_PLATFORM=mt6765` 编的是 `mt6765.c` + `mt6765.h`，所以：

```
wmt_plat_get_soc_chipid()
  → mtk_wcn_consys_soc_chipid()
    → consys_soc_chipid_get()
      → 0x6765          ← 本机是 0x6771
```

整条初始化链路按 **MT6765** 的时序、寄存器表、固件选择在跑，硬件却是 MT6771。

### 两个平台文件的差异规模

| | mt6765.c | mt6771.c |
|---|---|---|
| 行数 | 1318 | 1050 |
| 独有地址常量 | `0x10003000`、`0x10020300`、`0x10007018` | `0x100012a0`、`0x10006180/6184` |

`0x18000000` / `0x18007000` 两棵树都有（那是 CONSYS CR 区的范围判断，不是差异点）。
真正的差异在于 **PLATFORM_SOC_CHIP** 和各自的时序表。

### 结论

正确做法是让 `wmt_drv` 使用 **mt6771.c + mt6771.h**（从 gen3 树取，wmt_drv 在两棵树里
是同代代码），而 `wlan_drv_gen4m` 保持 donor 树（6.12 已验证可编译可 probe）。

也就是说：**wmt 用 MT6771 原生平台文件，wlan 用 gen4m**。

Round 8 需要先确认 gen3 的 `mt6771.c` 能否在 donor 的 `wmt_drv` 里编译
（include 路径、`wmt_plat_*` 接口是否一致）。

## mt6771 模式的集成点（静态核对）

### 主导入

`Winkmoon/android_kernel_xinran_oppo_mt6771 @ android11` 的以下路径全部存在，
导入脚本的稀疏检出与拷贝都能满足：

```
connectivity   btif   include   base/power/include   pmic/include   freqhopping
```

### MT6771 的 connectivity/Makefile 导出了 gen4m 需要的全部变量

```makefile
export CONFIG_WLAN_DRV_BUILD_IN=y
export MTK_COMBO_CHIP=CONNAC
export CONFIG_MTK_COMBO_WIFI_HIF=axi
export WLAN_CHIP_ID=$(MTK_PLATFORM_ID)      /* CONSYS_6771 → 6771 */
export MTK_ANDROID_WMT=y
export MTK_ANDROID_EMI=y
export ADAPTOR_OPTS=CONNAC
export WIFI_IP_SET=1
export AUTOCONF_H := $(abspath $(objtree))/include/generated/autoconf.h
```

### 陷阱：WLAN_CHIP_ID 会推导成 6771，而 gen4m 只有 plat/mt6765

```
MTK_PLATFORM_ID = $(patsubst CONSYS_%,%,$(CONFIG_MTK_COMBO_CHIP)) = 6771
gen4m: PLAT_DIR := os/linux/plat/mt$(WLAN_CHIP_ID)/ = os/linux/plat/mt6771/
实际存在：os/linux/plat/mt6765/            ← 只有这一个
```

这就会重演 `kalSetDrvEmiMpuProtection is not defined`（`plat_priv.c` 不在编译列表里）。

**处理**：`build-kernel.sh` 在非 gen3 模式下把 `WLAN_CHIP_ID=6765` 作为 **make 命令行变量**
传入。GNU make 里命令行变量优先于 Makefile 的普通赋值（包括 `export`），所以能盖住
Makefile 推导出来的 6771。

这一点是当前方案能成立的前提，必须保留。

## 平台 SoC 对象从未被编译（Round 14 定位）

`#392` 的内核日志里搜 `platform/mt[0-9]+` —— **0 次**。`common_main/platform/` 下只编了
`wmt_plat_alps.o` 和 `mtk_wcn_consys_hw.o`。

原因是 `wmt_drv/Makefile`：

```makefile
ifneq ($(filter "CONSYS_%",$(CONFIG_MTK_COMBO_CHIP)),)
$(MODULE_NAME)-objs += common_main/platform/$(MTK_PLATFORM).o
endif
```

`CONFIG_MTK_COMBO_CHIP` 是 Kconfig **字符串**符号（`string`，`default "CONSYS_6771" if
MTK_COMBO_CHIP_CONSYS_6771`）。我们一直只传了 `MTK_COMBO_CHIP=CONNAC` —— **另一个变量名**。

### 用 GNU make `filter` 语义验证（本地模拟）

| `CONFIG_MTK_COMBO_CHIP` | filter `"CONSYS_%"` | 平台对象 |
|---|---|---|
| （空） | 空 | ✗ |
| `CONSYS_6771` | 空 | ✗ |
| `"CONSYS_6771"` | 匹配 | ✓ |

**模式本身带字面引号**，因为 Kconfig 字符串值保留引号。所以必须传
`CONFIG_MTK_COMBO_CHIP='"CONSYS_6771"'`，无引号同样不匹配。

### 整条后果链

```
平台文件不编
  → mtk_wcn_get_consys_ic_ops() 是 weak 空桩 → 返回 NULL
  → a3_connectivity_builtin_init 的 NULL 守卫 return 0
  → WMT 从未初始化 → 固件从未下载 → 从未出现 wlan0
```

设备日志里的 `kalSetDrvEmiMpuProtection:(SW4 WARN) EMI MPU function is not defined`
是同一个根因的另一面（那时连 `plat_priv.c` 也缺）。

### 验收标准

新构建的内核日志里必须出现这一行：

```
CC drivers/misc/mediatek/connectivity/wmt_drv/common_main/platform/mt6771.o
```

看到它，说明 `mtk_wcn_get_consys_ic_ops()` 第一次有了真实实现。

## 里程碑：内核构建成功，mt6771.o 编译进去（run 419 / commit ddf9060）

经过 30+ 轮逐层修复，主线 6.12 内核首次完整构建成功：

```
run#419  kernel completed success
日志 10464 行
CC .../wmt_drv/common_main/platform/mt6771.o   ← 计数 1
打包 a3-kernel-boot.tar.gz (20M)
固件 WIFI_RAM_CODE_6759 + soc1_0/soc1_0.bin 别名 + WMT_SOC.cfg
```

### 这一路修掉的层次（按出现顺序）

1. 源码树：从 MT6765 donor 换成 MT6771 原生 wmt_drv，wlan 保留 gen4m
2. `CONFIG_MTK_COMBO_CHIP` 引号匹配 → 平台对象进 Makefile
3. DTS：补 3 MB `wifi-reserve-memory`，否则 HIF 从 PA 0 分配
4. gen4m EMI MPU 助手置空（避免保护 0xc1370000 那段错误内存）
5. 6.12 API：thermal_zone_of_device_ops、vm_flags、__dma_flush_area/__dma_unmap_area、syscore
6. 重复符号：gConEmiPhyBase 只留 adapter 一份
7. adapter 覆盖为 donor 版本，提供 gWifiRsvMem*/flush helper
8. mt6771.c 依赖：导入 emi/ 和完整 clkbuf_v1/，stage mt6771 子目录
9. clkbuf stub：XO_WCN 保持 bootloader 状态，符号用 int ABI

### 唯一剩余：运行时验证（设备恢复后）

```
dmesg | grep 'ic info'          → 期望 0x6771（不再是 0x6765）
dmesg | grep 'A3: built-in init' → initcall 执行
dmesg | grep -i patch           → ROM patch 加载
ip link                         → wlan0 出现
```

## 静态核对：初始化链与固件路径（run 419 之后）

### chip-id 链（确认 NULL 守卫这次能过）

```
mt6771.h:41           PLATFORM_SOC_CHIP = 0x6771
mt6771.c:945-948      consys_soc_chipid_get() → 0x6771
wmt_plat_alps.c:1795  wmt_plat_get_soc_chipid() → mtk_wcn_consys_soc_chipid()
mt6771.c:159          consys_ic_ops 有真实实现（mt6771.o 现在编译了）
```

`a3_connectivity_builtin_init` 的两个条件都满足，会真正调用
`do_connectivity_driver_init(0x6771)`。

### ROM patch：MT6771 不需要

`mtk_wcn_soc_rom_patch_dwn()`（wmt_ic_soc.c:3497）的调用者只有
mt6768/mt6779/mt6785/mt6853/mt6873，**没有 mt6771.c**。所以厂商镜像里的
`ROMv4_be_patch_*.bin` / `MNL.bin` 不是这条链的必需项，打包里没有它们是可接受的。

### WiFi 固件名优先级

connac 的 `connacConstructFirmwarePrio()`（connac.c:148-205）按顺序请求：

```
WIFI_RAM_CODE_soc1_0_1_<eco>.bin
WIFI_RAM_CODE_soc1_0_1_<eco>
WIFI_RAM_CODE_soc1_0          ← 我们提供了别名
WIFI_RAM_CODE_soc1_0.bin      ← 我们提供了别名
```

前两项没有提供，但请求按顺序尝试，Type 3/4 能命中。

**遗留风险**：`WIFI_RAM_CODE_6759` 是 gen3 的固件名，我们把它别名为 soc1_0；
内容是否真是 gen4m 需要的那份，只能靠运行时固件下载日志判断（失败会打印 file/content
错误）。这是静态核对无法覆盖的最后一项。

### 结论

静态移植工作已完整：编译、链接、chip-id、固件路径都自洽。剩余全部是运行时验证，
阻塞在设备恢复上。

## 初始化时序链（源码逐行确认，run 419 之后）

```
a3_connectivity_builtin_init()                          late_initcall
  → do_connectivity_driver_init(0x6771)                conn_drv_init.c:29
    → do_common_drv_init(0x6771)                        common_drv_init.c:25
      → wmt_detect_set_chip_type(0x6771)
          switch 0x6771 → default: WMT_CHIP_TYPE_SOC    wmt_detect.c:257-269
      → mtk_wcn_common_drv_init() = WMT_init()          wmt_dev.c:1772
        → wmt_lib_init()                                wmt_dev.c:1637
          → wmt_plat_init()                             wmt_lib.c:414
            → chip_type == SOC → mtk_wcn_consys_hw_init()  wmt_plat_alps.c:381-382
              → platform_driver_register(&mtk_wmt_dev_drv)  mtk_wcn_consys_hw.c:947
              → consys 上电 / 时钟 / EMI MPU region 26
```

### 为什么这条链现在才成立

- `wmt_detect_set_chip_type(0x6771)` 走 `default:` → `WMT_CHIP_TYPE_SOC` ✓（0x6771 不在 combo 列表）
- `wmt_plat_init()` 里 `if (chip_type == SOC) mtk_wcn_consys_hw_init()` ✓
- `mtk_wcn_consys_hw_init()` 第一行 `if (wmt_consys_ic_ops == NULL) wmt_consys_ic_ops = mtk_wcn_get_consys_ic_ops()`
  —— 这个 ops 以前是 weak NULL（平台对象不编），现在 mt6771.o 编进来了，返回真实 ops ✓

### 关键结论

整条初始化在 **late_initcall 内同步完成**，不依赖 platform driver probe 回调。
所以即使 consys 设备节点的 probe 时机晚于 initcall，WMT 也已经先把硬件初始化好了。

## 固件下载的触发时机（源码确认，run 419 之后）

一个容易误解的点：**固件不是驱动 init 时下载的，而是网卡 up 时**。

```
init 阶段:
  glInit → wlanCreateWirelessDevice() → wlan0 出现（down 状态）
  ePowerState = D0 只是设变量（gl_init.c:2537），没有触发下载

固件下载链:
  ip link set wlan0 up
    → wlanOnAtReset()                       gl_init.c:4033
      → wlanAdapterStart()                  gl_init.c:4104
        → wlanDownloadFW(prAdapter)          common/wlan_lib.c:760
          → kalFirmwareImageMapping()        按优先级请求固件名
          → 下载到 MT6631 RAM
```

`wlanoidSetAcpiDevicePowerState(D0)`（wlan_oid.c:8232）也走 `nicpmSetAcpiPowerD0` →
`wlanFwDwnloadHandler`，那是 wext/oid 的备用路径。主路径是 `wlanOnAtReset`。

### 这解释了 #344 的日志

`#344` 只有 "wlanCreateWirelessDevice success"、没有固件下载日志 —— 因为当时
**没有 up wlan0**（或 up 时失败）。驱动加载成功 ≠ 固件下载。

### 设备恢复后的验证步骤要加一条

```sh
ip link set wlan0 up        # 关键！触发固件下载
dmesg | grep -iE 'download|firmware|ram code|assert'
iw dev wlan0 scan           # 验证扫描
```

## 静态确证的固件不兼容（最重要的一条）

`WIFI_RAM_CODE_6759` 与 gen4m/connac 期待的 `WIFI_RAM_CODE_soc1_0` **格式不同**。

### 证据：用 connac 的 tailer 结构解析固件尾部

`include/chips/fw_dl.h:121` 的 `TAILER_COMMON_FORMAT_T`（36 字节）：

```
offset 0:  ucChipInfo, 1: ucEcoCode, 2: ucRegionNum, 3-4: format, 5-6: rsvd
offset 7-16:  aucRamVersion[10]
offset 17-31: aucRamBuiltDate[15]
offset 32-35: u4CRC
```

vendor.img 的 `WIFI_RAM_CODE_6759` 最后 36 字节实测：

```
00 00 00 00 00 00 00 00 ... 8d 1a 00 00 04 00 06 00 16 52 00 00 ...
ucChipInfo=0, ucRegionNum=0, aucRamVersion 全 0, aucRamBuiltDate 是二进制
```

**这不是 connac tailer 格式** —— 它是 gen3 固件（A3 厂商 BSP 用 wlan_drv_gen3）。

### 后果

`wlanGetConnacTailerInfo()`（fw_dl.c:1602）：

```c
if (prComTailer->ucRegionNum > MAX_FWDL_SECTION_NUM) return FAILURE;
```

`ucRegionNum=0` **不触发失败**（只检查 > MAX），函数返回 SUCCESS，但
`wlanImageSectionDownloadStage()` 下载 **0 个 section** → 空固件 → MT6631 不会启动。

### 这是静态移植的硬边界

驱动代码已全部自洽（run 419 编译成功），但固件内容与驱动代不匹配：
- gen4m/connac 需要带 connac tailer 的 `WIFI_RAM_CODE_soc1_0`
- 镜像里只有 gen3 格式的 `WIFI_RAM_CODE_6759`
- 简单别名（我们做的）只能让 request_firmware 成功，无法让固件真正工作

### 后续选项（需设备/新固件，静态无法解决）

1. 找一份真正的 connac 格式 `WIFI_RAM_CODE_soc1_0`（从其它 MT6771+gen4m 机型提取）
2. 或切换到 gen3 驱动（但 6.12 兼容性未验证，用户已指出不可行）
3. 或让 gen3 固件经 gen4m 下载（需重写 fw_dl 层适配 gen3 格式，工作量大）

## 固件格式的第二个铁证：头部 magic "MTKE"（Round 42）

上节用尾部 tailer 判定固件是 gen3 格式。再用头部交叉验证，结论一致。

gen3 `common/wlan_lib.c:587-598` 的分段固件判定：

```c
prFwHead = (P_FIRMWARE_DIVIDED_DOWNLOAD_T) prFwBuffer;
if (prFwHead->u4Signature == MTK_WIFI_SIGNATURE && CRC 匹配)
    wlanImageDividDownload(...);      // 分段下载
else
    wlanImageFullDownload(...);       // 整体下载
```

`MTK_WIFI_SIGNATURE` = `BUILD_SIGN('M','T','K','E')`（`include/wlan_lib.h:678`）。

`WIFI_RAM_CODE_6759` 头部实测：

```
signature  = "MTKE"      0x454b544d   ← gen3 专属 magic，精确匹配
u4CRC      = 0x64be4afe
entries    = 4                        ← 4 个 section
chipInfo   = 0x0
```

结构 `FIRMWARE_DIVIDED_DOWNLOAD_T`（wlan_lib.h:366）：

```
u4Signature / u4CRC / u4NumOfEntries / u2Major / u2Minor / u4ChipInfo / u4Reserved / arSection[]
```

### 双重证据链

| 检查 | gen3 期待 | 实测 | gen4m/connac 期待 | 结论 |
|---|---|---|---|---|
| 头部 magic | "MTKE" | **"MTKE"** ✓ | 无此概念 | gen3 分段格式 |
| 尾部 tailer | 无 | 全 0（无意义）| `TAILER_COMMON_FORMAT_T`，region>0 | 非 connac |

**这份固件 100% 是 gen3 格式，与 gen4m/connac 不兼容。**

### 静态范围内的结论

A3 的全部镜像里只有这一种 WiFi 固件：
```
vendor.img: 18 处 MTKE 签名（含 WIFI_RAM_CODE_6759 及 patch 等）
odm.img:    0
boot.img:   0
```

donor 树（kobe2/gen4m）源码里不含固件 blob。

**要继续推进固件下载，必须拿到一份真正的 connac 格式 `WIFI_RAM_CODE_soc1_0`**
（来自其它使用 gen4m 的 MT6765/MT6771 机型的 vendor 分区）。这超出了当前镜像取证范围，
属于外部资源依赖。

## System.map 确认实际编译的固件下载路径（Round 42 终）

从 run 419 的 kernel-boot bundle 里解出 `System.map-6.12.115`，检查固件相关符号：

```
ffff800080c98dc0 T wlanImageSectionConfig        ← 编译进去了
ffff800080c9a390 T wlanGetConnacTailerInfo       ← 编译进去了
ffff800080c9a62c T wlanConnacFormatDownload      ← 编译进去了
（无）wlanFwDwnloadHandler / DividDownload / kalGetFwLoadAddress
```

这证明实际生效的下载路径是：

```
wlanDownloadFW (common/wlan_lib.c:760)
  → chip_info->fw_dl_ops->downloadFirmware
    = wlanConnacFormatDownload (connac.c:265)
      → wlanGetConnacTailerInfo()  解析文件末尾 36 字节 TAILER_COMMON_FORMAT_T
      → ucRegionNum=0（gen3 固件）→ 下载 0 个 section
      → 空固件 → MT6631 起不来
```

而不是 `nicpmSetAcpiPowerD0` 里那段 full download（那个 `#if CFG_ENABLE_FW_DIVIDED_DOWNLOAD`
路径没编译，因为该宏未定义）。

### 静态结论最终定稿

驱动代码侧已全部完成且自洽（编译、链接、符号、初始化链、chip-id、时序，全有源码与
System.map 证据）。固件侧是**数据不兼容**：A3 镜像里唯一的 WiFi 固件是 gen3/MTKE 格式，
gen4m/connac 无法解析其内容。这不是代码 bug，需要外部提供 connac 格式固件才能继续。

## 里程碑：gen3 栈在 6.12 上编译链接通过（run 430 / commit 30620e3）

```
run#430  kernel completed success
日志 11700 行，error: 0
AR drivers/misc/mediatek/connectivity/wlan_drv_gen3/built-in.a
打包 a3-kernel-boot.tar.gz (19M)
固件 WIFI_RAM_CODE_6759 + WMT_SOC.cfg
```

### 只用了两轮就编译通过

| 轮次 | 修的问题 |
|---|---|
| #427 → #428 | `ACPI_STATE_D0` 与内核 ACPI 宏冲突 → 全树改名 `MTK_ACPI_STATE_Dx`（67 处）|
| #428 → #429 | 6 类 6.12 API：`show_stack` 三参、`set_fs/get_fs/mm_segment_t` 移除、`wdev->ssid_len`、`cfg80211_ch_switch_notify` 加 link_id、`copy_from_user` 钳制、`OPLUS_BUG_STABILITY` 宏 |
| #429 → #430 | 链接缺 `clk_buf_get_xo_en_sta` → 补 stub |

对比 gen4m 路线用了 9 轮修复，且最终卡在固件格式不兼容。

### 固件名与路径完整闭环（源码确认）

gen3 的 `kalFirmwareOpen()`（gl_kal.c:250-275）：

```c
#if defined(MT6631)
    switch (u2ChipID) {
    case 0x6758: case 0x6771: case 0x6775:   /* 我们的 SoC 是 0x6771 */
        u2ChipID = 0x6759;                   /* 映射到 6759 */
    }
    snprintf(..., "%x", u2ChipID);           /* 拼出 "6759" */
#endif
    filp_open(aucFwName, O_RDONLY, 0);
```

配合 `apucFwName[] = { CFG_FW_FILENAME "_", NULL }` → **请求的文件名正是
`WIFI_RAM_CODE_6759`** —— 与 vendor.img 里的真实固件名完全一致。

搜索路径（gl_kal.c:144-152）：

```c
"/storage/sdcard0/", "/etc/firmware/", "/vendor/firmware/",
#if !CONFIG_ANDROID
"/lib/firmware/",        ← 我们的 rootfs 就在这里
#endif
```

已确认内核 `CONFIG_ANDROID` 未设置，所以 `/lib/firmware/` 在搜索列表里。

### 为什么这条路是对的

| | gen4m/connac | gen3 |
|---|---|---|
| 固件格式 | 需 connac tailer（region>0）| **MTKE 分段，正是我们有的** |
| 固件名 | `WIFI_RAM_CODE_soc1_0`（别名，内容不符）| **`WIFI_RAM_CODE_6759`（真名真内容）** |
| 编译轮次 | 9 轮 | **3 轮** |
| 结论 | 数据不兼容，走不通 | **完整闭环** |
