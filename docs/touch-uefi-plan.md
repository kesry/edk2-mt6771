# UEFI 阶段触摸屏（NT36672A）移植可行性方案

> 状态：**调研/方案，不含实现代码**。最后核对：2026-12-11。
> 目标读者：决定"要不要做触摸"的 lead，以及之后接手的实现者。
> 结论摘要见第 8 节。所有事实都给出来源；无法确认的集中在第 9 节。

---

## 0. 一句话结论

- 这块屏的触摸 IC 是 **Novatek NT36672A（TDDI）**，挂在 **GPIO82/GPIO83 上的软件 I2C**（不是 MTK 硬件 I2C 控制器），
  地址 `0x62`，协议已经完整掌握（厂商源码 + 我们自己 Linux 驱动双份印证）。
- EDK2 侧**不需要**写 MTK I2C 控制器驱动：`Mt6771VbusDxe` 里已经有一份被真机验证过的 MTK **I2C v2** 主机实现
  （12 条总线 + 时钟门 + 时序），而触摸这条总线可以**纯 GPIO 位翻转**，连同 GPIO 寄存器布局都是现成的
  （`MtkGpioDxe` / `KeypadDeviceImplLib` / Linux 驱动三方一致）。
- 中断**不需要**：rEFInd 的指针协议本来就是"每次 `GetState()` 读一次"，配一个 10 ms 定时事件即可。
- 但有**更便宜的替代**：rEFInd 的文本模式菜单是**竖排**、`Up/Down` 直接移动选择，现有音量键立刻可用，
  **零固件改动**（第 7 节）。所以真正的问题不是"能不能做触摸"，而是"要不要为图标菜单付 3–8 人日 + 无串口调试风险"。

---

## 1. 触摸 IC：型号、总线、上电、报文

### 1.1 型号与驱动归属

| 事实 | 证据 |
|---|---|
| 芯片 = **NT36672A**（TDDI，触摸核与显示驱动同一 die） | 厂商板级 DTS：`chip-name = "NT36672A"` — `oppo-source/A3-8.1-kernel-source:arch/arm64/boot/dts/mediatek/oppo6771_18611.dts:412-417` |
| compatible = `nova-nt36672`，`reg = <0x62>` | 同上 `:412-414`；运行期 DTB `Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb` 里 `/i2c-touch/touch@62` 同样是 `reg = <0x62>` |
| 驱动框架是 **OPPO 自己的 nova/touchpanel 框架**，不是 MTK 的 `tpd` | `drivers/input/touchscreen/oppo_touchscreen/Novatek/NT36672/nvt_drivers_nt36672.c`（3681 行，`TPD_DEVICE "nova-nt36672"`），板级 DTS 把节点挂在 `&i2c0` 而不是 `&touch` |
| MTK `tpd` 框架的 `NT36xxx` 也存在，但**不是这块板用的** | `drivers/input/touchscreen/mediatek/NT36xxx/` 存在；运行期 DTB 里 `/touch`（`mediatek,touch`）只剩 `compatible`，参数全在 nova 节点上 |
| 触摸参数：1080 × 2280，最大 10 点，TX/RX 16×36 | 板级 DTS `:424-427`（`touchpanel,panel-coords = <1080 2280>`）；`a3-v186-tgpio.dtb` 的 `/touch` 里 `tpd-resolution = <0x438 0x780>` = 1080×1920（tpd 那套是给旧框架的，与 nova 无关） |

### 1.2 总线：**软件 I2C（i2c-gpio），不是硬件 I2C 控制器**

这是整个调研里最关键的一条，和"i2c-13 = 13 号硬件控制器"的直觉不同。

| 事实 | 证据 |
|---|---|
| 厂商板级 DTS 把它放在 `&i2c0`（硬件 0x11007000）下 | `oppo6771_18611.dts:373`（`&i2c0 {`）、`:412`（`nova_nt36672@62`） |
| **但我们这块板实际生效的是 GPIO 位翻转总线**：`sda = GPIO82`、`scl = GPIO83`，`i2c-gpio,delay-us = 1` | 运行期 DTB `a3-v186-tgpio.dtb` 的 `/i2c-touch` 节点：`compatible="i2c-gpio"`, `sda-gpios=<&pio 0x52 2>`, `scl-gpios=<&pio 0x53 2>`；同样内容见我们自己的板级 DTS `kernel/6.18/patches/0005-a3-mainline-dts.patch:2810-2823`（注释："Touch bus, bit-banged on the i2c0 pins (GPIO82 SDA / GPIO83 SCL)"） |
| 引脚复用：GPIO82/83 → `FUNC_SDA0` / `FUNC_SCL0`（mode 1） | `kernel/6.18/patches/0001-a3-6.18-board-ports.patch:421-426`（`i2c0_pins`，`PINMUX_GPIO82__FUNC_SDA0`） |
| **教训**：硬件 i2c0 控制器看不到这颗芯片，同一对 pad 上的位翻转总线可以 | 我们自己驱动的文件头注释：`0001-a3-6.18-board-ports.patch:7712-7716`"the hardware i2c0 controller never sees the chip, while a bit-banged bus on the very same pads (82/83) works, so the device is instantiated under the i2c-gpio node" |
| 为什么 Linux 侧会这样（未查实）：厂商代码里 I2C0 的 pad/IO 配置区在 `0x11000080`，且 `mediatek,hs_only` | `oppo-source/A3-8.1-kernel-source:arch/arm64/boot/dts/mediatek/mt6771.dts:538-553` |

**对 UEFI 的含义**：不需要 MTK I2C 控制器驱动就能读触摸。位翻转 I2C 在 UEFI 里约 120 行 C，
且 GPIO 的 mode/dir/dout/din 寄存器布局在本仓库里已有三份一致的实现（见 1.5）。

### 1.3 供电与复位

