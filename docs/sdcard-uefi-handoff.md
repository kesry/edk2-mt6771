# UEFI 读 TF 卡（MSDC1）：现状与交接

目标：让 EDK2 固件在 UEFI 阶段能读到 TF 卡，从而 rEFInd 可以从卡上加载内核。
当前状态：**未完成**。驱动能运行、能过供电、门控全开，但 MSDC1 的整个寄存器块读回全 0。

本文只写结论和证据，不写过程。所有数值都来自实机日志，出处标注在括号里。

---

## 1. 为什么需要这个驱动

rEFInd、GRUB 都是 UEFI 应用，**没有硬件驱动**，只能看见固件通过
`EFI_BLOCK_IO_PROTOCOL` 暴露的块设备。Linux 内核有自己的 `mtk-sd` 驱动，所以「内核从
ESP 读 + `root=/dev/mmcblk1p1`」能工作，但「内核文件放在卡上」不行。

固件里原来只有 eMMC 驱动（`Mt6771MmcHostDxe`，只处理 MSDC0），所以 UEFI 看不见卡。
新增的驱动是 `Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771SdHostDxe/`（约 2300 行），
**对 eMMC 驱动零改动**（`git diff` 里 `Mt6771MmcHostDxe` 不出现），这是硬约束。

---

## 2. 硬件参数（都有出处）

| 项 | 值 | 出处 |
|---|---|---|
| MSDC1 主窗口 | `0x11240000` | 主线 DTS / `PcdA3Msdc1MmioRegBase` |
| MSDC1 top 块 | `0x11e10000` | `PcdA3Msdc1TopMmioRegBase`；**布局与 eMMC 的 top 块无关**，见 `patches/0004` |
| 中断 | GIC SPI 78 | 全程轮询，不用 |
| 总线宽度 | 4-bit（CMD/DAT0-3 在 GPIO 29-34） | LK 已配好引脚复用，固件不动 pad mux |
| 卡时钟源 | **`msdcpll_d2`（200 MHz）= `msdc30_1_sel` 4** | LK 自己的选择：`#1180` 是**只读** build（`TOPCK_CK_CFG_4_SET/CLR/UPDATE` 定义了但全文未使用），实测 `CK_CFG_4=0x01040101` 的 bits16..18 = 4 只能来自 LK；厂商板级 dtsi `&msdc1 { clk_src = <MSDC30_CLKSRC_200MHZ>; }`（=4）同值。**#1175 那次读到 0 不可信，"LK 选了 clk26m" 这条已撤回** |
| topckgen | `0x10000000`，`CK_CFG_4` = `+0x80`，更新位 `CK_CFG_UPDATE` = `+0x004` bit18 | LK DTB `topckgen@10000000`；`clk-mt6771.c:220/78/808-810` |
| MSDCPLL | apmixed `0x1000c000`：CON0 `+0x250`、CON1 `+0x254`、PWR_CON0 `+0x25C` | `clk-mt6771.c:1937` |
| 门控 `MSDC1_CG` | `INFRA_AO` `0x10001000`+`0x88` bit4 | `clk-mt6771.c:1088-1113`；实测 `sta1`(`+0x94`)=`0x00010054` → bit4 已置 |
| 门控 `MSDC1_SCK_CG` | 同上 bit16 | 同上 |
| 门控 `MSDC1_SELF_CG` | `INFRA_AO`+`0xC0` bit1 | `clk-mt6771.c:1199-1203`；实测 `sta3`(`+0xC8`)=`0x00000042` → bit1 已置 |
| PMIC 门控 | MT6358 `0x1d70` bit0 `SD_EN` **必须为 0** | `patches/0008`；否则 VMCH 被卡检测 EINT 硬件门控 |
| PLL 使能位 | `PLL_EN` = **CON0 bit0**；`PWR_CON0` 只有 `PWR_ON`(bit0) / `ISO_EN`(bit1) | 厂商 `clk-mt6771.c:54-56`；`:2583` 就是读 `CON0 & 0x1` 判断"MSDCPLL 是否在跑" |

