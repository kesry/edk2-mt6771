# rEFInd 引导管理器（arm64）

> 目标：用 rEFInd 管理多系统引导，GRUB 降为备用。
> 现有 `esp-dvd.img`（GRUB 版）**保持不变**，rEFInd 作为**独立产物** `esp-refind.img`。

## 一句话

rEFInd 在 arm64 上**能直接引导我们的内核**（不需要 GRUB 中转），因为内核开了
`CONFIG_EFI_STUB` + `CONFIG_EFI_ARMSTUB_DTB_LOADER`；**但触摸屏用不了** ——
固件没有 `EFI_ABSOLUTE_POINTER_PROTOCOL`。

## 1. 引导链

```
EDK2 固件
   ↓
EFI/BOOT/BOOTAA64.EFI  =  rEFInd
   ├─→ /boot/Image + options "dtb=/a3.dtb root=..."   ← 主路径，直接引导
   │       └─→ 内核 EFI stub 自己从 ESP 读 /a3.dtb
   └─→ /EFI/grub/grubaa64.efi                          ← 备用，原 GRUB 菜单
           └─→ A / A1 / B / C / D / E / F / G
```

**关键：aarch64 内核必须有 DTB 才能启动**，而 rEFInd 的 `manual` 条目**没有
`devicetree` 指令**（那是 GRUB 的能力）。这条限制被内核配置绕过了：

| 配置 | 作用 |
|---|---|
| `CONFIG_EFI_STUB=y` | `Image` 本身是合法 EFI 应用，rEFInd 能 `loader` 它 |
| `CONFIG_EFI_ARMSTUB_DTB_LOADER=y` | EFI stub 支持 `dtb=` 内核参数，自己用 EFI Simple File System 协议加载 DTB |

（两者已在 `work/linux-6.18.58/.config` 中确认开启）

## 2. ESP 上的路径（由 `Tools/mkesp.sh` 决定）

| 文件 | ESP 路径 | 出处 |
|---|---|---|
| 设备树 | **`/a3.dtb`**（根目录）| `mkesp.sh:347`、`:387` |
| 内核 | **`/boot/Image`** | `mkesp.sh:312` 建目录 + A3KERNEL |
| GRUB（rEFInd 版里）| `/EFI/grub/grubaa64.efi` | 新增 |
| grub.cfg | `/boot/grub/grub.cfg`、`/EFI/debian/grub.cfg`、`/grub.cfg` | `mkesp.sh:343` 等 |

## 3. `refind.conf` 结构

```conf
timeout 10
default_selection "fnOS"

# 触摸屏不可用（见第 5 节），键盘/按键导航
#enable_touch
# USB 鼠标可用（UsbMouseDxe 已在固件里）
#enable_mouse

scanfor internal,external,optical,manual

menuentry "fnOS (eMMC)" {
    loader /boot/Image
    options "dtb=/a3.dtb root=PARTUUID=6fce83a6-5273-4748-1145-c205ebb4b8ad rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
}

menuentry "Alpine (microSD)" {
    loader /boot/Image
    options "dtb=/a3.dtb root=/dev/mmcblk1p1 rw rootwait oops=panic panic=2 loglevel=4 console=tty0 console=ttyS0,921600n8 cfg80211.ieee80211_regdom=CN clk_ignore_unused pd_ignore_unused fw_devlink=off iomem=relaxed regulator_ignore_unused"
}

menuentry "GRUB (backup menu)" {
    loader /EFI/grub/grubaa64.efi
}
```

**每条 `loader` 的 `options` 里必须有 `dtb=/a3.dtb`**，否则内核拿不到设备树，
启动会在 earlycon 之后停住。

## 4. aarch64 文件系统驱动

rEFInd 的驱动放在 `EFI/refind/drivers_aa64/`，**启动时自动加载**，不需要在
`refind.conf` 里声明。

来源：`techysy/rEFInd` 仓库的 `refind-bin-0.14.2/refind/drivers_aa64/`

| 驱动 | 大小 | 文件系统 |
|---|---|---|
| `btrfs_aa64.efi` | 60,904 | Btrfs |
| `ext2_aa64.efi` | 21,928 | ext2 |
| `ext4_aa64.efi` | 22,472 | ext3 / ext4 |
| `hfs_aa64.efi` | 23,112 | HFS+ |
| `iso9660_aa64.efi` | 21,128 | ISO9660 |
| `reiserfs_aa64.efi` | 24,360 | ReiserFS |

**原生支持（无需驱动）**：FAT12/16/32 —— 这是 UEFI 固件自带的，**ESP 永远能扫**。

**0.14.2 的 aa64 没有 NTFS 驱动**（0.11.4 有 `ntfs_aa64.efi` 27,488 B）。

**扫描能力**：