| 事实 | 证据 |
|---|---|
| `reset-gpio = <&pio 42 0x00>` → **GPIO42**，高有效 | `oppo6771_18611.dts:418` |
| `irq-gpio = <&pio 1 0x2001>` → **GPIO1**，`0x2001` 含 active-low | `oppo6771_18611.dts:417`；`interrupts = <1 0x00 1 0>` + `interrupt-parent = <&pio>` `:415-416` |
| 1.8V 供电 = **MT6358 `VLDO28`（`ldo_vldo28`）**，且 **`regulator-default-on = 1`** | 运行期 DTB `lk-vendor.dtb` 的 `/touch` 节点：`vtouch-supply = <0x8b>`，phandle 0x8b = `/pwrap@1000d000/mt6358-pmic/mt6358regulator/ldo_vldo28`，该节点带 `regulator-default-on` |
| 厂商驱动的取点路径**不做任何 regulator 操作** | `nvt_drivers_nt36672.c:1596-1652`（`nvt_get_touch_points()` 只有 i2c 读） |
| 复位脉冲时序（我们 Linux 驱动实测口径）：mode=GPIO → dir=out → 高 20 ms → 低 20 ms → 高 120 ms | `0001-a3-6.18-board-ports.patch:8017-8043`（`nt_reset_pulse()`） |

**对 UEFI 的含义**：VLDO28 默认常开，可以**先假设不用动 PMIC**（未实测，见第 9 节）。
复位脚 GPIO42 在 UEFI 阶段没有任何其他用途冲突（`a3.fdf` 里键位用 GPIO94 + PMIC，USB 用 PHY 寄存器）。

### 1.4 报文协议（全部有出处，可直接照抄）

寄存器/地址常量（厂商头文件 `nvt_drivers_nt36672.h`）：

```
:29  #define I2C_HW_Address   0x62    // 芯片命令通道（bootloader 命令）
:31  #define I2C_FW_Address   0x01    // 固件数据通道（页切换 + 读事件）
:33  #define POINT_DATA_LEN   65
:86-90  RESET_STATE_INIT=0xA0 … RESET_STATE_MAX=0xAF
:103  EVENT_MAP_RESET_COMPLETE = 0x60
```

事件缓冲区地址 `EVENT_BUF_ADDR = 0x21C00`：`nvt_drivers_nt36672.c:99-101`（`NT36672A_memory_map`）。

初始化/读取序列（`nvt_drivers_nt36672.c`）：

| 步骤 | 协议 | 出处 |
|---|---|---|
| 1. 复位脉冲 | GPIO42 高 20 ms → 低 20 ms → 高 120 ms | 本仓库 Linux 驱动 `:8017`（厂商侧只有 `nvt_reset_gpio_control()` `:1450-1458`，时序由 OPPO 公共层给） |
| 2. bootloader reset | 向 **0x62** 写 2 字节 `{0x00, 0x69}`，然后 **35 ms** | `:272-288`（`nvt_bootloader_reset()`） |
| 3. 等芯片就绪 | 从 **0x01** 读 `0x60` 起 6 字节，等 `buf[0] ∈ [0xA0, 0xAF]`，每 10 ms 重试，最多 100 次 | `:455-478`（`nvt_check_fw_reset_state()`） |
| 4. 选页到事件区 | 向 **0x01** 写 3 字节 `{0xFF, 0x02, 0x1C}`（即 `0x21C00 >> 16/8`） | `:490-493`、`:517-520`（`nvt_read_pid` / `nvt_get_fw_info` 同一写法） |
| 5. 读一帧 | 向 **0x01** 写 1 字节寄存器号 `0x00`，然后读 `len-1` 字节（一次读 61–65 字节） | `:255-269`（`nvt_i2c_read`，`touch_i2c_read(client, &buf[0], 1, &buf[1], len-1)`） |
| 6. 解析点 | 见下 | `:1596-1652` |

单点记录（每点 6 字节，`i` 从 0 起，`pos = 1 + 6*i`）：

```
state = buf[pos+0] & 0x07          // 1 = down, 2 = move
pid   = (buf[pos+0] >> 3) - 1      // 手指编号 0..9
x     = (buf[pos+1] << 4) | (buf[pos+3] >> 4)
y     = (buf[pos+2] << 4) | (buf[pos+3] & 0x0F)
w     = buf[pos+4]                 // 接触宽度
p     = buf[pos+5]                 // 压力；前两点的高字节在 buf[63]/buf[64]
```

出处：`nvt_drivers_nt36672.c:1611-1645`；本仓库 Linux 驱动同构实现 `0001-a3-6.18-board-ports.patch:8156-8185`。
坐标范围 0..1079 / 0..2279（面板 1080×2280，`NT_X_MAX/NT_Y_MAX` 见 `:7770-7772`）。

**厂商固件已经烧在芯片 flash 里**，UEFI 只需"复位 + 叫醒 + 读事件区"，**不需要下载固件**
（厂商的 `nvt_fw_update()` / `Write_Flash()` 是给 Android OTA 用的，UEFI 完全不碰）。

**实测出来的坑（建议直接抄进实现）**：这颗 IC 会吐**幽灵点**（`w` 为 1/3，真实手指 `w ≥ 5`），
还会在单帧里跳 400+ 像素。本仓库 Linux 驱动里的四条过滤规则值得照抄：
`w < 5 丢弃`、`连续 3 帧才算按下`、`60 px 内去重`、`单帧位移 > 400 px 视为毛刺`
（`0001-a3-6.18-board-ports.patch:7762-7768` 的参数定义、`:8160-8200` 的判定）。

### 1.5 GPIO 寄存器布局（UEFI 侧已有三份一致实现）

