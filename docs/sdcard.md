# microSD（MSDC1）移植：七层问题与根因

> 状态：**已可用**。卡能被枚举、分区可挂载。
> eMMC HS400 未受影响（200 MHz / 8-bit / timing 10 / 顺序写 171 MB/s）。

## 一句话

microSD 一整天不工作，不是单一 bug，而是**七个独立缺陷叠在一起**，
每一个都会单独让它失效；而且前六个修好后症状只是"换一种错误"，
直到第七层（PMIC 的 VMCH 供电门控）才真正让卡上电。

## 硬件事实

| 项 | 值 |
|---|---|
| 控制器 | `msdc@11240000`（MSDC1），`compatible = "mediatek,msdc"` → `mt6771_compat` |
| 控制器窗口 | `reg = <0 0x11240000 0 0x10000>, <0 0x11e10000 0 0x1000>`（第二段是 msdc1_top）|
| 中断 | GIC SPI 78（`interrupts = <0 0x4e 8>`）|
| 引脚 | GPIO29 CLK / 30 DAT3 / 31 CMD / 32 DAT0 / 33 DAT2 / 34 DAT1，function 1 |
| 引脚所在 iocfg | **`iocfg_1 = 0x11E80000`**（`reg_bases` 下标 2）|
| 时钟 | `source` = 200 MHz（`MSDC30_CLKSRC_200MHZ`），`hclk` = 26 MHz |
| 供电 | `vmmc` = `ldo_vmch`（2.9–3.3 V），`vqmmc` = `ldo_vmc`（1.8–3.3 V）|
| 卡检测 | 厂商用 `cd-gpios = <&pio 3 0>`（GPIO3），主线无 pinctrl → 改用 `broken-cd` 轮询 |

## 七层根因（按修复顺序）

### 1. PMIC 型号错配：DTB 写 MT6357，芯片是 MT6358

**根因**：出厂 DTB 的 `mt6358-pmic` 节点 `compatible = "mediatek,mt6357"`，
而硅片是 MT6358。内核绑 `mt6357-regulator`，用 MT6357 的寄存器地址操作
MT6358 —— **每一次 regulator 写入都落在无关注册器上**。

证据（两代厂商源码 + 主板自身特征）：

| 来源 | 内容 |
|---|---|
| A3 8.1 `mt6771.dts:4242` | `#include "mt6358.dtsi"` |
| Android 10 `mt6358.dtsi:15` | `compatible = "mediatek,mt6358-pmic"` |
| 主板 DTB | 节点名 `mt6358-pmic`、容器 `mt6358regulator`、含 `buck_vproc11/vproc12/vgpu/vs2`（MT6357 没有）|
| 主线 `mt6397-core.c:434` | 匹配的是 **`mediatek,mt6358`**（无 `-pmic` 后缀）|

典型错位：`LDO_VMCH_CON0` MT6357 是 `0x1ac4`、MT6358 是 `0x1cd8`。
`regulator_enable()` 写 `0x1ac4` → regmap 成功 → **硬件没动** → 电压读回 0 mV。

**为什么还能开机**：`mt6357_regulator_probe()` **没有芯片 ID 校验**，静默绑定；
而 LK 已经把开机所需的轨上电了，错位写恰好无害。

**修复**：`Tools/fdt_merge.js` 的 `fixPmicModel()` 改 `compatible` 为
`mediatek,mt6358`，并保留厂商 `mt6358regulator` 容器、不再克隆。
逃生开关 `A3_PMIC_MT6357=1`。详见 `docs/pmic-mt6358.md`。

### 2. eMMC 的 top 块调参被套到 MSDC1 上

**根因**：`mt6771_compat.needs_top_base = true`，probe 无条件
`devm_platform_ioremap_resource(pdev, 1)`，于是 MSDC1 的 `0x11e10000`
（厂商独立的 `msdc1_top` 块）被当成 MSDC0 的 `EMMC_TOP_CONTROL/CMD`，
驱动往里写 `PAD_CMD_RD_RXDLY_SEL`、`PAD_DAT_RD_RXDLY_SEL`、`SDC_RX_ENH_EN`。

实测：`0x11E10000 = 0x0000A000`（bit13+bit15）、`0x11E10004 = 0x00000800`（bit11）。

但 `reg[1]` **不能简单删掉**（`mtk-sd.c:3531-3535`，缺了 probe 直接失败）。

**修复**：`kernel/6.18/patches/0004-a3-msdc1-skip-emmc-top.patch`
新增 `msdc_has_emmc_top()`，用**阻止列表**语义：只排除已知的 MSDC1 窗口
`0x11e10000`，其它（含 MSDC0 和所有别的 SoC）保持原行为。

