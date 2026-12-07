# eMMC 速度：现状、依据与分步计划

## 1. 现状：50 MHz，8-bit，high speed（第 1 步已生效）

启动用的 `a3.dtb` 里 eMMC 节点 `msdc@11230000` 只有这 12 个属性：

```
bootable bus-width clock-names clocks compatible interrupts
max-frequency non-removable phandle reg status vmmc-supply
```

没有任何时序属性。主线取能力的链路完全在源码里：

| 步骤 | 位置 | 内容 |
|---|---|---|
| 1 | `drivers/mmc/core/host.c:358-396` | `mmc_of_parse()` 按 DT 属性置 caps：`cap-mmc-highspeed`→`MMC_CAP_MMC_HIGHSPEED`、`mmc-ddr-1_8v`→`MMC_CAP_1_8V_DDR`、`mmc-hs200-1_8v`→`MMC_CAP2_HS200_1_8V_SDR`、`mmc-hs400-1_8v`→`MMC_CAP2_HS400_1_8V\|MMC_CAP2_HS200_1_8V_SDR` |
| 2 | `drivers/mmc/host/mtk-sd.c:3105` | 驱动自己只设 `MMC_CAP_CMD23`，此外 `caps2 \|=` 仅 CQE / CRYPTO / SDIO_IRQ（:3023/:3103/:3107） |
| 3 | `drivers/mmc/core/mmc.c:203-267` | `mmc_select_card_type()` 逐项比对 caps 与卡的 `card_type`；全不匹配 → `avail_type=0`，`hs_max_dtr=hs200_max_dtr=0` |
| 4 | `drivers/mmc/core/mmc.c:1006-1014` | `mmc_set_clock()` 落到 `card->csd.max_dtr`（CSD TRAN_SPEED，默认 26 MHz） |

结论：**名义默认速度 26 MHz，控制器整数分频后实际 25 MHz × 8 bit SDR ≈ 25 MB/s 理论带宽**，
实测 21.5 MB/s。
总线宽度不受 caps 限制，`mmc_select_bus_width()`（`mmc.c:1855`）照常跑，所以仍是 8-bit。

LK 初始化时的速度不影响 Linux——Linux 会重新 CMD0/CMD1 走一遍识别和模式选择。

设备上确认：

```sh
cat /sys/kernel/debug/mmc1/ios
# clock: 26000000 Hz / bus width: 3 (8 bits) / timing spec: 0 (legacy)
```

注意这台机器的 eMMC 主机是 **mmc1**（块设备 `mmcblk1`），不是 mmc0。
第一版文档写成 mmc0 是错的，已订正。

### 实测（2026-12-02，6.18.58 首次启动）

```
uname -r                6.18.58
/proc/cmdline           a3_kernel=prod
dd 读 cache 分区         200 MiB / 9.747 s = 21.5 MB/s   (iflag=direct)
```

21.5 MB/s 与 26 MHz × 8 bit 的理论 26 MB/s 吻合（约 83% 效率），
**反证第 1 步还没生效**——这次跑的是 run 515 及更早的 DTB，里面没有
`cap-mmc-highspeed`。52 MHz 若生效，读数应在 40 MB/s 以上。

设备上读到的 `/sys/kernel/debug/mmc1/ios`（debugfs 挂载后）：

```
clock:          25000000 Hz
actual clock:   25000000 Hz
vdd:            21 (3.3 ~ 3.4 V)
bus mode:       2 (push-pull)
chip select:    0 (don't care)
power mode:     2 (on)
bus width:      3 (8 bits)
timing spec:    0 (legacy)
signal voltage: 0 (3.30 V)
driver type:    0 (driver type B)
```

两点值得注意：

- **实际 25 MHz**，不是名义的 26 MHz——控制器整数分频的结果。按 25 MHz 算理论 25 MB/s，
  实测 21.5 MB/s 正好是 86%，吻合。
- **`signal voltage: 0 (3.30 V)`**——现在跑在 3.3V 信号下。这正是 1.8V 各档（DDR52 /
  HS200 / HS400）必须先解决 VCCQ 的原因，见第 3 节。

另外这行 dmesg 也独立印证（见第 1 节表格）：

```
mmc1: new MMC card at address 0001
```

它由 `drivers/mmc/core/bus.c:351-366` 打印，`speed_mode` 依次检查
`mmc_card_hs` / `uhs` / `uhs2` / `ddr52` / `hs200` / `hs400es` / `hs400`，
全不匹配就是空字符串。所以 `new MMC card`（无修饰）= legacy 速度。
**以后判断档位只看这一行，不需要 debugfs：**

| 加了什么 | dmesg |
|---|---|
| 无（现状） | `new MMC card at address` |
| `cap-mmc-highspeed` | `new high speed MMC card at address` |
| `mmc-ddr-1_8v` | `new high speed DDR MMC card at address` |
| `mmc-hs200-1_8v` | `new HS200 MMC card at address` |
| `mmc-hs400-1_8v` | `new HS400 MMC card at address` |

存储容量 `DV6DMB 116 GiB`，分区 47 个（`mmcblk1p1`..`p47`），
根文件系统在 `/dev/mmcblk1p44`。

两项待补：

- `/sys/kernel/debug/mmc0/ios` 当时不存在——路径写错了，主机是 mmc1；debugfs 也已挂载，
  `mount -t debugfs none /sys/kernel/debug` 后才能读 `clock` / `timing spec`
- 写测试当时写到了 `/tmp`，865 MB/s 说明那是 tmpfs（内存），数字无效；
  要写 eMMC 上的路径才有意义。**写测试eMMC 会消耗寿命，只在需要时做，且用小文件。**

## 2. 厂商板级 DTS 是怎么配的

`oppo-source/A3-8.1-kernel-source`，
`arch/arm64/boot/dts/mediatek/cust_mt6771_msdc.dtsi:17`：

```dts
&msdc0 {
	bus-width = <8>;
	max-frequency = <200000000>;
	cap-mmc-highspeed;
	mmc-ddr-1_8v;
	mmc-hs200-1_8v;
	mmc-hs400-1_8v;
	non-removable;
	vmmc-supply = <&mt_pmic_vemc_ldo_reg>;
	clocks = <&infracfg_ao INFRACFG_AO_MSDC0_SCK_CG>,
		 <&infracfg_ao INFRACFG_AO_MSDC0_CG>;
	clock-names = "msdc0-clock", "msdc0-hclock";
	...
};
```

注意它**没有** `vqmmc-supply`——厂商驱动自己管 VCCQ，不走 regulator 框架。

另外 `a38` 那棵源码树里**没有 `drivers/mmc/`**，厂商的 MSDC 驱动源码不在手上，
所以"移植驱动"这件事无从做起；也不需要——主线 `mtk-sd.c` 就是同一个驱动的主线版，
`mtk-sd.c:699` 明确支持 `mediatek,mt6771-mmc`（`mt6779_compat`）。

**要移植的是 DTS 配置，不是驱动。**

## 3. 为什么先只加 `cap-mmc-highspeed`

1.8V 这一关目前过不去，有两个互相印证的证据：

1. 板上唯一的 eMMC 稳压器是 MT6357 的 `ldo_vemc`，范围 **2.9–3.3 V**
   （`mt6357.dtsi:201-207`），给不出 1.8 V。
2. eMMC 节点没有 `vqmmc-supply`，而 `mtk-sd` 的电压切换在没有 vqmmc 时
   **直接返回 0（假装成功）**：

```c
/* drivers/mmc/host/mtk-sd.c:1650 */
static int msdc_ops_switch_volt(struct mmc_host *mmc, struct mmc_ios *ios)
{
	if (!IS_ERR(mmc->supply.vqmmc)) {
		... mmc_regulator_set_vqmmc(mmc, ios); ...
	}
	return 0;      /* 没有 vqmmc 就什么都不做 */
}
```

所以现在加 `mmc-hs200-1_8v` / `mmc-hs400-1_8v`，会出现"核心以为切到 1.8V、实际信号仍是
3.3V"，卡进 HS200 后大概率 CRC 错误。