| | 值 | 出处 |
|---|---|---|
| GPIO 块基址 | `0x10005000` | `Silicon/MediaTek/MT8183Pkg/Library/MtkGpioImplLib/MtkGpioImplLib.c:7-16`（`PlatformInfo`）；`KeypadDeviceImplLib.c:263`（`A3_GPIO_BASE 0x10005000`）；Linux 驱动 `:7754`（`PIN_BASE 0x10005000`） |
| DIR | `+0x000 + (pin/32)*0x10`，1 = 输出 | `MtkGpioDxe.c:88-110` |
| DOUT | `+0x100` | `MtkGpioImplLib.c:12` |
| DIN | `+0x200` | `:13` |
| MODE | `+0x300 + (pin/8)*0x10`，每脚 4 bit | `MtkGpioDxe.c:19-24`（`PIN_MODE_BIT(P) = (P%8)*4`） |
| SET/CLR 镜像 | `+0x4 / +0x8` | `MtkGpioImplLib.c:9-10` |
| 引申：pin42 复位 = MODE `0x350` bit8，DOUT `0x110` bit10；pin82/83 = MODE `0x3a0` bit8/12，DIR `0x020` bit18/19，DIN `0x220` bit18/19 | | Linux 驱动 `:7774-7806` 的常量表，可直接换算核对 |

`MtkGpioDxe` 已经在 FDF 里（`Platform/OPPO/A3Pkg/a3.fdf:125`）并提供 `MTK_GPIO` 协议
（Get/Set/GetDir/SetDir/SetMode/GetMode/SetPullUpDown，见 `Silicon/MediaTek/MediaTekPkg/Include/Protocol/MtkGpio.h`），
所以触摸驱动可以**复用协议**也可以像 `A3KeysDxe` 一样直接 MMIO。两种都比从零写 GPIO 便宜。

---

## 2. I2C 控制器（如果走硬件 I2C 才有意义）

### 2.1 MT6771 用的是 MTK I2C **v2**

| 事实 | 证据 |
|---|---|
| `mt6771_compat = { .dma_support = 2, .idvfs_i2c = 1, .set_dt_div = 1, .set_ltiming = 1, .set_aed = 0, .check_max_freq = 1, .ext_time_config = 0x1801, .ver = 0x2 }` | `oppo-source/A3-8.1-kernel-source:drivers/i2c/busses/i2c-mtk.c:1827-1837` |
| v2 寄存器偏移表（`V2_OFFSET_DATA_PORT=0x00 … V2_OFFSET_FIFO_STAT=0xF4`） | `drivers/i2c/busses/i2c-mtk.h:232-273`（`enum I2C_REGS_OFFSET_V2`） |
| 本仓库 `Mt6771VbusDxe` 里的偏移**逐个对得上** | `Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771VbusDxe/Mt6771VbusDxe.c:58-95`（注释即引用 `i2c-mtk.h`） |

老的 `mtk-i2c`（v1，`i2c-mtk.h` 里 `I2C_REGS_OFFSET`）在 MT6771 上**不适用**；
Vbus 驱动文件头明确记录"v1 layout used earlier was wrong for this controller"（`Mt6771VbusDxe.c:56-62`），
这是踩过坑的结论。

### 2.2 总线基址 / 时钟门 / 中断

| I2C | 基址 | INFRA_AO 时钟门 | GIC SPI（来自 vendor dtsi） |
|---|---|---|---|
| I2C0 | `0x11007000`（+ pad/IO 配置区 `0x11000080`，0x80 字节） | INFRA0 `+0x80` bit11 | 81（level low） |
| I2C1 | `0x11011000`（+`0x11000480`） | INFRA0 bit12 | 85 |
| I2C2 | `0x11009000`（+`0x11000280`） | INFRA0 bit13 | 83 |
| I2C3 | `0x1100F000`（+`0x11000400`） | INFRA0 bit14 | 84 |
| I2C4/5 | `0x11008000` / `0x11017000` | INFRA2 `+0xA4` bit7 / bit18 | — |
| I2C6 | `0x11005000` | INFRA3 `+0xC0` bit6 | — |
| I2C7/8 | `0x1101A000` / `0x1101B000` | INFRA3 bit22 / bit23 | — |
| I2C9/10/11 | `0x11014000` / `0x11015000` / `0x11016000` | 在 `clk-mt6771.c` 里没找到门控位 | — |

- 基址表与门控表：`Mt6771VbusDxe.c:196-212`（`mI2cBases[]`）与 `:421-461`（`mI2cGates[]`，注释里写明取自 `clk-mt6771.c`）。
- i2c0 的 dtsi 定义（含 `clock-div = <5>`、`clock-frequency`、`mediatek,hs_only`）：`mt6771.dts:538-553`；
  运行期 DTB 里 `clock-frequency = 0x61A80` = 400 kHz。
- 26 MHz 源、`clock-div=5` 下 100 kHz 的时序值已在 Vbus 驱动里算好并验证：
  `TIMING=0x051A|TIMEOUT_EN`、`LTIMING`、`HS=0x0003|(5<<12)|(26<<8)`、`CLOCK_DIV`、`EXT_CONF=0x1801`
  （`Mt6771VbusDxe.c:146-158`、`:296-310`）。400 kHz 只需按 `mtk_i2c_calculate_speed()` 重算 sample/step。

### 2.3 EDK2 侧现状