### 3. 响应校验位没清（RSPCRCERR 的直接原因）

**根因**：vendor 对 MSDC1 执行 `msdc_set_check_endbit(host, 0)`
（`sd.c:988`，`host->id == 1` 时），清 `SDC_ADV_CFG0` 的
bit15 `INDEX_CHECK` 和 bit14 `ENDBIT_CHECK`。主线从不碰这两位。

**修复**：`0006-a3-msdc1-check-endbit.patch`，在 `msdc_init_hw()` 里
对 SD 主机清这两位，判据 `msdc_is_sd_host() = top_base && !top_base_is_emmc`。

实测修复后 `0x11240064` 从 `0x0018C000` → `0x00100000`（bit15/14 已清）。

### 4. SDIO / MMC 死探测

**根因**：`a3.dtb` 缺 `no-mmc`/`no-sdio`，`mmc_rescan_try_freq()` 先走
SDIO（CMD52/CMD5）和 MMC（CMD1）探测，纯 SD 卡不响应 →
`Card stuck being busy` / `error -22`。

厂商 `cust_mt6771_msdc.dtsi` 明确有这两个标志。

**修复**：`Tools/fdt_merge.js` 的 `wireMsdc1Sd()` 给 `msdc@11240000`
加 `no-mmc`、`no-sdio`（eMMC 节点不动）。

### 5. （假象）"CRC 全过"其实是校验位被关

第 3 层修好后，`msdc_track_cmd_data` 不再打印任何错误 —— 但这是**假象**：
该函数只在 `host->error != 0` 时打印，而 `INDEX_CHECK`/`ENDBIT_CHECK`
被关掉后，一个"没有结束位"的残帧不再报错。

`SDC_ADV_CFG0` 里有只读的响应回读字段（vendor `msdc_reg.h:627-629`）：

```c
SDC_ADV_CFG0_RESP_CRC    = bits [6:0]    /* 收到的 CRC7 */
SDC_ADV_CFG0_RESP_INDEX  = bits [12:7]   /* 收到的命令索引 */
SDC_ADV_CFG0_RESP_ENDBIT = bit 13        /* 收到的结束位 */
```

实测 `0x00100000` → **三个回读字段全 0 = 从未锁存到任何响应**。

### 6. `-95 / -22 / -84` 是尾随噪声，不是真错误

日志里的 `mmc1: error -95 whilst initialising SD card` 来自
`sd_ops.c:70`：CMD55 的 R1 响应缺 `R1_APP_CMD`(bit5) → `-EOPNOTSUPP`。

而 UHS-II 探测（`core.c:2302` → `sd_uhs2.c:1212`）也会返回 `-EOPNOTSUPP`。
这些错误码会随修复层层变化，**不能当根因**，只有
`msdc_track_cmd_data` 和寄存器回读是可信信号。

### 7. 【真正的根因】PMIC 的 VMCH 供电被卡检测 EINT 门控

**根因**：MT6358 寄存器 **`0x1d70` = `LDO_VMCH_EINT_SD_CFG`** 读数为 **`0x0001`**：

| 位 | 名称 | 值 |
|---|---|---|
| bit0 | `PMIC_RG_LDO_VMCH_SD_EN` | **1** |
| bit2 | `PMIC_RG_LDO_VMCH_SD_POL` | 0 |

`SD_EN=1` 表示 **VMCH 的供电路径由卡检测 EINT 硬件门控** —— 只有 EINT 报
"卡在位"才给卡槽供电。

本移植因为主线没有 mt6771 pinctrl 驱动、`cd-gpios` 会永久 `-EPROBE_DEFER`，
移除了 `cd-gpios` 改用 `broken-cd` 轮询 → **EINT 永远收不到信号 → 门永不开**。

于是：LDO 输出 3.3 V（`regulator_summary` 显示 `vmch 3300mV`、use 计数在 0/1 跳，
说明 rescan 在跑）、但 **电压从未到达卡槽** → 卡完全无电 → 不回话 →
`SDC_RESP0`(0x11240040) 恒 0。

vendor 驱动（`msdc_cust.c:344-359`）之所以设 1，是因为它有 `cd_gpio` 走 EINT，
为的是拔卡时硬件 fast-off。

**修复**：`0008-a3-msdc1-vmch-sd-en.patch`
- 从节点的 `vmmc-supply` 反查 regmap：`ldo_vmch` → `mt6358regulator` →
  `mt6358-pmic` → `of_find_device_by_node()` → 父设备（pwrap）的 regmap