`cap-mmc-highspeed` 是 52 MHz **SDR、3.3V**，不需要切电压、不需要 tuning，是唯一安全的一档。

## 4. 分步计划

| 步 | 加什么 | 需要 VCCQ 1.8V | 预期 | 状态 |
|---|---|---|---|---|
| **1** | `cap-mmc-highspeed` | 否 | 25 → 50 MHz，`timing spec` 变 `high speed` | **✅ 已上机验证（43.2 MB/s）** |
| 2 | `mmc-ddr-1_8v` | 是 | 52 MHz DDR | 阻塞：VCCQ 未定位 |
| 3 | `mmc-hs200-1_8v` | 是 | 200 MHz SDR | 阻塞：同上 + tuning |
| 4 | `mmc-hs400-1_8v` | 是 | 200 MHz DDR | 阻塞：同上 + `register_setting` 的采样边沿要翻译成 `mediatek,hs400-*` |

第 1 步的实现：`Tools/fdt_merge.js` 的 `wireMmcTiming()`，在 merge 时给
`msdc@11230000` 加一个长度 0 的布尔属性。和 consys 的三个 supply 走同一条路。

- `a3.dtb`（启动用）= 厂商 blob + LK merge + consys supply + **cap-mmc-highspeed**
- `a3-stock.dtb`（6.12 对照树，字节级不变量）用 `NO_MMC_TIMING=1` 跳过，保持 12 个属性

本地已验证：

```
a3.dtb       13 个属性（含 cap-mmc-highspeed）
a3-stock.dtb 12 个属性（不变）
二次 merge   cap-mmc-highspeed 仍只出现 1 次（幂等）
```

## 5. 第 2 步之前必须先查清的事

VCCQ 到底由谁供电。已知的事实：

- `vemc` = 2.9–3.3 V，是 VCC，不是 VCCQ
- 厂商 `&msdc0` 没有 `vqmmc-supply`
- 厂商驱动源码不在手上

在找到明确的、可被主线 regulator 框架驱动的 1.8V 电源之前，**不加 1.8V 相关属性**。
找不到就不做——宁可 52 MHz，也不要用错误的电平去跑 HS200。

## 6. 第 1 步实测结果（2026-12-02）

注入 `cap-mmc-highspeed` 后重启，`/sys/kernel/debug/mmc1/ios`：

```
clock:          52000000 Hz        ← 请求 52 MHz
actual clock:   50000000 Hz        ← 控制器整数分频落到 50 MHz
bus width:      3 (8 bits)
timing spec:    1 (mmc high-speed)
signal voltage: 0 (3.30 V)         ← 仍是 3.3V，正因如此才不需要切电压
driver type:    0 (driver type B)
```

`dmesg` 同步变成 `mmc1: new high speed MMC card at address 0001`。

| 项 | 之前 | 之后 | 倍数 |
|---|---|---|---|
| 实际时钟 | 25 MHz | 50 MHz | 2.00× |
| `dd` 直读 200 MiB | 21.5 MB/s | **43.2 MB/s** | 2.01× |
| timing spec | 0 (legacy) | 1 (high speed) | — |
| 信号电压 | 3.30 V | 3.30 V | 不变 |

带宽与时钟严格同步翻倍，说明这是干净的时钟提升。全程未改电压、未改 pinmux、未做 tuning。

## 7. 第 2 步的选项

现状：50 MHz / 8-bit / SDR / 3.3V。

### A. DDR52 at 3.3 V（不需要切电压）

DT 属性 `mmc-ddr-3_3v` → `MMC_CAP_3_3V_DDR`（`core/host.c:386`）。
`mmc_select_card_type()`（`mmc.c:224-227`）在 host 具备 `MMC_CAP_1_8V_DDR` **或**
`MMC_CAP_3_3V_DDR`、且卡声明 `EXT_CSD_CARD_TYPE_DDR_1_8V` 时启用 DDR。
DDR 模式本身不改电压，VCCQ 还是 3.3 V，所以不撞 VCCQ 那道墙。

**未知项**：这颗 DV6DMB 的 EXT_CSD 是否声明了 DDR 能力。仅凭源码推不出来，
只能试——如果卡拒绝，核心会回落到 HS（也就是现在的 50 MHz），不会更糟。

**风险**：低。最坏情况是退回现状。
**预期**：52 MHz DDR ≈ 104 MB/s 理论，实测 80~90 MB/s。

### B. 1.8 V 各档（HS200 / HS400）

需要真正的 VCCQ 1.8 V。已知障碍（第 3 节）：`ldo_vemc` 只有 2.9–3.3 V，
节点无 `vqmmc-supply`，而 `mtk-sd` 在没有 vqmmc 时会假装切换成功。

**在确认 VCCQ 由谁供电之前不做。**

## 8. 暂停点（2026-12-02）

第 1 步已生效并验证，eMMC 从 **21.5 MB/s → 43.2 MB/s**（25 → 50 MHz，8-bit，high speed，3.3V）。

**停在这里，暂时不继续。** 原因：

- 选项 A（`mmc-ddr-3_3v`）虽然有源码依据，但卡的 EXT_CSD 是否声明 DDR 能力未知，
  属于"试了才知道"的一类，不适合在推进 WiFi 的同时并行改启动路径。
- 选项 B（HS200/HS400）卡在 VCCQ 1.8 V，需要先定位那个电源。

将来继续时，从第 7 节的选项 A 开始。验证方式不变：

```sh
dmesg | grep "mmc1:"                                    # new high speed DDR MMC card ?
mount -t debugfs debugfs /sys/kernel/debug
cat /sys/kernel/debug/mmc1/ios                          # timing spec: 2 = DDR52
dd if=/dev/disk/by-partlabel/cache of=/dev/null bs=1M count=200 iflag=direct 2>&1 | tail -1
```

## 8. 待办：打开可插拔 SD 卡槽（`msdc@11240000`）

记录于 2026-12-03，尚未实施，优先级低于 WiFi。

### 现状

| 控制器 | compatible | 驱动绑定 | 用途 |
|---|---|---|---|
| `msdc@11230000` | `mediatek,mt6771-mmc`（我们改的） | ✅ `mtk-sd` | eMMC，`mmc0` / `mmcblk0`，8-bit，116 GiB |
| `msdc@11240000` | `mediatek,msdc`（厂商原值） | ❌ 无 | 可插拔 SD 槽 |

依据：本次启动日志里 `mmc0: new high speed MMC card at address 0001`、
`mmcblk0: mmc0:0001 DV6DMB 116 GiB`，以及 `EXT4-fs (mmcblk0p44): mounted`。
`msdc@11240000` 的 compatible 保留厂商值，主线没有匹配的驱动，所以该槽现在完全不可用。

（注意：本文档 1-7 节里按 `mmc1` 描述 eMMC 的说法是早期假设，与上面日志不符。
确切的对应关系是 eMMC = `mmc0` = `msdc@11230000`。）

### 打开它需要做的事（每条都有出处）

1. `compatible` 改成 `mediatek,mt6771-mmc`，与 eMMC 一致（`kernel/6.18/patches/0001-a3-6.18-board-ports.patch:829`）。
2. `clocks` 改成 `clk26m`（hclk）+ `clk_msdcpll`（source），和 eMMC 相同。
   原因写在补丁注释里：分频系数是按**假定**的源频率算的，标 26 MHz 而硬件实际跑
   msdcpll 会超频并产生 I/O 错误（同文件 `:561-566` 段）。
3. `vmmc-supply` → 固定 3.3 V regulator；`vqmmc-supply` → 先也给固定 3.3 V。
   没有 vmmc 时 mmc core 的 `ocr_avail` 为 0，任何卡都会以
   "no support for card's volts" 失败——eMMC 当初就是这个坑。
4. **先去掉 UHS 能力**：`sd-uhs-sdr12/sdr25/sdr50/sdr104`、`sd-uhs-ddr50` 以及
   `pinctl_sdr104/sdr50/ddr50` 全部摘掉，只跑默认速度/high speed。UHS 需要 1.8 V
   切换和 tuning，属于第二阶段。