| 事实 | 证据 |
|---|---|
| 固件里**没有**通用 I2C 控制器驱动/协议，但在 **Vbus 驱动里内嵌了一份可用的 v2 主机实现**：开时钟门、编程时序、`START`、轮询完成，写/写-读都实现了 | `Mt6771VbusDxe.c:263-282`（ungate）、`:284-310`（prepare+timing）、`:311-370`（`I2cWaitCompletion`）、`:371-394`（`I2cWriteBytes`）、`:395-446`（`I2cWriteReadBytesEx`）、`:483-499`（`I2cSelectBus`） |
| 这是**真机验证过**的（USB host 的 VBUS 5V 就是靠它开起来的） | `README.md` 状态表 "USB host（xHCI + VBUS）✅ 已验证"；`Mt6771VbusDxe.c:3-6` |
| `Silicon/MediaTek/MediaTekPkg/Include/Protocol/EFII2C.h` **不能用**：它是高通 QcomI2C 协议（`QCOM_I2C_PROTOCOL_GUID 0xb27ae8b1…`），全仓库**没有任何实现者** | `EFII2C.h:3-11`；`grep -rn "EFII2C\|gEfiMtkI2c"` 只命中该头文件自身 |
| EDK2 上游 `MdeModulePkg/Bus/I2c/`（`I2cHostDxe` / `I2cDxe`）是**抽象总线框架**：控制器要自己实现 `EFI_I2C_MASTER_PROTOCOL`（含 request packet、异步完成、总线频率协商） | 上游目录：`MdeModulePkg/Bus/I2c/`（本站 `Common/edk2` 子模块未 checkout，无法本地引用行号） |
| 是否要 pwrap/PMIC？**触摸不需要**：VLDO28 默认常开（见 1.3） | 同上 |

**建议**：不要接 `MdeModulePkg` 的 I2C 框架（触摸驱动只想要"读 N 字节"），
把 Vbus 里那套代码抽成 `Mt6771I2cLib`（或直接在新驱动里复制一份 200 行）即可。
如果要走硬件 I2C0，**必须先解决"为什么 Linux 下 i2c0 看不到芯片"**（大概率是 pad/`0x11000080` IO 配置区或上拉），
否则会在 UEFI 里重演同一个坑。

---

## 3. 中断 vs 轮询

### 3.1 中断路径存在，但不值得走

| 事实 | 证据 |
|---|---|
| 触摸中断是 **EINT1（GPIO1）**，EINT 控制器是 pinctrl 块 `0x1000b000`，挂 **GIC SPI 177，电平高** | 运行期 DTB：`/1000b000.pinctrl interrupts = <0 0xb1 4>`、`interrupt-controller`、`#interrupt-cells = <4>`；vendor dtsi `mt6771.dts` 同值（`GIC_SPI 177 IRQ_TYPE_LEVEL_HIGH`） |
| GIC 是 GICv3，`0x0c000000` | 运行期 DTB `/interrupt-controller@0c000000 compatible="arm,gic-v3"`；固件已带 `ArmGicDxe`（`a3.fdf` 内） |
| EINT 需要一个"EINT 银行"编程（polarity / debounce / mask / ack + IOCFG 的 INT 使能），不是普通 SPI 语义 | 只能从 LK 二进制看到它对 0x1000b000 有初始化；细节未能确认（第 9 节） |

结论：**不要做中断**。理由：① 需要额外实现 MTK EINT 银行驱动；② 触摸一次读 61 字节，正在读的时候
中断会反复触发，还得加重入保护；③ 收益只是"省一次 2 ms 读"。

### 3.2 轮询就够，而且必须做成"事件 + 轮询"两件事

UEFI 的绝对指针协议本来就是**状态查询**语义（`MdePkg/Include/Protocol/AbsolutePointer.h:132-155`：
`GetState()` 在"状态自上次调用以来没有变化"时返回 `EFI_NOT_READY`，变化时返回 `EFI_SUCCESS`）。
但 rEFInd **不是纯轮询**，它会把驱动的 `WaitForInput` 事件塞进 `WaitForEvent` 列表：

| rEFInd 行为 | 出处 |
|---|---|
| `LocateHandleBuffer(ByProtocol, &EFI_ABSOLUTE_POINTER_PROTOCOL_GUID, …)`，逐个 `OpenProtocol` | `refind/pointer.c:31`、`:51-73` |
| `pdWaitEvent()` 直接返回 `APointerProtocol[i]->WaitForInput` | `refind/pointer.c:167-180` |
| 菜单循环把这些事件和 `ConIn->WaitForKey` 一起丢给 `BS->WaitForEvent` | `refind/menu.c:1367-1392`（`GenerateWaitList` / `WaitForInput`） |
| 拿到事件后调 `pdUpdateState()` → `GetState()`；成功才更新，并用 `CurrentX * UGAWidth / Mode->AbsoluteMaxX` 缩放 | `refind/pointer.c:190-211` |
| `Holding = ActiveButtons & EFI_ABSP_TouchActive`（**必须置 bit0**，`0x00000001`） | `refind/pointer.c:209`；常量定义 `MdePkg/Include/Protocol/AbsolutePointer.h:89` |
| **按下判定在"抬手边沿"**：`Press = LastHolding && !Holding` | `refind/pointer.c:249` |
| 抬手 → `MenuExit = MENU_EXIT_ENTER`，也就是**一次点击 = 选中并启动** | `refind/menu.c:617-650` |

**这三条直接决定了固件接口的写法**（也是整个方案里最容易翻车的地方）：

1. `Mode->AbsoluteMaxX/Y` **必须非 0**（rEFInd 拿它当除数），按面板给 `1080 / 2280`。
2. `WaitForInput` **必须是能 signal 的事件**。若它永远不 signal，rEFInd 会卡在 `WaitForEvent` 里
   （`WaitForInput(0)` 只等键和指针事件），表现为"屏幕不动、只能按键"。
   最省事的两种做法：
   - 直接把 `WaitForInput` 做成 `EVT_TIMER` 周期事件（10 ms），rEFInd 每 10 ms 醒一次再去 `GetState()`；
   - 或者 `CreateEvent(EVT_NOTIFY_WAIT, TPL_NOTIFY, …)` 造等待事件，定时器每 10 ms 读一次芯片，
     **只有状态变化时才 `SignalEvent`**（更干净，多约 15 行）。
   仓库里已有 `EVT_TIMER` 用例可抄：`Mt6771VbusDxe.c:880-882`（`CreateEvent(EVT_TIMER, TPL_CALLBACK, …)` + `SetTimer(TimerPeriodic)`）。
