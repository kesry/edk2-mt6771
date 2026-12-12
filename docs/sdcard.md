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

## UEFI 侧：`Mt6771SdHostDxe`

> 状态：**代码已就位，待真机验证**。第一版是单块 CMD17/CMD24，
> 多块 CMD18/CMD25、高速模式（CMD6）、UHS 留到第二版。

### 为什么 Linux 的修复不会自动出现在 UEFI 里

UEFI 固件里既没有 `mtk-sd.c`，也没有内核的 regulator/mmc 框架，所以上面七层
根因里**有三层必须在 UEFI 里重做**，剩下四层属于 Linux 绑定/探测，不适用：

| 层 | Linux 侧补丁 | UEFI 侧对应处理 |
|---|---|---|
| 1 PMIC 型号错配 | `Tools/fdt_merge.js:fixPmicModel()` 改 DTB | **适用**：固件用 `PmicWrapperDxe` 的 pwrap 直接读写 MT6358 寄存器，不经 DTB、不经 `mt6357-regulator`，所以这一层天然不存在 |
| 2 top 块被当成 eMMC TOP | `0004` | **必须重做**：不写 `0x11e10000`，只读（`PcdA3Msdc1TopMmioRegBase` 仅用于日志）|
| 3 响应校验位没清 | `0006` | **必须重做**：`SDC_ADV_CFG0` bit15/bit14 清零（`Mt6771SdHostDxe.c` `SdHostInit()`）|
| 4 SDIO / MMC 死探测 | `Tools/fdt_merge.js:wireMsdc1Sd()` | 不适用：UEFI 里没有自动探测，SD 驱动只走 SD 命令序列 |
| 5 "CRC 全过"是假象 | 无（诊断结论） | 不适用：UEFI 侧直接看 `MSDC_INT` |
| 6 尾随错误码 | 无（诊断结论） | 不适用 |
| 7 VMCH 被卡检测 EINT 门控 | `0008` | **必须重做**：写 MT6358 `0x1d70` bit0 = 0（见下）|

### 为什么是独立模块，不是给 eMMC 驱动加第二个实例

`Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771SdHostDxe/`（`.c` / `.h` / `.inf`），
`Mt6771MmcHostDxe.c` **一行未改**。

- 硬约束是 eMMC 启动路径不能动。`Mt6771MmcHostDxe` 的全部状态是文件级
  `STATIC`（`mHost` / `mBlkMedia` / `mBlkIo` / trace 缓冲），改成实例数组等于
  重写它的 ~1200 行，而本机没有 EDK2 工具链，这种重构无法在本机验证。
- 识别流程本来就不共用：eMMC 是 CMD1/CMD8-EXT_CSD/CMD6-SWITCH/8-bit，
  SD 是 CMD8-SEND_IF_COND/ACMD41/CMD2/CMD3/CMD9/CMD7/ACMD51/ACMD6/4-bit。
  共用的只有 MSDC 寄存器访问层，已按原样抄过来（注释里逐条标了出处），
  但参数化到本模块自己的主机状态上。

另外，这个模块**不安装** `EFI_MMC_HOST_PROTOCOL`：`MmcDxe` 本来就不在
`a3.fdf` 里（它的 BlockIo 在这块控制器上 `Media->LastBlock` 恒为 0），
SD 侧直接发 `EFI_BLOCK_IO_PROTOCOL` 就够了。

### 初始化序列（每条命令的依据）

400 kHz / 1-bit 起步，`SdHostInit()` → `SdProbeCardPresent()` → `SdCardIdentify()`：

| 步 | 命令 | 作用 / 依据 |
|---|---|---|
| — | `MSDC_CFG` = MODE+PIO | eMMC 驱动同款：只用 PIO |
| — | `SDC_CFG` 清 SDIO/SDIOIDE | `msdc@11240000` 在 DTS 里带 `no-sdio`（`0005`），不能声明成 SDIO 主机 |
| — | `SDC_ADV_CFG0` 清 bit15/14 | 层 3；不清则每个 R1 都被报成 CRC/IDX 错 |
| 0 | CMD0 | 广播复位，把 LK 可能已经识别过的卡打回 idle（否则 RCA 不匹配等于空槽）|
| 1 | CMD55（探测）| 无卡时只要 ~150 ms（3×50 ms）就放弃，不拖慢 eMMC 启动 |
| 2 | CMD8 arg=0x1AA | v2.0 卡的电压/回显校验（R7）；超时= v1.x 卡，合法 |
| 3 | CMD55+ACMD41 | OCR（R3）轮询，最多 1 s（规范上限）；bit31=ready，bit30=CCS（SDHC/SDXC，按块寻址）|
| 4 | CMD2 | ALL_SEND_CID（R2，128 bit）|
| 5 | CMD3 | SEND_RELATIVE_ADDR（R6）→ RCA = resp[31:16] |
| 6 | CMD9 | SEND_CSD（R2）→ 容量 / 写保护位 |
| 7 | CMD7 | SELECT_CARD（R1b：DAT0 上有 busy）|
| 8 | CMD16 | SET_BLOCKLEN = 512（SDSC 需要，SDHC 忽略）|
| 9 | CMD55+ACMD51 | 读 8 字节 SCR → `SD_BUS_WIDTHS` bit2 是否支持 4-bit、`SD_SPEC` |