5. `cd-gpios` 节点里已经有了（`//msdc@11240000` 的 `cd-gpios = <0x1b 0x3 0x0>`，
   对应 `msdc1_ins`），插拔检测理论上可用，但需要确认 pin 的 pinmux 与中断。
   节点用的是厂商的 `pinctl` / `pinctl_sdr*` 属性，**主线不认**，所以引脚沿用 LK
   留下的状态（eMMC 就是这条路：日志里 `mtk-msdc 11230000.msdc: A3: no pinctrl,
   keeping LK pin mux`）。
6. `max-frequency` 目前是 `0xBEBC200`（200 MHz），初期限到 50–52 MHz 再逐步提。

### 为什么现在不做

WiFi 优先；而改 `msdc@11240000` 属于"新增驱动绑定"，风险类型和之前把 PMIC 绑到错误
型号一样——会引入新的 regulator 交互。刚因为那类改动开不了机，所以先记录、后实施，
并且实施时要单独一次提交、单独验证，不和 WiFi 改动混在一起。

---

## 6. 第一步：声明 3.3 V 可用的两种模式（2026-12-06）

排查结论：**这颗 eMMC 从来没有被声明过任何速度能力**，固件与厂商内核的设备树里
`msdc@11230000` 都只有 `bus-width / max-frequency / non-removable`，没有任何 `cap-*` /
`mmc-*` 属性。于是 `mmc_select_card_type()` 匹配不到任何模式，`hs_max_dtr = hs200_max_dtr = 0`，
时钟退回卡的 CSD（本机 52 MHz），时序停在 legacy。

厂商 LK DTB 与 Android 内核 DTB（`vendor/a3-v186-good.dtb`）都一样缺这些属性，所以"厂商能跑得快"
这个假设在这台机器上不成立——厂商也是 52 MHz legacy。

先加两个**不需要切换电压**的能力：

```dts
cap-mmc-highspeed;   /* HS 52 MHz，同一时钟、更严格的时序 */
mmc-ddr-3_3v;        /* DDR52：每个时钟双沿，理论带宽翻倍 */
```

两者都在 3.3 V I/O 下工作，不需要 `vqmmc-supply`，因此不涉及板级供电改动。
按 8 bit 计算：legacy/HS 52 MHz ≈ 52 MB/s 理论（实测约 21–40 MB/s），
DDR52 约翻倍到 104 MB/s 理论。

**HS200/HS400 仍未启用**：它们要求 1.8 V 信令，需要
① 可切到 1.8 V 的 `vqmmc-supply`（板上 `vmc` 可 1.8–2.9 V，`vaux18` 固定 1.8 V），
② `mmc-hs200-1_8v` / `mmc-hs400-1_8v` 属性，
③ 控制器侧的 tuning（`mt6779_compat` 已带 `data_tune = true`、`pad_tune_reg = MSDC_PAD_TUNE0`）。
在确认 eMMC 的 I/O 供电确实是 1.8 V 之前不要贸然打开，否则是信号电平不匹配的 I/O 错误。

验证：

```sh
cat /sys/kernel/debug/mmc1/ios      # timing spec 应为 8 (DDR52) 或 2 (HS)，clock 52000000
dd if=/dev/mmcblk1p1 of=/dev/null bs=1M count=200 iflag=direct
```

---

## 7. 实测基线（2026-12-06，设备上 mmc0）

```
# cat /sys/kernel/debug/mmc0/ios
clock:          52000000 Hz
actual clock:   50000000 Hz
vdd:            21 (3.3 ~ 3.4 V)
bus width:      3 (8 bits)
timing spec:    1 (mmc high-speed)
signal voltage: 0 (3.30 V)
driver type:    0 (driver type B)

# cat /sys/block/mmcblk0/device/name
DV6DMB

# dd if=/dev/mmcblk0p43 of=/dev/null bs=1M count=200 iflag=direct
209715200 bytes copied, 4.84454 s, 43.3 MB/s
```

**订正**：本文前面"legacy 26 MHz / 21.5 MB/s"是 2026-12-02 的早期状态。现在这台设备已经是
**high-speed 50 MHz、43.3 MB/s**（运行中的内核所带 DTB 已含 high-speed 能力）。

43.3 MB/s ≈ 50 MHz × 8 bit × 87%，正是 HS SDR 的实际上限，说明这条链路本身是健康的。

注意设备是 **mmc0 / mmcblk0**，不是早期文档写的 mmc1 / mmcblk1；根分区位于 `mmcblk0p43`。

## 8. 加速路线与预期

| 模式 | 时钟 | 理论带宽 | 预期实测 | 前提 |
|---|---|---|---|---|
| HS（现状）| 50 MHz SDR | 50 MB/s | 43.3 MB/s ✔ | 3.3 V |
| **DDR52** | 50 MHz 双沿 | 100 MB/s | ~85 MB/s | 3.3 V，`mmc-ddr-3_3v` |
| HS200 | 200 MHz SDR | 200 MB/s | ~160 MB/s | **1.8 V 信令** + tuning |
| HS400 | 200 MHz DDR | 400 MB/s | ~300 MB/s | 1.8 V + HS400 tuning + 8 bit DDR |

`0002-a3-emmc-speed-caps.patch` 提供前两档。HS200/HS400 需要：
① 可切 1.8 V 的 `vqmmc-supply`（板上 `vmc` 1.8–2.9 V、`vaux18` 固定 1.8 V 都是候选），
② `mmc-hs200-1_8v` / `mmc-hs400-1_8v`，
③ 控制器 tuning（`mt6779_compat` 已有 `data_tune = true`、`pad_tune_reg = MSDC_PAD_TUNE0`）。

在确认 eMMC 的 I/O 供电确实是 1.8 V 之前不要打开，否则得到的是信号电平不匹配的 I/O 错误。

---

## 9. 关键机制：打包的 DTB 不是由我们的 DTS 生成的

这一步踩了个大坑：改 `mt6771-oppo-a3.dts`（以及 `0002-a3-emmc-speed-caps.patch`）**对设备毫无影响**。

真正进 `/boot/a3.dtb` 的是 **厂商 blob**，不是内核 `make dtbs` 的产物：

```
Tools/patch-bundle-dtb.sh
  base tree: Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb      ← 实际打包的树
  + Tools/fdt_merge.js 做二进制属性补丁（CONSYS、eMMC timing、Wi-Fi NVRAM…）
```

`make dtbs` 生成的 DTB 只是编译流程的副产物，会被丢弃；`fdt_merge.js` 才是"给设备树加属性"的地方。

eMMC 的能力属性就写在 `Tools/fdt_merge.js` 的 `MMC_CAPS_STEP1`：

```js
const MMC_CAPS_STEP1 = ["cap-mmc-highspeed", "mmc-ddr-1_8v", "mmc-hs200-1_8v"];
```

（`cap-mmc-highspeed` 之前就在这里，所以设备早就是 52MHz HS；只加它是脚本里原先的保守判断。）

## 10. 为什么可以加 1.8 V 的模式（推翻脚本里的旧注释）

脚本原先注释说"本板 VCCQ 只能是 3.3V（只有 MT6357 ldo_vemc），所以不能加 1.8V 能力"。
Android 8 的厂商配置直接反驳了这一点：

```dts
/* oppo-source/A3-8.1-kernel-source
   arch/arm64/boot/dts/mediatek/cust_mt6771_msdc.dtsi */
&msdc0 {
        cap-mmc-highspeed;
        mmc-ddr-1_8v;
        mmc-hs200-1_8v;
        mmc-hs400-1_8v;
        vmmc-supply = <&mt_pmic_vemc_ldo_reg>;
        /* 没有 vqmmc-supply */
};
```

HS200/HS400 都是 1.8 V 信令模式，厂商既然开启且**不需要切换**，说明板上 eMMC 的 I/O 就是**固定 1.8 V**。
主线 `mtk-sd` 的行为也吻合：没有 `vqmmc` 时 `start_signal_voltage_switch` 无对象可驱动，直接返回 0，
于是 mmc core 可以放心把卡切到 HS200 时序。

## 11. 下一档与验收

