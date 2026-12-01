# WiFi 移植清单（MT6631 / MT6771 / 主线 6.12）

逐个环节核对，每项都有源码依据。✅ 已完成 / ⬜ 待办 / ⚠️ 需注意

## 1. 组件来源

| 组件 | 来源 | 状态 |
|---|---|---|
| `wmt_drv` | Winkmoon/android_kernel_xinran_oppo_mt6771 @ android11 | ✅ 整份导入 |
| `include/mt-plat/mt6771` | 同上 | ✅ |
| `connectivity` 其余（common/bt_drv/gps_drv/fmradio_drv/wmt_chrdev_wifi） | 同上 | ✅ |
| `wlan_drv_gen4m` | kobe2 @ lineage-18.1（6.12 已验证可 probe） | ✅ 覆盖导入 |
| `connectivity/Makefile` | MT6771 树，`wlan_drv_gen3/` → `wlan_drv_gen4m/` | ✅ sed 改指向 |

## 2. 构建变量

```
MTK_PLATFORM=mt6771                       ✅ 决定 wmt 平台文件与 SoC 身份
WLAN_CHIP_ID=6765                         ✅ gen4m 只有 os/linux/plat/mt6765
MTK_COMBO_CHIP=CONNAC                     ✅ 选 chips/connac
CONFIG_MTK_COMBO_CHIP='"CONSYS_6771"'     ✅ 让平台对象进编译列表（引号必须带）
CONFIG_MTK_COMBO_WIFI_HIF=axi             ✅
AUTOCONF_H=$SRC/include/generated/autoconf.h  ✅
```

**验收**：内核日志出现
`CC .../wmt_drv/common_main/platform/mt6771.o`

## 3. DTS（consys 节点）

我们的主线 DTS 与厂商 `vendor_mt6771.dts` 逐项一致：

```
reg        4 段：0x18070000/0x10007000/0x10001000/0x10006000  ✅
interrupts 0x121(289 BGF_EINT) + 0x123(291 WDT_EINT)          ✅
clocks     <&scpsys SCP_SYS_CONN>, clock-names="conn"          ✅
wifi_ant_swap_gpio                                              ✅
```

对应驱动侧：`consys_read_reg_from_dts` / `consys_read_irq_info_from_dts` /
`consys_clk_get_from_dts` 都有数据可用。

## 4. PMIC 稳压器 ⚠️

`CONSYS_PMIC_CTRL_ENABLE = 1`（两棵树都是），所以会执行：

```c
reg_VCN18      = regulator_get(&pdev->dev, "vcn18");
reg_VCN28      = regulator_get(&pdev->dev, "vcn28");
reg_VCN33_BT   = regulator_get(&pdev->dev, "vcn33_bt");
reg_VCN33_WIFI = regulator_get(&pdev->dev, "vcn33_wifi");
if (!reg_XXX) WMT_PLAT_PR_ERR(...);      /* 只打日志，不返回错误 */
return 0;                                 /* 恒返回 0 */
```

**厂商 DTS 的 consys 节点里没有任何 regulator**，所以这四项在真机上本来也会失败。
即：**不是我们的移植缺陷**，预期会看到四条 `Regulator_get ... fail`。

注意 6.12 上 `regulator_get()` 失败返回 `ERR_PTR` 而不是 NULL，`if (!reg)` 抓不住；
但后续 `regulator_enable(ERR_PTR)` 内部有 `IS_ERR` 检查，不会崩。

## 5. 与已有 a3-consys-power 的关系 ✅

参考仓库 `arch/arm64/kernel/a3-consys-power.c` 已经在早期给 CONSYS 上电、等 PWR_ACK、
解除时钟门控（启动日志可见 `A3 CONSYS: PWR_ACK ok`）。

厂商 `wmt_drv` 的 `consys_hw_power_ctrl()` 有两条编译路径，由
`CONSYS_PWR_ON_OFF_API_AVAILABLE` 选择：

| 值 | 路径 | 风险 |
|---|---|---|
| **1（mt6771 就是 1）** | `clk_prepare_enable(clk_scp_conn_main)` | 无 |
| 0 | 裸写 SPM 寄存器 + `while (value == 0)` 忙等 | **ack 不来就死循环，开机挂住** |

