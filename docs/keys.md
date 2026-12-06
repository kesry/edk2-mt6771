# 实体按键在 GRUB 里选系统（音量上/下 + 电源）

目标：不插 USB 键盘，用手机实体键在 GRUB 菜单里上下选择、确认。

| 实体键 | 上报给 UEFI | GRUB 里的效果 |
|---|---|---|
| 音量上 | `SCAN_UP` | 上移光标 |
| 音量下 | `SCAN_DOWN` | 下移光标 |
| 电源 | `CHAR_CARRIAGE_RETURN` | 回车确认 |

结论：**已实现**（2026-12-06，run 891）。固件与内核分工如下：按键**只在 UEFI 阶段生效**，Linux 侧不参与。

---

## 1. 三个键各自接在哪（全部来自 android10 厂商源码与 vendor LK DTB）

| 键 | 硬件路径 | 依据 |
|---|---|---|
| **音量上** | **PMIC（MT6358）的 rst/home 键** | `kpd.c`：`if (kpd_dts_data.kpd_sw_rstkey == KEY_VOLUMEUP) vol_key_info.homekey_as_vol_up = true;`，且 LK DTB 里 `mediatek,kpd-sw-rstkey = 0x73`（115 = KEY_VOLUMEUP）|
| **音量下** | **GPIO 94 的裸电平** | LK DTB `kp@10010000`：`keypad,volume-down = <&pio 94 0x00>` |
| **电源** | PMIC 的 pwr 键 | `mediatek,kpd-sw-pwrkey = 0x74`（116 = KEY_POWER）|

**这就是"音量上一直能用、音量下一直不能用"的根本原因**：音量上走 PMIC 协议（`HomeButtonDebounce`），固件里现成可用，完全不需要配置引脚；音量下是裸 GPIO，在 Linux 里由 pinctrl 框架代劳（`volume_down_as_int` 状态：function 0 + input-enable + bias-pull-up），**而 UEFI 没有 pinctrl 框架**，没人配这颗 pad。

顺带：LK DTB 里 `keypad,volume-up = <&pio 20 0>` 这个属性在本工程**不被使用**——`homekey_as_vol_up` 为真时，厂商驱动整段跳过 GPIO 音量上的配置（`kpd.c` 里 `if (!vol_key_info.homekey_as_vol_up)`）。所以不要去配 GPIO 20，那是死的。

## 2. 固件里的结构：用厂商两段式框架，不要自己注册控制台

```
GenericKeypadDeviceDxe    产出 KEYPAD_DEVICE_PROTOCOL + KeypadDevicePath
        ↓
KeypadDxe                 消费它，安装 SimpleTextIn / SimpleTextInputEx
        ↑
KeypadDeviceImplLib       真正采样引脚与 PMIC 的库
        ↓
PlatformBootManagerLib    在 BeforeConsole 里把 keypad 的 DevicePath 加入 ConIn
```

三件事缺一不可，缺任何一件都是"按键没反应"：

1. **a3.dsc 里必须列这三个模块**。此前它们只在 `a3.fdf` 出现、DSC 里没有，等于从未编译进固件。
2. **`KeypadDeviceImplLib` 的实例必须是我们的那份**。`a3.dsc` 里的 `[LibraryClasses]` 映射会被之后的 `!include MT8183Pkg/MT8183.dsc` 覆盖——**真正生效的是 MT8183.dsc 里那一行**。踩过的坑：所有对引脚/极性的修改都编进了不会被链接的库，固件行为一直等于原版。
3. **BDS 必须把 keypad 加进 `ConIn`**。`KeypadDxe` 只把协议装到自己的控制器上，不会自动成为系统控制台；GRUB 读的是 `gST->ConsoleInHandle`。正确位置是 `PlatformBm.c` 的 `BeforeConsole`，与 USB 键盘、串口并列：

```c
EfiBootManagerUpdateConsoleVariable (ConIn, (EFI_DEVICE_PATH_PROTOCOL *)&mUsbKeyboard, NULL);
EfiBootManagerUpdateConsoleVariable (ConIn, (EFI_DEVICE_PATH_PROTOCOL *)&mInternalKeypadDevicePath, NULL);
```

**不要**在 DXE 驱动里自己写 `ConIn` 变量、也不要改 `gST->ConIn`/`ConsoleInHandle`：实测三种偷跑方式全部导致**黑屏但系统仍启动**——控制台已激活时换输入设备，ConSplitter 重建控制台句柄，ConOut 侧落到没有输出设备的句柄上。BDS 在控制台连接之前执行，就没有这个问题。

## 3. 音量下这颗 pad 在 UEFI 里怎么配

UEFI 没有 pinctrl，必须自己写寄存器。字段位置全部来自厂商规格表
`drivers/pinctrl/mediatek/pinctrl-mt6771.c`，其中 `PIN_FIELD_BASE(s_pin, e_pin, i_base, s_addr, x_addrs, s_bit, x_bits)`
的实际位号是 **`s_bit + (pin - s_pin) * x_bits`**（不是 `s_bit`；按组首引脚算会全部错开）。

