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


## 7. CONSYS 电源为什么没打开（2026-12-02 定位）

`systemctl start a3-wifi` 失败，内核日志里这三行是根：

```
[WMT-CONSYS-HW][E]consys_pmic_get_from_dts(396):Regulator_get VCN_1V8 fail
[WMT-CONSYS-HW][E]consys_pmic_get_from_dts(401):Regulator_get VCN_2V8 fail
[WMT-CONSYS-HW][E]consys_pmic_get_from_dts(406):Regulator_get VCN33 fail
```

`mt6771.c:386` 的 `consys_pmic_get_from_dts()` 三个 `devm_regulator_get()` 全部返回
`-ENODEV`，`reg_VCN18/28/33` 都成了 NULL。而 `consys_hw_vcn18_ctrl()` 和
`consys_hw_vcn28_ctrl()` 里每个 `regulator_enable()` 都包在 `if (reg_X)` 里：

```c
if (reg_VCN18) {
        regulator_set_voltage(reg_VCN18, 1800000, 1800000);
        if (regulator_enable(reg_VCN18)) ...
}
```

**所以 CONSYS 的 1.8 V / 2.8 V / 3.3 V 从头到尾一次都没被使能过**，固件在缺电状态下跑起来。

### 为什么取不到

`devm_regulator_get()` 走 `regulator_of_get_init_node()`
（`drivers/regulator/of_regulator.c:478-518`）：

```c
if (desc->regulators_node)
        search = of_get_child_by_name(dev->of_node, desc->regulators_node);
...
for_each_available_child_of_node(search, child) {
        name = of_get_property(child, "regulator-compatible", NULL);
        if (!name) name = child->name;              /* 没有该属性就用节点名 */
        if (!strcmp(desc->of_match, name)) return child;
}
```

`mt6357-regulator.c` 声明的 `regulators_node = "regulators"`，`of_match` 全部用连字符：
`"ldo-vcn18"`、`"ldo-vcn28"`、`"ldo-vcn33-wifi"`（:360-362、:397-398）。

而我们启动的 DTB 里是什么：LK 的 vendor 树把它写成厂商驱动的形状，
`mt6358regulator` 容器 + 下划线子节点：

| LK / vendor 写法 | mainline 要求 |
|---|---|
| 容器 `mt6358regulator` | 容器 `regulators` |
| `ldo_vcn18` | `ldo-vcn18` |
| `ldo_vcn28` | `ldo-vcn28` |
| `ldo_vcn33_wifi`（且无 compatible） | `ldo-vcn33-wifi` |

**容器名和子节点名一个都对不上**，所以每次查找都失败。

补充事实：基线 blob（`a3-v186-tgpio.dtb`）里 `mt6358-pmic` 下**完全没有子节点**，
这些 regulator 节点全部来自 LK 的 `lk-vendor.dtb`，经 `Tools/fdt_merge.js` 并进来的。

### 修法

`Tools/fdt_merge.js` 的 `wireConsys()` 现在会：

1. 在 `mt6358-pmic` 下建 `regulators` 容器
2. 把 LK 的 `ldo_vcn18` / `ldo_vcn28` / `ldo_vcn33_wifi` **克隆**成
   `ldo-vcn18` / `ldo-vcn28` / `ldo-vcn33-wifi`，保留原 phandle
   （树里别处已经在引用这些 phandle），并去掉 `compatible = "regulator-fixed"`
   —— 留着会让 fixed-regulator 驱动抢先认领，而不是 mt6357-regulator
3. 只**删掉**被克隆的那 3 个 vendor 节点（`ldo_vcn18` / `ldo_vcn28` /
   `ldo_vcn33_wifi`），**保留** `mt6358regulator` 容器和其余 39 个子节点
4. 把 consys 的三个 supply 指向新节点

第 3 步是必须的：新旧节点 phandle 相同，重复的 phandle 会让
`of_find_node_by_phandle()` 返回先遍历到的那个（旧的），等于没修。

但**不能整棵删**。`mt6358regulator` 下另外 39 个子节点（`ldo_vemc`、`ldo_vmch`、
`ldo_vmc`、各个 buck）在 mainline 里没有对应节点，而树里别处还在按 phandle 引用它们：