| 阶段 | 属性 | 期望 `ios` | 期望吞吐 |
|---|---|---|---|
| 现状 | `cap-mmc-highspeed` | timing 1 / 50 MHz / 3.30 V | 43 MB/s ✔ |
| **本次** | + `mmc-ddr-1_8v`、`mmc-hs200-1_8v` | timing **9** / 200 MHz / **1.80 V** | ~150 MB/s |
| 后续 | + `mmc-hs400-1_8v`（需 HS400 tuning）| timing 11 / 200 MHz DDR | ~300 MB/s |

若 HS200 的 tuning 失败，按厂商的 `msdc0_register_setting_default` 处理：各 pad `drive-strength = 4`，
`cmd_edge / rdata_edge / wdata_edge = MSDC_SMPL_RISING`。

## 12. 实测：HS200 生效（2026-12-06）

```
clock:          200000000 Hz
actual clock:   200000000 Hz
timing spec:    9 (mmc HS200)
signal voltage: 1 (1.80 V)
journalctl: mmc0: new HS200 MMC card at address 0001

dd if=/dev/mmcblk0p44 of=/dev/null bs=1M count=400 iflag=direct
  419430400 bytes, 4.65559 s, 90.1 MB/s
```

| 阶段 | timing | 时钟 | 电压 | 实测 |
|---|---|---|---|---|
| 起点 | 1 (HS) | 50 MHz | 3.3 V | 43.3 MB/s |
| **HS200 生效** | **9 (HS200)** | **200 MHz** | **1.8 V** | **90.1 MB/s** |
| 下一档 HS400 | 11 | 200 MHz DDR | 1.8 V | 目标 ~180 MB/s |

90 MB/s 约为 HS200 理论 200 MB/s 的 45%，明显低于常见的 70–80% 效率，还有空间可挖。
可能原因（按优先级）：

1. **未上 HS400** —— 同样 200 MHz 时钟，DDR 双沿把上限直接翻倍
2. 卡的顺序读上限（128 GB eMMC 5.1 典型 150–300 MB/s，本卡未知）
3. 控制器侧 pad delay / 采样窗仍用主线默认值，而非厂商的 `drive-strength 4` +
   `cmd/rdata/wdata_edge = MSDC_SMPL_RISING`
4. `dd iflag=direct` 单线程本身偏保守，可用多线程 fio 复核

按 (1) → (3) → (4) 顺序验证，每项都能单独回退。

### ESP 镜像里的 a3.dtb 保持原始 blob（有意为之）

`Tools/fetch-debian-dvd-esp.sh` 直接把 `Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb` 打进 ESP，
**不**经过 `fdt_merge.js`，所以 ESP 上那份树没有 eMMC 速度能力——只有 GRUB 条目 A 的回退分支
（根分区 `/boot/Image` 缺失/加载失败时启动 ESP 里的 `a3-Image`）才会用到它。

这不是遗漏：回退路径的唯一目的是"远程升级把 boot 弄坏时还能开机"，速度无关，**保持原样**
可以少一个可能影响该路径的变量。要提速请走正常路径（根分区 `/boot`，其 DTB 来自内核包，
已由 `patch-bundle-dtb.sh` 合并过）。

## 13. HS400 尝试失败（run 898），已回退

加上 `mmc-hs400-1_8v` 后设备**无法开机，eMMC 报 I/O 错误**——并没有像预期那样"tuning 失败自动退回 HS200"。
说明这条路径在本平台上不可用，已从 `fdt_merge.js` 中撤掉，恢复到经过验证的 HS200。

回退后的能力表（当前有效配置）：

```js
const MMC_CAPS_STEP1 = ["cap-mmc-highspeed", "mmc-ddr-1_8v", "mmc-hs200-1_8v"];
```

HS400 若要再试，必须先补齐两件事，缺一不可：

1. **pad/采样设置**：厂商 `msdc0_register_setting_default` 的 `cmd_edge / rdata_edge / wdata_edge = RISING`
   与各 pad `drive-strength = 4`。主线 `mtk-sd` 在我们这条路径上没有 pinctrl 提供这些，需显式写进
   `MSDC_PAD_TUNE0`（`msdc_set_pad_tune()` / `msdc_set_driving()`）。
2. **HS400 tuning**：`mt6779_compat` 的 `hs400_tune = false`，而 HS400 需要专门的 tuning 序列
   （`msdc_hs400_tune` 之类）；不补这段，卡会在 200 MHz DDR 下直接出错。

结论：**HS200（90 MB/s，2.08×）是当前的安全上限**；HS400 属于"需要移植 vendor tuning 代码"的独立任务。

## 14. HS400 的正确做法（已实现，待验证）

run 898 的失败日志指明了缺失的两块：

```
mtk-msdc 11230000.msdc0: Failed to get DLY1 delay!
mtk-msdc 11230000.msdc0: Failed to tuning DS pin delay!
mmc1: mmc_select_hs400 failed, error -5
```

HS400 的 pad 调优寄存器（`PAD_DS_TUNE` 的 DLY1/DLY2/DLY3）位于 **MSDC0 top 块 `0x11f50000`**，
主线驱动通过

```c
host->top_base = devm_platform_ioremap_resource(pdev, 1);   /* msdc 节点的第 2 个 reg */
```

获取它，并且只有 SoC 描述里 `needs_top_base = true` 时才映射。我们此前复用的 `mt6779_compat`
没有这一项，厂商树里 `msdc0_top@11f50000` 又是**独立节点**（主线不认），于是 `top_base == NULL`，
tuning 读 DLY 失败，卡初始化 -5，直接起不来。

因此需要两处同时补齐（缺一不可）：

| 位置 | 改动 |
|---|---|
| `Tools/fdt_merge.js` | 给 `msdc@11230000` 的 `reg` 追加第二个条目 `<0x0 0x11f50000 0x0 0x1000>`（`wireMsdcTopBase()`）|
| `kernel/6.18/patches/0003-a3-emmc-hs400-top.patch` | 新增 `mt6771_compat` = `mt6779_compat` + `needs_top_base = true`，并把 `mediatek,mt6771-mmc` / `mediatek,msdc` 指向它 |

合并后 DTB 的 `msdc@11230000` 应为 8 个 cell：

```
0x0 0x11230000 0x0 0x10000   0x0 0x11f50000 0x0 0x1000
```

能力表同时恢复 `mmc-hs400-1_8v`。

验证（与 §12 同法）：`timing spec` 期望 11 (HS400)、时钟 200 MHz DDR、吞吐目标 150–180 MB/s。
若仍失败，下一步是补厂商的 pad 设置（`drive-strength 4`、`cmd/rdata/wdata_edge = RISING`）到
`MSDC_PAD_TUNE0`。

## 15. HS400 第二次尝试：top 块补齐后仍失败（run 901）

run 901 已确认基础设施到位（CI 日志）：

```
applied 0003-a3-emmc-hs400-top.patch
emmc top base : msdc0@11f50000 added as reg[1]
emmc timing   : cap-mmc-highspeed mmc-ddr-1_8v mmc-hs200-1_8v mmc-hs400-1_8v
```

但设备上依然失败，且失败点更具体：

```
mtk-msdc 11230000.msdc0: phase error: [map:0000000000000001]
mtk-msdc 11230000.msdc0: Failed to get DLY1 delay!
mmc1: mmc_select_hs400 failed, error -5
```

对照主线 `msdc_execute_hs400_tuning()`：

```c
for (i = 0; i < PAD_DELAY_HALF; i++) {          /* 0..15 */
        sdr_set_field(host->top_base + EMMC50_PAD_DS_TUNE, PAD_DS_DLY1, i);
        ret = mmc_get_ext_csd(card, &ext_csd);   /* 每次读一次 EXT_CSD */
        if (!ret) result_dly1 |= BIT(i);
}
dly1_delay = get_best_delay(host, result_dly1);
if (dly1_delay.maxlen == 0) dev_err("Failed to get DLY1 delay!");
```

**这不是寄存器访问失败**（top_base 已可读），而是**16 个 DLY1 取值全部读不出 EXT_CSD** —— 总线在 HS400
下的信号窗口完全不可用。旁证是同一行日志里的

