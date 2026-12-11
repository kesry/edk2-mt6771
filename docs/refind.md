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
   ├─→ rootfs(p44 ext4) 的 /boot/Image + options "dtb=boot/a3.dtb root=…"  ← 主路径，
   │       └─→ 内核 EFI stub 自己用 EFI SimpleFileSystem 打开
   │           <内核所在卷>/boot/a3.dtb
   ├─→ ESP 的 /a3-Image + options "dtb=a3.dtb …"                          ← 回退路径
   │       └─→ 内核从 ESP 根读 /a3.dtb（只读 FAT，无驱动依赖）
   ├─→ /EFI/tools/A3Reboot.efi  /  /EFI/tools/A3Shutdown.efi              ← 重启 / 关机，
   │       └─→ 各自一次 ResetSystem(EfiResetCold/EfiResetShutdown)          作为普通条目
   │           即 PSCI SYSTEM_RESET / SYSTEM_OFF（见 3.2）                  和系统条目同一排
   └─→ /EFI/grub/grubaa64.efi                                             ← 备用，原 GRUB 菜单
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

| 文件 | 在哪个分区 | 路径 | 出处 |
|---|---|---|---|
| 设备树 | **ESP（FAT32, p43）** | **`/a3.dtb`**（根目录）| `mkesp.sh` 的 `mcopy ... ::/a3.dtb` |
| 回退内核（发布版）| **ESP（FAT32, p43）** | **`/a3-Image`**（根目录）| `mkesp.sh -A` → `::/a3-Image` |
| 装机器内核 | ESP | `/Image` + `/initrd.gz` | `mkesp.sh -k/-i` |
| **主内核** | **rootfs（ext4, p44）** | **`/boot/Image`** + `/boot/a3.dtb` | 内核包 `install.sh` 写进去的 |
| GRUB（rEFInd 版里）| ESP | `/EFI/grub/grubaa64.efi` | 新增 |
| grub.cfg | ESP | `/boot/grub/grub.cfg`、`/EFI/debian/grub.cfg`、`/grub.cfg` | `mkesp.sh` 三份同一内容 |
| **图标集**（图形模式）| ESP | **`/EFI/BOOT/icons/*.png`** + `/EFI/refind/icons/*.png`（各 76 个，含 `licenses/`）| `mkesp.sh`，源来自 `Tools/fetch-refind.sh` |
| 文件系统驱动 | ESP | `/EFI/{BOOT,refind}/drivers_aa64/*.efi` | `mkesp.sh -R`，见第 4 节 |
| **重启 / 关机应用** | ESP | **`/EFI/tools/A3Reboot.efi`**、**`/EFI/tools/A3Shutdown.efi`** | `mkesp.sh -r` + `A3_TOOLS_DIR`，见 3.2 |

> ⚠️ 这张表是修正过的：`mkesp.sh` 只**建**了 `/boot` 目录放 `grub.cfg`，
> 它从来**没有**往 ESP 上写过 `/boot/Image`。ESP 上的内核是 `/a3-Image`，
> 主内核 `/boot/Image` 在 **p44 的 ext4** 上 —— 这直接决定了
> 「要不要 ext4 驱动」和「`dtb=` 写什么」（见第 3 节）。

## 3. `refind.conf` 结构

实际文件由 `Tools/mkesp.sh -r` 生成（模板在该脚本里，落到 ESP 的
`/EFI/BOOT/refind.conf` 和 `/EFI/refind/refind.conf` 两份），结构是：