> ⚠️ 驱动头文件里的 `APMIXED_PLL_EN = PWR_CON0 bit4` **不存在**，屏幕上那行 `en4=0` 是无效信息。
> `CON1 bit24` 也不是"掉电位"：#1180 里 mainpll 正在跑，而它的 `CON1=0x81150000` 该位就是 1。
> 所以 `clock-pll` 里"读到 bit24 是 0 就置 1"那段是按错误模型写一个活着的 PLL，**应当删掉**
> （#1180 里该位读到 1，所以实际没写）。
> 另：#1180 的 `MSDCPLL CON0=0x00000181`（bit0=1）、`PWR=0x80000001`（PWR_ON=1、ISO=0）
> 说明 **MSDCPLL 是开着的** —— 时钟树这条线到此可以合上。

`sta3` 的位序做过交叉验证：同组 bit6 = `I2C6_CG`，正是 `Mt6771VbusDxe` 用来读 PMIC 的那个位。

### 卡本身

**扩容卡（counterfeit）**。`f3probe` 实测：

```
Usable size:    310.90 MB (636727 blocks)
Announced size:  58.59 GB
```

分区表是 **MBR**（GPT 备份头会落在不存在的扇区，永远坏），一个 309.9 MB 的 ext4，
`PARTUUID=7b910df3-01`，`LABEL=a3-alpine`。`/boot/Image`（46 MB）确实在卡上。

驱动**不针对扩容卡做任何特殊处理**：`LastBlock` 按 SD 规范从 CSD 读，正品卡上同一份代码原样工作。

---

## 3. 已经排除的（每条都有实机证据）

| 假设 | 结论 | 证据 |
|---|---|---|
| 驱动没 dispatch（Depex） | ❌ 排除 | 屏幕上出现 `A3 SD: full build reached`，且初始化跑到了 clock 阶段 |
| PMIC 供电门控没清 | ❌ 排除 | 没报 `pmic-gate`；`0x1d70` 写入成功 |
| INFRA1/INFRA3 门控没开 | ❌ 排除 | `sta1=0x00010054`（bit4/16 都在）、`sta3=0x00000042`（bit1 在） |
| MSDCPLL 没上电 / mux 没选对 | ❌ **无关** | LK 选的 `msdc30_1_sel=0` 是 `clk26m`，**不经过 MSDCPLL**。把 PLL 点着、mux 切 4，窗口仍然死 |
| 读寄存器的方法不对 | ❌ 排除 | **同一套代码**读 MSDC0 得到 `CFG=0x02000499 PS=0x01FF0002 SDCCFG=0x03000000`，全正常 |
| MSDC1 top 块不可访问 | ❌ 排除 | `0x11e10000` 读出 `+08=0x00000003 +0c=0x00018000`，不挂死 |
| `sta0=0x00007000` 是线索 | ❌ 无关 | 那是 `I2C1/2/3_CG`（`clk-mt6771.c` 的 `GATE_INFRA0` 表 shift 12/13/14），VbusDxe 扫 I2C 总线时开的 |

---

## 4. 当前阻塞点

**MSDC1 主窗口的每一个寄存器都读回 0。**

```
peek MSDC1  CFG=00000000 IOCON=00000000 PS=00000000 INT=00000000
peek MSDC1  INTEN=00000000 FIFOCS=00000000 SDCCFG=00000000 STS=00000000
peek MSDC0  CFG=02000499 PS=01FF0002 SDCCFG=03000000 STS=00000000    ← 对照
```

判活用的是 `MSDC_INTEN`：写 1、读回。**它不是自清零位**，读回 0 就说明写操作没有落地。

> ⚠️ 不要用 `MSDC_CFG.RST`(bit2) 判断「控制器是否在复位」——**它是自清零位**，
> 块死掉时读回也是 0，看起来像「已复位」，会假通过。早期三次排查都栽在这里。

**结论（#1183 之后，已定性）：不是"块被按住"，是驱动自己的写把它关掉了。**

`#1183` 里加了两处只读探针（见 5.4），实机读数：