```
phase error: [map:0000000000000001]
```

HS200 的相位图只有一个相位有效（正常应有连续一段，通常 4–8 个），说明**当前 pad 状态本就偏紧**，
HS400 只是把它彻底压垮。

根因方向明确：主线 `msdc_init_hw()` 的 `def_tune_para` 是**从寄存器里读出来的现值**（继承 LK 留下的状态），
而厂商内核会用 `msdc0_register_setting_default` 显式设定采样沿与驱动强度：

| 厂商设置 | 含义 |
|---|---|
| `cmd_edge / rdata_edge / wdata_edge = MSDC_SMPL_RISING` | 命令/读/写数据都按上升沿采样 |
| 各 pad `drive-strength = 4` | 驱动强度档位 4 |
| `MSDC_IOCON` 的 DSPL / W_DSPL / DDLSEL 等 | 采样点选择 |

因此 HS400 属于"**需要移植厂商 pad 调优参数**"的独立任务：要在 `mtk-sd` 里为 MT6771 显式设置
`MSDC_IOCON` 与 `MSDC_PAD_TUNE0`（而不是继承 LK），并可能调整 `hs400_tune`。做完这项，HS200 的相位窗口
也会变宽（对稳定性同样有益）。

**当前结论：HS200（90 MB/s，2.08×）为稳定上限**；top 块与 `mt6771_compat` 的基础设施保留，供后续调优直接使用。

## 16. 与 Android 10 驱动对比后找到的真正差异（run 902 起）

把 `Winkmoon/android_kernel_xinran_oppo_mt6771`（android10）的 `drivers/mmc/host/mtk-sd.c` 拉下来对比，
发现关键区别：

| 能力 | 厂商驱动（android10 / MTK 原厂）| 主线 `mtk-sd` |
|---|---|---|
| `prepare_hs400_tuning` | ✅ 有，按 DTS `mediatek,hs400-ds-delay` 写 `EMMC50_PAD_DS_TUNE` | ✅ 有（同逻辑）|
| `execute_hs400_tuning`（DLY1 0..15 扫描）| ❌ **没有** | ✅ 有（主线新增）|

`Failed to get DLY1 delay!` 就是主线这个**新增的扫描函数**的失败路径：它逐档改 DLY1 再读 EXT_CSD，
16 档全失败就放弃并**直接丢掉卡**（不退 HS200）。而厂商在这颗芯片上根本不做扫描，
只把固定延迟写进去，让后续常规调优收敛。

因此 `0004-a3-emmc-hs400-vendor-path.patch` 的做法是：给 `mtk_mmc_compatible` 增加
`skip_hs400_dly_scan` 标志，MT6771 置真，`msdc_execute_hs400_tuning()` 里提前返回 0 ——
**按厂商路径走，不扫 DLY1**，同时恢复 `mmc-hs400-1_8v` 能力。

| 文件 | 改动 |
|---|---|
| `kernel/6.18/patches/0004-a3-emmc-hs400-vendor-path.patch` | `skip_hs400_dly_scan` 字段 + MT6771 置真 + 调优函数提前返回 |
| `Tools/fdt_merge.js` | 能力表恢复 `mmc-hs400-1_8v` |

这是"照抄厂商行为"而不是自行发明：差异点是从两份源码里对比出来的，且每一步都能单独回退。

## 18. 从 Android 备份里取到的真实配置（决定性）

`android/boot.img` 里含 Android 内核自己的 DTB（FDT 魔数位于 `0xabd3ad`，大小 104466 字节）。
提取后 `msdc@11230000` 节点内容如下（这是本机 Android 实际使用的配置，不是推测）：

```
compatible      = "mediatek,msdc"
clk_src         = 1
bus-width       = 8
max-frequency   = 200000000
cap-mmc-highspeed; mmc-ddr-1_8v; mmc-hs200-1_8v; mmc-hs400-1_8v;
pinctl / pinctl_hs200 / pinctl_hs400 = <msdc0@default>
    pins_cmd / pins_dat / pins_clk / pins_rst / pins_ds  →  drive-strength = 4
register_setting = <msdc0@register_default>
    cmd_edge = 0, rdata_edge = 0, wdata_edge = 0
（没有 hs400-ds-delay 属性）
```

由此可以确定三件事：

1. **能力声明与我们现在的完全一致**（四项）。
2. **eMMC pad 的驱动强度就是 4**，覆盖 cmd / dat / clk / rst / ds 五组——和我们 `0006` 补丁的目标相同。
3. **没有 `hs400-ds-delay`**，也就是说厂商写进 `PAD_DS_TUNE` 的延时值是 **0**。
   之前从 mt8183 抄来的 `0x12814` 对本板是错的，已撤销。

厂商真正跑通 HS400 的关键不在 DT，而在**内核里的 autok**：

```
drivers/mmc/host/mediatek/ComboA/
    autok.c        198 KB   自动校准（TX/RX 延时、采样点）
    autok_dvfs.c    30 KB   按芯片硬件版本的校准偏移表
    msdc_tune.c     17 KB   在线/离线调优
    mt6771/autok_cust.h     结构与特性开关
    mt6771/msdc_cust.c      本 SoC 的 pad/延时下发
```

`AUTOK_PLAT_PARA_TX` 结构里逐 pad 的 TX 延时（`msdc0_hs400_clktx/cmdtx/dat0..7tx/txskew/ddr_ckd`）说明
这些值是**校准出来并按芯片版本选取**的，不存在一个可以"抄过来"的固定 DT 值。

另一个补充事实：`vendor.img`（ext4）的 `/lib/modules` 里只有
`bt_drv / wlan_drv_gen3 / wmt_drv / met / fpsgo / kneuron / gps_drv / fmradio_drv / wmt_chrdev_wifi`，
**没有 MSDC 模块**——它是编进内核的，所以 autok 的校准表在 `boot.img` 的内核二进制里，
需要反汇编才能取出（本机 `debugfs` 只能读 ext4，无法解压内核镜像里的数据表）。

### 结论

| 层面 | 状态 |
|---|---|
| DT 能力声明 | ✅ 与厂商逐项一致 |
| pad 驱动强度 4 | ✅ 已实现（按 `PINS_FIELD` 共享字段语义）|
| 延时参数 | ✅ 与厂商一致（0）|
| **运行期校准（autok）** | ❌ **缺失**，这是 HS400 不可用的根本原因 |

继续推进 HS400 只有一条路：**移植 autok 的校准流程与参数表**（或等价地在启动时实测扫描，即
`0008` 补丁正在做的事 1024 组组合）。如果该扫描报告 `no HS400 window found`，就说明仅靠
DT 可控的旋钮不足以找到窗口，必须引入 autok 的 TX/RX 校准维度（`AUTOK_PLAT_PARA_TX` 里的 TX 延时与 txskew）。

## 19. 厂商 HS400 完整流程（从本机出厂驱动栈挖出，行号级）

**关键前提**：这台机器跑的不是上游 `drivers/mmc/host/mtk-sd.c`，而是 MediaTek 的
`drivers/mmc/host/mediatek/ComboA/`。两个仓库（`oppo-source/A3-8.1-kernel-source` 与
`Winkmoon/android_kernel_xinran_oppo_mt6771` 分支 `android10`）的
`execute_online_tuning_hs400()` **逐行一致**，差异仅为内存分配方式与错误跳转风格。

### 19.1 调用链

```
mmc_select_hs400()
 ├─ prepare_hs400_tuning()            = sd.c 仅置 host->hs400_mode = true（不写任何寄存器）
 ├─ 切换到 HS400 时钟后                = sd.c set_ios 里 timing==MMC_TIMING_MMC_HS400 时：
 │      msdc_execute_tuning(host->mmc, MMC_SEND_TUNING_BLOCK_HS200)
 │      mmc_retune_disable()
 └─ 厂商没有 execute_hs400_tuning 这个 op
```

`msdc_execute_tuning()`（sd.c:4229）依次做：

