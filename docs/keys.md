# 实体按键（音量上/下 + 电源）在 GRUB 阶段的映射

目标：不插 USB 键盘也能在 GRUB 菜单里操作。

| 实体键 | 映射为 | 用途 |
|---|---|---|
| 音量上 | `Up` | 上移光标 |
| 音量下 | `Down` | 下移光标 |
| 电源 | `Enter` | 确认/进入 |

实现：`Silicon/MediaTek/MediaTekPkg/Drivers/A3KeysDxe`，仅固件阶段生效，Linux 完全不受影响。

---

## 1. 硬件接线（来自厂商源码，不是推测）

音量键是**普通 GPIO**，不是 MTK 键盘矩阵。厂商板级 DTS 里：

```
keypad,volume-up   = <&pio 20 0x00>;
keypad,volume-down = <&pio 94 0x00>;
```

（出处：主线仓库 `script/a3-gpiokeys-dts.py` 头部引用厂商 DTS 的这段）

电源键不走 GPIO，走 PMIC（MT6358/MT6357）的 PWRKEY。

## 2. 寄存器（来自 OPPO Android 8 kernel-4.4）

来源：`oppo-source/A91` 仓库 `kernel-4.4/drivers/pinctrl/mediatek/pinctrl-mtk-mt6771.h`
（`mtk_pin_info_*` 表，`struct mtk_pin_info { pin, offset, bit, width, ip_num }`）。

GPIO 基址 `0x10005000`，寄存器地址 = 基址 + offset。

### GPIO 20（音量上）

| 功能 | offset | bit | width | 说明 |
|---|---|---|---|---|
| mode | 0x320 | 16 | 3 | 0 = GPIO |
| dir | 0x000 | 20 | 1 | 1 = 输入 |
| ies | 0x000 | 3 | 1 | 1 = 使能输入缓冲 |
| datain | 0x200 | 20 | 1 | 0 = 按下 |
| pullen | 0x060 | 13 | 1 | 板上已有外部上拉，未改动 |
| pullsel | 0x080 | 13 | 1 | 同上 |

### GPIO 94（音量下）

| 功能 | offset | bit | width | 说明 |
|---|---|---|---|---|
| mode | 0x3b0 | 24 | 3 | 0 = GPIO |
| dir | 0x020 | 30 | 1 | 1 = 输入 |
| ies | 0x000 | 2 | 1 | 1 = 使能输入缓冲 |
| datain | 0x220 | 30 | 1 | 0 = 按下 |

### 交叉验证

GPIO 41（USB ID 脚）在这张表里是 `datain offset 0x210 / bit 9`，
与已经跑通的 `extcon-a3-usb-id.c` 完全一致 —— 说明这份表可信。

### 顺带：主线那张表为什么是坏的

主线补丁里的 `a3_pin_tables.h` 由厂商表生成，但把十进制 bit 当十六进制写了：

```
厂商: pin20 dir bit = 20
生成: a3_dir_bit[20] = 0x20  → 32
```

移位 32 对 u32 是未定义，配置落到错误的位 → 这就是"按键实验未验证通过"的原因。

## 3. 按下判定（来自厂商 kpd 驱动）

`kernel-4.4/drivers/input/keyboard/mediatek/kpd.c`：

```c
input_report_key(kpd_input_dev, KEY_VOLUMEUP, !vol_key_info.vol_up_val);
```

`gpio_get_value()` 取反上报 → **读到 0 表示按下**（外部上拉，按键接地）。

## 4. 电源键

固件已有 PMIC 驱动，直接复用协议：

```
gMediaTekMT6358PmicProtocolGuid -> PowerButtonDebounce()
gMediaTekMT6357PmicProtocolGuid -> PowerButtonDebounce()
```

驱动先试 MT6358（本机实际使用），再退回 MT6357。两者内部都是
`Read16(TOPSTATUS) & PWRKEY_DEB`，取反即按下。

## 5. 驱动行为

- 20 ms 轮询；同一状态连续 2 次采样才算稳定（去抖）
- 按下立即上报一次，之后 500 ms 开始自动重复，间隔 200 ms
- 通过 `EFI_SIMPLE_TEXT_INPUT_PROTOCOL` 暴露给 UEFI 控制台，ConSplitter 会聚合，
  所以 GRUB 和 UEFI Shell 都能用
- 电源键映射为 `Enter`（`UnicodeChar = 0x0D`）

## 6. 验证

刷 `boot-uefi-<run>` 后：

1. 开机进 GRUB 菜单
2. 按音量下 → 光标下移；音量上 → 上移
3. 电源键 → 启动选中项

不生效时的排查（UEFI Shell，菜单 D）：

```
mm 0x10005200     # GPIO20 的 DIN，按住音量上应看到 bit20 = 0
mm 0x10005220     # GPIO94 的 DIN，按住音量下应看到 bit30 = 0
```

如果 DIN 不变化，说明引脚模式没配对（检查 0x320/0x3b0 的 mode 字段是否被其它
驱动改回）；如果 DIN 正确变化但菜单不动，说明 ConSplitter 没聚合到我们的实例，
看 `dmem` 或把 `A3KeysDxe` 的 Depex 改成依赖 ConSplitter。