```
A3 SD [n/6]: pre@11240000 CFG=02000099 INTEN=00000000 live=1     ← 写任何东西之前：活的
A3 SD [n/6]: FAIL at clock-liveness ... window dead: CFG=00000000 ... INTEN=00000000
A3EmmcInfo: msdc1@11240000 CFG=00000000 PS=00000000 INTEN=00000000
A3EmmcInfo: msdc1 ADV=00000000 live=0 (INTEN 1->00000000)        ← 几秒后、另一个模块：死的
```

三件事同时被定住：

1. **驱动被 dispatch 时窗口是活的**：`INTEN` 写 1 读回 1（`live=1`），且
   `MSDC_CFG=0x02000099` 里 bit7 `CKSTB`=1 —— **LK 已经把 MSDC1 的时钟打开并稳定**。
2. 之后整场 boot 都是 0（连 Shell 里另一个模块读也是 0）→ 伤害是**不可恢复**的，不是"还没打开"。
3. 从 `live=1` 到读回 0 之间，驱动只写了两个寄存器：`INFRA1 0x88 ← BIT4|BIT16` 和
   `INFRA3 0xc0 ← BIT1`（`#1183` 的 `MSDCPLL PWR=0x80000001`、`CON1 pd=1`，APMIXED 那条路一次都没写）。

**头号嫌疑是 `INFRA3 0xc0 ← BIT1`**（"MSDC1_SELF_CG"）：`sta3=0x42` 里 bit0（MSDC0_SELF）是 **0**，
而 MSDC0 工作正常 —— 说明这个"SELF 门"对本块寄存器访问不是必要条件，写它没有收益只有风险。
`INFRA1 0x88` 大概率无罪：eMMC 驱动用同一寄存器写 bit2|6 打开 MSDC0，MSDC0 全程正常。

**修法**：窗口活着就**绝不写门控**（往正在跑的控制器写门控寄存器不是"确保打开"，是干扰）。
现在 `clock-gate` 先用和探针 A 同样的 `INTEN` 写读回判活：活的就一个字节都不写（`writes=0`，
用 LK 的状态）；死的才依次写 INFRA1、复查、再写 INFRA3；两次写完还死才在这一阶段报失败。

顺带记一条被推翻的旧论证：原 §5.1/驱动头注释说"MSDC0 的 self 门 LK 早就开着，所以 MSDC1 的是关着的"——
`sta3` 的 bit0=0 直接否掉了它（MSDC0 的 self 门是关的，MSDC0 照样工作）。

**边界（硬约束）**：这个模块对 eMMC 一个字节都不能碰。核对方式与现状：

| 检查 | 结果 |
|---|---|
| `git diff 00dfc2a..HEAD -- Drivers/Mt6771MmcHostDxe/` | **空**，eMMC 驱动一行未改 |
| 写寄存器清单 | 只有 `0x11240000`（MSDC1 自己的窗口）+ `INFRA1 0x88 bit4\|16`、`INFRA3 0xc0 bit1`（都是 MSDC1 的位，且现在只有窗口不响应时才写）|
| `APMIXED` 写 | **已全部删除**（原来有两个条件写：`PWR_CON0 bit0`、`CON1 bit24`）。理由：MSDCPLL 不是 TF 卡的私有资源——`msdc50_0_sel` 选 `msdcpll_ck` 给 **eMMC** 当源时钟（`clk-mt6771.c:570-577`），写它等于为了一个卡槽去动启动设备自己的时钟树；而且 #1180/#1183 两次都读到那两个位本来就是好的，写从来没执行过，纯风险 |
| 数据面 | 识别阶段**不写任何数据**；`WriteBlocks` 只在 BlockIo 被上层调用时才写，且只写 TF 卡 |

---

## 5. 下一步建议（按优先级）

### 5.1 复位组这条线：地址先纠正（原文已撤回）

原文写「MTK 的模块复位寄存器在 `INFRA`（`0x10000000`）+ `0x100..0x140`」。**`0x10000000` 不是 INFRA，是 topckgen**：