| 场景 | 能扫？ |
|---|---|
| ESP（FAT32）| ✅ 固件原生 |
| ext4 分区上的 Linux | ✅ 需 `ext4_aa64.efi` |
| Btrfs 分区 | ✅ 需 `btrfs_aa64.efi` |
| XFS / JFS / ZFS | ❌ rEFInd 无驱动 |
| NTFS | ⚠️ 0.14.2 无 aa64 驱动 |

我们的 `/boot/Image` 和 `/a3.dtb` 都在 **FAT32 的 ESP 上**，所以**不需要任何额外驱动**。

## 5. 输入设备（重要）

| 输入 | 支持 | 原因 |
|---|---|---|
| **按键 / USB 键盘** | ✅ | rEFInd 标准键盘导航 |
| **USB 鼠标** | ✅ 配置 `enable_mouse` | `MdeModulePkg/Bus/Usb/UsbMouseDxe` 已在固件 FV 里（`a3.fdf:175`）|
| **触摸屏** | ❌ **不可用** | 见下 |

### 为什么触摸不行

rEFInd 的 `enable_touch` 依赖固件提供 **`EFI_ABSOLUTE_POINTER_PROTOCOL`**。
rEFInd 自己的 `refind.conf-sample` 就写明：

```
# Enable touch screen support. ... Note, however, that not all
# computers' EFIs provide the necessary underlying support!
#enable_touch
```

我们的固件**没有 I2C 触摸驱动**：

- 触摸屏是 **I2C 设备**（`nova-nt36672`，i2c-13），不是 USB
- EDK2 侧只有 `UsbMouseDxe`，**没有任何 I2C-HID / 触摸驱动**
- 全仓 `find Silicon/MediaTek -iname "*touch*"` **无结果**

### 要做触摸需要什么（未实施）

| 组件 | 说明 |
|---|---|
| MT6771 I2C 控制器 EDK2 驱动 | EDK2 侧无现成驱动 |
| nt36672 触摸 IC 驱动 | 上电序列 + 中断 + 多点坐标解析（参考 Linux `nova-nt36672`）|
| HID 多点触摸 → `EFI_ABSOLUTE_POINTER_PROTOCOL` | 协议实现 |

工作量中等偏大，**但收益不限于 rEFInd**：整个固件阶段（设置界面、启动菜单）
都能触屏。

**当前决定：暂不做触摸，用按键导航。**

## 6. 两个 ESP 产物

| 产物 | 引导链 | 用途 |
|---|---|---|
| **`esp-dvd.img`** | EDK2 → GRUB（`EFI/BOOT/BOOTAA64.EFI`）→ A/A1/B/C/D/E/F/G | **现状不变**，回退用 |
| **`esp-refind.img`**（新）| EDK2 → rEFInd → 直接引导 / GRUB 备用 | 多系统管理 |

**两个文件名必须不同**，避免刷错。

## 7. 应急：rEFInd 起不来怎么办

按可靠性排序：

1. **等 `timeout 10` 超时** → 自动进 `default_selection` 指向的系统
2. **固件 Boot Manager**：开机按厂商键进 EDK2 的 Boot Manager，手选
   `EFI/grub/grubaa64.efi`
3. **UEFI Shell**：选 GRUB 菜单里原有的 `E) UEFI Shell`（如果能进 GRUB），或从
   固件 Boot Manager 启动 Shell，然后：
   ```
   FS0:
   \EFI\grub\grubaa64.efi
   ```
4. **刷回 `esp-dvd.img`**（GRUB 版）—— 最彻底

**刷 rEFInd 版之前，确保手上有 `esp-dvd.img` 可以回退。**

## 8. 上机验证顺序

```sh
# 1) 刷 esp-refind.img 后开机，先看 rEFInd 界面出不出来
#    出来了 = 二进制正确
# 2) 选 "fnOS (eMMC)" → 确认能进系统
cat /proc/cmdline | grep -o "dtb=[^ ]*"    # 应看到 dtb=/a3.dtb
# 3) 重启，选 "GRUB (backup menu)" → 确认原菜单 A/A1/B/C/D/E/F/G 都在
# 4) 选 "Alpine (microSD)" → 确认能从 TF 卡启动
```

**任何一步失败都重启回第 1 步，rEFInd 界面还在就能重选。**

## 待确认（上机才能验证）

1. **`dtb=` 的路径语义**：是相对 ESP 根（那 `/a3.dtb` 正确）还是相对 loader 目录。
   需要看内核 `drivers/firmware/efi/libstub/` 的实现确认；若不对，试 `dtb=a3.dtb`
   或 `dtb=/boot/a3.dtb`。
2. rEFInd 是否真的能正确把 `options` 里的 `dtb=` 传给 EFI stub（字符串透传，理论上可以）。
3. `default_selection` 的匹配方式（按标题子串还是全等）。

## 相关文档

- `docs/boot-flow.md` —— 现有 GRUB 引导链（两套并存）
- `docs/sdcard.md` —— microSD 移植（D) 条目依赖它）
- `docs/pmic-mt6358.md` —— PMIC 型号修正