- read-modify-write `0x1d70`，**只清 bit0 SD_EN**（保留 SD_POL 和其它位）
- 限定 `msdc_is_sd_host(host)`
- 逃生口 `mtk_sd.a3_vmch_sd_en=-2`（不写）/ `=1`（复现旧状态）

SD_EN=0 不是自创值：vendor 自己在**掉电分支**写的就是它
（`else { udelay(1500); ...(SD_EN, 0); }`）—— 关掉门控，VMCH 只听 LDO enable，
这是轮询检测唯一能工作的形态。

## 被推翻的假设（重要，避免重走）

排查过程中有**四个假设**被实机数据逐一推翻，每个当时都"有证据"：

| 假设 | 实机结果 | 为什么会误判 |
|---|---|---|
| 引脚没有复用 | ❌ 6 个脚 `mode=1`（MSDC1）| pinctrl MODE 偏移算错：应为 `0x300 + (pin/8)*0x10`、字段 `(pin%8)*4`，误用 `0x300 + pin*0x10` → 读到地址空洞里的 0 |
| MSDC1 时钟门控关着 | ❌ `STA1`(0x10001094) bit4/16 = 0（开着）| **读错寄存器**：MSDC1 的门在 STA1/STA3，不在 STA0(0x10001090) |
| pad 的 IES 关闭 | ❌ `0x11E80000 = 0xFFFF` 全开 | pad bank 写错：应为 `iocfg_1 = 0x11E80000`（`reg_bases` 下标 2），误用 `0x11E70000`（下标 3，属于 pin 35–49）|
| top 块调参是根因 | ⚠️ 位确实被置上，但**不是根因** | 真正根因在 PMIC 侧，MSDC 侧的修复只是必要非充分 |

**核心教训**：地址错的时候，读回来的数据是**自洽的**，会一路支持错误结论。
每次读硬件寄存器前，必须先用厂商源码交叉验证**地址本身**
（`i_base` 是 `reg_bases` 的数组下标；`PIN_FIELD` 的 offset 是
`s_addr + x_addrs*(bits/32)`）。

## 验证命令

```sh
# 1) 卡是否被枚举
lsblk | grep mmcblk1
cat /sys/class/mmc_host/mmc1/mmc1:*/name

# 2) VMCH 门控是否已清（应为 0000，原值 0001）
cat /sys/kernel/debug/regmap/1000d000.pwrap/registers | grep -E "^1d70:"

# 3) 驱动打印
journalctl -k -b0 --no-pager | grep -i "VMCH_SD_CFG"
journalctl -k -b0 --no-pager | grep -iE "mmc1" | tail -10

# 4) 响应是否真的收到
busybox devmem 0x11240040      # SDC_RESP0，非 0 说明有响应
busybox devmem 0x11240064      # SDC_ADV_CFG0 回读字段

# 5) 卡对象属性
cat /sys/class/mmc_host/mmc1/mmc1:*/type    # 应为 SD
cat /sys/class/mmc_host/mmc1/mmc1:*/cid
```

期望日志：

```
A3: MT6358 VMCH_SD_CFG 0x1d70: 0x0001 -> 0x0000 (SD_EN 1->0, SD_POL 0, polled detect 1, ...)
mmc1: new high speed SD card
mmcblk1: mmc1:0001 XXXXXX 58.6 GiB
```

## eMMC 未受影响的验证

所有新代码都用 `msdc_is_sd_host()` / `msdc_has_emmc_top()` 双向限定：

| 补丁 | 对 MSDC0 的影响 |
|---|---|
| `0004` `msdc_has_emmc_top()` | eMMC 返回 true → 走原 top 块路径，行为不变 |
| `0006` `msdc_is_sd_host()` | eMMC 返回 false → 不清 `SDC_ADV_CFG0` |
| `0008` `msdc_a3_vmch_sd_en()` | eMMC 返回 false → 不写 PMIC |

实测：`/sys/kernel/debug/mmc0/ios` → `timing spec: 10 (mmc HS400)`、
`clock: 200000000 Hz`、`bus width: 3 (8 bits)`、`signal voltage: 1 (1.80 V)`；
47 个分区 + `boot0/boot1/rpmb` 齐全；顺序写 171 MB/s。

## 相关文档

- `docs/pmic-mt6358.md` —— PMIC 型号错配（第 1 层）的完整分析
- `docs/emmc-timing.md` —— eMMC HS400 移植
- 补丁：`kernel/6.18/patches/0004`、`0006`、`0008`