之后 `SdSelectBusTiming()` 按 **4-bit/25 MHz → 1-bit/25 MHz → 1-bit/400 kHz**
逐级下降，每一级都用一次 CMD17 读 LBA0 验证（CMD+DAT0-3+CRC 全走一遍），
失败就复位控制器、回到慢速再试。选最高可用档。

### 供电门控（层 7，UEFI 版）

内核是从 `vmmc-supply` 反查 regmap 拿到 pwrap 的；UEFI 里更直接：
`PmicWrapperDxe` 已经导出了 `gMediaTekPmicWrapperProtocolGuid`
（`MTK_PWRAP{Read16,Write16}`，16 位 WACS2，PMIC 地址按 2 步进）。
`MT6358PmicDxe.c` 就是用它读写 MT6358 的，所以 SD 驱动也用它：

```
读 0x1d70 → 清 bit0(SD_EN) → 写回 → 再读确认     (位定义见 patch 0008)
再确认 LDO_VMCH_CON0(0x1cd8)/LDO_VMC_CON0(0x1cc4) 的 bit0(SW_OP_EN)=1
   —— 只 RMW 这一位，VOSEL 在 ANA_CON0(0x1e48/0x1e4c) 里，不会被碰
最后把 0x1ce6/0x1cd2 的 bit15(STA) 和 ANA_CON0 的 VOSEL 打进 DEBUG 日志
```

顺序是 **先开门控、等 5 ms、再初始化控制器/发命令**：LK 很可能整个 boot
都把 VMCH 门在 EINT 后面，卡一直没电。

> 待真机确认：LK 有没有把 `LDO_VMCH` / `LDO_VMC` 的 SW_OP_EN 打开。
> 上表第二步就是为此兜底（只在为 0 时置 1）。若仍有问题，先看 DEBUG 日志里
> `VMCH sta=` / `vosel=` 两行（`vosel` 期望 0x05=3.3 V、0x02=2.9 V、0x03=3.0 V）。

### 时钟 / 总线宽度 / 引脚

| 项 | 处理 | 来源 |
|---|---|---|
| 时钟门控 | `INFRA_AO(0x10001000)+0x88` 写 `BIT4|BIT16`（MSDC1_CG / MSDC1_SCK），然后读 `+0x94` 打日志 | eMMC 驱动同款寄存器；位号按 vendor `clk-mt6771.c` 的 `GATE_INFRA1` 分组（MSDC0 是 bit2/bit6）|
| 源时钟 | 200 MHz（`MSDC30_CLKSRC_200MHZ`），`PcdA3Msdc1SourceClockHz` | vendor LK DTB `msdc@11240000` 的 `max-frequency=0xbebc200`；主线树 `clk_msdc30 = <0xbebc200>`（`0005:940-978`）|
| 分频 | `source/(4*(div+1))`，400 kHz → div=124；25 MHz → div=2 | 与 eMMC 驱动同一套算术 |
| 总线宽度 | 4-bit（`SDC_CFG` bit16 写 1 + ACMD6 arg=2）；SCR 说不支持就留 1-bit | 卡 SCR；DTS `bus-width=<4>` |
| 引脚复用 | **不动**。GPIO29..34 已经是 MSDC1 功能（mode=1）| 见上文"被推翻的假设"表；eMMC 驱动同样不碰 pad |
| top 块 | **不写**，只在 DEBUG 日志里读 `0x11e10000/0x11e10004` | 层 2 |

`MSDC_PATCH_BIT*` 也不写（和 eMMC 驱动的策略一致：LK 已经调过的不覆盖）。

### 容量：只信 CSD，不做真伪检测

`Media->LastBlock` 来自卡自己的 CSD，本驱动不判断卡是不是扩容卡、也不裁剪
容量——那是卡的问题，不是驱动的问题，正品卡上同一份代码必须原样工作。

| CSD 结构 | 算法 | 寻址 |
|---|---|---|
| v1.0（`CSD_STRUCTURE=0`，SDSC）| `(C_SIZE+1) × 2^(C_SIZE_MULT+2) × 2^READ_BL_LEN` 字节 | **字节地址**：CMD17/CMD24 的 arg = LBA×512 |
| v2.0（`=1`，SDHC/SDXC）| `(C_SIZE+1) × 512 KiB` | **块地址**：arg = LBA |

CSD 位定义：`CSD_STRUCTURE[127:126]`、v1 的 `C_SIZE[73:62]`/`C_SIZE_MULT[49:47]`/
`READ_BL_LEN[83:80]`、v2 的 `C_SIZE[69:48]`、`PERM_WRITE_PROTECT[13]`/
`TMP_WRITE_PROTECT[12]`。