```c
msdc_ungate_clock(host);
msdc_init_tune_path(host, mmc->ios.timing);      /* 按 timing 配置 pad/path */
autok_msdc_tx_setting(host, &mmc->ios);          /* 按 timing 写 TX 延时 */
host->tuning_in_progress = true;
msdc_pmic_force_vcore_pwm(true);                 /* 校准时 PMIC 强制 PWM */
ret = emmc_execute_dvfs_autok(host, opcode);     /* 内部：hs400_execute_tuning() */
msdc_pmic_force_vcore_pwm(false);
```

### 19.2 `execute_online_tuning_hs400()` 的 13 步（autok.c:3489-3707）

| 步 | 动作 | 关键点 |
|---|---|---|
| 0 | `autok_init_hs400()` | 通路配置，见 19.3 |
| 1 | 回填 11 个 TX 平台参数 | **MT6771 全为 0，且不扫描**（`AUTOK_EMMC_OFFLINE_TUNE_TX_ENABLE = 0`）|
| 2 | `autok_tuning_parameter_init()` | 29 参数整表落盘（避免残留脏值）|
| 3 | CMD 路径双缘扫描 | 每缘 **64 tap**，每 tap **`AUTOK_CMD_TIMES/2 = 10`** 次探测，命令 = **CMD13**；任一次失败即判 fail |
| 4 | 选边 + 取延迟 | 规则：**取"最优延迟更小"的那一缘**（`autok.c:1872-1883`）|
| 5 | `DLY3 = ds_dly3_hs400 = 20` | **固定，不扫描**（`DS_DLY3_SCAN = 0`）|
| 6 | 再次整表落盘 | |
| 7 | CMD13 查 device status | CQ 模式下再读 QSR（仅打印）|
| 8 | DAT pad 扫描 0..31 | 每 tap **5** 次（`/4`），命令 = **CMD8 (SEND_EXT_CSD)**；**找到第一个失败 tap 就停在那里** |
| 9 | 整表落盘 | |
| 10 | DS pad 扫描 0..31 | 每 tap **5** 次 CMD8，记 fail 位图 |
| 11 | 高 32 位强制 fail | 把窗口限制在 0..31 |
| 12 | `autok_window_apply(DS_DATA_WIN)` | → `autok_ds_dly_sel()`：**取最宽 PASS 窗中心** |
| 13 | 整表落盘 + dump + 版本号 | |

### 19.3 `autok_init_hs400()` + `autok_path_sel()` 的寄存器终态（MT6771）

| 寄存器 | 值 |
|---|---|
| `EMMC_TOP_CONTROL`(top+0x00) | `SDC_RX_ENH_EN`(bit15)=**1**、`DATA_K_VALUE_SEL`=0、`PAD_RXDLY_SEL`=0 |
| `MSDC_PATCH_BIT2` | `CRCSTSENSEL`[31:29]=0、`RESPSTENSEL`[18:16]=0、`CFGCRCSTS`=0、`CFGRESP`=0、`POPENCNT`=8 |
| `MSDC_PATCH_BIT1` | `WRDAT_CRCS_TA_CNTR`=0、`CMD_RSP_TA_CNTR`=0、`GET_BUSY_MA`=1、`STOP_DLY_SEL`=3、bits[20:19]=3 |
| `EMMC50_CFG0` | `CRC_STS_SEL`(bit4)=**1**、`CMD_RESP_SEL`=0、`PADCMD_LATCHCK`=0、`CRC_STS_EDGE`=0、`READ_DAT_CNT`[23:21]=1、`END_BIT_CHK_CNT`[8:5]=3、`TXSKEW_SEL`(bit29)=0 |
| `EMMC50_CFG1` | `CKSWITCH_CNT`[10:8]=4、`DSCFG`=0 |
| `MSDC_IOCON` | `R_D_SMPL_SEL`=0、`W_D_SMPL_SEL`=0、`DDLSEL`=0 |
| `SDC_FIFO_CFG` | `WR_VALID_SEL`=0、`RD_VALID_SEL`=0（`multi_sync=1` 分支）|
| `MSDC_PATCH_BIT0` | `CKGEN_MSDC_DLY_SEL`[14:10]=0（`ckgen_val=0`）|
| `TOP_EMMC50_PAD_CTL0`(top+0x08) | `PAD_CLK_TXDLY`=0、`DCC_SEL`=0、`HL_SEL`=0 |
| `MSDC_CFG` | `CKMOD`=3、`CKMOD_HS400`(bit22)=**1**、`CKDIV`=0（400MHz→200MHz）、**`START_BIT`[24:23]=2（双沿）** |

### 19.4 MT6771 平台参数（`mt6771/autok_cust.h`）

```
TX: clktx/cmdtx/dat0..7tx/txskew 全 0；msdc0_ddr_ckd = 1
RX: ckgen_val=0；cmd_ta_val=0；crc_ta_val=0；busy_ma_val=1
    read_dat_cnt_hs400=1；end_bit_chk_cnt_hs400=3；latchck_switch_cnt_hs400=4
    ds_dly3_hs400=20（无 ds_dly2_hs400）
func: new_path_*=1；multi_sync=1；rx_enhance=1；bypass_duty_modify=1
top_ctrl: msdc0_rx_enhance_top=1
无任何按 chip_hw_ver 的偏移表（该字段未被赋值，msdc 侧无调用者）
```

### 19.5 阈值常量

| 常量 | 值 | 位置 |
|---|---|---|
| `AUTOK_CMD_TIMES` | 20（CMD 路径用 /2=10，DAT/DS 用 /4=5）| `autok.c:43` |
| `AUTOK_TUNING_INACCURACY` | 10 tap | `autok.c:45` |
| `AUTOK_MERGE_MIN_WIN` | 10 | `autok_dvfs.c:32` |
| 失败判定 | **任一次失败即 fail 并 break**（不是统计通过率）| `autok.c:3562` |

## 20. 我方位移清单与两个已修的真实错误

### 20.1 错误 ①：CMD 接收延时写错寄存器（rev ≤35）

```c
/* 旧（无效）：*/ writel(v, host->base + PAD_CMD_TUNE);        /* 0x18c，仅无 top 块时使用 */
/* 厂商实际：*/  EMMC_TOP_CMD(0x11f50004).PAD_CMD_RXDLY[9:5] / RXDLY2[4:0] + 选择位
```
→ 该段扫描此前**完全没生效**，日志中的 `cmd rx dly` 结论不可信。

### 20.2 错误 ②：DS 延时写到了主块

厂商 HS400 走 **top 块** `TOP_EMMC50_PAD_DS_TUNE = 0x11f5000c`：
`DLY3[4:0]`、`DLY2[9:5]`、`DLY1[14:10]`、`DLY2_SEL bit15`、`DLY_SEL bit16`。
主块 `0x188` 是**另一套布局**，在本 SoC 的 HS400 路径上不生效。

### 20.3 我们"多做"的（均为厂商 HS400 不做的事，已删除）

| 项 | 厂商依据 |
|---|---|
| TX 延时扫描 | `AUTOK_EMMC_OFFLINE_TUNE_TX_ENABLE = 0`，平台值恒 0 |
| DLY3 扫描 | `DS_DLY3_SCAN = 0`，固定 20 |
| 逐 lane TX 精调 | 同上 |
| `PAD_DS_TUNE` 写 `hs400_ds_delay`（0）| 厂商 HS400 分支不碰主块 0x188 |

## 21. rev 36 的实现（当前版本）

```c
/* 走主线自带的 top 块感知 helper，避免手写错寄存器 */
msdc_set_cmd_delay(host, dly);    /* → EMMC_TOP_CMD.PAD_CMD_RXDLY */
msdc_set_data_delay(host, dly);   /* → EMMC_TOP_CONTROL.PAD_DAT_RD_RXDLY */

顺序（= 厂商）：
  TX = 0                                    /* 不扫 */
  CMD 双缘 64 tap × 10 次 CMD13，取最优延迟更小的一缘
  DLY3 = 20 固定（top+0x0c）
  DAT pad 延迟走到第一个失败 tap（5 次 CMD8 判定）
  DS DLY1 0..31 扫描，5 次 CMD8 判定，取最宽窗口中心
  最终 5 次 CMD8 校验
```

### 21.1 构建/产物自检（每次出包必做）

