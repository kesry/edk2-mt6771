# USB 角色切换（UEFI / GRUB / Linux）

这份文档只讲一件事：这块板子的 USB 端口什么时候是 host、什么时候是 device，
以及固件和内核各自能做什么、不能做什么。

---

## 1. 源码事实

| 项目 | 值 | 出处 |
|---|---|---|
| USB 控制器 | `mtu3`，`11201000.usb3` | DTB / dmesg |
| 基础树 `dr_mode` | `peripheral` | `a3-v186-tgpio.dtb` |
| USB ID 脚 | GPIO 41 | `extcon-a3-usb-id.c` 头注释 |
| ID 寄存器 | `0x10005000 + 0x210`，bit 9 | 同上（DI 寄存器）|
| ID = 0 | 接地 → 插了 OTG 转接头 → **host** | 同上 |
| ID = 1 | 悬空 / 普通线 → **device** | 同上 |
| extcon 驱动 | `compatible = "oppo,a3-usb-id"`，200 ms 轮询 | `extcon-a3-usb-id.c` |
| 内核配置 | `CONFIG_EXTCON_A3_USB_ID=y`、`CONFIG_USB_MTU3=y`（DUAL_ROLE）| `a3_defconfig` |
| gadget 配置 | `CONFIG_USB_CONFIGFS` + `_RNDIS` + `_ECM` + `_ACM` 全 `=y` | 同上 |

`mtu3` 支持双角色，并会消费 `extcon` phandle；仓库 patch 修掉了"DUAL_ROLE 构建
总是强制 host、忽略 `dr_mode`"的问题，并加了 `a3_lazy_host` 参数。

---

## 2. 关键发现：PHY 的 host 模式不可逆

`Mt6771UsbHostInit()` 和 `Mt6771UsbPhyHostMode()` 会改写这 9 个寄存器：

| 寄存器 | 宏 |
|---|---|
| U3 PHY DTM0 | `MT6771_UPHY_DTM0` |
| U3 PHY DTM1 | `MT6771_UPHY_DTM1` |
| U3 PHY ACR4 | `MT6771_UPHY_ACR4` |
| U3 PHY ACR6 | `MT6771_UPHY_ACR6` |
| IPPC U2 端口控制 | `U3D_SSUSB_U2_CTRL_0P` |
| IPPC U3 端口控制 | `U3D_SSUSB_U3_CTRL_0P` |
| MAC 设备控制 | `U3D_DEVICE_CONTROL` |
| 电源管理 | `U3D_POWER_MANAGEMENT` |
| USB20 时序参数 | `U3D_USB20_TIMING_PARAMETER` |

**实测结论**：PHY 一旦进入 host 模式，就不再拉起 D+ 上拉电阻，PC 永远看不到
这台手机；而 Linux 的 `mtu3` 接手后**不会**把这些寄存器复位，所以该次启动内
device 模式（RNDIS 网卡 + ACM 串口）永久丢失。

这就是"刷了某个固件后插电脑没反应"的根因，在飞牛 rootfs 上表现为
"没有网卡也没有串口"，看起来像系统坏了，其实是端口角色错了。

---

## 3. 固件当前实现（截至 `ef13320`）

```
Mt6771UsbHostDxe
  ├─ 启动时读 ID 脚
  │   ├─ ID 低（插了 OTG）→ Mt6771UsbHostInit + PHY host + XHCI 注册
  │   └─ ID 高（普通线/无）→ 完全不碰 PHY，端口留给 Linux
  ├─ 快照 9 个寄存器（在任何改写之前）
  └─ ExitBootServices 回调：ID 高 → 恢复快照（把端口还给 device 状态）

Mt6771VbusDxe
  ├─ ID 脚每 200 ms 轮询
  ├─ ID 低 → BQ24196 REG01 bit5（OTG_ENABLE）打开 → 输出 5 V
  └─ ID 高 → 清除 bit5 → 不输出 5 V
```

屏幕诊断：启动前打印并停留 3 秒

```
USB ID: reg 0x10005210 = 0xXXXXXXXX  bit9=?  -> HOST / DEVICE
```

---

## 4. UEFI / GRUB 阶段的自动切换：方案与进度

### 安全铁律

**只要 ID 脚不是接地状态，固件绝不输出 5 V。**

理由：如果手机在插着普通 PC 数据线时对外输出 5 V，两端同时供电，可能损坏
PC 的 USB 口。ID 脚是硬件给出的权威信号：

| ID 脚 | 物理含义 | 固件动作 |
|---|---|---|
| 0（接地）| 插了 OTG 转接头，对方是**设备** | 允许输出 5 V，可切 host |
| 1（悬空/普通线）| 对方是**主机**（PC）| **禁止 5 V**，保持 device |

所以整个方案的前提是 **ID 脚读数可信**；测不到就必须先修引脚，不能上运行时切换。

