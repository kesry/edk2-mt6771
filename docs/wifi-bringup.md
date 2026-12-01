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

## ESP 自动兜底的硬性前提（踩过的坑）

自动兜底靠 GRUB 的 `a3_tries` 标记，而**标记只能由 rootfs 在启动成功后清除**。这要求：

| 组件 | 要求 | 缺了会怎样 |
|---|---|---|
| 内核 | `CONFIG_VFAT_FS=y` | 挂不上 ESP，标记永远清不掉 |
| rootfs | `/usr/local/sbin/a3-boot-ok` + `a3-boot-ok.service` | 同上 |
| ESP | `/boot/grub/grubenv` 存在且可写 | `save_env` 失败，计数不生效 |
| **release 里的回退内核** | **也必须 `CONFIG_VFAT_FS=y`** | 回退后自己也无法解除兜底 → **死锁** |

最后一条最容易漏：回退内核本身也要能挂 ESP，否则它启动后同样清不掉标记，
设备会永久停在恢复条目上。

`CONFIG_VFAT_FS` 在 `362c216` 才加入，所以那之前构建的内核（包括最初的 release）
都不满足。release 必须用 `#363` 或之后的内核重新上传。