扩容卡上"读到真实容量以外"的扇区会返回错（或被卡内部回卷成假数据），
`MsdcPioRead` 遇到数据错误会复位控制器并返回 `EFI_DEVICE_ERROR`，上层
`PartitionDxe` 会照常回退 MBR/GPT 判断。要让这类卡稳定使用，做法是**按真实
容量重新分区**，而不是让驱动去猜容量。

### 读写

- 读：`ReadBlocks` 每块 CMD17（与 eMMC 驱动的 Direct BlockIo 同形状）；
  单块失败会复位控制器 + 恢复已验证的时序后重试，最多 2 次。
- 写：`WriteBlocks` 每块 CMD24，**整区间先预校验**（避免写到一半越界留下半个
  文件系统更新），写完读回校验（`A3_SD_VERIFY_WRITES`，理由同 eMMC 侧：
  `XFER_COMPL` 只证明数据出了 FIFO）。读回用的 CMD17 会等 DAT0 busy 结束，
  也就是卡真正的编程窗口。
- CSD 的 `TMP_WRITE_PROTECT`/`PERM_WRITE_PROTECT` 任一置位 →
  `Media->ReadOnly = TRUE`，`WriteBlocks` 返回 `EFI_WRITE_PROTECTED`。
  （卡套上的物理写保护开关没有接到这块控制器的任何引脚，读不到。）
- 识别阶段**不写任何数据**。

### 怎么验证 UEFI 侧真的看到卡了

屏幕是这块板唯一的输出，而它有两层"清屏"：BDS 打印的东西在 UEFI Shell 启动的
瞬间被 `cls` 掉，Shell 里又每条命令（尤其 `map -r`）再清一次。所以读数有两条
互相独立的通道，一次刷机可以对着这两处看：

**通道 1：探针驱动自己周期性重播（`A3_SD_PROBE_ONLY=1` 时）**

驱动入口不阻塞、不等按键、不 Stall（早期版本用 5 秒 Stall、等按键、1 秒重播，
分别造成黑屏等待和屏幕闪烁，都被否掉了），只挂一个 **10 秒**周期定时器，重播 **6 次**
（约 60 秒）后自己删除。10 秒不是 1 秒：1 秒会和 Shell 自己的输出抢屏，看起来就是闪；
10 秒落在 Shell 启动输出结束之后。

```
A3 SD: probe build reached - driver dispatched
A3 SD: probe build returning (summary every 10s, 6x)
A3 SD [1/6]: BlockIo=4 handle(s)
A3 SD [1/6]:   VenHw(4BB9B3E8-5F66-49C9-9A51-67A2A2038E5C) eMMC x3
A3 SD [1/6]:   VenHw(8F2B1C34-5D7A-4C19-9E22-74B10C3D5518) microSD x1  <- this line = published
A3 SD [1/6]: microSD BlockIo OK: LastBlock=636702, 310 MB of 512 B
```

没发布时（探针版的设计就是这样）：

```
A3 SD [1/6]: SD BlockIo NOT published
A3 SD [1/6]:   (the probe driver installs none by design)
```

判读（三选一，都有明确含义）：

| 看到什么 | 结论 |
|---|---|
| 连 `A3 SD` 一行都没有 | 模块根本没 dispatch（FV 里没有，或 Depex 没满足）|
| 有 `[n/6]`，但结论是 `SD BlockIo NOT published` | 跑了，但没发布 BlockIo（探针版本来就不发布，这是预期的）|
| `microSD … <- this line = published` 出现 | 驱动发布了 BlockIo，控制器→卡→BlockIo 全通；`LastBlock` 就是卡的真实容量 |

每次重播都**重新枚举** BlockIo 句柄，不是缓存第一次的结果，所以"晚发布"也能反映
出来；`LastBlock`/`BlockSize` 取自 `EFI_BLOCK_IO_MEDIA`，不碰寄存器；回调里不做
任何 MMIO，不会扰动控制器。

**通道 2：Shell 启动后自动跑的 `A3EmmcInfo.efi`**

`Platform/OPPO/A3Pkg/startup.nsh`（编进固件 FV，由 `FvSimpleFileSystemDxe` 暴露给
Shell）在提示符出现后自动执行 ESP 根目录的 `A3EmmcInfo.efi`
（`Tools/mkesp.sh` 安装，`A3_TOOLS_DIR` 提供构建产物）。**默认三行**：前两行是
MSDC1 窗口探针（见 `docs/sdcard-uefi-handoff.md` 5.4，探针 B），最后一行是判据。

```
A3EmmcInfo: msdc1@11240000 CFG=00000000 PS=00000000 INTEN=00000000
A3EmmcInfo: msdc1 ADV=00000000 live=0 (INTEN 1->00000000)
A3EmmcInfo: eMMC handles=48, microSD handles=1 (636703 blocks, 310 MB)
```

- `msdc1@… live=1` 表示 MSDC1 的寄存器窗口在这个时间点是活的（写进去读得回来）；
  `live=0` 且 `CFG/PS/INTEN` 全 0 表示窗口不响应。这两行是给 SD 驱动排障用的，
  日常看最后一行就够；
- `eMMC handles` 含 eMMC 的分区句柄（所以是几十个），这是正常的；
- `microSD handles` 是唯一的判据：**0 = 驱动没发布 BlockIo**；≥1 时后面跟的是卡的
  真实几何（块数 × 512 B）；