```
msdc@11240000    vmmc-supply  -> ldo_vmch  (0x1c)
msdc@11240000    vqmmc-supply -> ldo_vmc   (0x1d)
ufshci@11270000  vcc-supply   -> ldo_vemc  (0x14)
```

整棵删会让这三处悬空，SD 卡和 UFS 拿不到电源。第一版就是这么写的，本地检查发现后改成精确删除。

### 本地验证

```
regulators 子节点: 3
   ldo-vcn18          ph=0x79
   ldo-vcn28          ph=0x7c
   ldo-vcn33-wifi     ph=0x89
旧的 mt6358regulator 还在吗: 已移除 ✓
consys supplies 解析:
   vcn18-supply -> //pwrap@1000d000/mt6358-pmic/regulators/ldo-vcn18 ✓
   vcn28-supply -> //pwrap@1000d000/mt6358-pmic/regulators/ldo-vcn28 ✓
   vcn33-supply -> //pwrap@1000d000/mt6358-pmic/regulators/ldo-vcn33-wifi ✓
```

幂等性：二次 merge 后仍是 3 个节点，旧容器不再出现。

`a3-stock.dtb`（`NO_CONSYS_WIRING=1`）不受影响：没有 `regulators` 容器、旧容器保留、
consys 的 supply 数为 0。

### 上机后怎么确认

```sh
journalctl -k -b --no-pager | grep -E "Regulator_get|VCN|consys_pmic"
```

修好之后这三条 `Regulator_get ... fail` **应该消失**。然后看：

```sh
journalctl -k -b --no-pager | grep -E "WMT-IC|WMT-CORE" | head -40
```

如果 ROM patch 下载不再中途失败（不再出现
`read WMT_PATCH_EVT length(5, 0) fail(-1)` 和 `patch dwn:-1 frag(314, 94) fail`），
说明电源确实是那个原因。

### 8.1 引入的回归：重启卡在 `vcn28: disabling`

第 7 节的修复把 `ldo_vcn18` / `ldo_vcn28` / `ldo_vcn33_wifi` 从 `regulator-fixed`
的假节点变成了真正的 MT6357 LDO。副作用是重启卡死，屏幕停在：

```
vcn28: disabling
```

这条日志来自 `drivers/regulator/core.c:6514` 的 `regulator_late_cleanup()`——
**启动末期**（不是关机），内核检查所有"没人用"的 regulator 并把它们关掉：

```c
static int regulator_late_cleanup(struct device *dev, void *data)
{
	struct regulation_constraints *c = rdev->constraints;

	if (c && c->always_on)
		return 0;                              /* always_on 直接跳过 */
	...
	if (_regulator_is_enabled(rdev) <= 0)
		goto unlock;
	if (have_full_constraints()) {
		rdev_info(rdev, "disabling\n");        /* ← 卡在这条之后 */
		ret = _regulator_do_disable(rdev);     /* ← 写 PMIC，卡住 */
```

#### 为什么 stock 不会卡

厂商 `mt6357.dtsi:102-115` 把这两个写成了固定轨：

```dts
mt_pmic_vcn28_ldo_reg: ldo_vcn28 {
	compatible = "regulator-fixed";     /* ← 没有开关能力 */
	regulator-name = "vcn28";
	...
};
mt_pmic_vcn18_ldo_reg: ldo_vcn18 {
	compatible = "regulator-fixed";
	...
};
```

`regulator-fixed` 在没有 GPIO 的情况下不具备 `REGULATOR_CHANGE_STATUS`，
所以厂商驱动里的 `regulator_disable(reg_VCN28)` 是**空操作**，永远不写 PMIC。

而 `ldo_vcn33_bt` / `ldo_vcn33_wifi` 在厂商树里**没有** compatible，是真正可开关的 LDO。

上一版把 compatible 去掉了、也没加 `always_on`，于是 vcn28 成了可开关的真 LDO，
启动末期清理真的去写 PMIC → 卡住 → 系统停在半启动状态 → **USB gadget 还在枚举
（RNDIS 可见），但用户态服务全没起来，ECM 自然永远不会出现**。

