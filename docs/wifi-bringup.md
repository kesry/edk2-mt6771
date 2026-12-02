# WiFi 运行时点亮步骤（MT6771 / MT6631，gen4m 内建）

> 前提：内核构建成功（产物含 `boot/Image`、`boot/a3.dtb`、`firmware/`）。
> 当前厂商栈是**内建**（`CONFIG_MTK_COMBO=y`），不需要 insmod。

## 1. 刷机

```
boot/Image          → /boot/Image
boot/a3.dtb         → /boot/a3.dtb
firmware/*          → /lib/firmware/
boot/config-6.12.115 → /boot/
```

`install.sh` 会一并处理；手工刷时按上面路径拷。

## 2. 确认固件就位

```sh
ls -l /lib/firmware/ | grep -E 'WIFI_RAM|WMT_SOC'
```

期望看到：

```
WIFI_RAM_CODE_6759
WIFI_RAM_CODE_soc1_0
WIFI_RAM_CODE_soc1_0.bin
WMT_SOC.cfg
```

后两个是同一份数据的别名（gen4m 请求 `WIFI_RAM_CODE_soc1_0*`）。

## 3. 确认驱动已编进内核

```sh
grep -E 'CONFIG_MTK_COMBO=|CONFIG_WLAN_DRV_BUILD_IN|CONFIG_MTK_BTIF=' /boot/config-$(uname -r)
```

期望三个都是 `=y`。

## 4. 看 CONNSYS 是否上电

```sh
dmesg | grep -iE 'consys|connsys|wmt|wlan' | head -40
```

关键节点（按厂商驱动顺序）：

| 阶段 | 期望日志 |
|---|---|
| CONSYS 上电 | `wmt_plat_pwr_ctrl` / `CONN_PWR_CON` 相关 |
| WMT 初始化 | `wmt_core` / `WMT version` |
| 固件下载 | `wlan download` / `request_firmware` 成功 |
| wlan 注册 | `register netdev` / `wlan0` |

## 5. 检查接口

```sh
ip -br link | grep wlan
iw dev 2>/dev/null || echo "iw 未安装"
```

## 6. 扫描

```sh
ip link set wlan0 up
iw dev wlan0 scan | head -30
```

## 常见失败与对应动作

| 现象 | 含义 | 下一步 |
|---|---|---|
| `request_firmware ... failed` | 固件名/内容不匹配 | 看日志里请求的具体文件名，从 vendor.img 补 |
| `WMT version` 无输出 | CONSYS 未上电 | 查 `scpsys`/`conn` 电源域、`WMT_SOC.cfg` |
| 有 wlan0 但扫描无结果 | 射频/天线配置 | 查 `WMT_SOC.cfg` 的 `wifi_ant_swap_mode` |
| 完全没有 wmt 日志 | 驱动未 probe | `dmesg | grep -i apwmt`；确认 DTB 的 consys 节点 compatible |

## 已知风险（未验证）

1. **固件命名**：厂商分区叫 `WIFI_RAM_CODE_6759`，gen4m 请求
   `WIFI_RAM_CODE_soc1_0*`。我们做了别名，但**内容格式可能不匹配**。
2. **WMT 代际**：`wmt_drv/Makefile` 把 `CONSYS_6771` 归为 `MTK_WCN_WLAN_GEN3`，
   而我们编的是 gen4m 驱动。两者对固件的期望可能不同。
3. **板型 cfg**：vendor 分区有 `WMT_SOC_17175.cfg` / `17331.cfg` 等变体，
   目前只装通用 `WMT_SOC.cfg`。

以上三点任一不成立，WiFi 都点不亮 —— 届时以 dmesg 的第一条失败为准。

## DTB 前提检查结果（静态分析，已确认）

| 需求 | DTB 实际 | 结论 |
|---|---|---|
| consys 节点 | `compatible = "mediatek,mt6771-consys"` @ `0x18070000` | ✅ 匹配厂商 `apwmt_of_ids` |
| wifi 节点 | `wifi@180f0000 { compatible = "mediatek,wifi"; }` | ✅ 匹配 `axi.c` 的 `of_find_compatible_node` |
| MCU 预留内存 | `consys-reserve-memory` | ✅ 存在 |
| WiFi 预留内存 | `mediatek,wifi-reserve-memory` | ❌ **不存在** |

最后一项：`connectivity_build_in_adapter.c` 里有

```c
RESERVEDMEM_OF_DECLARE(reserve_memory_wifi, "mediatek,wifi-reserve-memory", ...)
```

厂商 DTB 用的是旧命名 `consys-reserve-memory`，所以这个 hook 不会触发。
影响：驱动拿不到 WiFi 专用预留内存，可能回退到动态分配，也可能在 buffer 分配阶段失败。
**这是运行时需要观察的点**，不是编译问题。

## 电源域：不需要主线框架

厂商 connectivity 驱动**不使用** PM domain 框架：

```
grep -rn 'pm_domain|genpd|power-domain'  → 无匹配
上电走 mtk_wcn_consys_hw_pwr_on() 的直接寄存器操作
```

所以 CONN 电源域**不需要**加进主线的 `mt6771` pmdomain 驱动（对比 VDEC 就必须加）。
`0008-pmdomain-mediatek-add-mt6771-dis-vdec.patch` 只管 DIS/VDEC，与 WiFi 不冲突。

DTB 里 `scpsys` 节点存在但没有 `#power-domain-cells`，说明它也不是给主线框架用的。

## WiFi 预留内存缺失的影响（已查证）

DTB 里没有 `mediatek,wifi-reserve-memory`，所以
`connectivity_build_in_adapter.c` 的 `RESERVEDMEM_OF_DECLARE` 不触发，
`gWifiRsvMemPhyBase` / `gWifiRsvMemSize` 保持 0。