- 想看每个句柄的设备路径、BlockIo 几何、GPT/MBR 分区表，手工跑 `A3EmmcInfo -v`。
  自动调用故意不加 `-v`：48 个分区 × 4 行会把关键信息淹掉。参数从
  `EFI_LOADED_IMAGE_PROTOCOL->LoadOptions` 读，所以不依赖 ShellPkg。

```
fs0:\> A3EmmcInfo -v
A3EmmcInfo: enumerate BlockIo devices (verbose)

[45] VenHw(4BB9B3E8-5F66-49C9-9A51-67A2A2038E5C)/HD(44,GPT,...)
  host: eMMC (MSDC0)
  BlockIo: BlockSize=512 LastBlock=16777215 Size=8192MB RO=NO
  GPT: header OK, first partition entries:
...
A3EmmcInfo: eMMC handles=48, microSD handles=1 (636703 blocks, 310 MB)
```

一次开机屏幕上于是只有三行（前两行是探针，成功时 `live=1`、`CFG` 非 0）：

```
A3 SD [1/6]: OK  636702 blocks (310 MB), microSD BlockIo published
A3 SD [1/6]: pre@11240000 CFG=00000299 INTEN=00000000 live=1
A3EmmcInfo: msdc1@11240000 CFG=00000299 PS=00008000 INTEN=00000000
A3EmmcInfo: eMMC handles=48, microSD handles=1 (636703 blocks, 310 MB)
```

**别的方式**：Shell 里手工 `map -r`，`blk0:` = eMMC、`blk1:` = TF 卡（`VenHw(8f2b1c34-…)`）；
或者手工再跑一次 `A3EmmcInfo`。

**eMMC 未被影响的证据**：上面两条通道里 eMMC 那几行必须和刷这个固件之前完全一样。

### 三种镜像：日常 / 探针 / 完整

同一个 `Mt6771SdHostDxe` 源码，两个正交的构建开关决定出哪种镜像
（`a3.dsc` [Defines]、`a3.fdf` 的 `!ifdef`、以及组件块里的 `<BuildOptions>`）：

| 镜像 | 开关 | FV 里有模块 | 入口行为 |
|---|---|---|---|
| `boot-uefi-otg.img`（日常）| 默认 | **没有** | — |
| `boot-uefi-otg-sd.img`（探针）| `-D A3_ENABLE_SD_HOST=TRUE` | 有，`A3_SD_PROBE_ONLY 1` | 打两行 + 挂重播定时器，**不碰任何硬件**，立刻返回 |
| `boot-uefi-otg-sd-full.img`（完整）| 再加 `-D A3_SD_HOST_FULL=TRUE` | 有，`A3_SD_PROBE_ONLY 0` | 完整上电/识别/发布 BlockIo |

开关怎么到编译器：`-D A3_SD_HOST_FULL=TRUE` 变成 DSC 宏，组件块里的
`<BuildOptions>` 再把它翻成 `-DA3_SD_PROBE_ONLY=0`；模块自身 `#ifndef` 兜底为 1
（探针），所以这条管道一旦失效，镜像只会变"哑"不会变"莽"。CI 用
`strings -el FVMAIN.Fv | grep "full build reached"` 机械确认完整版的代码真的编进去了
（那条字符串只存在于 `#else` 分支）。

### #1170：整块重播消失的教训

第一次把 `clock` 拆细的镜像（#1170）在实机上**一行 `A3 SD [` 都没有**，而拆细之前
的 #1168 能看到 `init failed at clock (time out)`。产物里 `A3 SD [%u/%u]:` 格式串
仍在（`strings -el` 可查），入口的定时器安装位置也和 #1168 逐字节相同，所以不是
LTO、也不是装晚了 —— 是**运行时卡死**。

两处新增的、这台机器上从未有人访问过的 MMIO 是嫌疑人：

- topckgen `0x10000000 + 0x80 / 0x04`（`clock-source` 想报告 msdc30_1 mux）
- MSDC1 top 块 `0x11e10000`（`clock-top` 想报告里面两个寄存器；旧代码只在
  `DEBUG()` 里读过，RELEASE 镜像里等于从没读过）

未验证的 MMIO 在 MTK 上不是「读出垃圾」就是「总线挂死」——后者正好解释「连定时器
都不再出字」。两处都删掉了（阶段名保留、只打一行 `not probed`），并加了一条不依赖
定时器的保底输出：

```
A3 SD: final: FAIL at clock-stable (Timeout) CFG=0x00000082 CGSTA1=0x00010010 CGSTA3=0x00000002
```

这行在 `A3SdFullInitialize()` 返回后立即打印，所以**即使定时器一次都没响**，屏幕上
也一定有一行结论。`Tools/verify_firmware.py` 现在会拒绝 topckgen / top 块重新出现。
**完整版的硬约束**（`Mt6771SdHostDxe.c` 顶部注释 + `Tools/verify_firmware.py`
会机械检查）：