`i_base` 是 IOCFG bank 索引，来自 LK DTB 的 `reg_bases` 顺序：

```
0 gpio@10005000   1 iocfg_0@11f20000   2 iocfg_1@11e80000   3 iocfg_2@11e70000
4 iocfg_3@11e90000   5 iocfg_4@11d30000   6 iocfg_5@11d20000   7 iocfg_6@11c50000
8 iocfg_7@11f30000
```

GPIO 94 的完整配置（**实现位置：`KeypadDeviceImplLib.c` 首次 `GetKeys` 里，只做一次**）：

| 项目 | 寄存器 | 位 | 值 |
|---|---|---|---|
| 功能选择 | `0x10005000 + 0x3B0`（MODE，+0x8 为 clear）| bit 24..27 | 清 0 → GPIO |
| 方向 | `0x10005000 + 0x020`（DIR，+0x8 为 clear）| bit 30 | 清 0 → 输入 |
| 输入使能 | `0x11D20000 + 0x000`（IES）| bit 5 | 置 1 |
| 上拉 | `0x11D20000 + 0x0C0`（PUPD/R1R0）| bit 14 = 1，bit 12/13 = 0 | pull-up, R1R0=00 |
| **读电平** | `0x10005000 + 0x220`（DIN）| bit 30 | 1 = 松开，0 = 按下 |

要点：

- **必须直接读 DIN 寄存器**，不要用 GPIO 协议的 `Get()`：它先看方向位，方向为"输出"时返回 DOUT（未驱动的 pad 恒 0），于是按键永远像"按住"。
- 极性：**按下 = 低电平**（`kpd.c`：`input_report_key(..., !vol_key_info.vol_down_val)`）。
- 写寄存器放在**第一次轮询**而不是库构造函数里：构造函数运行时控制台尚未建立，一旦出错就是黑屏不能启动。已验证 `0x11D20000` 与 `0x10005000` 两个块在该固件里都可访问。

## 4. 防"幽灵按键"

`KeypadDeviceImplGetKeys()` 里有两个必须处理的问题：

1. **`IsPressed` 不能跨键共享**（基线代码声明在循环外且不清零，一个键判为按下会让同一轮后续键也"按下"）。每个键开始前清零。
2. **GPIO 键必须先被看到一次"松开"电平**才允许上报按下。这样即使 pad 因未配置好而恒读 0，后果也只是"这个键暂时无效"，而不是"菜单自己往下滚"。

## 5. 排错备忘（都是踩过的坑）

| 现象 | 原因 |
|---|---|
| 刷了固件按键没反应，`ConIn` 里也没有 keypad | BDS 那一行没加，或 `KeypadDxe`/`GenericKeypadDeviceDxe` 不在 DSC 里 |
| 改了引脚/极性毫无效果 | 库映射被 `!include MT8183.dsc` 覆盖（见 §2 第 2 条）|
| 黑屏但系统能启动 | 有人在 DXE 驱动里写 `ConIn` 变量或改 `gST->ConIn` |
| 黑屏且不进系统 | 在库构造函数里写 MMIO；或 BASE 类型库里调用 `gRT->SetVariable`（`gRT` 为 NULL）|
| 音量下一直触发 | pad 恒读 0 + 极性为"低=按下"；查方向位（是否输出）与 DIN 直读 |
| 想在 Linux 侧核对引脚 | `mount -t debugfs none /sys/kernel/debug`；`/sys/kernel/debug/pins` 的 `io` 列可信，`ien/ie` 列**不可信**（`a3_ies_addr` 落在 GPIO 块 0x000，读的其实是 pin2/pin3 的方向位）|

RELEASE 构建里 `DEBUG()` 全部被编译掉，所以没有任何日志可看；调试只能靠行为（屏幕/菜单）或写 UEFI 变量（务必从 DXE 驱动里写，不能用 BASE 库）。

## 6. 涉及文件

| 文件 | 作用 |
|---|---|
| `Silicon/MediaTek/MediaTekPkg/Drivers/GenericKeypadDeviceDxe/` | 产出 KEYPAD_DEVICE_PROTOCOL |
| `Silicon/MediaTek/MediaTekPkg/Drivers/KeypadDxe/` | 装 SimpleTextIn/Ex |
| `Silicon/MediaTek/MediaTekPkg/Library/KeypadDeviceImplLib/` | MT6771 采样实现（本板唯一改动点）|
| `Silicon/MediaTek/MT8183Pkg/MT8183.dsc` | `KeypadDeviceImplLib` 映射到上面那份（**真正生效的位置**）|
| `Platform/OPPO/A3Pkg/a3.dsc` | 三个 keypad 模块加入 `[Components.common]` |
| `Platform/OPPO/A3Pkg/a3.fdf` | 三个模块进 FV |
| `Silicon/MediaTek/MediaTekPkg/Library/PlatformBootManagerLib/PlatformBm.c` | `BeforeConsole` 里把 keypad 加入 `ConIn` |

`Silicon/MediaTek/MediaTekPkg/Drivers/A3KeysDxe/` 是早期自研实现，**已退出 FDF**，保留作参考：它自己注册控制台，正是黑屏的来源。
