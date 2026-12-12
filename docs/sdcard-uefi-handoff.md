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
| 卡时钟源 | **`clk26m`（26 MHz）= `msdc30_1_sel` 0** | LK 的实际选择，实测 `CK_CFG_4=0x01040101` 的 bits16..18 = 4 是**我们写的**，LK 原始值是 0 |
| topckgen | `0x10000000`，`CK_CFG_4` = `+0x80`，更新位 `CK_CFG_UPDATE` = `+0x004` bit18 | LK DTB `topckgen@10000000`；`clk-mt6771.c:220/78/808-810` |
| MSDCPLL | apmixed `0x1000c000`：CON0 `+0x250`、CON1 `+0x254`、PWR_CON0 `+0x25C` | `clk-mt6771.c:1937` |
| 门控 `MSDC1_CG` | `INFRA_AO` `0x10001000`+`0x88` bit4 | `clk-mt6771.c:1088-1113`；实测 `sta1`(`+0x94`)=`0x00010054` → bit4 已置 |
| 门控 `MSDC1_SCK_CG` | 同上 bit16 | 同上 |
| 门控 `MSDC1_SELF_CG` | `INFRA_AO`+`0xC0` bit1 | `clk-mt6771.c:1199-1203`；实测 `sta3`(`+0xC8`)=`0x00000042` → bit1 已置 |
| PMIC 门控 | MT6358 `0x1d70` bit0 `SD_EN` **必须为 0** | `patches/0008`；否则 VMCH 被卡检测 EINT 硬件门控 |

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

**结论：不是时钟、不是驱动写法，是 MSDC1 主寄存器块被按住（模块复位未释放 / IP 未使能）。**

---

## 5. 下一步建议（按优先级）

### 5.1 扫 `INFRA`（`0x10000000`）的复位组 —— 注意别扫错页

`#1180` 的探针扫的是 `INFRA_AO`（`0x10001000`）+ `0x100..0x13C`，**那是错的页**。
MTK 的模块复位寄存器在 `INFRA`（`0x10000000`）+ `0x100..0x140`（`INFRA_RST0/1/2/3`）。

先**只读**扫一遍 `0x10000100..0x1000013F`，按 MSDC0/MSDC1 的位序规律找
（门控是 bit2/6 对 bit4/16，所以复位位可能也是成对的）。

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