1. **零阻塞**：没有 `gBS->Stall`、没有 `WaitForEvent`、没有 `for (;;)`；
   等按键的 `A3SdHoldScreen()` 已删除（它正是 #1162 黑屏的原因）。
2. **每个轮询都有上限**：`A3_SD_MAX_POLL_US = 2 s`，任何单个轮询不得超过。
3. **整条路径共享 5 秒预算**：`A3_SD_INIT_BUDGET_US = 5 s`，由 `TimerLib` 的
   性能计数器计（`A3SdBudgetArm/Expired`），预算耗尽后每个等待立刻返回
   `EFI_TIMEOUT`。
4. **PMIC 门控失败就跳过 SD**：VMCH 打不开时不碰 MSDC1，只打一行。
4b. **结论不依赖定时器**：`A3SdVerdict()` 同时供重播定时器和 init 返回后的
    `A3 SD: final: ...` 保底行使用，且 `CreateEvent`/`SetTimer` 的返回值都检查并
    打日志。
5. **失败绝不影响启动**：每个失败分支都 `return EFI_SUCCESS`，只记录阶段名。

阶段名（重播里会原样出现，一行说完，不再枚举 BlockIo 句柄）：

- `pmic-gate` —— MT6358 VMCH 门控（失败即跳过 MSDC1，不碰控制器）
- 时钟线索拆成六个子阶段，因为"clock 超时"这一个词没法排查：
  `clock-gate`（写 INFRA1 `0x88` bit4|bit16 **和** INFRA3 `0xc0` bit1（MSDC1_SELF_CG），
  然后**回读** `0x94` 与 `0xc8` 两个状态寄存器）/
  `clock-liveness`（往 `MSDC_INTEN` 写 1 再读回：**读回 0 = 这块窗口是死的**；
  不用 `MSDC_CFG.RST` 判断，因为它是自清零位，读全是 0 时看起来像"复位完成"）/
  `clock-source`（**不碰 MMIO**，只记一个阶段名：topckgen 留给 LK/Linux）/
  `clock-reset`（`MSDC_CFG.RST` 自清）/ `clock-div`（写分频后**回读**比对）/
  `clock-stable`（等 `MSDC_CFG` bit7 CKSTB）/ `clock-top`（**不碰 MMIO**，
  `0x11e10000` 只记阶段名）
- 识别：`card-detect` / `cmd0` / `cmd8` / `acmd41` / `cmd2` / `cmd3` /
  `cmd9` / `csd` / `cmd7` / `cmd16` / `acmd51` / `clock-buswidth`
- 收尾：`data-path` / `publish`

成功与失败各一行（第三次重播时屏幕上是这样）：

```
A3 SD [3/6]: OK  636702 blocks (310 MB), microSD BlockIo published
A3 SD [3/6]: FAIL at clock-stable (Timeout) CFG=0x00000082 CGSTA1=0x00010010 TOP4=0x00030000
```

失败行里跟的是该阶段读到的寄存器值（每个子阶段不同：`CGSTA1` / `want` /
`CFG` / `want_div` / `got_div` / `TOP4`）。要完整的 BlockIo 句柄列表时，去
Shell 里跑 `A3EmmcInfo`（它本来就会自动跑一次），驱动不再重复打印那份列表。

**### 寄存器读回 0 时，怎么区分"复位没放开"和"根本没有时钟"

#1172 的实机数据是：`FAIL at clock-div (Device Error) CFG=0x00000000 want_div=125
got_div=0 CGSTA1=0x00010054`——门控真的开了（bit4=MSDC1_CG、bit16=MSDC1_SCK），
分频算对了，但**写进 MSDC1 的内容读回是 0**。

这里有个陷阱：`SdResetHardware()` 等的是 `MSDC_CFG.RST` 自清零。**如果读永远返回 0，
这个位看起来就是"已经清零了"**，于是复位那一步会假通过。所以现在多了一步
`clock-liveness`：往 `MSDC_INTEN`（普通读写寄存器，不自清零）写 1 再读回，
读回 0 就说明整个窗口不响应——这时任何命令都不可能工作，直接停在这里并把
`CFG / PS / SDC_CFG / INTEN / CGSTA1 / CGSTA3` 一起打到屏幕上。

判据：

| 下次日志 | 结论 |
|---|---|
| `clock-liveness` 通过（INTEN 读回 1），后面 `clock-div`/`clock-stable` 失败 | 窗口活着，问题在时钟源/分频时序 |
| `FAIL at clock-liveness ... window dead` 且 `CG3` 里 bit1=1 | 三个门都开了，窗口仍不响应 → 查复位/电源，不是门控 |
| `FAIL at clock-liveness ... window dead` 且 `CG3` 里 bit1=0 | `INFRA3` bit1（MSDC1_SELF_CG）没置起来 → 位号或写的地址有问题 |

**另外**：初始化顺序已改成和这块板上唯一被证实的序列一致——先写
`MSDC_CFG.MODE/PIO`、`SDC_CFG.SDIO`，**再**做软复位（`Mt6771MmcHostDxe.c:1676-1685`
和主线 `msdc_init_hw()` 都是这个顺序；`MSDC_CFG.RST` 不清这些字段）。

**eMMC 驱动里没有任何"解复位"代码**：它只做控制器内部的 `MSDC_CFG.RST` 软复位
（`Mt6771MmcHostDxe.c:308-320`），不碰 INFRA/PERI 的复位控制器。既然 MSDC0 这样就能
工作，MSDC1 缺的就不是某个"外设解复位"步骤——这也把"复位"这条线收窄了。

### MSDC1 的时钟树（全部有出处，不再有猜的）

`#1173` 实测 `window dead`（`INTEN` 写 1 读回 0），而 `CG1=0x00010054` 证明 INFRA1 门控
确实开着。这块板「未时钟化的块读全 0、写无效」的同类案例已经在 `kernel/6.18/vpu/
compat/apmixed/a3-apmixed.c` 里记录过（VDEC/VENC：PLL 没起来，寄存器读回全 0、写不
落地），所以下一步只能查时钟树本身。