**mt6771.h 里 `CONSYS_PWR_ON_OFF_API_AVAILABLE = 1`**，所以走 CCF 时钟那条，
忙等代码不参与编译。

两者共存也没问题：`clk_prepare_enable` 是引用计数的，a3-consys-power 提前开过也只是
再加一次引用，不会冲突。

## 6. 固件

```
connac 后端请求：WIFI_RAM_CODE_soc1_0[.bin]
厂商分区提供：   WIFI_RAM_CODE_6759
打包时已生成两个别名 → 请求可解析                        ✅
WMT_SOC.cfg 随固件一起安装                              ✅
```

## 7. 初始化入口

`Tools/fetch-vendor-wireless.sh` 往 `conn_drv_init.c` 追加：

```c
late_initcall(a3_connectivity_builtin_init);
```

它先检查 `mtk_wcn_get_consys_ic_ops() == NULL` —— 之前因为平台对象没编，这里一直为 NULL，
所以整个 WMT 初始化被静默跳过。**第 2 项的修复就是让这个检查第一次通过。**

## 8. WMT 接口兼容性 ✅

gen4m 侧调用 wmt_drv 的符号，全部在 MT6771 的 `wmt_drv/common_main/include/wmt_exp.h` 里：

```
mtk_wcn_wmt_ic_info_get          mtk_wcn_wmt_msgcb_reg
mtk_wcn_wmt_wlan_reg             mtk_wcn_wmt_msgcb_unreg
mtk_wcn_wmt_wlan_unreg           mtk_wcn_wmt_assert_timeout
mtk_wcn_wmt_wifi_fem_cfg_report  mtk_wcn_wmt_assert_keyword
```

**两代之间的 WMT 控制接口没有断裂** —— 这是移植前最大的担忧，已排除。

## 9. 设备侧日志判据

WMT 初始化与固件下载阶段，按源码里的字符串建立判据：

| 日志片段 | 含义 | 期望 |
|---|---|---|
| `ic info: ... (0x6771/...)` | WMT 读到 SoC 身份 | **必须是 0x6771**（之前是 0x6765） |
| `BF/AF get patch, pPatch(...)` | 从 `WMT_SOC.cfg` 加载 ROM patch | 指针非 0 |
| `ANT ram code <name>` | 请求的固件名 | `WIFI_RAM_CODE_soc1_0` |
| `get patch num from launcher = %d` | patch 数量 | > 0 |
| `firmware assert` / `NoAck trigger firmware assert` | 失败信号 | 不应出现 |
| `Regulator_get VCN* fail` | PMIC 稳压器缺失 | **预期出现**（厂商 DT 也没配） |

第一条是最重要的验收点：`ic info` 里出现 **0x6771** 就说明 mt6771 平台文件真正生效了。

## 10. 还在待办

- ⬜ `consys_emi_mpu_set_region_protection` 内部用的 EMI region 与 gen4m 侧 region 25 的对应关系
- ⬜ `wlan_drv_gen4m` 的 `gl_init.c` policy 补丁在 gen3 的 wmt_drv 环境下是否仍需保留（会保留，无副作用）
- ⬜ 整链一次完整构建 + 设备恢复后的实机验证

## 11. EMI MPU 空区域防护 ✅（已修）

这是**我们自己修好 `plat_priv.c` 之后才暴露出来的**风险：

```c
/* axi.c, axiAllocHifMem() —— 无任何条件判断 */
request_mem_region(gWifiRsvMemPhyBase, gWifiRsvMemSize, axi_name(pdev));
kalSetDrvEmiMpuProtection(gWifiRsvMemPhyBase, 0, gWifiRsvMemSize);
```

本机 `gWifiRsvMemPhyBase = 0`、`gWifiRsvMemSize = 0`（厂商 DTS 没有
`mediatek,wifi-reserve-memory`，见第 4 节），于是 `plat_priv.c` 里：

