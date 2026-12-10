# PMIC 型号错配：设备树写 MT6357，芯片是 MT6358

> 这是本移植里**影响面最大**的一个 DTB bug。它不影响开机，却让所有 PMIC 寄存器操作静默失效；
> microSD 是唯一暴露出来的设备，因为它是唯一"必须由内核上电"的外设。

## 一句话

OPPO 出厂的 DTB 把 PMIC 节点的 `compatible` 写成了 `mediatek,mt6357`，而硅片是 **MT6358**。
内核因此绑 `mt6357-regulator`，用 MT6357 的寄存器地址去操作 MT6358 —— **每一次 regulator 写入都落在无关注册器上**。

## 证据链（两代厂商源码 + 主板自身）

| 来源 | 内容 |
|---|---|
| A3 8.1 源码 `mt6771.dts:4242` | `#include "mt6358.dtsi"` —— 只 include MT6358 |
| Android 10 源码 `mt6358.dtsi:15` | `compatible = "mediatek,mt6358-pmic"` |
| Android 10 源码 `mt6358.dtsi:258` | `mt6358regulator { compatible = "mediatek,mt6358-regulator"; }` |
| 主板 vendor DTB | 节点名 `mt6358-pmic`、容器 `mt6358regulator`、子节点 `mt6358_rtc` / `mt6358_gauge` / `mt6358-auxadc` |
| 主板 vendor DTB 轨清单 | 含 `buck_vproc11`、`buck_vproc12`、`buck_vgpu`、`buck_vs2`、`ldo_vbif28` —— **MT6357 没有这些轨** |
| CPU 需求 | 本板 8 核 ARM64（4×A73 + 4×A53）需要**两路 VPROC**，MT6357 硬件做不到 |
| **主板 vendor DTB 的 `compatible`** | ❌ **`mediatek,mt6357`** ← 唯一自相矛盾处 |

## 寄存器错位实证

| 寄存器 | MT6357（驱动写入）| MT6358（实际芯片）|
|---|---|---|
| LDO_VMCH_CON0 | `0x1ac4` | `0x1cd8` |
| VMCH_ANA_CON0 | `0x1c38` | `0x1e48` |
| LDO_VMC_CON0 | `0x1ab0` | `0x1cc4` |
| VMC_ANA_CON0 | `0x1c3c` | `0x1e4c` |

`regulator_enable()` → `regulator_enable_regmap()` 写 `0x1ac4` bit0 → **regmap 返回成功**（地址合法）
→ `use_count` 变 1 → **但 MT6358 上那个地址不是 VMCH 使能位** → 硬件没动。
电压读 `0x1c38` bits[10:8] → 恒为 0 → `vmch_voltages[0] = 0` → 显示 `0mV`。

## 为什么设备照样能开机

`mt6357_regulator_probe()` **没有芯片 ID 校验**，无条件注册全部 42 个 regulator 描述符：

```c
for (i = 0; i < MT6357_MAX_REGULATOR; i++)
        devm_regulator_register(&pdev->dev, &mt6357_regulators[i].desc, &config);
return 0;   /* 没有任何 chip id 检查 */
```

于是：

1. **LK/引导阶段已把开机所需的轨上电**（核心 buck、`vemc`、显示相关）。内核的错位写不会关掉它们。
2. 消费者只调 `regulator_enable()`，regmap 返回 0 就算成功，没人核对硬件。
3. **eMMC 的 vmmc 是 `regulator-fixed`**，根本不经过 PMIC —— 所以 HS400 一直正常。
4. 错位地址在 MT6358 上多数是无关位，写 1 不改变关键状态。

## 为什么偏偏 microSD 不行

microSD 是**唯一一个"开机时断电、必须由内核主动上电"的外设**：

```
卡槽 vmch/vmc 开机为关
  → broken-cd 轮询触发 mmc_power_up
  → regulator_enable(vmch) 写到 MT6357 的 0x1ac4
  → MT6358 上该地址无意义 → 卡无电
  → CMD/DAT 返回非法帧 → MSDC_INT_RSPCRCERR → REQ_CMD_EIO
  → 永远检测不到卡
```

**注意**：`RSPCRCERR` 而不是 `CMDTMO`（超时）是"卡能回但内容错"的特征，
这也是最初把排查引向"采样时序"而非"供电"的原因。

## 修复

只在 `Tools/fdt_merge.js`，纯 DTB，不重编内核：

1. **`fixPmicModel()`**：`pwrap@1000d000/mt6358-pmic` 的 `compatible`
   `"mediatek,mt6357"` → **`"mediatek,mt6358"`**
   （主线 `mt6397-core.c:434` 认的是 **无 `-pmic` 后缀**的字符串；vendor 源码用的是
   `mediatek,mt6358-pmic`，两者不同，不要混）