```conf
timeout 10                          # REFIND_TIMEOUT 可覆盖；两种模式下都生效
default_selection "1) fnOS"         # REFIND_DEFAULT 可覆盖
use_nvram false                     # 不写 NVRAM
                                    # 默认图形模式：没有 textonly 行（见 3.1）
#use_graphics_for +linux            # 注释掉的开关，见 3.1
showtools                           # 不带参数 = 关掉第二排工具图标（见 3.2）
scanfor manual,internal,external,optical
scan_all_linux_kernels false        # 不把 ESP 上装机器 /Image 列进来
dont_scan_files + grubaa64.efi      # GRUB 只由显式条目提供，避免重复项

# 1) 主路径：rootfs 的 /boot/Image，等价于 GRUB 菜单 A
menuentry "1) fnOS: kernel from the eMMC rootfs /boot (same as GRUB entry A)" {
    icon /EFI/BOOT/icons/os_fnos.png
    volume 6FCE83A6-5273-4748-1145-C205EBB4B8AD      # p44 的 GPT 分区 GUID
    loader \boot\Image
    options "a3_kernel=prod dtb=boot/a3.dtb root=PARTUUID=6fce83a6-… …"
}

# 2) 回退：ESP 上的发布版内核，只读 FAT，最稳
menuentry "2) fnOS rollback: the released kernel on the ESP (/a3-Image)" {
    icon /EFI/BOOT/icons/os_fnos_backup.png
    loader \a3-Image
    options "a3_kernel=rollback dtb=a3.dtb root=PARTUUID=6fce83a6-… …"
}

# 3) 已移除：GRUB 条目（GRUB 仍在 ESP 上，见 3.2 末尾与 mkesp.sh 里的注释）

# 4) microSD 上的 root（只在 REFIND_TF_VOLUME 给出时是真条目，否则是注释模板）
menuentry "4) Alpine: kernel and root filesystem on the microSD card" {
    icon /EFI/BOOT/icons/os_alpine.png
    volume 1D6C6FBC-63BD-4241-8B87-D12B9D5F7AD2
    loader \boot\Image
    options "…"
}

# 5) 6) 重启 / 关机 —— 普通条目，不是 rEFInd 的工具图标（见 3.2）
menuentry "5) Reboot" {
    icon /EFI/BOOT/icons/func_reset.png
    loader \EFI\tools\A3Reboot.efi
}

menuentry "6) Shut down" {
    icon /EFI/BOOT/icons/func_shutdown.png
    loader \EFI\tools\A3Shutdown.efi
}
```

**`dtb=` 到底写什么（已查实，见第 9 节）**：`dtb=` 的路径由**内核 EFI stub** 解析，
相对的是**内核文件所在的那个卷**，不是 ESP、也不是 rEFInd 所在目录。
所以同一个 `dtb=/a3.dtb` 不可能同时对两个内核成立：

| 内核 | 内核在哪个卷 | 正确写法 | 写成 `dtb=/a3.dtb` 会怎样 |
|---|---|---|---|
| `\boot\Image`（+ `volume`） | p44 ext4 | `dtb=boot/a3.dtb` | 去 **ext4 根目录**找 `/a3.dtb` → 找不到，`Failed to load device tree!` |
| `\a3-Image`（ESP 根） | ESP FAT32 | `dtb=a3.dtb`（前导 `/` 会被去掉，写 `dtb=/a3.dtb` 也行） | 正确 |

不写 `dtb=` 的最坏情况不是"用错 DTB"，而是**根本没有 DTB**：固件没有在 EFI
configuration table 里放 device tree（`Platform/`、`Silicon/` 下没有任何
`InstallConfigurationTable` + FDT GUID 的代码），内核会打印
`Generating empty DTB`，然后在 earlycon 之后停住。

> 触摸屏不可用（见第 5 节），导航只能靠按键 / USB 键盘。图形模式下虽然画出了图标，
> 但点不了（没有 `EFI_ABSOLUTE_POINTER_PROTOCOL`），所以 `enable_mouse` 仍然不放；
> 想用 USB 鼠标导航，可以在 conf 里加一行 `enable_mouse`（固件已带
> `UsbMouseDxe`，`a3.fdf:175`）。

### 3.1 显示模式：默认图形（图标 + 菜单），`REFIND_TEXTONLY=1` 退回文本

**现在的默认是图形模式**：rEFInd 画它自己的标准界面 —— 顶部内置 banner、第一排 OS
图标、第二排工具图标、底部按键提示，菜单文字用内置的 Liberation Mono 位图字体。
这和上游 rEFInd 在 PC 上的默认外观一致。

**决定图形模式的是图标目录，不是某个开关。** `configfile.html`（`icons_dir`）原文：

> if no icons directory is found (either `icons` or one specified by `icons_dir`),
> rEFInd switches to text-only mode, as if `textonly` had been specified.

所以这次是两半改动：`Tools/fetch-refind.sh` 下载图标集，`Tools/mkesp.sh` 把图标装到
`EFI/BOOT/icons/` 和 `EFI/refind/icons/`，同时**不再**往 `refind.conf` 里写
`textonly`。