3. `GetState()` 的语义要严格：**按下、移动、抬起 三种"变化"都要返回 `SUCCESS` 一次**，
   抬起时连坐标一起返回（rEFInd 用返回值里的坐标决定启动哪一项），空闲时返回 `EFI_NOT_READY`。
   抬起不给 `SUCCESS`，就永远不会启动；抬起给 (0,0)，就会去启动左上角那一项。

带宽核算：位翻转 I2C 每个 bit 约 3 µs（`bb_*` 里每个相位 1 µs `udelay`），62 字节 ≈ 1.7 ms；
10 ms 轮询 → CPU 占用约 17%，对 UEFI 菜单完全可接受。

---

## 4. EDK2 模块划分与工作量

### 4.1 建议模块（MVP 用一个驱动，不做框架化拆分）

```
Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771TouchDxe/
├── Mt6771TouchDxe.inf        # DXE_DRIVER, depex: TRUE
├── Mt6771TouchDxe.c          # 入口 + 协议安装 + 定时器 + 生命周期
├── Nt36672.c/.h              # 芯片：复位、bootloader reset、状态轮询、选页、一帧解码、滤波
└── BbI2c.c/.h                # GPIO 位翻转 I2C（SDA=82 / SCL=83），或复用 Mt6771I2cLib 走 hw I2C0
```

接线：`a3.dsc` 加入 `.inf`，`a3.fdf` 加 `INF`（参照 `a3.fdf:126` 的 `SimpleFbDxe`、`:168` 的 `Mt6771VbusDxe`）。
协议安装方式参照 `SimpleFbDxe.c:463`（入口里 `InstallMultipleProtocolInterfaces`），
**不需要** `ConnectController`，也**不是** `EFI_SIMPLE_TEXT_INPUT_EX` —— 触摸和键盘是两条独立通道：
rEFInd 用 `EFI_ABSOLUTE_POINTER_PROTOCOL`，键位继续由 `KeypadDxe` 提供。

### 4.2 可抄的现成实现（框架层）

| 参考 | 位置 | 价值 |
|---|---|---|
| `MdeModulePkg/Bus/Usb/UsbMouseAbsolutePointerDxe/UsbMouseAbsolutePointer.c`（31.8 KB） | EDK2 上游 | AbsolutePointer 协议的标准骨架（Reset/GetState/WaitForInput/Mode 填写、事件生命周期） |
| `Silicon/Qualcomm/QcomPkg/Drivers/SynapticsRmi4Dxe/SynapticsTouchDxe.c`（**547 行**） | `edk2-porting/edk2-msm` 仓库 | **最贴近的例子**：I2C 触摸 → `EFI_ABSOLUTE_POINTER_PROTOCOL`，含 `CreateEvent(EVT_NOTIFY_WAIT, TPL_NOTIFY, AbsPWaitForInput, …)`（`:203-205`）、`AbsPGetState`（`:313-339`）、`AbsoluteMaxX` 的填法（`:116`）。注意它用的是高通私有 `EFII2C` 协议和 Synaptics RMI4 报文，**IC 层不能抄** |
| `MdePkg/Include/Protocol/AbsolutePointer.h` | EDK2 上游 | 协议语义（`EFI_ABSP_TouchActive=0x1` 在 `:89`，GetState 契约 `:132-155`） |

### 4.3 分阶段工作量（人日，单人）

| 阶段 | 内容 | 代码量 | 人日 | 主要风险 |
|---|---|---|---|---|
| S0 事实核对 | 确认总线（位翻转 vs hw i2c0）、VLDO28 是否常开、GPIO42 是否被别处占用 | 0 | 0.5 | 无（本方案的结论已覆盖 80%） |
| S1 底层 I/O | 位翻转 I2C（start/stop/write/read/ack）+ GPIO mode/dir/dout 配置；**或**把 Vbus 的 I2C 抽成 lib 并走 hw I2C0 | 150–250 行 | 1–1.5 | 上拉/驱动强度；hw i2c0 若走不通要回退位翻转 |
| S2 芯片初始化 | 复位脉冲、`{0x00,0x69}`、等 0xA0..0xAF、选页 `{0xFF,0x02,0x1C}`，含重试与"芯片不在"降级 | 140–180 行 | 1–2 | 芯片在 LK→UEFI 交棒时的状态未知；失败没有串口可看 |
| S3 报文与滤波 | 一帧 61–65 字节解析、单点提取、幽灵点/跳变过滤 | 100–130 行 | 1 | 幽灵点若不滤会出现"自己点自己" |
| S4 协议与事件 | AbsolutePointer 三函数 + Mode + `EVT_TIMER`/`EVT_NOTIFY_WAIT` + 卸载清理 | 160–200 行 | 1 | GetState 语义写错 → 要么点不动要么乱点（3.2 节） |
| S5 集成与实机 | dsc/fdf、refind.conf 打开 `enable_touch`、ESP 重建、实机调试 | 40–60 行 + 配置 | 1–2 | **没有串口**，只能靠屏幕输出/`SimpleFbDxe` 画字调试；每次迭代要刷机 |
| **合计** | | **≈ 600–800 行 C** | **5.5–8 天** | |

（对照：`Mt6771VbusDxe` 916 行含大量诊断/README 级注释，`A3KeysDxe` 约 1100 行。600–800 行是合理量级。）

---

## 5. 最小可行版本（MVP）

**建议 MVP = 单点 + 位翻转 I2C + 轮询 + "点哪选哪、抬手启动"。**

| 砍掉的东西 | 为什么可以砍 |
|---|---|
| 多点触摸 | rEFInd 只用一个指针状态，第 2 点以后完全无用 |
| 手势/黑屏手势/双击唤醒 | UEFI 阶段没有休眠 |
| 中断（EINT/GIC） | 轮询 10 ms 足够，且省掉 EINT 银行驱动 |
| 硬件 I2C 控制器 | 位翻转已在本板 Linux 上跑通；hw i2c0 有未解明的失败史 |
| 固件校验/升级、MP 测试、校准 | 芯片 flash 里的固件是现成的，UEFI 只读事件 |
| 虚拟按键（菜单/返回三键区） | rEFInd 用不到 |
| 压力/面积上报 | 只用 `w` 做幽灵点过滤，不上报 |

