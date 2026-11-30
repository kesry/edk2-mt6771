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

---

## 7. 更正：主线仓库里已有大量 WiFi 工作（gen4m 路线）

上面第 4 节的"无解"结论**只对 gen3 成立**。看完 `kesry/mainline-linux-mt6771`
的 `docs/wifi.md` 与补丁后，情况完全不同。

### 7.1 他们已经做到哪一步

`patch/0005` 里包含四个胶水层文件：

| 文件 | 行数 | 作用 |
|---|---|---|
| `a3-consys.c` | 127 | CONSYS 上电、等 PWR_ACK、解除时钟门控 |
| `a3-wmac.c` | 246 | WiFi MAC 胶水（netdev、固件加载入口） |
| `a3-wmt-bridge.c` | 106 | WMT 控制通道桥接 |
| `a3-wmt-stubs.c` | 145 | 厂商栈缺失符号的桩 |

`docs/wifi.md` 记录的实测日志（上电成功）：

```
A3 CONSYS: CONN_PWR_CON = 0x00000112
A3 CONSYS: PWR_ACK ok (ack=0x00dfffde ack_s=0x00d07fde)
A3 CONSYS: btifc=1 apdmac=1 (STA0=0x00000000 STA1=0x00000000)
A3 CONSYS: INFRA2_CG_STA now 0x00000000 (cqdma ungated=1)
```

状态：**上电通了，但没有 wlan0**，固件还没通过 WMT 下载进去。

### 7.2 为什么选 gen4m 而不是 gen3

厂商 4.4 的 `wlan_drv_gen3.ko` 只有二进制；即使有源码也过不了 6.12 的
cfg80211/mac80211 API。gen4m 是 MTK 新一代开源的 WLAN 驱动框架，**并且它有
`chips/connac` 后端** —— connac 正是 MT6631/MT6771 这一代的芯片族。

也就是说：**gen4m + connac 后端在原理上可以驱动 MT6631。**

### 7.3 源码在哪里（补丁里写的仓库名有误）

补丁 Kconfig 里写的是 `xiaomi-mt6789-devs/connectivity_wlan_core_gen4m`，
该名字 **404**。实际可用的仓库：

| 仓库 | 大小 | 内容 |
|---|---|---|
| `xiaomi-mt6789-devs/kernel_mediatek-modules_connectivity_wlan_core_gen4m` | 15.6 MB | 纯 gen4m 模块 |
| `huawei-mediatek-devs/android_kernel_huawei_kobe2`（`lineage-18.1`） | 1.3 GB | **完整厂商 connectivity 栈** |

后者（MT6765，与 MT6771 同代 connac）的目录结构：

```
drivers/misc/mediatek/connectivity/
├── wmt_drv/              ← WMT 驱动源码（common / common_detect / common_main）
├── wmt_chrdev_wifi/      ← WMT 字符设备
├── wlan_drv_gen4m/
│   ├── chips/connac/connac.c    ← MT6631 后端 ✅
│   ├── chips/connac2x2, mt6632, mt7663, mt7668
│   ├── mgmt/ nic/ os/ common/
├── bt/ fm/ gps/
└── common/               ← wmt_build_in_adapter.c 等
```

**这是主线的补丁缺的那一块**：WMT 固件下载 + connac 后端。

### 7.4 真正的工作量

| 阶段 | 内容 | 风险 |
|---|---|---|
| P1 | 把 `wmt_drv` + `wlan_drv_gen4m` + `btif` 拉进构建（32 MB，不进 git，按 commit 拉取） | 低 |
| P2 | 让它们在 6.12 编译通过（4.4/4.19 → 6.12 API 差异） | **中高**，主要是 `cfg80211`、`sk_buff`、`net_device` 接口 |
| P3 | WMT 通道跑通：读版本号、发命令 | 中 |
| P4 | 下载 `WIFI_RAM_CODE_6759` 到 MT6631，回读校验 | 中 |
| P5 | 建 BTIF DMA 通道，注册 wlan0 | 中 |
| P6 | cfg80211 接入，跑 wpa_supplicant | 低 |

### 7.5 固件

```
运行中的 rootfs： /lib/firmware/WIFI_RAM_CODE_6759  ← 已在
                 /lib/firmware/WMT_SOC.cfg
vendor 分区：     /firmware/WIFI_RAM_CODE_6759（480 KB）
                 ROMv4_be_patch_1_0_hdr.bin / 1_1
                 WMT_SOC*.cfg（17175 / 17331 两种板型）
```

固件是现成的，**唯一缺的是主机侧驱动编译 + WMT 时序**。

---

## 8. 本地集成试验（P1/P2 的第一步）

已经把厂商栈拉到本地并做了静态分析（本地没有 gcc/make/clang，编译只能交给 CI）。

### 8.1 用稀疏克隆取源码，不进 git

```
git clone --depth 1 --filter=blob:none --sparse --branch lineage-18.1 \
    https://github.com/huawei-mediatek-devs/android_kernel_huawei_kobe2
git sparse-checkout set drivers/misc/mediatek/connectivity drivers/misc/mediatek/btif
```

结果：**13 MB / 423 个文件**，pin 在
`05edffbaf5085d6ffe6e6ba0afdf3f12ff3ae036`。
脚本：`Tools/fetch-vendor-wireless.sh`。

### 8.2 依赖面比想象的小