| 项 | 值 | 出处 |
|---|---|---|
| topckgen 基址 | `0x10000000` | **LK 自己的 DTB**：`Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb` 里 `topckgen@10000000 [mediatek,mt6765-topckgen syscon]` |
| MSDC1 卡时钟 mux | `CK_CFG_4` = topckgen **`+0x080`**，字段 **bits 16..18** | `clk-mt6771.c:808-810`（`MUX_CLR_SET_UPD(TOP_MUX_MSDC30_1, ..., CK_CFG_4, ..., 16, 3, 23, CLK_CFG_UPDATE, 18)`）|
| mux set / clr 影子 | `+0x084` / `+0x088` | `clk-mt6771.c:220-224` |
| mux 生效触发位 | `CK_CFG_UPDATE` = `+0x004` 的 **bit18** | `clk-mt6771.c:78`、`:810` |
| mux 父时钟 | 0=`clk26m`(26 MHz) 1=`univpll_d3_d2` 2=`syspll_d3_d2` 3=`syspll_d7` **4=`msdcpll_d2`(200 MHz)** | `clk-mt6771.c:579-586`；`dt-bindings/mmc/mt6771-msdc.h`：`MSDC30_CLKSRC_200MHZ = 4` |
| topckgen 侧分频 | **没有**，分频由控制器 `MSDC_CFG.CKDIV` 自己做 | 同上文件没有 msdc30 的 div 表 |
| MSDCPLL | apmixed(`0x1000c000`) `CON0=+0x250`、`CON1=+0x254`、`PWR_CON0=+0x25C`，使能位 bit0 | `clk-mt6771.c:1937`（`PLL(APMIXED_MSDCPLL, "msdcpll", 0x0250, 0x025C, 0x1, ...)`）|
| MSDCPLL 速率 | LK DTB 里 `clk_msdcpll` = `0x17d78400` = 400 MHz → `msdcpll_d2` = 200 MHz | `lk-vendor.dtb` 的 `clocks/clk_msdcpll` |

### #1178 结论：时钟树不是瓶颈，寄存器窗口才是

把 MSDCPLL 上电、并把 `msdc30_1_sel` 写到 4（=msdcpll_d2）之后，实机读数：

```
MSDCPLL   PWR=0x80000001  CON1=0x021D09DB   b24=0 b31=0   ← 不锁定
mainpll   PWR=0x80000001  CON1=0x81150000   b24=1 b31=1   ← 在跑（系统靠它）
univ2pll  PWR=0x80000001  CON1=0x001B0000   b24=0 b31=0
MSDC0     CFG=0x02000499  PS=0x81FF0002                   ← eMMC 寄存器读得到
MSDC1top  +00..0c = 0 / 0 / 0 / 0x00018000                ← top 块能读
```

四条结论：

1. **`PWR_CON0` 不区分死活**：三个 PLL 都是 `0x80000001`，所以 bit0/bit31 都不是"已上电"的判据。
2. **`CON1` 位没有仓库内定义**：本树没有 `clk-mtk.h`/`clk-pll.h`，`CON1` 的 bit24/bit31 无权威命名。
   实测差异只有"在跑的 mainpll 有 bit24|bit31，而 MSDCPLL 两个都没有"；univ2pll 也没有 bit31，
   所以 bit31 更像"锁定/使能状态"，但这是推断，不足以据它去写位。
3. **LK 从来没有给 MSDCPLL 上电**：`#1175` 在任何写之前读到 `PWR=0x00000000`。
   所以不是我们把 LK 的配置搞坏了，而是这块 PLL 一直是关的；
   要让它输出 400 MHz 得自己算 PCW/分频（`clk_set_rate` 那一套），风险和工作量都不小。
4. **而 LK 给 MSDC1 选的是 `clk26m`（`msdc30_1_sel=0`，26 MHz 常开晶振）** ——
   这对识别完全够用（400 kHz = 26 MHz/(4×16)），默认速度上限 25 MHz 也够。
   **窗口在 `clk26m` 状态下就是死的**，所以时钟源不是病因。

于是驱动改成：