```sh
# 1) 补丁是否真的应用
grep -E "applied 000|skipped 000" <job log>
# 2) 三阶段哨兵（构建脚本内置，缺失即失败）
grep "sentinel in" <job log>        # .o / vmlinux / arch/arm64/boot/Image 均应为 1
# 3) 产物字符串核对
for s in "HS400 cmd edge=" "dat pad delay parked at" "HS400 DS dly1=" "HS400 tuning complete at"; do
  grep -ac "$s" boot/Image; done     # 均应为 1
for s in "cmd rx dly=" "A3: HS400 tx window" "per-lane TX refined"; do
  grep -ac "$s" boot/Image; done     # 均应为 0（旧实现已移除）
```

run 948（commit `a241118`）已按上述三步核对通过：
`applied 0002` ✅、三阶段哨兵 1/1/1 ✅、新串全 1 / 旧串全 0 ✅。

### 21.2 判读要点

| 日志 | 含义 |
|---|---|
| `A3: HS400 cmd edge=E dly=D (rise R, fall F)` | CMD 路径结果；`-1` 表示该缘无窗口 |
| `A3: HS400 dat pad delay parked at N` | DAT 延迟落在第一个失败点上（厂商行为）|
| `A3: HS400 DS dly1=N window A..B run=L` | DS 采样窗；`run` 是宽度，厂商要求 ≥10 |
| `A3: HS400 tuning complete at 200000000 Hz` | 全部通过最终校验 |
| `A3: mmc error #N: ... DAT_CRC / RSP_CRC / CMD_TMO` | 真实流量错误（2 的幂限流打印）|

## 22. 看似"HS200 偶发 I/O 错误"，实为 eMMC 上电写保护区（2026-12-07 定位）

### 22.1 症状

长时间运行后 `/dev/mmcblk0` 上出现大量**写**失败（读正常）：

```
I/O error, dev mmcblk0, sector 1939040 op 0x1:(WRITE) flags 0x1000000 phys_seg 1
Write-error on swap-device (179:0:1939040)
I/O error, dev mmcblk0, sector 4639984 op 0x1:(WRITE) ...
```

同时 `dd of=/root/wtest.bin oflag=direct` 只有 983 kB/s 且 16 MB 即中断。**这不是 HS400 的问题，也与驱动无关。**

### 22.2 排查过程（结论由数据排除得出）

| 检查 | 结果 | 排除项 |
|---|---|---|
| `mmc extcsd read`: Life Time A/B | `0x04`（30–40% 用量）| 不是整盘磨损 |
| `PRE_EOL_INFO` | `0x01`（正常）| 不是寿命耗尽 |
| `USER_WP` / `PARTITIONS_ATTRIBUTE` / `ENH_SIZE_MULT` | `0x00` / `0` / `0` | 不是用户区写保护、无增强区 |
| 裸读 p44 | **108 MB/s** | 读路径正常 |
| rootfs 写 p44 | **72.8 MB/s** | **eMMC 写能力正常** |
| 裸写 p41/p42（多个偏移、4 KiB～512 KiB）| **全部 0 字节失败** | 不是局部坏块、不是请求尺寸问题 |
| 分区映射（p42 首扇区 vs 整盘同偏移 md5）| 相同 | 不是分区表错位 |
| `md0` 成员 | 只有 p45 | 不是 RAID 占用 |
| `mmc status get` | `TRANS / READY_FOR_DATA` | 卡片状态正常 |

### 22.3 根因

```sh
# mmc writeprotect user get /dev/mmcblk0
Write Protect Group size in blocks/bytes: 16384/8388608
Groups 0-33    (Blocks 0-557055)          : No Write Protection
Groups 34-34   (Blocks 557056-573439)     : Power-on Write Protection      ← p17
Groups 35-40   (Blocks 573440-671743)     : No Write Protection
Groups 41-706  (Blocks 671744-11583487)   : Power-on Write Protection      ← ★ 覆盖 p41/p42
Groups 707-14908 (Blocks 11583488-...)    : No Write Protection            ← p43 起正常
```

- **p41（start 1916928）与 p42（start 4636672）完全落在 671744–11583487 内** → 写入被卡片拒绝
- p44（rootfs，start 12468224）在保护区之外 → 读写正常
- 该保护**不体现在 `USER_WP`**（那是整盘开关），所以一开始完全看不出来
- `mmc writeprotect user set none 671744 10911744 /dev/mmcblk0` **清不掉**，重启后依旧存在 ⇒ 由 bootloader 每次开机设置（或 permanent 级）

### 22.4 处置

1. **p41/p42 弃用**：本来就是厂商保护区内的分区，不应作 swap
2. `/etc/fstab` 中 p41/p42 的 swap 行删除
3. **swap 改用 zram**（内核缺失 lzo 时用 zstd）：
   ```sh
   cat /sys/block/zram0/comp_algorithm        # 看支持哪些算法（方括号为当前）
   sed -i 's/^ALGO=.*/ALGO=zstd/' /etc/default/zramswap   # zram-tools 的配置文件
   systemctl restart zramswap && swapon --show
   ```
   若 `comp_algorithm` 里既无 zstd 也无 lz4，则需在 `kernel/6.18/config.fragment` 中补相应 `CONFIG_CRYPTO_*` 后再出包。

### 22.5 结论

- **HS200 侧没有遗留问题**：200 MHz / timing 9 / 8-bit / 1.8 V，读 108 MB/s、写 72.8 MB/s
- 之前所有"HS200 偶发 I/O 错误"均由此写保护区导致，与 mtk-sd 驱动、HS400 试验无关
- 教训：**在 eMMC 上新建分区/swap 前，先跑 `mmc writeprotect user get` 确认目标 LBA 未被厂商保护**

## 23. p41/p42 写入失败的真因：eMMC 上电写保护区（2026-12-07）

### 23.1 GPT 名字揭示了被锁对象

`lsblk -o NAME,PARTLABEL,SIZE,START` 输出与 `mmc writeprotect user get` 对照：

| WP 组 | 块范围 | 对应分区（PARTLABEL）|
|---|---|---|
| group 34 | 557056–573439 | **`seccfg`**（p17，正好 8 MiB = 1 个 WP 组）|
| groups 41–706 | 671744–11583487 | **`sec1`(p19) 起 → `system`(p42) 止**，即 `sec1 / proinfo / md1img / spmfw / scp1-2 / sspm_1-2 / cam_vpu1-3 / gz1-2 / nvram / lk / lk2 / boot / logo / odmdtbo / tee1-2 / odm / vendor / system` |

即：**被锁的是 Android 的安全分区 + 系统分区整段**（外加 `seccfg` 单独一组）。这是厂商防篡改设计。

### 23.2 我们踩的坑

我们曾把 swap 建在 **p41 = `vendor`** / **p42 = `system`** 上 —— 正好落在禁区内，所以：

- 读正常（分区内容可读）
- 写全部失败（`I/O error, dev mmcblk0, sector 4636672 op 0x1:(WRITE)`），任何偏移、任何请求大小都失败
- 驱动层不打印具体错误（HS200 内核里 `msdc_track_cmd_data()` 用 `dev_warn`，`loglevel=4` 吞掉）
- 表现上像是"HS200 偶发 I/O 错误"，实际与 HS200、与 HS400 试验**毫无关系**

### 23.3 已排除的假设

| 假设 | 证据 |
|---|---|
| eMMC 磨损 | `LIFE_TIME_EST A/B = 0x04`（30–40%）、`PRE_EOL = 0x01`（正常） |
| 整盘写保护 | `USER_WP = 0x00` |
| 增强区/分区属性 | `PARTITIONS_ATTRIBUTE=0`、`ENH_SIZE_MULT=0` |
| 分区表错位 | p42 首扇区与整盘同偏移 md5 一致（`bf619eac…`）|
| RAID 占用 | `md0` 成员只有 p45 |
| 请求尺寸 | 4 KiB 与 512 KiB 都失败 |
| 大突发/DMA | p44 写 72.8 MB/s、读 108 MB/s 正常 |

### 23.4 处置