### 需求

- EDK2 阶段：**device**（不输出 5 V、不切 host）
- GRUB 阶段：**热插拔** —— 插外设切 host，拔掉恢复 device
- 交棒给 Linux：**device**

### 关键约束

xHCI 控制器只能在 DXE 阶段绑定（`XhciDxe` 的 DriverBinding 是一次性的），
而绑定要求控制器已经上电可访问。所以必须"控制器常驻 + 端口按需切换"。

### 拆分 host 初始化

现有 `Mt6771UsbHostInit()` 可以拆成两段：

| 步骤 | 内容 | 归属 |
|---|---|---|
| 1–3 | IP 软复位、给 device IP / host IP 上电（时钟、控制器）| **阶段 A：开机就做** |
| 4–5 | U2/U3 端口 `PDN/DIS` 清零并置 `HOST_SEL` | **阶段 B：ID 低时才做** |
| 6 | PHY `FORCE_IDDIG`、`OTG_SEL`、`VBUSVALID` | **阶段 B** |

阶段 A 只让控制器活着（端口报"未连接"），端口路由仍是 device，**不输出 5 V**，
PC 完全正常地把它当设备看待。

### 状态机

```
开机（阶段 A）：IP 上电 + XHCI 注册，端口 = device，5 V 关
   │
   ├─ 每 200 ms 读 ID
   │     ID 低 → 阶段 B（HOST_SEL + PHY host + 5 V 开）→ 键盘/U 盘枚举
   │     ID 高 → 回滚（恢复快照 = device 路由，5 V 关）
   │
   └─ ExitBootServices：强制回滚到 device 路由 + 5 V 关，交给 Linux
```

热插拔能否被 `XhciDxe` 立刻发现，取决于切到 host 后 PORTSC 的
connect-change 是否触发它的中断处理；这一点需要实测（阶段 B 生效后插键盘验证）。

### 进度

| 阶段 | 内容 | 状态 |
|---|---|---|
| 1 | 9 个寄存器快照 / 恢复 | ✅ `587d3d1` |
| 2 | 拆分 host 初始化：控制器上电（A）与端口切 host（B）分开 | ⏳ 待做 |
| 3 | `ExitBootServices` 无条件回滚 + 关 5 V | ⏳ 待做 |
| 4 | 用 3 秒屏幕诊断确认 ID 脚读数可信 | ⏳ 待验证（安全前提）|

### 完成后的行为矩阵

| 固件阶段插什么 | EDK2 | GRUB | 交给 Linux |
|---|---|---|---|
| 什么都不插 | device，5 V 关 | device，5 V 关 | device |
| OTG 转接头 + 键盘 | device，5 V 关 | **host，键盘可用** | device |
| 普通 PC 线 | device，5 V 关 | device，5 V 关 | device（电脑能枚举）|

---

## 5. Linux 侧的自动切换（extcon）——尚未打通

### 现状

`a3-otg.dtb` 由 `Tools/mk-otg-dtb.py` 生成：

1. `dr_mode` 从 `peripheral` 改为 `otg`
2. `usb3` 节点加 `extcon = <&a3_usb_id>;`
3. 根节点实例化 `compatible = "oppo,a3-usb-id"` 的 extcon 节点

用这份 DTB 启动后，**端口完全无 pullup**，电脑和键盘都不认。

### 两种可能

| 现象 | 含义 |
|---|---|
| dmesg 里没有 `a3-usb-id:` 行 | extcon 驱动没 probe → mtu3 一直 defer |
| dmesg 里有 `a3-usb-id: host`（没插转接头）| ID 读成 0 → mtu3 切 host，内核里没人开 5 V → 端口全哑 |

### 判别方法

固件的 3 秒屏幕诊断会给出 `bit9` 的原始值。插/不插转接头各测一次：

- `bit9` 会变 → 引脚可用，问题在 extcon/mtu3 侧
- `bit9` 不变 → GPIO41 的 MUX 或内部上拉没配好，需要在固件里配置引脚

### 暂定策略

在 extcon 通路打通之前，**默认用基础 DTB**（`dr_mode = "peripheral"`），
保证 USB 网卡和串口可用；`a3-otg.dtb` 只作实验，改名即可启用。

---

## 6. 已知限制

- **UEFI 阶段无法"插上就变 host"而同时又天然保持 device 可用**：xHCI 在 DXE
  阶段绑定，所以方案只能是"控制器常驻 + 端口按 ID 切换"（见第 4 节）。
- **Linux 侧的 host 模式**目前只能通过 `a3-host.dtb`（`dr_mode = "host"`）
  重启进入，且依赖 `mtu3` 的 host 路径能工作（未完全验证）。
- 运行中把 OTG 转接头插在已经以 `peripheral` 启动的 Linux 上，**不会有任何
  反应** —— 这是 `dr_mode` 决定的，不是 bug。