- `clock-pll` / `clock-mux` **恢复只读**（不再写 APMIXED / topckgen），只把读到的值打到屏幕；
- 源时钟按 LK 的实际选择取 26 MHz（`msdc30_1_sel==0` 时），分频算出来的卡时钟会偏慢但合法；
- 探针继续只读地 dump：MSDC1 top 块 `+00..1c`、四组 INFRA 门控状态、六个 PLL 的 `PWR`。

真正要查的是「MSDC1 主窗口读全 0，而它的 top 块能读到 `0x18000`」——这是**块被按住/没被开门**的样子，
不是驱动读写方式的问题（同一套代码读 MSDC0 得到 `0x02000499`）。下一步在复位组和 top 块的使能位上。

> **更正（#1180 之后）**：上面第 3、4 条已被实机否证。
> `#1180` 的只读 build 读到 `MSDCPLL CON0=0x00000181`（bit0=1，PLL 是开着的）和
> `CK_CFG_4=0x01040101`（`msdc30_1_sel=4` = msdcpll_d2，且这一版驱动不写 topckgen，所以是 LK 写的）。
> 厂商板级 dtsi 也确实是 `clk_src = <MSDC30_CLKSRC_200MHZ>`。另外 `CON1 bit24` 不是"掉电位"
> （在跑的 mainpll 该位就是 1），`PLL_EN` 在 **CON0 bit0** 而不是 `PWR_CON0 bit4`。
> 当前结论、探针与分支见 `docs/sdcard-uefi-handoff.md` 第 5 节。
### 时钟 ID 交叉验证：`msdc30_1_sel` 确实属于 MSDC1

担心的是「200 MHz 会不会是 eMMC 的、TF 不该用这个 mux」。用三份互相独立的证据排除：

1. **LK DTB 的时钟 ID**（`Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb`）：
   `msdc@11240000  clocks = <0x15 0x29 0x15 0x1e>`、`clock-names = [msdc1-clock, msdc1-hclock]`。
   phandle `0x15` 解析出来是 **`infracfg_ao@10001000`**（不是 topckgen），
   而 `0x29`=41、`0x1e`=30 在 `dt-bindings/clock/mt6771-clk.h:202,213` 里正是
   **`INFRACFG_AO_MSDC1_SCK_CG`** 和 **`INFRACFG_AO_MSDC1_CG`**。
   → MSDC1 在 LK 的树里只挂这两个**门控**，一个 topckgen 时钟都没有。
2. **门控的父时钟**（`clk-mt6771.c:1090,1112`）：
   `MSDC1_CG` 的父是 `axi_sel`（总线），`MSDC1_SCK_CG` 的父是 **`msdc30_1_sel`**；
   而 `MSDC0_SCK_CG` 的父是 `msdc50_0_sel`。SD 与 eMMC 的卡时钟 mux **在这一层就分开了**。
3. **同一寄存器的四个字段**（`:803-812`）：`CK_CFG_4` 里
   bits 0..1 = `msdc50_hclk_sel`、bits 8..10 = `msdc50_0_sel`（eMMC）、
   bits 16..18 = `msdc30_1_sel`（SD）、bits 24..26 = `msdc30_2_sel`。
   所以「读错寄存器」的可能不存在：两路 mux 在同一个寄存器里，只是字段不同。

另外为了判断「`CK_CFG_4` 读回 0 到底是真值还是整页死读」，探针里加了两组对照：

- `CK_CFG_4` 的另外三个字段（`msdc50_hclk` / `msdc50_0` / `msdc30_2`）——eMMC 在用
  `msdc50_0`，如果它也读 0，说明这一页返回 0 是「读不到」而不是「没配」；
- APMIXED 里的 `mainpll` / `univ2pll` 的 `PWR_CON0`（`0x22C` / `0x23C`）——这两个 PLL
  必须在上电状态，是同一读路径的已知良样本。

eMMC 那一侧：`msdc@11230000  clocks = <0x110 0x2c>`，phandle `0x110` = `clocks/clk_msdcpll`
（LK 当成 400 MHz 固定时钟），`clock-names` 却是 `[source, hclk]`——LK 的 DTB 在这里少给
了一个 specifier，所以它只能当参考，不能当「eMMC 的源就是 MSDCPLL」的证据；
对照组读数才能定这件事。
### #1175 读数与据此的修复

第 2 拍的只读探针（topckgen 这一页在 UEFI 里**能读**，没有挂死）给出：

```
peek MSDCPLL CON0=0x031c0000            ← 分频字段是写好的
peek MSDCPLL PWR=0x00000000  pwron=0    ← 但 PLL 根本没上电
peek topckgen CK_CFG_4=0x00000000  msdc30_1_sel=0  upd=0x00000000
                                        ← mux 选的是 clk26m，不是 msdcpll_d2
```

于是 bring-up 里多了两个阶段（每个都读回验证、都先打面包屑）：