2. **`wireConsys()` 在 mt6358 模型下不再克隆**：保留厂商 `mt6358regulator` 容器与全部 42 个子节点，
   只补 consys 的 `vcn18/28/33-supply`；`ldo_vcn33_wifi` 加 `regulator-compatible="ldo_vcn33"`
   （驱动只有一条 VCN33 项覆盖两个 enable 位）
3. **`wireMsdc1Sd()` 在 mt6358 模型下不再克隆 vmch/vmc**：`vmmc/vqmmc` 直接指向厂商
   `ldo_vmch`(0x1c) / `ldo_vmc`(0x1d)
4. **逃生开关 `A3_PMIC_MT6357=1`**：一键生成旧的 mt6357 模型（含克隆），完全可逆

### 安全网：`regulator_ignore_unused`

换用正确驱动后，`regulator_late_cleanup()`（`core.c`）会在启动末尾关掉"无人使用"的轨。
该开关在 **`Tools/mkesp.sh` 的 GRUB 命令行**里加 —— **不能加在 DTB 的 `chosen.bootargs`**，
本板 cmdline 来自 ESP 的 GRUB 菜单项，DTB 里的 bootargs 根本不被读取（已踩过两次）。

## 风险与回滚

| 风险 | 说明 |
|---|---|
| **芯片判定错**（若真是 MT6357）| `mt6358-regulator` 会 `unsupported chip ID: 87`(0x57) 拒绝 probe → 全部 PMIC regulator 不注册。**不会写坏硬件**，但可能开不了机 |
| 约束重设 | 换用正确驱动后第一次真正加载约束，可能按 DT 的 min/max 重设某些轨电压（数值均取自厂商 DTB）|
| 影响面 | 这是**整个 PMIC 驱动**的切换，不只是 SD 卡 |

**回滚**：`cp /boot/a3.dtb.bak /boot/a3.dtb` 后重启。DTB 不进内核，回滚零成本。

**刷机时机：必须在设备旁，不要远程刷。**

## 验证

```sh
# 1) 驱动的仲裁（改动本身就是判据）
dmesg | grep -iE "mt6358|mt6357|chip id|unsupported"

# 2) 电压是否真的生效
grep -E "^ (vmc|vmch)" /sys/kernel/debug/regulator/regulator_summary
#   修好前： 0mV        修好后： 3300mV（enable 期间）

# 3) 其它 MT6358 轨是否出现
grep -iE "vemc|vcn33|vbif28|va12|vproc11|vproc12|vgpu" \
  /sys/kernel/debug/regulator/regulator_summary

# 4) TF 卡
dmesg | grep -iE "mmc1|mmcblk"; lsblk | grep mmcblk1
```

出现 `unsupported chip ID: 87` ⇒ 判定错误，回滚 DTB。

## 排查过程中被推翻的假设（留档，避免重走）

microSD 一路排查里，**有四个假设被实机数据逐一推翻**，每个都曾被"证据"支持：

| 假设 | 实机结果 | 当时为什么会误判 |
|---|---|---|
| 引脚没有复用 | ❌ 6 个脚 `mode=1`（MSDC1）| pinctrl MODE 偏移算错（`0x300+pin*0x10` 而非 `0x300+(pin/8)*0x10`），读到的是地址空洞里的 0 |
| MSDC1 时钟门控关着 | ❌ `STA0=0x7800`，bit4/16 均为 0 | 同上，基于假数据推断 |
| pad 的 IES 输入缓冲关闭 | ❌ `0x11E80000=0xFFFF` 全开 | pad bank 写错（`iocfgg_2` vs `iocfg_1`，`i_base` 是**数组下标**不是名字里的数字）|
| top 块调参导致采样错 | ⚠️ 位确实被置上了，但**不是根因** | 驱动每轮 rescan 重写，手动清零无法证伪；真正的判断来自"电压恒为 0mV" |

**教训**：每次读硬件寄存器，先用厂商源码交叉验证**地址本身**（`i_base` 是下标、
`PIN_FIELD` 的 offset 是 `s_addr + x_addrs*(bits/32)`），再看值。
地址错的时候，读回来的数据是自洽的，会一路支持错误结论。

## 相关文档

- `docs/emmc-timing.md` —— eMMC HS400 移植
- `docs/vpu-status.md` —— VPU 内核侧状态
- 补丁：`kernel/6.18/patches/0004-a3-msdc1-skip-emmc-top.patch`（MSDC1 不套用 eMMC top 块调参）