`axi.c:axiAllocHifMem()` 里没有零值保护：

```c
request_mem_region(gWifiRsvMemPhyBase, gWifiRsvMemSize, axi_name(pdev));
kalSetDrvEmiMpuProtection(gWifiRsvMemPhyBase, 0, gWifiRsvMemSize);
grMem.pucRsvMemBase = gWifiRsvMemPhyBase;
grMem.u4RsvMemSize  = gWifiRsvMemSize;
DBGLOG(INIT, INFO, "gWifiRsvMemPhyBase[%pa], gWifiRsvMemSize[0x%llx]\n", ...);
```

**运行时会看到**：

```
gWifiRsvMemPhyBase[0000000000000000], gWifiRsvMemSize[0x0]
```

这块区域用于 WiFi paging / MCU buffer，**不是固件下载的必要条件**。若后续出现
buffer 分配失败，再考虑在 DTB 里补节点（需要正确的地址和大小，不能猜）。

## 自动兜底的前提

现在**没有**"标志位自动回退"机制。原因是固件限制：EDK2 的 eMMC 块设备驱动
`A3BlkWriteBlocks` 无条件返回 `EFI_WRITE_PROTECTED`，GRUB 写不了盘，所以任何
"GRUB 自己清标志位"的设计都不成立（详见 `docs/boot-flow.md` 最后一节）。

保留的两条路：

| 机制 | 触发条件 | 需要什么 |
|---|---|---|
| 菜单 A 的 `fallback` | `linux /boot/Image` **加载失败**（返回错误）时，同一次启动内改启动 ESP 上的内核 | 无需操作 |
| 菜单 A2 | 手动选 `/boot/Image.prev`（上一份内核） | 实体按键可用 |

GRUB **发现不了**"内核加载成功但随后挂住/panic"——这种情况下只能断电重开，
或者用 fastboot 重刷。

## 6.18 实测进展（2026-12-02）

模块、固件、设备节点都就位，`systemctl start a3-wifi` 走到最后一步 `echo 1 > /dev/wmtWifi`
返回 EIO。逐层拆开后的实测结论：

### 已排除的

| 项 | 证据 |
|---|---|
| 模块安装 | `modinfo -n wmt_drv` → `/lib/modules/6.18.58/.../wmt_drv.ko`；`lsmod` 里 btif / wmt_drv / wmt_chrdev_wifi / wlan_drv_gen3 全在 |
| 固件就位 | `WMT_SOC.cfg`、`WIFI_RAM_CODE_soc1_0{,.bin}`、`ROMv4_be_patch_1_{0,1}_hdr.bin` 全部存在 |
| 设备节点 | `/dev/wmtWifi`（153,0）、`/dev/stpwmt` 都创建成功 |
| CONSYS 上电 | `CONSYS-HW-PWR-ON, finish(0)`，无 `Maybe has a consys power on issue` |
| 芯片 ID | `polling_consys_chipid:retry(8)consys chipId(0x00000788)`——`0x0788` 正是源码里的期望值（`mt6771.c` 的 `polling_consys_chipid()` 只在等于它时 break） |
| EMI 映射 | `Reset EMI(0xF0080000 ~ 0xF0080400)` 成功，`EMIaddr:0x25fe` |
| ROM patch 文件解析 | launcher 报告 seq 1 地址 `0x008007f0`、seq 2 地址 `0x00800900`，与 header 里 `(count<<4)\|seq` 一致 |

### 故障现象

上电后约 1 秒固件 assert，然后驱动收集 coredump、整芯片复位，**每 3 秒重复一轮**：

```
{asser_type=4} / {WIFI_ST=0xFFFFFFFF} / [CONSYS]core dump start
[STP-BTM] _stp_btm_handler: whole chip reset start!
```

`echo 1 > /dev/wmtWifi` 的 EIO 来自 `adaptor/wmt_cdev_wifi.c:304`：`retval` 初值 -EIO，
只有 `mtk_wcn_wmt_func_on(WMTDRV_TYPE_WIFI)` 成功才改成 `count`。

### 之前一直在盲查的原因

`common_main/include/wmt_exp.h` 把 WMT 核心层的日志全部包在 `#ifdef DEBUG_LOGGING` 里，
stock 源码是 `//#define DEBUG_LOGGING` 注释状态，`#else` 分支把所有宏变成
`do { } while (false)`——**连 `WMT_ERR_FUNC` 都被抹掉**。

所以日志里只有 `[STP]` 和 `[WMT-PLAT]` / `[WMT-CONSYS-HW]` 前缀，**一条 `[WMT-CORE]` 都没有**。
`mtk_wcn_soc_patch_dwn()` 里三条必然打印的日志（`valid patch found`、
`[ConsysPatch]BuiltTime`、`patch dwn:%d frag`）全都不见，就是这个原因，
不能据此推断"下载函数没被调用"。

修复：`common/Kbuild` 里加 `ccflags-y += -D DEBUG_LOGGING`（commit `5f56d73`）。
代价只是镜像大一点，等 WiFi 稳定后可以去掉。

### 下一步

装带日志的模块后重跑，看 `[WMT-CORE]` 段落，重点确认：

1. `mtk_wcn_soc_init` 是否走到 `patch info perpare` 之后
2. `wmt_power_on_dlm_table` / `set_mcuclk_table_*` / `init_table_3` 是否通过
3. `mtk_wcn_soc_patch_dwn` 是否执行、STP 事务是否成功
4. 固件 assert 是在下载 ROM patch 之前还是之后

这三种情况的修法完全不同：脚本表不匹配、ROM patch 与芯片 ROM 版本不配套、STP 事务超时。