| 块 | 地址 | 出处 |
|---|---|---|
| `topckgen` | `0x10000000` | 厂商 `mt6771.dts:400` |
| `infracfg_ao` | `0x10001000` | 同上 `:406` |
| `pericfg` | `0x10003000` | 同上 `:459` |
| `apmixed` | `0x1000c000` | 同上 `:787` |
| `infracfg`（nao） | `0x1020e000` | 同上 `:1042` |

`0x10000100` 落在 topckgen 的 `CK_CFG_20…` 那一片 mux 里，**去扫它等于重演 #1170 丢控制台的操作，不要再做。**

`#1180` 那两行 `peek INFRA 100..11c / 120..13c` 实际读的是 `INFRA_AO + 0x100`（`0x10001100`），
行标签写错了；该页除 `+0x10C = 0x0000000F` 外全 0，本树没有这一页的权威定义，不足以据此下结论。

机制上也要打折：厂商 8.1 源码（`oppo-source/A3-8.1-kernel-source`）里**没有任何 `INFRA_RST` 的使用**，
MT6771 的 MSDC 只有三个门控（INFRA1 bit4/16、INFRA3 bit1）加 `MSDC_CFG.RST` 软复位。
所以「某个模块复位位被按住」目前没有源码依据；真正没查过的是**总线保护**，见 5.4。

### 5.2 查 pad 使能

eMMC 侧有 `msdc_a3_emmc_pads()` 做 pad 使能。MSDC1 是否需要等价的一步**尚未确认**
——LK 只配了引脚复用（mode=1），没配 pad 驱动/使能（这是早期排查的结论）。

`MSDC1top +0x0c = 0x00018000`（bits 15,16）有可能就是 pad/PHY 使能位，但
**`msdc1_top` 在 MT6771 上的布局仓库里没有头文件**，不能按 eMMC 的 `EMMC_TOP_*` 语义解读
（`patches/0004` 记着：按 eMMC 语义写它正是 CMD8/CMD55 全部 `RSPCRCERR` 的原因）。

### 5.3 对比 LK

LK 能初始化这张卡。LK DTB 里 `msdc@11240000` 只给了两个时钟
（`clocks = <0x15 0x29 0x15 0x1e>`、`clock-names = ["msdc1-clock","msdc1-hclock"]`），
**没有第三个时钟**。所以「缺第三个时钟」这条假设基本可以放下。

### 5.4 探针（#1181 起）：一次刷机定性

`#1180` 缺的不是读数，是**时序**。驱动对 MSDC1 的第一次访问发生在写门控**之后**
（`SdHostInit()` 的 `clock-gate` 就是第一个阶段，`:2454-2462` 先写 `0x88`/`0xc0`，`:2605` 才第一次读），
所以"本来就死的"和"被自己写死的"在屏幕上完全一样。三处只读探针补上这个：

| 探针 | 位置 | 屏幕输出 | 判读 |
|---|---|---|---|
| **A** | 驱动入口，`A3SdFullInitialize()` **之前**（只在 full build，probe build 不碰硬件） | 每次重播一行 `A3 SD [n/6]: pre@11240000 CFG=… INTEN=… live=…` | `live=0` → 写门控之前就是死的（甲）；`live=1` → 是我们自己的写杀的（乙） |
| **B** | `A3EmmcInfo.efi`（Shell 阶段、独立模块、另一时间点） | `A3EmmcInfo: msdc1@… CFG=… PS=… INTEN=…` 与 `… ADV=… live=…` | A、B 都 0 → 块真的不响应；A=0 而 B=1 → 块是好的，是驱动的访问路径 |
| **C** | 刷 SD 镜像后**不重启**，直接从 ESP 起 Linux | `busybox devmem 0x11240000` / `0x11240010` / `0x11240064` | 同一 boot、另一套驱动；读到非 0 就直接否掉"块被按住" |

探针 B 在**没有 SD 驱动的日常镜像**里也跑，它顺便回答一个从没测过的问题：
一个 UEFI 从没碰过 MSDC1 的 boot 里，这块窗口读出来是不是 0。

**结果（#1183）**：A=`live=1`，B=`live=0` → 走的正是"乙"分支：**块本来是好的，是驱动自己的写把它关掉的**。
结论与修法见第 4 节；下面这段总线保护是当时"甲"分支的备选，留作记录。