| 项 | 值 |
|---|---|
| 图标来源 | `refind-bin-0.14.2/refind/icons/` —— 与二进制同一个包（不是 `EFI/rEFInd/icons/` 那个 x64 包，两者文件集不同：x64 包没有 `vol_efi.png`、`os_uefi.png`、`os_endeavouros.png`、`os_manjaro.png`、`func_bootorder.png`、`func_install.png`） |
| 文件数 | 81（76 个 PNG + `README` + `licenses/` 里 4 份许可证），逐个固定 SHA-256 |
| 总大小 | 640,078 B（625 KiB）；ESP 上两份拷贝共约 1.21 MiB（1,266,680 B） |
| ESP 预算 | 400 MiB 镜像、实测用掉约 114 MiB，剩下约 280 MiB；1.21 MiB 毫无压力。图标源目录超过 5 MiB 时 `mkesp.sh` 会打 `note:` 提醒 |

**`refind.conf` 里故意不写**的图形选项（每条都要么需要一个没下载的文件，要么会把面板
推到它可能不支持的模式）：

| 选项 | 为什么不写 | 依据 |
|---|---|---|
| `banner` | rEFInd 自带内置 banner（就是那幅 rEFInd 图标 + 名字），`banner` 只是把它**换成图片**。包里 `banners/refind_banner.png` 是同一幅画，下载它只会在"未测过的 ARM64 图形路径"上多一次 PNG 解码，界面上看不出区别 | `configfile.html` banner 条目；`refind-bin-0.14.2/banners/` |
| `banner_scale` | 默认 `noscale`；改成 `fillscreen` 会把图拉伸满屏 | 同上 |
| `resolution` | 不写 = 保持固件已经设好的 GOP 模式。文档明确警告：给显卡合法、给面板非法的模式会让"屏幕一直黑到进 OS 重新设模式"，`max` 尤其危险 | `configfile.html` resolution 条目 |
| `icons_dir` | 默认就是 `icons`，相对二进制目录 —— 正是我们装的位置 | `configfile.html` icons_dir 条目 |
| `theme` | 需要 `themes/` 目录；本次没下载（2.2 MB，且不是 rEFInd 的默认外观） | `themes.html` |

唯一的图形相关开关写成**注释掉**的一行，留在 conf 里当文档：

```conf
#use_graphics_for +linux
```

它让 rEFInd 启动 Linux 时**不切回文本模式**，屏幕更"无缝"但没有启动信息。文档说它
只在某一款 Gigabyte 主板上是必须的（不设会挂住）；我们这块板是否受益未知，而启动信息
是这台机器上唯一的调试线索（没有可用串口之外的第二条路），所以默认不启用。

`timeout` 不受模式影响：它是全局选项，图形模式下就是画一个倒计时，
所以 `REFIND_TIMEOUT` / `default_selection` 的语义与改动前完全一致。

**退回文本模式**（两条路，任选）：

```sh
# A) 重新构建（推荐，产物可复现）
REFIND_TEXTONLY=1 Tools/mkesp-refind.sh -g …    # 写回 textonly 行，且不装图标

# B) 只改已经刷进机器的 ESP（ESP = /dev/mmcblk0p43，FAT32）
echo textonly >> /mnt/esp/EFI/BOOT/refind.conf
echo textonly >> /mnt/esp/EFI/refind/refind.conf          # 两份 conf 是同一内容
rm -rf /mnt/esp/EFI/BOOT/icons /mnt/esp/EFI/refind/icons  # 第二道保险
```

> 只加 `textonly` 就够（它显式压过图形模式）；删 `icons/` 是第二道保险，因为"没有
> 图标目录"本身就是 rEFInd 退回文本模式的触发条件。两条都做，断电重启也不可能再进
> 图形模式。

**风险（必须知道）**：上游 ARM64 移植的 `NEWS.txt` 原文是

> I couldn't get QEMU to create a video card, so I used a serial terminal, which
> means that the graphics features are untested -- I ran rEFInd with "textonly"
> uncommented in refind.conf.

即**这条图形路径上游没在真机测过**。我们这边的有利条件是：rEFInd 的图形输出走
`SimpleFbDxe` 提供的 GOP（`a3.fdf:126`），而 GRUB 的图形菜单已经在同一套 GOP 上跑起来
了（`GraphicsConsoleDxe` `a3.fdf:115`、HII 字体 `HiiDatabaseDxe` `a3.fdf:195`、
`LogoDxe` `a3.fdf:246`）。这是"有理由认为能行"，**不是**"验证过能行"。