MVP 规模：**约 400–450 行**（S2+S3 里的滤波压到 10 行的"w≥5"规则），**3–4 天**可上机。
坐标映射：`AbsoluteMaxX=1080`、`AbsoluteMaxY=2280`，剩下的交给 rEFInd 缩放
（注意 GOP 是 **1088×2280**，见 `a3.dsc:47` 的 `PcdMipiFrameBufferWidth|1088`，缩放由 rEFInd 做，我们不用管）。

**"能不能只支持点一下就选中"**：可以，而且本质上就是这样 —— rEFInd 的 `Press` 是抬手边沿，
按下时高亮、抬手即启动（`refind/pointer.c:249`、`refind/menu.c:640-648`）。
所以"轻点一次"= 完整操作，不需要滑动手势。

---

## 6. LK 里有没有可抄的代码

结论：**触摸没有；I2C 有，但我们已有更好的。**

方法：手头只有二进制 `android/lk.bin`（5 MB，另有一份 `android/lk2.bin`），没有 LK 源码。
把 ASCII 串抽出来逐条看：

| 发现 | 证据 |
|---|---|
| LK **有完整的 MTK I2C 主机驱动**（含 DMA、高速模式、轮询/中断两条路径、寄存器 dump） | `lk.bin` 字符串：`[I2C-LK] %d: I2C structure:`、`[I2C-LK] Trans_len=%x,Trans_num=%x,Trans_auxlen=%x,Data_size=%x,speed=%d`、`[I2C-LK] DMA Transfer mode!`、`[I2C-LK] %d: i2c_set_speed fail,return_value=%d` 等 102 条；还有 `[GPIO] %s: 19531 open i2c-2/i2c-4 inside pull-up` 这类板级补丁 |
| LK **没有任何触摸驱动**：没有 `tpd`/`novatek`/`nt36xxx`/`request_irq` 之类的触摸符号，`touch` 只以 DT 节点名出现 | `lk.bin` 里与 touch 相关的串只有 `touch`、`mediatek,touch`、`/touch`；`nt36672` 只出现在 **DSI 屏** 名字里（`oppo17331_auo_nt36672_1080p_dsi_vdo` 等），是屏幕不是触摸 |
| LK 只是把 DT 节点透传给内核 | 同一份 LK 的 DTB `Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb` 里有完整 `/touch` 节点（`tpd-resolution=1080×1920`、`tpd-max-touch-num=5`、`pinctrl-names = default/state_eint_as_int/state_eint_output0/1/state_rst_output0/1`、`vtouch-supply=&ldo_vldo28`、`interrupts=<1 2 1 0>`） |

所以：
- **触摸驱动：无可抄**（LK 根本不点触摸；这符合 MTK 方案——触摸只在 Android 内核里跑）。
- **I2C：可以抄，但没必要**——`Mt6771VbusDxe` 里那份 v2 实现是同一套寄存器、已被真机验证，
  而 LK 源码本身拿不到（只有 bin）。真要抄，MTK 的 LK I2C 源码 `platform/mt6771/i2c.c` 在各类
  MTK LK 仓库里都能找到，但对我们没有增量价值。
- **唯一值得注意的收益**：LK 的串证实了"LK 会在启动早期把 I2C 控制器配好"，
  这与 Vbus 驱动注释一致（`Mt6771VbusDxe.c:284-291`："LK already configured this bus … a soft reset would clear TIMING/CLOCK_DIV…"），
  也就是说 UEFI 阶段**不要对触摸总线做 SOFT_RESET**（如果走硬件 I2C0 的话）。

---

## 7. 不改固件的替代方案（**先看这一节**）

### 7.1 直接用 rEFInd 的文本模式：`textonly` —— 零代码，今天就能用

rEFInd 的**文本模式菜单是竖排的**，而且竖排模式下 `SCAN_UP/SCAN_DOWN` 就是"选择项 -1 / +1"，
不是"换行"：

| 事实 | 出处 |
|---|---|
| 文本菜单样式里注释就写着 `// vertical layout` | `refind/menu.c:692-707` |
| 文本模式 `SCROLL_MODE_TEXT` 下：`SCROLL_LINE_UP` → `CurrentSelection--`，`SCROLL_LINE_DOWN` → `CurrentSelection++` | `refind/menu.c:216-249`（`UpdateScroll()` 的两个 `else` 分支） |
| 图形模式 `SCROLL_MODE_ICONS` 下：`SCROLL_LINE_UP/DOWN` 只在两行之间跳，**同一行内移动必须 `LEFT/RIGHT`** | `refind/menu.c:210-247` |
| `textonly` 会置 `AllowGraphicsMode = FALSE` | `refind/screen.c:190-193` |
| 文本模式用 `TextMenuStyle`（不是 `MainMenuStyle`） | `refind/menu.c:1800`、`:1816-1821` |

也就是说：**把 `textonly` 打开，现有三个条目（A3 fnOS / A3 ESP / GRUB）用音量上/下就能全部选到，
电源键启动，完全不需要左右键，也不需要触摸。**

实现方式（仓库里已有开关）：`Tools/mkesp.sh:60` 的 `REFIND_TEXTONLY=1`，重建 `esp-refind.img`；
或在 ESP 上直接往 `refind.conf` 加一行 `textonly`。

**代价（必须说清）**：
1. 图标/主题没了，回到纯文本竖排菜单（功能不缺）。
2. 文本模式下 rEFInd **根本不启用指针**：`PointerEnabled = PointerActive = pdAvailable();`
   只在 `if (AllowGraphicsMode)` 分支里执行（`refind/menu.c:1816-1822`）。
   所以"文本模式 + 触摸"= 无效组合；触摸只在图形模式有意义。