- ~~A=1：先单独去掉 `INFRA3 0xc0 ← BIT1`~~ → 已按更彻底的方式处理：门控写入现在整体条件化
  （只有窗口不响应时才写），所以 `INFRA3` 那条在窗口活着时根本不会被执行。
- ~~A=0：按 B/C 判甲/乙~~ → 已判定为乙。

"甲"分支（块真的不响应）当时留下的备选机制是**总线保护**（读回 0、写丢弃、门控照常显示开着，正是它的形状）：
厂商 power-gate 驱动就是用这几个寄存器做保护/解保护的（`clk-mt6771-pg.c:202-224`）：

| 寄存器 | 地址 |
|---|---|
| `INFRA_TOPAXI_PROTECTEN` | `0x10001220` |
| `INFRA_TOPAXI_PROTECTSTA0` | `0x10001224` |
| `INFRA_TOPAXI_PROTECTEN_STA1` | `0x10001228` |
| 以及 `infracfg_nao` `0x1020e000`、SPM `0x10006000` 各几个字 | |

这些都还没人读过，值得作为下一次探针的一部分（只读）。

---

## 6. 三个固件变体（CI 各自独立 artifact）

| 镜像 | 开关 | 内容 | 用途 |
|---|---|---|---|
| `boot-uefi-otg.img` | — | **完全不含 SD 模块** | 日常使用。CI 有安全门：FVMAIN.Fv 里出现该模块即 job 失败 |
| `boot-uefi-otg-sd.img` | `A3_ENABLE_SD_HOST=TRUE` | 探针版，入口只打印 | 证明驱动不会把机器搞坏 |
| `boot-uefi-otg-sd-full.img` | `+ A3_SD_HOST_FULL=TRUE` | **完整初始化** | 真机测试 |

`A3_ENABLE_SD_HOST` 在 `a3.dsc` 里**默认 FALSE**；`A3_SD_PROBE_ONLY` 在模块里
**兜底为 1**（管道坏掉时镜像只会变「哑」，不会变「莽」）。

---

## 7. 踩过的坑（别再踩）

| 坑 | 现象 | 原因 |
|---|---|---|
| **无限等按键导致黑屏** | 刷完黑屏，连 EDK2 logo 都没有 | `A3SdHoldScreen()` 里 `for (;;) WaitForEvent` 无超时，BDS 卡死。**已整块删除**，现在零阻塞 |
| **Depex 去掉 PMIC 依赖后提前 dispatch** | 同上 | 驱动在屏幕初始化之前就跑，日志打给看不见的 console |
| **读 topckgen 挂死** | 整块控制台消失，连重播定时器都不响 | `#1170` 在 init 路径读了 `0x10000000+0x80`。**现在只允许在结论上屏之后的延迟探针里读** |
| **重播刷屏** | 48 个 eMMC 句柄把关键行淹没 | `A3EmmcInfo` 默认打印全量列表；驱动重播也打句柄。**都改成一行结论** |
| **`echo -r` 报错** | `echo: Unknown flag - '-'` | UEFI Shell 的 `echo` 把 `-r` 当自己的参数，要加引号 |

---

## 8. 顺带修掉的一个严重回归

`Mt6771UsbHostDxe` 原来用**固定 3 秒定时器**给 xHCI 端口上电，赌「3 秒后 `XhciDxe` 已经
绑定」。任何让启动变慢的改动都会打破这个赌注：`SD 探针版` 的 5 秒 `Stall` 就导致
`HCRST` 在写 `PORTSC.PP` **之后**发生，把港口重新上电状态清掉，而定时器已经自杀
——**USB OTG 彻底失效**（插什么都不认）。

已改成**等条件**：轮询 `gEfiUsb2HcProtocolGuid`（`XhcDriverBindingStart()` 的最后一步
安装，它出现 ⟺ `HCRST` 已过），上电后回读 `PORTSC.PP` 校验。见 `docs/otg.md` 3.3 节。

---

## 9. 相关文件