| 依赖 | 情况 |
|---|---|
| `drivers/misc/mediatek/btif` | ✅ 同仓库自带（WMT 下载固件用的串行通道） |
| `mt-plat/met_drv.h` | 只用于 trace → 空桩即可 |
| `mt-plat/aee.h` | 只用于异常上报 → 空桩即可 |
| `conninfra.h` | **只有 FM + CONNAC2 才用**（`#if CFG_FM_CONNAC2`）→ 关掉 FM 就不需要 |
| `base/power/include` 等 | 只在 Makefile 的 `-I` 里，实际 include 未使用 |

也就是说：**WiFi + BT 的依赖面是可控的**，不需要整个 MTK vendor 树。

### 8.3 已知的 API 断裂点（4.19 → 6.12）

静态扫描结果（文件数）：

| 符号 | 文件数 | 6.12 的变化 |
|---|---|---|
| `proc_create` | 6 | 5.6 起参数是 `struct proc_ops *` |
| `cfg80211_scan_done` | 4 | 5.1 起多一个 `struct cfg80211_scan_info *` |
| `access_ok` | 2 | 5.0 起签名变为 `(addr, size)` |
| `ndo_do_ioctl` | 2 | 5.15 起改名 `ndo_siocdevprivate` |
| `netif_rx_ni` | 1 | 5.18 移除 |
| `kernel_read` / `kernel_write` | 各 1 | 5.10 起是 `(file, buf, count, pos)` |

这些都是机械性修改，**没有发现架构级不兼容**。

### 8.4 下一步（P2）

1. `Tools/fetch-vendor-wireless.sh <kernel-src>` 导入源码
2. 补丁 0009：把 `drivers/misc/mediatek/connectivity` 和 `btif` 挂到
   `drivers/misc/Kconfig` / `Makefile`
3. 打开 `CONFIG_MTK_COMBO`、`CONFIG_MTK_COMBO_CHIP_MT6631`（connac）、
   `CONFIG_WLAN_DRV_GEN4M`、`CONFIG_MTK_BTIF_DRV`、`CONFIG_A3_CONSYS`
4. CI 编译，按报错逐个修 API

---

## 9. 逐文件核对主线 WiFi 实现的真实程度

读过 `patch/0005` 里那四个文件后，必须修正说法：**主线项目的 WiFi 是脚手架，
不是可用驱动**。各文件自己的注释就写明了。

### 9.1 `a3-consys.c`（127 行）——诊断驱动

> "This is a *diagnostic* platform driver, not the real wlan driver: it claims the
> vendor 'mediatek,mt6771-consys' node ... and reports whether the subsystem
> answers on the bus after a3-consys-power ... has raised the CONN domain"

作用：占住设备节点、映射寄存器、报告总线是否应答。**不做 WiFi**。

### 9.2 `a3-wmac.c`（246 行）——mac80211 空壳

> "the full mac80211 callback table, each entry returning -EOPNOTSUPP until the
> chip protocol core lands ... Probe deliberately stops after registering
> nothing -- it logs the hardware state and exits with -EPROBE_DEFER"

作用：分配 `ieee80211_hw`、填好 2G/5G 频段、所有回调返回 `-EOPNOTSUPP`，
probe 直接 `-EPROBE_DEFER`。**不会产生 wlan0**。

### 9.3 `a3-wmt-bridge.c`（106 行）——平台回调

> "Everything is wired but the exported registration symbol is not consumed
> until the vendor wmt_drv lands"

作用：提供 5 个平台回调（温度、时钟 dump、chip assert）。**等厂商 wmt_drv 到位才有用**。

### 9.4 `a3-wmt-stubs.c`（145 行）——缺符号的桩

> "Stub implementations for vendor wmt symbols the glue layer references"

作用：让胶水层能链接通过。**导入真正的 wmt_drv 之后这些桩应当删掉**。

### 9.5 结论

主线做到的是：

```
✅ CONSYS 上电（a3-consys-power.c，日志证明 PWR_ACK ok）
✅ 寄存器映射与总线探测
✅ mac80211 骨架、平台回调、Kconfig/Makefile 挂钩
❌ 没有 gen4m 协议核心（这才是 wlan0 的来源）
❌ 没有 wmt_drv（固件下载）
❌ 因此没有 wlan0
```

### 9.6 修正后的集成方案

不要沿用主线的空壳，而是：

```
导入  drivers/misc/mediatek/connectivity/{wmt_drv, wlan_drv_gen4m, common}
      drivers/misc/mediatek/btif
保留  a3-consys-power.c（上电已经验证有效）
丢弃  a3-wmac.c / a3-wmt-stubs.c（被真正的 gen4m + wmt_drv 取代）
按需  a3-wmt-bridge.c（若 gen4m 需要平台回调）
```

导入脚本与配置接线已经在 `Tools/fetch-vendor-wireless.sh` +
`Tools/build-kernel.sh`（`WIFI_VENDOR=1`）里准备好。

### 9.7 关于所用的厂商树

`huawei-mediatek-devs/android_kernel_huawei_kobe2` 是**华为某 MT6765 机型**的
内核源码（LineageOS 18.1 分支，仓库内可见 `mt6765_battery_prop.dtsi` 等）。
选它的理由只有一个：**它是公开可得的、带完整 connectivity 栈（含 `chips/connac`
后端和 `wmt_drv`）的 MT6765 树**，而 MT6765 与 MT6771 同属 connac 一代。
它的 Kconfig 里也明确提供了 `MTK_COMBO_CHIP_CONSYS_6771`。

这不是"拿来就用"：芯片参数、固件名、板级配置都要按 MT6771 核对。