### 7.2 折中：让音量键同时发 UP + LEFT（约 30 行固件改动）

图形模式下 rEFInd 只用 `LEFT/RIGHT` 移动选择（`menu.c:543-556`），`UP/DOWN` 在第一行是空操作；
GRUB 的菜单是竖排、只认 `UP/DOWN`。所以给一次按键**同时入队 `SCAN_UP` 和 `SCAN_LEFT`**
（`SCAN_DOWN` + `SCAN_RIGHT`）理论上两边都能走：rEFInd 用 LEFT/RIGHT、GRUB 用 UP/DOWN。

- 落点：`Silicon/MediaTek/MediaTekPkg/Library/KeypadDeviceImplLib/KeypadDeviceImplLib.c:356/359`
  （现在 `VolumeDown → SCAN_DOWN`、`VolumeUp → SCAN_UP`），键位表在 `:195-199`。
- 风险：① 文本模式会**双步跳**（UP 和 LEFT 都移动选择，`menu.c:216-235`）；
  ② GRUB 收到 LEFT/RIGHT 的行为**未验证**；③ UEFI `SimpleTextIn` 一次只出一个键，要加一个 2 深度队列。
- 定性：**hack，可用作一晚上的临时方案，不建议进主线**。

### 7.3 其它（都有明显缺陷）

| 方案 | 问题 |
|---|---|
| 把 GRUB 当主菜单（现成竖排 + 现有按键） | 零改动，但没有图标、没有触摸；rEFInd 的优点全丢 |
| 插 USB 鼠标 + `enable_mouse` | 固件已有 `UsbMouseDxe`（`a3.fdf:175`），但需要外接鼠标，且 `enable_mouse` 与 `enable_touch` 互斥（`refind/config.c:839-849`） |
| 只留 1 个 rEFInd 条目 | 菜单没得选，等于放弃多系统 |

**结论**：如果目的只是"能在 rEFInd 里选系统" → **7.1 就够了**，成本接近 0。
只有当目的是"图形菜单 + 手指点图标"时，才需要第 1–5 节的固件工作。

---

## 8. 结论：建议做/不做

**建议：分两步，先做 7.1，再决定要不要触摸。**

1. **立刻（0.5 人日，0 风险）**：加 `textonly`，确认音量键在竖排菜单里能选到全部三个条目。
   这一步同时把"我到底需不需要触摸"这个问题问清楚——如果 textonly 就够用，触摸的钱不该花。
2. **如果明确要图形菜单 + 触摸（3–4 天 MVP / 6–8 天完整）**：按第 4 节 S1–S5 做，顺序不要变
   （先 I/O 通了再谈芯片，先芯片通了再谈协议），理由：
   - 技术可行性**高**：协议/寄存器/GPIO 布局全都有三份互相印证的现成资料；EDK2 侧缺的两块
     （I2C 主机、GPIO）在本仓库里都已经有可用实现；rEFInd 侧只要一个 `WaitForInput` + `GetState`。
   - 唯一真正的风险是**调试通道**：这台机器没有串口，每次迭代要刷机 + 看屏。建议 S2 开始就在
     `SimpleFbDxe` 的画面上打状态字（`Mt6771VbusDxe.c:225-238` 有现成的 `ScreenLog()` 写法可抄）。
3. **不建议**做的事：走硬件 I2C0（未解明的失败史）、上中断（不值得）、抄 `EFII2C.h`（高通死代码）、
   拆 `MdeModulePkg` I2C 框架（抽象层成本 > 收益）。

---

## 9. 未能确认 / 需要实机验证的点（不要当成已知）

1. **触摸在 Linux 下到底通没通**：项目 README 明确写"显示 / 触控（Linux 侧）⬜ 未验证"。
   本方案的协议来自**厂商源码**（`nvt_drivers_nt36672.c`）+ 我们自己写的 Linux 驱动（未实测），
   没有"我们在本机上真的读到过点"的证据。
2. **UEFI 阶段 VLDO28 是否始终在电**：dts 里 `regulator-default-on = 1`，但这是给内核的语义；
   LK 交棒时若关过，UEFI 里需要经 `MT6358PmicDxe` 重开（固件里有这个驱动，但没验证过触摸供电）。
3. **LK 交棒时触摸 IC 处于什么状态**（复位完成？睡眠？）——决定 S2 是否必须强制复位脉冲。
   建议实现时无条件做一次复位脉冲 + bootloader reset，宁可多花 200 ms。
4. **硬件 i2c0 为什么在 Linux 下看不到芯片**：只知道现象（我们自己驱动的注释），根因未查。
5. **GPIO82/83 是否需要内部上拉 / 是否有板载上拉**：厂商 pin table 记的是 mode 1、无内部 pull
   （`0001-a3-6.18-board-ports.patch:402-406`），位翻转总线依赖外部上拉，未实测。
6. **LK 源码不可得**（只有 `lk.bin`/`lk2.bin`），第 6 节的结论来自二进制字符串，不能反推具体初始化序列。
7. **EINT 银行（0x1000b000）的编程细节**未调研（本方案不需要）。
8. **GOP 宽度 1088 vs 面板 1080**：`a3.dsc:47` 的 `PcdMipiFrameBufferWidth|1088` 是 stride 口径还是可视宽度，
   未在实机上用 `mode` 命令确认；rEFInd 会按 `AbsoluteMaxX` 缩放，理论上不影响点击定位（最多差 0.7%）。

---

## 附录 A：关键文件与行号索引

