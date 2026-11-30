# WiFi 调研（MT6771 / OPPO A3）— 为什么主线移植失败

> 先澄清一个误会：`0x40080000` 是 **MTK 内核加载地址**（LK 把 kernel 放到这里），
> 和 WiFi 无关。WiFi 的"地址"指的是仓库/驱动源码，本文就是查这个。

## 1. 硬件：不是网卡，是 CONNSYS 子系统

厂商设备树（`vendor_mt6771.dts`）：

```
wifi@180f0000         compatible = "mediatek,wifi"
    reg = <0x180f0000 0x1100>,   /* WIFI-HIF 主机接口 */
          <0x10212180 0x006c>,   /* DMA */
          <0x10001000 0x1000>,   /* INFRACFG_AO */
          <0x180e0000 0x0070>;   /* CONN remap */
    interrupts = <GIC_SPI 290 ...>, <GIC_SPI 118 ...>;   /* HIF / DMA */
    clocks = <&infracfg_ao INFRACFG_AO_CQ_DMA_CG>;

consys@18070000       compatible = "mediatek,mt6771-consys"
    reg = <0x18070000 0x1000>,   /* CONN_MCU_CONFIG */
          <0x10007000 0x0100>,   /* TOP_RGU */
          <0x10001000 0x1000>,   /* INFRACFG_AO */
          <0x10006000 0x1000>;   /* SPM */
    interrupts = <GIC_SPI 289 ...>, <GIC_SPI 291 ...>;   /* BGF / WDT */
    clocks = <&scpsys SCP_SYS_CONN>;
```

也就是说 WiFi 是**集成在 SoC 里的连接子系统**（CONNSYS + 一颗跑固件的 MCU），
不是 SDIO/PCIe 独立网卡。主机侧通过 WIFI-HIF 寄存器 + DMA 与固件通信。

## 2. Android 侧的软件栈（全部是预编译 .ko）

从 `vendor.img`（ext4，1.3 GB）的 `/lib/modules` 里实际读到：

| 模块 | 大小 | 作用 |
|---|---|---|
| `wmt_drv.ko` | 2.1 MB | WMT：CONNSYS 上电、固件下载、各子系统复用 |
| `wlan_drv_gen3.ko` | 4.0 MB | **WLAN 主驱动**（gen3 架构） |
| `wmt_chrdev_wifi.ko` | 50 KB | WMT 字符设备（WiFi 控制通道） |
| `bt_drv.ko` | 37 KB | 蓝牙 |

固件在 `/firmware`：

```
WIFI_RAM_CODE_6759        480 KB   ← WiFi 固件（注意是 6759，MT6771 与 6759 共用）
ROMv4_be_patch_1_0_hdr.bin 229 KB
ROMv4_be_patch_1_1_hdr.bin 314 KB
WMT_SOC*.cfg               多个     ← 各平台 WMT 配置
```

## 3. 主线内核的现状

- `drivers/net/wireless/mediatek/mt76/` 只覆盖 **MT76xx 系列 PCIe/USB 网卡**，
  与 CONNSYS 完全无关
- 主线**没有任何** MTK CONNSYS / WMT / gen3 WLAN 驱动
- `drivers/misc/mediatek/connectivity/` 在主线不存在

## 4. 为什么 kesry 的移植失败

三个硬约束，任何一个都足以让移植失败：

1. **驱动是二进制**：MT6771 用的是 `wlan_drv_gen3.ko`，厂商没有公开 gen3 的源码。
   我在 GitHub 上搜了 `filename:wlan_drv_gen3`、`"wlan_drv_gen3" source`，
   **零结果**；公开的只有 MT6589/MT6620 时代的老驱动（gen1/gen2 架构）和
   MT6789/MT6983 的 `wlan_drv_gen4m_*.ko`（同样是二进制）。
2. **ABI 强耦合**：即使拿到 4.4 的 .ko，也无法在 6.12 加载 —— 内核结构体、
   `struct net_device`、cfg80211 API 全都变了。
3. **固件与 WMT 协议**：WMT 负责给 CONNSYS 上电、下固件、建立各子系统通道，
   协议没有公开文档，只能靠厂商源码或逆向。

`oppo-source/A91`（Android 8 官方开源）里只有 `connectivity/common/`，
**WLAN 驱动被剔除了** —— 这也是 OEM 常见做法（WLAN 常以二进制形式提供）。

## 5. 可行路线

| 方案 | 可行性 | 说明 |
|---|---|---|
| **A. USB WiFi 网卡** | ✅ 立刻可用 | 主线自带 `mt76usb`、`rtl8xxxu`、`rtl8192cu` 等；插上即用 |
| **B. 继续用 USB 网卡(USB-Ethernet)** | ✅ 已在用 | 现在的方案，NAS 通过 USB 网络访问 |
| C. 移植 gen3 驱动 | ❌ 无源码 | 公开渠道找不到 MT6771 的 gen3 WLAN 源码 |
| D. 移植 conninfra + gen4m | ❌ 不匹配 | gen4m 是 MT6789/6983 等新平台的，与 MT6771 的 CONNSYS 不兼容 |
| E. 自己写 CONNSYS 驱动 | ❌ 不现实 | 需要 WMT 协议 + 固件接口，无文档 |

**结论：这台设备的 WiFi 在主线上基本无解，除非拿到 MTK 的 gen3 驱动源码
（非公开）。建议用 USB WiFi 网卡，或继续用 USB 网络。**

## 6. 如果仍想尝试

唯一可能的方向是找到包含 gen3 源码的 OEM 树。需要找的特征文件：

```
drivers/misc/mediatek/connectivity/wlan/os/linux/gl_kal.c
drivers/misc/mediatek/connectivity/wlan/common/
drivers/misc/mediatek/connectivity/wmt/
```

如果哪天在某个 MT6771/MT6763 开源包里看到 `wlan_drv_gen3` 的 **源码**
（不是 .ko），再来评估移植 —— 那时的工作量大致是：
WMT 上电/固件下载（数千行）+ gen3 主机驱动（数万行）+ cfg80211 适配（4.4 → 6.12）。