**黑屏 / 花屏的恢复步骤**（按代价从低到高）：

1. **刷回 `esp-dvd-<n>.img`（GRUB 版）** —— 最彻底。那个镜像里根本没有 rEFInd，
   也不会有 `icons/`，开机会直接落到 GRUB 文本菜单；只要 LK/fastboot 还能用，就不
   依赖设备里的任何东西。
2. **还能进 Linux 时改 ESP**：按上面 B) 的两条命令（加 `textonly` + 删 `icons/`）。
3. **进固件内置 UEFI Shell**（`a3.fdf:229`）：`map -r` → `fs0:` →
   `\EFI\grub\grubaa64.efi` 直接跳过 rEFInd；或在 Shell 里 `edit \EFI\BOOT\refind.conf`
   加一行 `textonly`。
4. **连 Shell 都进不去**：只能 fastboot 重刷 `esp-dvd-<n>.img`。

**第一次刷图形版请守着机器看菜单**：图标行一出来就说明这条路径通了；黑屏/花屏就按
上面第 1 或第 2 条回退（`esp-dvd-<n>.img` 要在手边，见第 7 节）。

microSD 那条路（原来的 D 条目）仍然走 GRUB：rEFInd 的 `volume` 只能按
文件系统标签 / 分区标签 / 分区 GUID 认卷，而 TF 卡的分区 GUID 要插上卡格式化
之后才知道，无法在构建镜像时写死。`refind.conf` 里留了一个注释掉的模板，
要手工填 `volume` 才能用。（CI 构建时用 `REFIND_TF_VOLUME` 给出 CI 自带卡的分区
GUID，那种情况下它是真条目 —— 所以 `check-refind-conf.js` 数的是
「4 个 `menuentry` + 1 个 microSD 占位符 = 5」。）

### 3.2 重启 / 关机为什么是「独立 EFI 应用」，不是 rEFInd 的工具

**问题**：rEFInd 自带的 `reboot` / `shutdown` 是**工具（tools）**，它画在菜单的
**第二排**（`refind.conf-sample` 原话："the function icons in the second row"）。
在排与排之间移动靠 `Up/Down`。这块板子只有三个键 —— 音量加、音量减、电源 ——
而固件的键盘驱动把音量键映射成 **`Left/Right`**
（`Silicon/MediaTek/MediaTekPkg/Library/KeypadDeviceImplLib`，经
`GenericKeypadDeviceDxe` + `KeypadDxe` 提供 `SimpleTextIn`），`Left/Right` 只在
**同一排内**移动。所以第二排工具行**根本走不到**，`reboot` / `shutdown` 也就点不到。
`refind.conf` 里因此直接写了不带参数的 `showtools` —— 工具行整排关掉，而不是画一排
谁也选不中的图标。

**办法**：rEFInd 的 `menuentry` + `loader` 不只认内核，它 `LoadImage`+`StartImage`
任何 EFI 程序。于是把两个操作各做成一个**独立的 EFI 应用**，它们就成了**普通条目**，
和系统条目在**同一排**里 —— 音量键一路 `Left/Right` 就能走完全部选项，不需要任何
「换行」的键。

