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

## 7. 为什么必须同时提供 SimpleTextInputEx（源码依据）

只装 `EFI_SIMPLE_TEXT_INPUT_PROTOCOL` 时，**GRUB 完全看不到这些键**，症状就是
"菜单里按键无反应"，而固件自己的菜单（用 SimpleTextInput）却是好的。

两段源码决定了这件事：

1. GRUB 2.12 的 EFI 终端读的是 **Ex** 协议。
   `grub-core/term/efi/console.c`，`grub_efi_console_input_init()`：

   ```c
   text_input = grub_efi_open_protocol (grub_efi_system_table->console_in_handler,
                                        &text_input_ex_guid,       /* SimpleTextInputEx */
                                        GRUB_EFI_OPEN_PROTOCOL_GET_PROTOCOL);
   ```

   只有这个 open 失败，`grub_console_getkey()` 才回落到
   `con_in->read_key_stroke()`（`grub_console_getkey_con`）。

2. EDK2 的 ConSplitter 是**两张独立的表**。
   `MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitter.c`：
   - `ConSplitterConInDriverBindingStart()` 先 `ConSplitterTextInAddDevice()`，
     然后**仅当**该 handle 也有 SimpleTextInputEx 时才
     `ConSplitterTextInExAddDevice()`；
   - `ConSplitterTextInExReadKeyStrokeEx()` 只遍历 `Private->TextInExList`。

   所以只装 SimpleTextInput 的设备进了 `TextInList`，Ex 读取路径永远碰不到它。

结论：`A3KeysDxe` 必须把两个协议装在**同一个 handle**上（同一份队列、两个
WaitForKey 事件）。顺带两个实现细节：

- `SetState` 要返回 `EFI_SUCCESS`：`ConSplitterTextInSetState()` 会把第一个子设备
  的错误原样返回，返回 `EFI_UNSUPPORTED` 会让整个控制台报错。
- `RegisterKeyNotify` 必须真的成功：`ConSplitterTextInExAddDevice()` 会把聚合器上
  已注册的每个热键重新注册到新设备，任何一个失败就**放弃添加这个设备**，键会静默
  失效。

## 8. MtkGpioDxe 的 `GpioGetDir()` 曾经是坏的

`Silicon/MediaTek/MediaTekPkg/Drivers/MtkGpioDxe/MtkGpioDxe.c` 里原实现：

```c
Offset = PlatformInfo.DataInOffset + PIN_SG_OFFSET (Pin);   /* 读的是 DIN，不是 DIR */
*Direction = (GpioReg & (1 << (Pin % 32))) ? 0 : 1;         /* 极性还反了 */
```

于是 `GpioGet()`（先问方向，再决定读 DIN 还是 DOUT）在引脚为输入且线上为高
（键松开、外部上拉）时走 DOUT 分支，读到的是没有驱动过的 DOUT 位 = 0，永远
报告"按下"。修好后方向读 `DirOffset + (Pin / 32) * 0x10`，位 `Pin % 32`。

同文件另外两处一并修了：

- `PIN_MODE_BIT(P)` 原为 `((P > 8) ? (P % 8) * 4 : P * 4)`，`P == 8` 时移位 32
  （u32 未定义）。正确式 `(P % 8) * 4`，与厂商 pin 表一致
  （`mode_bit[8] = 0`、`[20] = 16`、`[94] = 24`）。
- `GpioSetPupd()` 在本 SoC 上 `PupdTable[]` 是空表（`MtkGpioImplLib.c:19`），
  查找必然落空，`PinInfo` 未初始化就被 `MmioRead32/MmioWrite32` 当地址用。
  已加"找不到就返回"。`A3KeysDxe` 也不再调用它 —— 板上是外部上拉。