1. p41/p42 **弃用**（它们本来就是 Android 的 vendor/system 分区）
2. `/etc/fstab` 中对应 swap 行删除
3. swap 改用 **zram**（内核缺 lzo，需 `ALGO=zstd`，配置文件 `/etc/default/zramswap`）
   或放在 **p45（`data`，102 GB，完全在保护区外）** 的 LVM 逻辑卷里
4. 若要在 eMMC 上新建任何分区/swap，**先跑 `mmc writeprotect user get`** 确认目标 LBA 不在保护区内

### 23.5 待验证（用户实验进行中）

用户已删除 p41/p42 并在该空间重建了一个 swap 分区，重启后观察：

- `mkswap` 成功 → 说明 **LK 按分区表推导保护范围**，删分区即释放该区域
- `mkswap` 失败（I/O error）→ 说明保护与分区表无关（卡片固件级/永久），软件无法解除
- p41/p42 变回 `vendor`/`system` → 说明 **LK 用内嵌分区表覆盖了 GPT**，此时只能改 LK

### 23.6 LK 侧线索（供后续）

`lk.bin`（5 MiB，`md5 be18a0a519a0db211eba4e539426e2c9`）分析结果：

- 镜像头 0x200 + ARM 跳转表 @0x200 + **Thumb-2 代码 @0x400**
- 内嵌分区表 @`0xb8140`（46 条 × 0x50 字节：index + name[32] + name2[32] + 尾部）
- WP 相关符号字符串：`set_write_prot_by_groups`、`mmc_set_write_protect_by_group`、
  `mmc_clr_write_protect_by_group`、`mmc_set_user_wp`、`mmc_set_boot_wp`、
  `[SD%d] EXT_CSD_ERASE_GRP_DEF is On/Off, wp_size = %dKB`、`write protect Done!`
- **加载基址 = `0x57000000`**（由 kaeru 自动探测得到，见 `docs/kaeru.md`）
- 该 LK 为**完全 PC 相对寻址**：7856 个字符串探针 × 全基址扫描命中率 ≈0.9%；715 个 `movw/movt`
  常量无法反推一致基址 ⇒ **静态 xref 不可行**，定位"设 WP 的调用点"必须用 Ghidra 手工分析
  或运行时 hook

### 23.7 事故记录：改分区表导致无法启动，用 `pgpt` 救回（2026-12-07）

**经过**：为验证"写保护区是否由 LK 按分区表推导"，删除了 p41(`vendor`)/p42(`system`) 并在该空间重建
了一个 swap 分区，同时调整过 `userdata` 的布局。重启后设备**卡在 logo1 后被看门狗反复重启**，
USB 不枚举。

**根因（LK 内字符串定位）**：

```
LK 文件 0xaa548:  "verify boot fail,it will power off!"
LK 文件 0xb0236:  "Dlplatform/common/avb/libavb/avb_slot_verify.c"
```

即 **AVB 校验失败**：vbmeta 中指向 `vendor`/`system` 的描述符读不到 → LK 执行 "power off" →
看门狗重启 → 循环。`logo` 在校验前绘制，所以表现为"卡 logo 后重启"。
LK 另有内嵌分区表（镜像 `0xb8140`，46 条），GPT 与它不一致时也可能触发重写/校验路径。

**恢复方法（已验证有效）**：刷入 **`pgpt` 分区**（MTK 的分区表分区）即可重建 GPT，设备恢复正常启动。
比"手动用 sgdisk 重建分区项"更稳、更快。

**教训（写进规则）**：

1. **不要在没有 `pgpt` 镜像 / 官方固件包 / SP Flash Tool 的情况下改 GPT**；
   `sgdisk --backup` 只能救"Linux 侧还能启动"的场景，救不了 LK 校验失败。
2. 改任何 GPT 前先确认：手上有 `pgpt` 镜像或完整固件包，且 BROM 可进（音量上+下+插线）。
3. **swap 永远不要放在 eMMC 保护区**（本机 = 块 671744–11583487 + `seccfg` 单独一组）：
   用 zram（`ALGO=zstd`）或 p45 上的 LVM 卷。
4. 新建分区前先跑 `mmc writeprotect user get`，确认目标 LBA 不在保护组内。

## 24. HS400 达成（2026-12-07，rev 36 / CI run #955）

### 24.1 结果

```
# cat /sys/kernel/debug/mmc0/ios
clock:          200000000 Hz
actual clock:   200000000 Hz
bus mode:       2 (push-pull)
bus width:      3 (8 bits)
timing spec:    10 (mmc HS400)        ← ★
signal voltage: 1 (1.80 V)
driver type:    0 (driver type B)
```

```
# dmesg | grep "A3:"
A3: HS400 data path configured (vendor autok_path_sel + init_hs400)
A3: HS400 cmd edge=0 dly=13 (rise 13, fall 22)
A3: HS400 dat pad delay parked at 0
A3: HS400 DS dly1=11 window 1..20 run=20
A3: HS400 tuning complete at 200000000 Hz
```

实测吞吐（`dd if=/dev/mmcblk0p44 of=/dev/null bs=1M count=512 iflag=direct`）：

| 模式 | 读速度 |
|---|---|
| HS200 @200 MHz | 108 MB/s |
| **HS400 @200 MHz** | **184 MB/s（+70%）** |

### 24.2 达成的关键（对应第 19–21 章的分析）

1. **按厂商 autok 顺序重写调优**：`autok_path_sel` → 清 TXSKEW_SEL → `init_hs400` →
   TX 平台值（全 0，不扫描）→ CMD 双沿扫描（64 tap × 10 次 CMD13，取延迟小的一沿）→
   `DLY3 = ds_dly3_hs400 = 20`（固定，不扫描）→ DAT pad delay 走到第一个失败 tap →
   DS DLY1 扫 0..31（5 次 CMD8）取最宽窗口中心
2. **CMD RX 延时写到 `EMMC_TOP_CMD`(0x11f50000+0x04)**，DS 延时写到
   **`TOP_EMMC50_PAD_DS_TUNE`(0x11f50000+0x0c)** —— 第 20 章指出的两个寄存器错误已修正
3. **`MSDC_CFG.START_BIT = 2`（rising+falling）**，仅 HS400 时有效
4. pad drive strength `0x44444` 与厂商 `DRV0` 一致；`needs_top_base` 兼容标记让驱动能访问 top 块
5. 移除所有自创逻辑（TX 扫描、DLY3 扫描、逐 lane 微调、自适应 nudging、64 KiB 上限）

### 24.3 观测到的"预期内错误"

调优扫描期间 dmesg 会有若干：

```
A3: mmc error #1/#2/#4/#8: cmd_err=-110 data_err=0 host_error=0x2     (-110 = ETIMEDOUT，CMD13 探针)
A3: mmc error #16: cmd_err=-84 data_err=-84 host_error=0x5            (-84 = EILSEQ，边界探针)
A3: mmc error #32/#64: host_error=0x1 / 0x4                           (CMD/DAT CRC，扫到窗口外)
```

这些是"找边界"必然产生的失败，**不代表不稳定**；判定标准是最终 `tuning complete` 且
`ios` 显示 `timing spec 10 (mmc HS400)`。

### 24.4 复现步骤（重要，避免以后再走弯路）

1. 用 CI 产物 `kernel-boot-<run>` 里的 **ESP 镜像整块写** `cache`(p43)：
   `dd if=esp-dvd-<run>.img of=/dev/mmcblk0p43 bs=1M conv=fsync`
2. **删掉/改名 rootfs 里的 `/boot/Image` 与 `/boot/a3.dtb`**，否则 GRUB 的 A 项会优先用
   老内核（`search --file --set=root /boot/Image`），导致"内核与 DTB 不配套"的假故障
3. `p44` 的 PARTUUID 必须等于 grub.cfg 里硬编码的 `6fce83a6-5273-4748-1145-c205ebb4b8ad`：
   `sgdisk --partition-guid=44:6fce83a6-5273-4748-1145-c205ebb4b8ad /dev/mmcblk0`
4. 校验：`cat /sys/kernel/debug/mmc0/ios` 里 `timing spec: 10 (mmc HS400)`