这就解释了"只看到 USB 设备、看不到 ECM 网口"：不是 USB 的问题，是启动没走完。

#### 修法

给三个克隆节点加 `regulator-always-on`：

```js
if (!node.props.some(([n]) => n === "regulator-always-on"))
        node.props.push(["regulator-always-on", Buffer.alloc(0)]);
```

效果：

- `regulator_late_cleanup()` 在 `if (c && c->always_on) return 0;` 处直接返回，
  不再写 PMIC —— 启动不再卡
- consumer 调 `regulator_disable()` 时，最后一个用户的关闭被跳过
  （`core.c:3057` 的 `!rdev->constraints->always_on` 条件），也不报错

对 vcn18 / vcn28 来说这**完全等于厂商语义**（厂商就是 fixed rail）。
对 vcn33-wifi 是唯一的小偏离：厂商把它做成了可开关 LDO，我们保持常开，
因为消费它的 `wmt_drv` 模块在 `late_initcall` 之后才加载，
清理阶段 `use_count` 为 0，同样会走到那段会卡的 PMIC 写入。

#### 验证

```
regulators children: 3
  ldo-vcn18        phandle,regulator-always-on,regulator-enable-ramp-delay,...
  ldo-vcn28        phandle,regulator-always-on,regulator-enable-ramp-delay,...
  ldo-vcn33-wifi   phandle,regulator-always-on,regulator-enable-ramp-delay,...

reserved-memory: OK all 26 nodes identical
2nd merge: idempotent, always-on count 3
stock tree: no regulators container, 42 vendor children intact, 0 consys supplies
dangling refs: none
```

### 8.2 上机验证（2026-12-02）

`22879b6` 刷入后**可以正常开机**。现象：通电后屏幕黑一段时间，随后进入系统。

黑屏是已知且预期的，不是卡死：

> `SYSFB`, `SYSFB_SIMPLEFB`, `DRM_SIMPLEDRM` —— without an fbdev driver nothing can
> be printed to the panel, so a booting kernel looks like a hang
> —— `docs/kernel-6.18.md`

面板要等 DRM 面板驱动绑定后才有输出，在那之前屏幕上什么都没有。所以判断真机是否
卡死只能看**串口**或**网络能不能通**，不能看屏幕。

对照关系：

| 版本 | 结果 |
|---|---|
| `a0c6abc` / `c65c769` | 真卡死：停在 `regulator_late_cleanup()` 打印 `vcn28: disabling` 之后，启动永远走不完 |
| `22879b6` | 正常启动（黑屏后进系统）|

两者现象相似（都是黑屏），但 `a0c6abc` 是启动流程根本没结束，`22879b6` 是会进系统的。
区分方法只有等足够久 + 看能否联网/串口有输出。

## 8. 进展记录（2026-12-03）

### 已解决：ROM 补丁下载

`WMT_PATCH_FRAG_LAST` 在这颗 ROM 上是 **0x2**，不是厂商代码里的 `0x3`。
flag=3 被芯片当作非法值拒绝并触发 assert，所以最后一个分片永远没有被确认。
改成 0x2 之后两个补丁都完整下载（`patch dwn:0 frag(315,94) ok` / `frag(230,306) ok`），
`init_table_3`（WMT reset）随之通过。

### 已定位：wlan probe 进不去的两道门

1. `opfunc_wlan_probe` 只实现了 SDIO 分支，BTIF 直接落到 `else` 报
   `not implemented yet hifType: 0x2`。厂商有一个 BTIF 分支：保持 BT 在 BTIF，
   临时切 SDIO 给 SDIO2 槽上电再调用 probe。移植后该错误消失。

2. **wlan 驱动的所有 DBGLOG 原本被编译掉了**：`include/debug.h:38` 是
   `#define DBG_DISABLE_ALL_LOG 1`，于是 `DBGLOG(...)` 全部展开成
   `do { } while (false)`。这就是 probe 返回 -1 却一条日志都没有的原因——
   那些错误字符串从来没进过二进制。改成 0 之后驱动才具备"说话"的能力，
   日志量由 `/proc/net/wlan/dbgLevel` 控制（写 `0xff:0x3` 开全部模块 TRACE）。