| 文件 | 内容 |
|---|---|
| `Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771SdHostDxe/` | 驱动本体（`.c` / `.h` / `.inf`） |
| `Platform/OPPO/A3Pkg/a3.dsc` | `A3_ENABLE_SD_HOST` / `A3_SD_HOST_FULL` 开关与组件守卫 |
| `Platform/OPPO/A3Pkg/a3.fdf` | `INF` 守卫 |
| `Tools/verify_firmware.py` | 不变量检查：禁 `0x3FFFFF`（PCW 掩码）、禁 bring-up 里写 APMIXED/topckgen、禁 `0x11e10000` 之外… |
| `docs/sdcard.md` | Linux 侧七层根因与寄存器细节（UEFI 侧对应章节在文末） |
| `docs/otg.md` | USB 端口上电时序与 #1163 事故 |
| `kernel/6.18/patches/0004` `0005` `0006` `0008` | mtk-sd 侧的关键修改与寄存器注释 |


---

## 结论（microSD 从"完全不可用"到可用）

**根因：驱动自己的 5 秒 bring-up 预算把之后所有 BlockIo 读都判成了超时。**

```c
// SdPioRead() 入口
Limit = MT6771_DAT_WAIT_TIMEOUT_US;
if (!A3SdPollAllowed (&Limit)) {
    A3SdLog (L"A3 SD: budget exhausted before a data read\r\n");
    return EFI_TIMEOUT;          // 连读都不读
}
```

`A3SdPollAllowed()` 返回 `!A3SdBudgetExpired()`，而那个预算
（`A3_SD_INIT_BUDGET_US = 5000000`）是 bring-up 的**总额**。于是：

| 时刻 | 谁在读 | 结果 |
|---|---|---|
| bring-up 后几毫秒 | `PartitionDxe` 读分区表 | ✅ 在窗口内，所以 `map -r` 有 `HD(1,…)` |
| 5 秒之后 | rEFInd 的 ext4 驱动 / `FatDxe` 扫目录 | ❌ 每个读立刻 `EFI_TIMEOUT` |
| Shell 里 | `A3EmmcInfo` 的 read test | ❌ 同上 |

这条 bug 让排查走了一大圈弯路，因为**每一层的表现都像那一层自己的问题**：
GPT 尾部坏（扩容卡的假容量）、`needs_recovery`、`64bit`/`metadata_csum`、
缺 `DiskIo`、分区名/GUID 不对……全都被逐一排除，而它们确实都不是原因。

**修复**：发布 BlockIo 成功后解除预算（`mA3SdBudgetReady = FALSE`）。
每次等待仍受 `MT6771_*_WAIT_TIMEOUT_US`（2 秒，且被 `A3_SD_MAX_POLL_US` 夹住）
限制，所以"死卡不能拖住启动"这个安全性没有丢。

**验证结果**：修复后 rEFInd 立刻识别到卡上 FAT 分区里的内核，`Timeout while
scanning boot` 消失，`A3 SD: budget exhausted before a data read` 不再出现。

### 卡上的可用布局

FAT 分区放内核、ext4 分区放根文件系统（rEFInd `volume TFBOOT` 匹配 FAT 卷标）：

```
p1  512MB  FAT32 label TFBOOT   \\boot\\Image + \\boot\\a3.dtb
p2  其余   ext4                  root=/dev/mmcblk1p2
```

读路径修好之后单分区 ext4 布局（`volume <GPT 分区名>`）也应该可用，只是内核在
ext4 上时 rEFInd 需要 `ext4_aa64.efi` 把卷挂上——现在它不会因为预算超时而失败了。

---

## 最终结论（2026-12-13）：microSD 从"完全不可用"到能启动

两晚的排查收敛成两个独立的 bug，都在我们自己的代码里。

### bug 1：5 秒 bring-up 预算把之后所有读都判成超时

```c
// SdPioRead() 入口
if (!A3SdPollAllowed (&Limit)) {
    A3SdLog (L"A3 SD: budget exhausted before a data read\r\n");
    return EFI_TIMEOUT;          // 连读都不读
}
```