| 阶段 | 动作 | 验证 |
|---|---|---|
| `clock-pll` | APMIXED `+0x25C` 读-改-写：置 `PWR_ON`(bit0)、清 `ISO_EN`(bit1)、置 `PLL_EN`(bit4) | 轮询 `pwron` 最多 100 ms + 再等 20 ms，然后回读并把 `pwron/iso/en` 三个位打到屏幕 |
| `clock-mux` | topckgen `CK_CFG_4_CLR(+0x88)` 写字段掩码 → `CK_CFG_4_SET(+0x84)` 写 `4<<16` → `CK_CFG_UPDATE(+0x04)` 置 bit18 | 回读 `CK_CFG_4`，`msdc30_1_sel` 必须是 4，否则报 "write did not stick" |

两阶段都在 `clock-liveness` **之前**，所以只要时钟起来了，紧接着的 `MSDC_INTEN` 写读回
就会通过，然后才轮到 `clock-reset`/`clock-div`/`clock-stable`。任何一个阶段失败都会
在屏幕上留下具体阶段名与寄存器值，`A3 SD: final: ...` 保底行不变。

若 `clock-mux` 报 "write did not stick"，说明 topckgen 写被保护（读可以、写不行）——
那就是 LK 侧的问题了，UEFI 这边不再继续瞎试。

**为什么先只读**：`#1170` 就是在 init 路径里读了 topckgen 之后整块控制台消失的。所以
topckgen 的读取现在被挪到**重播定时器的第 2 拍**（结论已经打到屏幕上之后），而且读之前
先打一行 `peek topckgen: reading 0x10000080 next ...`——挂了也能从屏幕最后一行看出是
哪个地址。APMIXED 那几读放在前面，因为它所在的页 `Mt6771UsbHostDxe` 已经在用
（写 `APMIXED+0x20`），是已验证可访问的块。

**等读回来之后再写 mux**（本轮一行都不写）：拿到 `msdc30_1_sel != 4` 且 MSDCPLL 已
上电时，用读-改-写 `CK_CFG_4`（只动 bits 16..18，保留 msdc50/msdc30_2 字段）再置
`CK_CFG_UPDATE` bit18 即可；若 MSDCPLL 的 `pwron=0`，则先按 `PLL()` 表的使能位把
MSDCPLL 打开（APMIXED 页，已验证可访问）。
**门控位号的出处**（原来是"用户给的实机事实"，现在有源码了）：
`kernel/6.18/vpu/vendor/clk/clk-mt6771.c:1088-1113` 的 `GATE_INFRA1` 表给的是
MSDC0_CG=2、**MSDC1_CG=4**、MSDC0_SCK_CG=6、**MSDC1_SCK_CG=16**；`:975-979` 的
`infra1_cg_regs` 给的是 set/clr/sta = `0x88/0x8c/0x94`。也就是说驱动用的
bit4|bit16 + `0x88/0x94` 与 vendor 完全一致，**不是猜的**。

**还有第三个门**：`:1199-1203` 的 `GATE_INFRA3(INFRACFG_AO_MSDC1_SELF_CG,
"infra_msdc1_self", ..., 1)` —— INFRA3 组（set/sta = `0xc0/0xc8`，`:987-991`）。
SELF 是该模块的根时钟：eMMC 驱动只开 INFRA1 bit2|6 就能用，说明 MSDC0 的 self 门
LK 早就开着（它要从 eMMC 启动）；而启动链没人需要 MSDC1，它的 self 门很可能一直
关着 —— 控制器没有根时钟时**任何寄存器都答不了**，`MSDC_CFG.RST` 永远不自清。
所以现在 INFRA1 bit4|16 和 INFRA3 bit1 一起开，并且两个状态寄存器都回读上报。
MSDC1 的卡时钟源是 topckgen 的 `TOP_MUX_MSDC30_1`（`:808-810`，`CK_CFG_4`
位 16..18，update 位 18）；topckgen 基址 `0x10000000` 见
`kernel/6.18/patches/0005-a3-mainline-dts.patch:998-1000`。驱动只读不写它。

### UEFI 侧的已知未验证项

- **LK 是否给 MSDC1 上过电/选过时钟 mux**：本驱动只开 `INFRA1` 门控并自己算
  分频，源时钟按 200 MHz 假设。若所有命令都超时，第一个要查的是
  `0x10001094`（`INFRA1_CG_STA` 的 bit4/16）和 `0x11240000`（`MSDC_CFG`
  读回值），而不是先去改命令序列。
- **4-bit / 25 MHz 的采样裕量**：这块板没有 pad 调参（LK 只写了 drive
  strength 3），所以做了三级回退阶梯。真机上如果掉到 1-bit 或 400 kHz，
  日志里能看出是哪一级失败。
- **写路径**：只做了 CMD24 单块 + 读回校验，未在实机上写过。
- **扩容卡**：按规范读 CSD，超出真实容量的读会失败或被回卷，见上文。

## 相关文档

- `docs/pmic-mt6358.md` —— PMIC 型号错配（第 1 层）的完整分析
- `docs/emmc-timing.md` —— eMMC HS400 移植
- `docs/refind.md` —— 卡上内核条目怎么才真的能落地（`volume` 标签的限制）
- 补丁：`kernel/6.18/patches/0004`、`0006`、`0008`
- 驱动：`Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771SdHostDxe/`