```c
region_info.start = emiPhyBase + offset            = 0;
region_info.end   = emiPhyBase + offset + size - 1 = 0xFFFFFFFF;
region_info.region = 29;
emi_mpu_set_protection(&region_info);   /* 保护整个 4GB 地址空间 */
```

**之前不会触发，只因为 `plat_priv.c` 根本没编**（weak 空桩打出
`EMI MPU function is not defined`）。现在它编进去了，这段就会真执行 ——
极可能导致开机挂死。

已在 `fetch-vendor-wireless.sh` 里插入防护：

```c
/* no reserved region: start/end would span the whole address space */
if (emiPhyBase == 0 || size == 0)
        return;
```

本地用真实的 `plat_priv.c` 验证过插入位置正确（紧跟函数左花括号之后，
内核 6.12 允许语句后声明）。

## 12. MT6771 的 EMI MPU region 分配（厂商对照）

| region | 用途 | 来源 |
|---|---|---|
| **26** | CONSYS share memory | `wmt_drv/common_main/platform/mt6771.c` 的 `consys_emi_mpu_set_region_protection()` |
| **25** | WiFi | `wlan_drv_gen3/.../plat/mt6771/plat_priv.c` |
| 24 | WiFi（gen4m donor 的 2 参数版本） | `wlan_drv_gen4m/.../plat/mt6765/plat_priv.c` → 已改 25 |
| 29 | WiFi（gen4m donor 的 3 参数版本，axi.c 走的） | 同上，**无 MT6771 依据** |

`wmt_drv` 自己的 region 26 来自 MT6771 原生代码 ✓，不需要我们改。
`axi.c` 走的 region 29 没有 MT6771 参照，但**加了空区域防护后不会再产生全空间保护**。

## 13. gen4m 的 EMI MPU 助手在 MT6771 上是错的（已置空）

`kalSetEmiMpuProtection(base, enable)` 用固定偏移：

```c
start = emiPhyBase + WIFI_EMI_MEM_OFFSET   /* 0x177000 */
end   = start + WIFI_EMI_MEM_SIZE - 1      /* 0xBD000 */
```

调用点是 `chips/common/fw_dl.c`（固件下载前后）、`gl_init.c`、`axi.c`，
参数都是 `gConEmiPhyBase`。

本机 `gConEmiPhyBase = 0xbfc00000`，consys 保留区只有 **2 MB**
（`0xbfc00000..0xbfdfffff`），而算出来的窗口是：

```
start = 0xc1370000
end   = 0xc142cfff          ← 完全在保留区之外
```

即**去保护一段无关的系统内存**，AP 会失去访问权。`fw_dl.c` 在每次固件下载都会调用，
所以第一次 WLAN 初始化就会触发。

**MT6771 的 `wmt_drv` 自己已经做对了**：

```c
/* common_main/platform/mt6771.c */
region_info.start = gConEmiPhyBase + SZ_1M/2 - SZ_64K;
region_info.end   = gConEmiPhyBase + gConEmiSize - 1;
region_info.region = 26;
```

所以把 gen4m 的助手置空，而不是去猜第二个窗口：

```c
void kalSetEmiMpuProtection(phys_addr_t emiPhyBase, bool enable)
{
	/* EMI MPU is handled by wmt_drv with the MT6771 ranges */
	return;
```

### plat_priv.c 的三处补丁（顺序执行，已在真实文件上验证）

| 位置 | 补丁 |
|---|---|
| `kalSetEmiMpuProtection` 开头 | `return;` —— 由 wmt_drv 接管 |
| 函数体内 `region_info.region = 24` | → `25`（MT6771 WiFi 区） |
| `kalSetDrvEmiMpuProtection` 开头 | `if (base == 0 \|\| size == 0) return;` —— 空区域防护 |

## 14. 缺少 wifi-reserve-memory 节点（已补）—— gen4m 的 HIF 会从物理地址 0 分配

`axiAllocRsvMem()` 把 `grMem.pucRsvMemBase` **直接当物理地址**用：

```c
prMem->pa = grMem.pucRsvMemBase + grMem.u4Offset;
prMem->va = ioremap_nocache(prMem->pa, u4Size);   /* base=0 → 从 PA 0 映射 */
grMem.u4Offset += u4Size;
```