**本仓库（EDK2 / 平台）**
- `Platform/OPPO/A3Pkg/a3.fdf:126` SimpleFbDxe；`:125` MtkGpioDxe；`:155-157` 键盘三件套；`:168` Mt6771VbusDxe；`:175` UsbMouseDxe
- `Platform/OPPO/A3Pkg/a3.dsc:47` `PcdMipiFrameBufferWidth|1088`；`:83-87` KeypadDeviceImplLib / KeypadDxe
- `Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771VbusDxe/Mt6771VbusDxe.c:58-95` I2C v2 寄存器；`:146-158` 时序常量；
  `:196-212` 总线基址表；`:225-238` ScreenLog；`:263-310` ungate/prepare/timing；`:311-446` 传输与轮询完成；
  `:421-461` 时钟门表；`:880-882` EVT_TIMER 用法
- `Silicon/MediaTek/MediaTekPkg/Drivers/MtkGpioDxe/MtkGpioDxe.c:19-24,88-110` GPIO MODE/DIR 语义
- `Silicon/MediaTek/MT8183Pkg/Library/MtkGpioImplLib/MtkGpioImplLib.c:7-16` GPIO 基址/偏移
- `Silicon/MediaTek/MediaTekPkg/Library/KeypadDeviceImplLib/KeypadDeviceImplLib.c:195-199,263,356,359` 键位与 GPIO 基址
- `Silicon/MediaTek/MediaTekPkg/Include/Protocol/EFII2C.h:3-11` 高通协议 GUID（死代码）
- `Silicon/MediaTek/MediaTekPkg/Drivers/SimpleFbDxe/SimpleFbDxe.c:463` 入口安装协议范例
- `kernel/6.18/patches/0001-a3-6.18-board-ports.patch:421-426` i2c0 引脚复用；`:7706-8440` 我们自己的 NT36672A 位翻转驱动（`:7712-7716` hw i2c0 不工作、`:7774-7806` pinctrl 寄存器、`:8017` 复位时序、`:8156-8200` 解析与滤波）
- `kernel/6.18/patches/0005-a3-mainline-dts.patch:2810-2823` `/i2c-touch` 节点
- `Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb`（运行期 DTB）、`Blob/lk-vendor.dtb`（LK DTB，含完整 `/touch`）
- `Tools/mkesp.sh:60`、`:570+`（`refind.conf` 模板，含 `@REFIND_TEXTONLY@`）

**厂商内核 `oppo-source/A3-8.1-kernel-source`（GitHub，用 API 抓取）**
- `arch/arm64/boot/dts/mediatek/oppo6771_18611.dts:412-427` 触摸节点（0x62 / GPIO1 / GPIO42 / 1080×2280）
- `arch/arm64/boot/dts/mediatek/mt6771.dts:538-553` i2c0（`0x11007000` + `0x11000080`，SPI 81，clock-div 5）
- `drivers/i2c/busses/i2c-mtk.c:1827-1837` `mt6771_compat`（`ver = 0x2`）
- `drivers/i2c/busses/i2c-mtk.h:232-273` v2 寄存器偏移
- `drivers/input/touchscreen/oppo_touchscreen/Novatek/NT36672/nvt_drivers_nt36672.c:99-101`（`EVENT_BUF_ADDR=0x21C00`）、
  `:240-269`（i2c 读写原语）、`:272-288`（bootloader reset）、`:455-478`（reset state）、`:485-505`（选页 0xFF/02/1C）、
  `:1596-1652`（点的解析）
- `drivers/input/touchscreen/oppo_touchscreen/Novatek/NT36672/nvt_drivers_nt36672.h:29-33,86-90,103`（地址/常量）

**rEFInd 0.14.2 源码（`refind-src-0.14.2.tar.gz`，主站下载）**
- `refind/pointer.c:31,51-73,167-180,190-211,249`（协议定位、等待事件、GetState 缩放、TouchActive、抬手判按下）
- `refind/menu.c:197-250`（`UpdateScroll` 文本 vs 图标两种选择语义）、`:543-556`（键处理）、
  `:617-650`（点击 → 选中并启动）、`:692-707`（文本竖排）、`:1367-1392`（WaitForEvent）、`:1800,1816-1822`（图形模式才启用指针）
- `refind/config.c:839-849`（`enable_mouse` / `enable_touch` 互斥）
- `refind/screen.c:190-193`（`textonly` → `AllowGraphicsMode = FALSE`）

## 附录 B：UEFI 侧实现要点清单（给实现者）

1. 入口里 `InstallMultipleProtocolInterfaces` 挂 `EFI_ABSOLUTE_POINTER_PROTOCOL`（不用 DriverBinding，不用 ConnectController）。
2. `Mode = { AbsoluteMinX/Y/Z = 0, AbsoluteMaxX = 1080, AbsoluteMaxY = 2280, AbsoluteMaxZ = 1, Attributes = 0 }`，**Max 不能为 0**。
3. `Reset()`：重做一次复位脉冲 + bootloader reset + 选页，状态清零，返回 `EFI_SUCCESS`。
4. `GetState()`：只在上报"按下/移动/抬起"这些**变化**时返回 `EFI_SUCCESS`，其余 `EFI_NOT_READY`；
   `ActiveButtons = EFI_ABSP_TouchActive`（按下）或 `0`（抬起），坐标=最后一次有效坐标。
5. `WaitForInput`：`CreateEvent(EVT_NOTIFY_WAIT, TPL_NOTIFY, …)`；10 ms `EVT_TIMER` 里读一帧，状态变化才 `SignalEvent`。
6. 10 ms 定时器回调里做 I2C 读，**不要在 `GetState()` 里做**长事务（rEFInd 在菜单循环里高频调用它）。
7. 卡死保护：连续 N 帧读失败 → 重新初始化（间隔 ≥1 s，最多每 5 s 一次），避免"一次毛刺就再也不响应"。
8. 滤波：`w < 5` 丢弃；同点连续 3 帧才算按下；60 px 内去重；单帧位移 > 400 px 丢弃。
9. 系统表里已有 GOP（`SimpleFbDxe`），**不要**在本驱动里再装 GOP；两者互不依赖。
10. 调试输出用 `SimpleFbDxe` 的屏幕（抄 `Mt6771VbusDxe.c:225-238`），因为**没有串口**。