### 当前卡点

`wlanProbe()` 已经走过 `glBusInit()` / `wlanNetCreate()` / `glBusSetIrq()`
（`gl_init.c:2269` 的 `update_driver_loaded_status(0)` 在它们之后），
之后返回 -1。具体原因等 DBGLOG 打开后的日志。

### 已确认但非致命的差异

- 实际启动的 DTB（由 `fdt_merge.js` 从厂商 blob 合并）里 wifi 节点的
  `clocks = <&topckgen 78>` 是厂商旧编号，主线不认，内核报
  `of_clk_hw_onecell_get: invalid index 78`。驱动里该错误的
  `return PTR_ERR(...)` 被注释掉了，所以不影响 probe。
  主线 DTS 写的正确值是 `<&infracfg CLK_INFRA_CQ_DMA>`。
- wifi 节点的 `reg`（4 段）与 `interrupts`（2 个 SPI）与实际 DTB 完全一致，不是失败原因。

## 9. NVRAM（校准数据）在 nvdata 分区（2026-12-03）

驱动按路径读两份数据（`os/linux/platform.c:55-56`）：

```
/mnt/vendor/nvdata/APCFG/APRDEB/WIFI
/mnt/vendor/nvdata/APCFG/APRDEB/WIFI_CUSTOM
```

读不到时只打印 `[wlan]glLoadNvram:(INIT WARN) Nvram not available` 然后用默认值继续
（`gl_init.c:752-803`）。这两份数据在 **p13 `nvdata`**（ext4）里，不在 `vendor` 分区——
`vendor.img` 的 `/firmware` 只有四个固件文件。

本机实测提取到的 `WIFI`（1026 字节，格式见 `include/CFG_Wifi_File.h:250`）：

```
偏移 0   u2Part1OwnVersion  = 0x0107
偏移 4   aucMacAddress      = 7c:6b:9c:ae:b0:d9
偏移 10  aucCountryCode     = 00 00
末尾     ���验和 aa 5e
```

`BT_Addr` 是 `7c:6b:9c:ae:b0:d8`（比 WiFi MAC 小 1），蓝牙工作需要时也从同一目录取。

`a3-wifi.service` 因此在加载模块之前把该分区只读挂到 `/mnt/vendor/nvdata`：
不依赖 `by-partlabel`（sysinit 阶段 udev 可能还没建好符号链接），而是遍历
`/dev/mmcblk*p13` 逐个尝试挂载，直到出现 `APCFG/APRDEB/WIFI` 为止——设备名在这台
机器上会在 mmcblk0/mmcblk1 之间变化，写死不可靠。挂载失败不阻塞启动，服务日志会说明
是 "nvdata mounted, WIFI nvram present" 还是 "no APCFG/APRDEB/WIFI mounted"。

## 10. NVRAM 直接打进固件目录（2026-12-03）

第 9 节的做法（启动时挂 `nvdata` 分区）能用但没必要。改为把校准数据作为普通固件文件打包：

| 项 | 值 |
|---|---|
| 源 | `nvdata` 分区（p13）的 `/APCFG/APRDEB/WIFI`，取前 1024 字节 |
| 仓库内 | `Platform/OPPO/A3Pkg/Firmware/WIFI_NVRAM` |
| 安装后 | `/lib/firmware/WIFI_NVRAM` |
| 驱动读取路径 | 设备树 `wifi@180f0000` 的 `mediatek,nvram-file` 属性 |

为什么是 1024 字节：`CFG_SUPPORT_PCC = 1`（`include/config.h:880`）时 `EXTEND_NVRAM_SIZE = 1024`，
`CFG_Wifi_File.h:342` 的编译期断言就是 `sizeof(WIFI_CFG_PARAM_STRUCT) == 1024`。
分区里的文件是 1026 字节（两条 512 字节记录 + 2 字节校验），所以取**前 1024 字节**。
偏移 0 版本 `0x0107`、偏移 4 MAC。

之前误按 512 打包，设备日志直接指出：
`[A3] /lib/firmware/WIFI_NVRAM: read 512 of 1024 bytes` → 被拒。