| 项 | 值 |
|---|---|
| 源码 | `Silicon/MediaTek/MediaTekPkg/Applications/A3Reboot/`、`.../A3Shutdown/`（各一个 `.c` + 一个 `MODULE_TYPE = UEFI_APPLICATION` 的 `.inf`） |
| 做什么 | 各自**只有一次运行时服务调用**：`gRT->ResetSystem(EfiResetCold, …)` / `(EfiResetShutdown, …)` |
| 背后是啥 | 本平台的 `ResetSystemLib` 是 `ArmSmcPsciResetSystemLib`（`MediaTekCommonDsc.inc`），即 PSCI `SYSTEM_RESET` / `SYSTEM_OFF` —— 和 GRUB 菜单 F) `reboot` / G) `halt` 走的是同一条路 |
| 怎么被编译 | `Platform/OPPO/A3Pkg/a3.dsc` 的 `[Components.common]` 无条件列出两个 INF（普通 `./build.sh` 就会产出 `.efi`） |
| 为什么不进固件 | **故意不写进 `a3.fdf` 的 FV**：固件里没有任何东西会启动它们，放进去只是白占 flash。因此 `.efi` 只存在于构建树里，由 CI 取出来 |
| 怎么上 ESP | `Tools/mkesp.sh -r` 把它们拷到 `\EFI\tools\`，并在 `refind.conf` 末尾写 5) / 6) 两个条目。输入目录由环境变量 **`A3_TOOLS_DIR`** 给出；缺文件时 `mkesp.sh` **直接报错退出**，不会写出「指向不存在文件的条目」 |
| 图标 | `func_reset.png`（rEFInd 的「重启」图标；**0.14.2 的图标集里没有 `func_reboot.png`**，`Tools/fetch-refind.sh` 的固定清单里只有 about/bootorder/csr_rotate/exit/firmware/hidden/install/**reset**/shutdown）和 `func_shutdown.png` |
| 图标大小 | 它们是**第一排**条目，所以按 `big_icon_size`（默认 128×128）画；只有第二排工具才是 48×48（`configfile.html`）。不需要额外指定尺寸，写 `icon` 只是指定文件名 |

为什么放在 `\EFI\tools\`：`scanfor` 里有 `internal`，rEFInd 会扫 ESP 上的 `.efi`
当作可启动程序 —— 这两个文件若放在别处，就会**多出两个自动生成的重复条目**（名字还是
通用的 "boot loader" 一类）。rEFInd 自己把 `EFI\tools` 排除在这个扫描之外：
`refind/scan.c:1136` 遍历 `EFI` 目录时 `if (MyStriCmp(EfiDirEntry->FileName, L"tools") …) continue;`
（注释：*doesn't contain boot loaders or is scanned later*）。"scanned later" 指的是
`FindTool()`：它只在 `showtools` 点名要某个工具时才去这个目录找，而这里的 `showtools`
**不带参数 = 一个工具都不要**。净效果：菜单里就只有 5) / 6) 这两个显式条目，没有重复项。

**代价 / 风险**（如实写）：

- 关机是否**真的断电**取决于厂商固件那半边（PSCI `SYSTEM_OFF` 的实现）。如果它只是
  halt，屏幕会黑、机器还在通电，长按电源键收尾 —— 与 GRUB 的 G) 条目完全同样的行为，
  不是这次改动带来的新风险。
- ESP 镜像的构建从此**需要这两个 `.efi`**：CI 里 `esp` job 因此加了 `needs: build`
  （只为了取这两个几 KiB 的文件；在 esp job 里重跑一遍 EDK2 构建要多花整套工具链的
  时间）。本地构建 `esp-refind.img` 时同样要给 `A3_TOOLS_DIR`：

  ```sh
  ./build.sh -t RELEASE OPPO/A3Pkg
  mkdir -p /tmp/a3-power
  # 构建树里每个应用一个目录，最后一级字面上就是 DEBUG（RELEASE 构建也一样）
  find Build/a3 -name 'A3Reboot.efi'   -exec cp -v {} /tmp/a3-power/ \;
  find Build/a3 -name 'A3Shutdown.efi' -exec cp -v {} /tmp/a3-power/ \;
  A3_TOOLS_DIR=/tmp/a3-power Tools/mkesp-refind.sh -g grubaa64.efi -k vmlinuz …
  ```

- **一个必须知道的副作用**：`esp` job 加上 `needs: build` 之后，固件构建失败时 ESP
  镜像（`esp-dvd-*.img` / `esp-refind-*.img`）也不会再产出 —— 改动前这两条线是并行的。
  这是为了这两个几 KiB 的文件付的代价；如果哪天不能接受，替代方案是单独开一个小 job
  只编这两个应用（仍要装 stubs + BaseTools + clang 交叉工具链，省不了多少），或者在
  esp job 里也跑一次 `./build.sh`（最慢）。三种方案都记在这里，方便以后重新评估。

- `check-refind-conf.js`（静态）与 `check-refind-esp.sh`（读镜像）都盯着这两条：
  条目标题、`loader` 指向、图标文件名、ESP 上文件存在且是 **aarch64 PE**
  （用脚本里已有的 `machine_of`），以及镜像里 `menuentry` 数量 ≥ 4。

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
| ext4 分区上的 Linux（**我们的 rootfs /boot/Image**）| ✅ 需 `ext4_aa64.efi` |
| Btrfs 分区 | ✅ 需 `btrfs_aa64.efi` |
| XFS / JFS / ZFS | ❌ rEFInd 无驱动 |
| NTFS | ⚠️ 0.14.2 无 aa64 驱动 |

**驱动放哪 / 会不会自动加载**：会。`drivers.html` 的原文是「把驱动复制到
`drivers` 或 `drivers_arch` 子目录 —— 也就是 rEFInd **主安装目录**下」，重启后
「rEFInd 会自动发现并使用你装的驱动」。主安装目录就是**二进制所在目录**，在
`esp-refind.img` 里是 `EFI/BOOT`，所以正确位置是 `EFI/BOOT/drivers_aa64/`；
`configfile.html` 也直接给出了 `/boot/EFI/BOOT/refind.conf` 这种路径。
为了不赌 rEFInd 认哪个目录，镜像里 **`EFI/BOOT/drivers_aa64/` 和
`EFI/refind/drivers_aa64/` 各放一份**（同一批文件，多 0.34 MiB）。

**所以 `esp-refind.img` 必须带驱动**：主条目要读 **p44 ext4** 上的
`/boot/Image`，没有 `ext4_aa64.efi` 这条就废了。`Tools/fetch-refind.sh` 默认下
**二进制 + 图标集**（图形模式要的，见 3.1），驱动仍然要 `REFIND_FETCH_DRIVERS=1`，
CI 里就是这么调的。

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

先看清楚固件会做什么（`PlatformBm.c` 的 `PlatformTryEspLoader`）：它对每个 FAT 卷
尝试 `LoadImage`+`StartImage` `\EFI\BOOT\BOOTAA64.EFI`，**失败就试下一个卷**，
全都失败就落到固件内置的 **UEFI Shell**（`a3.fdf:229`）。
唯一救不了的情况是 rEFInd 启动成功但自己卡死（固件没有看门狗超时）。

按可靠性排序：

1. **等 `timeout 10` 超时** → 自动启动 `default_selection` 指向的条目（默认是
   rootfs 内核）。菜单出来了但默认条目报错时：按 `↓` 选
   `A3 ESP kernel`（只读 FAT）或 `GRUB: original menu`，回车。
2. **连菜单都没出来**：断电重启让固件落到内置 Shell（rEFInd 返回错误时固件自己会
   落下去），在 Shell 里 `map -r` → `fs0:` → `\EFI\grub\grubaa64.efi`，等于原来的机器。
   需要 **USB 键盘**（触摸屏在固件阶段不能用，见第 5 节）。
3. **还能进 Linux**：把 GRUB 复制回原位，rEFInd 立刻失效：
   `cp /mnt/esp/EFI/grub/grubaa64.efi /mnt/esp/EFI/BOOT/BOOTAA64.EFI`
   （ESP 是 `/dev/mmcblk0p43`）。或者只改 `/mnt/esp/EFI/BOOT/refind.conf`：
   `default_selection "GRUB"`、`timeout 3`。
4. **黑屏 / 花屏（只有图形模式才会有的失败）**：菜单画不出来但机器其实在跑，
   按第 3.1 节的 A) 或 B) 把显示模式退回文本 —— 加 `textonly`、删 `icons/`。
   注意此时 `timeout` 仍然会到期，默认条目仍然会启动，所以黑屏未必是死机。
5. **刷回 `esp-dvd.img`（GRUB 版）** —— 最彻底，不依赖设备里任何东西，只要
   LK/fastboot 还能进。

**刷 rEFInd 版之前，确保手上有 `esp-dvd.img` 可以回退；第一次刷请守着键盘看菜单。**
图形模式是默认，所以第一次刷之后先确认图标行真的画出来了（见第 8 节第 1 步）。

## 8. 上机验证顺序

```sh
# 1) 刷 esp-refind.img 后开机，先看 rEFInd 菜单出不出来（出来了 = 二进制/路径正确）
#    菜单应该是五条、并且在**同一排**：
#      1) fnOS / 2) ESP rollback / 4) Alpine(microSD) / 5) Reboot / 6) Shut down
#    音量加/减 = Left/Right，一路能走完全部五条 —— 这正是 3.2 的全部目的。
#    第二排工具图标应该是**空的**（refind.conf 里 showtools 不带参数）。
#    默认图形模式：顶部有 banner，每条各带大图标（企鹅 / 硬盘 / Alpine / 重启 / 关机）。
#    **看不到图标 = 退回了文本模式**，先查 ESP 上
#    /EFI/BOOT/icons 是否存在（Tools/check-refind-esp.sh 会检查）
# 2) 串口或屏幕上确认 DTB 是内核从命令行拿的：
#      应该出现   Using DTB from command line
#      不该出现   Ignoring DTB from command line. / Generating empty DTB
# 3) 进系统后核对命令行与设备树：
cat /proc/cmdline                       # 应含 dtb=boot/a3.dtb（rootfs 条目）
ls -l /proc/device-tree/compatible      # 有内容 = DTB 真的生效了
head -c 200 /proc/device-tree/compatible
# 4) 试 5) Reboot：机器应立刻冷重启（等价于 GRUB 的 F) reboot）。
#    试 6) Shut down：应断电（PSCI SYSTEM_OFF）。只黑屏不断电 = 厂商固件把它做成了
#    halt，长按电源键收尾即可 —— 与 GRUB 的 G) 完全相同，见 3.2 的风险一节。
#    两条都要在**不进任何系统**的情况下试，那才是它们存在的意义。
# 5) microSD 条目（4)）需要 REFIND_TF_VOLUME 与卡上分区 GUID 一致；对不上时它会
#    报 "Invalid loader file"，此时仍可以进系统用 GRUB 的 D) 条目启动 TF 卡。
# 6) 显示模式回退演练（可选但建议做一次）：
#      在 ESP 的 refind.conf 里加一行 textonly 重启 → 应该回到旧的纯文本菜单；
#      去掉该行再重启 → 图标回来。确认回退路径真的能用，而不是相信自己记住了。
```

**任何一步失败都重启回第 1 步，rEFInd 菜单还在就能重选。**

## 9. 已查实的实现细节（原来的"待确认"）

| 原待确认项 | 结论 | 依据 |
|---|---|---|
| `dtb=` 是相对 ESP 根还是相对 loader 目录 | **相对内核文件所在卷的根目录**，不是 ESP，也不是 loader 目录；路径前导 `/`、`\` 会被去掉 | `drivers/firmware/efi/libstub/efistub.h:1099`（`efi_load_dtb` → `handle_cmdline_files(image, L"dtb=", …)`）、`file.c:190` `handle_cmdline_files()`、`file.c:110` `find_file_option()` 去前导斜杠、`file.c:82` `efi_open_volume(image)` 用**内核 image 的 device_handle** 开卷 |
| `dtb=` 会不会被安全启动吞掉 | **Secure Boot 开着时会被静默忽略**（打印 `Ignoring DTB from command line.`）。本板固件没有任何 SecureBoot 支持 → `SecureBoot` 变量不存在 → `EFI_NOT_FOUND` → disabled，所以生效 | `fdt.c:249-252`；`include/linux/efi.h:1146`；`Platform/`、`Silicon/` 全仓搜不到 SecureBoot |
| rEFInd 能不能把 `options` 里的 `dtb=` 传给 EFI stub | 能：`options` 就是 `LoadImage` 的 LoadOptions 字符串，efi stub 从 `image->load_options` 里解析 `dtb=` | `file.c:194` `efi_table_attr(image, load_options)`；rEFInd `configfile.html` 的 options 条目 |
| `default_selection` 是按标题子串还是全等 | **子串匹配**（单字符串还按首字符匹配），支持逗号分隔多个、`+` 意思是最上次启动的 | `configfile.html` 的 default_selection 一节原文："Any string, which is matched against boot descriptions… rEFInd matches substrings"；`refind.conf-sample:549-554` |
| rEFInd 自动加载 ESP 上的 `drivers_aa64` | 会，位置是**二进制的目录**下 | `drivers.html`（"main rEFInd installation directory" / 自动检测）|

## 相关文档

- `docs/boot-flow.md` 第 10 节 —— 实现细节：布局、体积、构建命令、文件系统矩阵
- `docs/sdcard.md` —— microSD 移植（D) 条目依赖它）
- `docs/pmic-mt6358.md` —— PMIC 型号修正