而 `grMem.pucRsvMemBase = gWifiRsvMemPhyBase`，本机是 **0**（DTS 无
`mediatek,wifi-reserve-memory`，见第 4 节）。于是所有 TX/RX 描述符环、TX cmd、
RX data/event、MSDU 缓冲都从**物理地址 0** 开始 ioremap，DMA 会踩到那里 ——
固件下载不可能成功。

### 为什么厂商没这个问题

A3 厂商 BSP 用 **gen3**，HIF 内存分配方式不同，不需要这个节点。我们用的是 gen4m，
它按节点初始化 `gWifiRsvMemPhyBase`（`connectivity_build_in_adapter.c` 里
`reserve_memory_wifi_fn` 只认 `mediatek,wifi-reserve-memory`）。

### 已补进 DTS（patch 0005）

```dts
wifi-reserve-memory {
    compatible = "mediatek,wifi-reserve-memory";
    no-map;
    size = <0x00 0x300000>;        /* 3 MB */
    alignment = <0x00 0x1000000>;  /* 16 MB */
    alloc-ranges = <0x00 0x40000000 0x00 0x80000000>;
};
```

大小与对齐取自厂商 MT6765（`arch/arm64/boot/dts/mediatek/mt6765.dts`），因为同一个
gen4m 驱动就是对着那个布局写的。MT6765 那边 consys 是 4 MB、wifi 是 3 MB；本机
consys 只有 2 MB（厂商 DTS 如此），wifi 新增 3 MB。

**同时修正了 diff 的 hunk 头**：插入 20 行后 `@@ -1,323 +1,4622 @@` 必须变成
`+1,4642`，否则补丁应用会失败。

## 15. 初始化入口与 PPM 依赖 ✅

| 检查项 | 结果 |
|---|---|
| `wmt_drv/common_detect/drv_init/conn_drv_init.c` 路径 | 两棵树一致 ✓ |
| `do_connectivity_driver_init()` | `conn_drv_init.c:29` ✓ |
| `wmt_plat_get_soc_chipid()` | `common_main/platform/wmt_plat_alps.c` ✓ |
| `mtk_wcn_get_consys_ic_ops()` | `common_main/platform/*.c` ✓ |
| `WMT_DETECT_PR_INFO` | `common_detect/wmt_detect_pwr.c` ✓ |
| `kalBoostCpu` 的 PPM 符号 | #392 编译并链接成功（`plat_priv.o` 在日志里，内核构建成功）✓ |

初始化链路在符号层面完整。

## 16. 本轮次移植的完整改动清单

| # | 改动 | 位置 |
|---|---|---|
| 1 | `WIFI_SOURCE=mt6771`：整份 connectivity/include/btif 取自 MT6771 树 | `fetch-vendor-wireless.sh` |
| 2 | `wlan_drv_gen4m` 从 donor 覆盖，Makefile 由 gen3 改指 gen4m | 同上 |
| 3 | `MTK_PLATFORM=mt6771`，`WLAN_CHIP_ID=6765` 分开设置 | `build-kernel.sh` |
| 4 | `CONFIG_MTK_COMBO_CHIP='"CONSYS_6771"'` —— 让平台对象进编译列表 | 同上 |
| 5 | plat_priv.c 三处补丁（EMI 置空 / region 25 / 空区域防护） | `fetch-vendor-wireless.sh` |
| 6 | DTS 补 `wifi-reserve-memory` 3 MB | `patches/0005-*` |
| 7 | rootfs 不再安装 a3-boot-ok | `build-rootfs-uefi.sh` |

## 17. 待设备验证的判据（按顺序）

```
1. CC .../wmt_drv/common_main/platform/mt6771.o      ← 构建日志
2. ic info: ... (0x6771/...)                          ← dmesg，SoC 身份正确
3. BF/AF get patch, pPatch(...)                       ← ROM patch 加载
4. ANT ram code WIFI_RAM_CODE_soc1_0                  ← 固件请求
5. 不出现 firmware assert / NoAck trigger             ← 下载成功
6. wlan0 出现
```