内核侧 `kalNvramLoadFromFile(dt_path, buf, len)`（`platform.c`）按顺序尝试：
设备树属性 → `/mnt/vendor/nvdata/APCFG/APRDEB/WIFI` → `/lib/firmware/WIFI_NVRAM`。
`glLoadNvram()` 在 `fgNvramAvailable == 0` 时调用它。

> **注意**：`WIFI_NVRAM` 里有本机 MAC（`7c:6b:9c:ae:b0:d9`）和工厂发射功率表，
> 是**单机数据**。做给其他机器的镜像时必须替换：从目标机的 nvdata 分区取
> 前 512 字节覆盖该文件即可：

```sh
mkdir -p /mnt/nv && mount -o ro /dev/mmcblk1p13 /mnt/nv
head -c 512 /mnt/nv/APCFG/APRDEB/WIFI > Platform/OPPO/A3Pkg/Firmware/WIFI_NVRAM
```

为什么不用用户态那条路：`/dev/wmtWifi` 的 `WR-BUF:NVRAM` 协议在这里不可用——
handler 收到正确长度后从 `copy_from_user` 返回 `-EINVAL`，写操作得到 `-ENOTSUPP(524)`，
`fgNvramAvailable` 始终为 0。

## 11. ROMv4 补丁从来没被应用（2026-12-03）

### 现象

`section-config seq=1/2 status=0`、`WIFI_START override=1 addr=0x000a5800 seq=3 status=0`
全部正常，但固件就是不跑：`WCIR=0x00100788`（bit20 `POR_INDICATOR` 置位、bit21
`WLAN_READY` 清零）。

### 用 devmem 定位

```sh
busybox devmem 0xbfc78000 32     # 补丁 1_1 正文应该在 EMI+0x78000
busybox devmem 0x18070160 32     # cpupcr
```

实测：

```
0xbfc78000 = 0x000081CC        (应为 0x60500096)
0x18070160 = 0x00001170        (两次读相同 = MCU 不动)
```

`0x000081CC` 正好是补丁文件**偏移 28** 处的 `u4PatchVer` —— 说明内核把
**头部当成正文**发出去了。`cpupcr` 停在 `0x1170` 与参考移植项目
（t1100-ubuntu §66.1）记录的"MCU 仍在 ROM"完全一致。

### 根因：两个长度都错

`mtk_wcn_soc_patch_dwn()` 用 `sizeof(WMT_PATCH)`（**28 字节**）剥头，但这类文件是：

| 区段 | 长度 | 内容 |
|---|---|---|
| `struct wmt_rom_patch` | **48** | DateTime[16] + PLat[4] + HwVer + SwVer + **u4PatchAddr** + u4PatchType + **u4CRC[4]** |
| 校验 | **2** | `7f ff` |
| 正文 | 余下 | `96 00 50 60 80 08 5c f0 ...` |

48 + 2 = **50** 才是正文起点。厂商代码对 `0x6765/0x3967/0x6761` 会额外
`pPatchBuf += BCNT_PATCH_BUF_CHECKSUM`，`0x0788` 不在那份列表里，所以两处都要补。

### 修复

`mtk_wcn_soc_patch_dwn()` 里按芯片选择头长度，并打印实际跳过量和正文首字：

```c
if (wmt_ic_ops_soc.icId == 0x0788)
        hdrLen = osal_sizeof(struct wmt_rom_patch) + BCNT_PATCH_BUF_CHECKSUM;  /* 48 + 2 */
else
        hdrLen = osal_sizeof(WMT_PATCH);
...
WMT_INFO_FUNC("[A3] patch %d: skipping %u header bytes, body %u bytes, first body word 0x%08x\n",
              index, hdrLen, patchSize - hdrLen, *(UINT32 *)(pPatchBuf + hdrLen));
```

### 验证方法（下次开机）

```sh
busybox devmem 0xbfc78000 32     # 期望 0x60500096
busybox devmem 0x18070160 32; sleep 1; busybox devmem 0x18070160 32   # 期望两次不同
```

补丁真正生效后，`WIFI_START` 之后固件才会开始执行，`WLAN_READY` 才可能置起。