`A3SdPollAllowed()` 返回 `!A3SdBudgetExpired()`，那个预算是 bring-up 的**总额**
（`A3_SD_INIT_BUDGET_US = 5000000`）。于是 bring-up 后几毫秒的分区表读成功
（所以 `map -r` 有 `HD(1,…)`、GPT 解析正常），**5 秒之后每个读立刻 EFI_TIMEOUT**。

表现：ext4 挂不上、`FatDxe` 扫目录报 `Timeout while scanning boot`、
`A3EmmcInfo` 的 read test 在每个 LBA 都超时。

修复：发布 BlockIo 成功后解除预算（`mA3SdBudgetReady = FALSE`），每次等待仍受
`MT6771_*_WAIT_TIMEOUT_US`（2 秒，且被 `A3_SD_MAX_POLL_US` 夹住）限制。

### bug 2：内核在镜像里是稀疏文件，rEFInd 的 ext4 驱动打不开

`mke2fs -d`（e2fsprogs 1.47）会**按内容里的零块打洞**，与源文件是否稀疏无关。
45MB 的内核有几段大零块，于是落进镜像时变成带洞的若干 extent：

```
0..4520, 4528..4649, 4653..4939, …
```

内容是**对的**（把文件从镜像里 dump 出来，md5 与源一致），但 rEFInd 的
`ext4_aa64.efi` 打不开它：

```
launch_efi.c:153  RootDir->Open(RootDir, &FileHandle, "\boot\Image", READ)   ← 失败
                  → return LOADER_TYPE_INVALID
StartEFIImage:    if (LoaderType == EFI || GZIP) { …LoadImage… }              ← 整块跳过
                  → return ReturnStatus（函数开头初始化的 EFI_NOT_FOUND）
                  → "Not found while loading Image"
```

而**扫描阶段一切正常**（只读目录块），所以菜单里能看到条目 —— 这个"能识别但打不开"
的组合是这类问题的签名。

**铁证**：同一份 45MB 内核字节，从 eMMC（6 extent、无洞）`cp` 到卡上 → **能启动**；
用镜像自带的那份（2 extent、带洞）→ `Not found while loading Image`。
所以判据是**有没有洞**，不是 extent 数量。

修复（`rfs_pack`）：`mke2fs -d` 之后、`e4defrag` 之前，在 loop 挂载的镜像里用
`cp --sparse=never` 重写 `boot/Image` 和两个 dtb，把零块写成真实块；随后
`e4defrag` 整理、`resize2fs -M` 收缩。

### 出包前自检

`Tools/check-rootfs-img.sh`（由 `rfs_pack` 调用，失败即中止构建）验证：

- `e2fsck -fn` 干净、超级块无 `needs_recovery`
- `boot/Image`、`boot/a3.dtb`、`boot/refind_linux.conf` 存在
- **`boot/Image` 是 dense（无洞）** ← 关键
- `boot/Image` 的 extent 数 ≤ 8（eMMC 上能启动的那份是 6）

CI 日志里应当出现：

```
ok   /boot/Image is dense (all 46828032 bytes allocated)
ok   /boot/Image is contiguous enough (4 extents, limit 8)
a3-rootfs-alpine.img: OK (7 checks)
```

### 已有卡出问题时的修法

```sh
resize2fs /dev/mmcblk1p1          # 先腾出连续空间
mount /dev/mmcblk1p1 /mnt
cp --sparse=never /mnt/boot/Image /mnt/boot/Image.dense && \
  mv -f /mnt/boot/Image.dense /mnt/boot/Image
e4defrag /mnt/boot/Image
filefrag /mnt/boot/Image          # ≤ 8 extents，且 stat 的 alloc==size
sync && umount /mnt
```

### 走过的弯路（记下来避免重犯）

- 扩容假卡（62.9GB）留下的 GPT 备份头损坏 → 与此无关，rEFInd 只读主表、只用来取分区名
- `needs_recovery` / `64bit` / `metadata_csum` → 卡与 eMMC 特性完全一致，与此无关
- 缺 `DiskIo`、分区名/GUID 不匹配 → 都不是原因
- "FAT 才能被 rEFInd 挂载" → 错，ext4 驱动能挂；真正的限制是 sparse 文件和读路径
