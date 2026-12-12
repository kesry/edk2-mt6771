# 启动流程与内核安装（A 方案：内核放在 rootfs 的 /boot）

> **Status (2026-12-13): the GRUB half of this document is history.**
>
> The ESP is rEFInd-only now. GRUB, its `grub.cfg` copies, the `/Image` +
> `/initrd.gz` installer pair and the Debian ISO loopback entries went away with
> run #1186 (`Tools/check-grubcfg.js` and `Tools/fetch-debian-dvd-esp.sh`
> deleted, `Tools/mkesp.sh` builds exactly one image, `esp.img`).
>
> What changed on the rEFInd side afterwards:
>
> * `scan_all_linux_kernels true` - kernels are discovered, not listed by hand;
>   the fixed microSD stanzas (`volume TFBOOT` / `volume TF_SYSTEM`) are gone.
> * the eMMC rootfs is excluded with `dont_scan_volumes`, so its kernel appears
>   once (entry 1), not twice;
> * the kernel bundle ships `boot/refind_linux.conf`, which `install.sh` copies
>   into the rootfs `/boot` - that file supplies the command line for a
>   discovered kernel, and without it rEFInd can only produce `ro root=...`;
> * the microSD read path was broken by a 5 s bring-up budget inside
>   `Mt6771SdHostDxe` (`SdPioRead()` refused every read after it expired); it is
>   fixed and the card now boots from a plain `dd` of the rootfs image, FAT
>   partition not required.
>
> Sections below that talk about GRUB entries, `esp-dvd.img`, the installer or
> `/EFI/grub` describe how it used to work. They are kept for the reasoning and
> have not been rewritten yet.


## 1. 分区角色

| 分区 | 标签 | 文件系统 | 作用 |
| --- | --- | --- | --- |
| p35 | boot | (Android boot) | LK 加载的 boot.img，里面是 UEFI 固件 |
| p43 | cache | FAT32 | **ESP**：GRUB、设备树、安装器内核 |
| p44 | userdata (fnos-root) | ext4 | **rootfs**：内核与模块在 `/boot`、`/lib/modules` |

ESP 上的内容（`esp-dvd.img`，一直以来的产物，**没有改动**）：

```
/EFI/BOOT/BOOTAA64.EFI   GRUB（来自 Debian ISO）
/boot/grub/grub.cfg      菜单
/EFI/debian/grub.cfg     同一份菜单（Debian 的 GRUB prefix）
/grub.cfg                同一份菜单（保险）
/a3.dtb                  我们的设备树
/Image                   安装器内核（可选，仅用于装机）
/initrd.gz               安装器 initrd（可选）
```

> 另有一个**独立的可选产物** `esp-refind.img`：同样的内容，但
> `/EFI/BOOT/BOOTAA64.EFI` 换成 rEFInd、GRUB 退到 `/EFI/grub/grubaa64.efi`。
> 两个文件互不影响，见本文档第 10 节。

## 2. 启动链

```
LK → boot.img（伪内核 BootShim）→ EDK2
  → PlatformTryEspLoader 扫描 FAT，找到 \EFI\BOOT\BOOTAA64.EFI
  → GRUB 读菜单
  → 菜单 A：devicetree /boot/a3.dtb ; linux /boot/Image root=PARTUUID=…
  → 内核挂载 p44 → systemd
```

刷 `esp-refind.img` 时前半段不变、中间多一层（详见第 10 节）：

```
LK → BootShim → EDK2
  → PlatformTryEspLoader 找到 \EFI\BOOT\BOOTAA64.EFI   （现在是 rEFInd）
  → rEFInd 菜单
      ├─ 默认条目：loader \boot\Image + dtb=boot/a3.dtb → 内核（不经 GRUB）
      └─ 末条："GRUB: original menu" → \EFI\grub\grubaa64.efi
                                       → 原来的 A/A1/B/C/D/E/F/G 菜单
```

## 3. GRUB 菜单

| 项 | 内容 | 何时用 |
| --- | --- | --- |
| A | `/boot/Image` + `/boot/a3.dtb`（p44 上，我们的内核）| 日常启动 |
| B | ESP 上的安装器内核 + initrd | 装系统（需要 ISO 或网络）|
| C | p45 上的 Debian DVD ISO（loopback）| 完整离线安装 |
| D | UEFI Shell | 兜底 |

菜单 A **不带 initrd**：我们的内核把 `MMC_MTK`、`COMMON_CLK_MT6779`、
`EXT4_FS` 都编进去了，可以直接挂载 rootfs。

## 4. 安装我们的内核到 rootfs

CI 的 `kernel-boot-<run>` 产物里是 `a3-kernel-boot.tar.gz`：

```
boot/Image                    内核
boot/a3.dtb                   设备树
boot/config-<ver>             配置
boot/System.map-<ver>         符号表
lib/modules/<ver>/            模块
install.sh                    安装脚本
```

装到一个已挂载的 rootfs：

```sh
tar -xzf a3-kernel-boot.tar.gz
sudo ./install.sh /mnt/rootfs
```

`install.sh` 会：

1. 备份 rootfs 里同版本的 `/lib/modules/<ver>`
2. 覆盖 `/boot/Image`、`/boot/a3.dtb`
3. 写入 `config-<ver>`、`System.map-<ver>`
4. 复制 `lib/modules/<ver>`

> 如果打算完全替换原有 `/boot`（例如飞牛自带的内核），先备份：
> `mv /boot /boot.bak` 再安装。GRUB 菜单 A 只认 `/boot/Image`。

## 5. 关键补丁：去掉内核自带的命令行

主线 `a3_defconfig` 里原本是：

```
CONFIG_CMDLINE="… root=PARTUUID=6fce83a6-… …"
CONFIG_CMDLINE_FORCE=y
```

`CMDLINE_FORCE=y` 会让内核**忽略引导器传入的命令行**，所以 GRUB 的
`root=` 完全不生效。`Tools/build-kernel.sh` 在编译前把它改成：

```
CONFIG_CMDLINE=""
# CONFIG_CMDLINE_FORCE is not set
```

这样 GRUB 传的 `root=PARTUUID=…` 才生效，改 rootfs 也不用重编内核。

同时该脚本禁用 `CONFIG_ZFS`（OpenZFS 是树外模块，无法只用上游 tarball 编译）。

## 6. 验证顺序

| 阶段 | 观察点 |
| --- | --- |
| 1 | GRUB 菜单出现（说明固件→ESP→GRUB 通）|
| 2 | 选 A 后内核日志滚动 |
| 3 | `mmc0: new HS400 MMC card`（eMMC 起来）|
| 4 | `VFS: Mounted root (ext4)` 并进入 systemd |
| 5 | 能登录 / 进飞牛界面 |

## 7. 两个必须由固件处理的硬件状态（实测踩坑）

### 7.1 MediaTek 看门狗

板级 DTB 里只有：

```
toprgu@10007000 {
    compatible = "mediatek,toprgu";
};
```

**没有 `mtk-wdt` 子节点**，所以 Linux 的 `mtk_wdt` 驱动绑定不上，永远不会去
喂狗或停狗。LK 在跳转前会显式停掉看门狗，这也是"同一个内核，LK 能启动、
UEFI 启动就秒重启"的原因：内核其实在正常启动，只是几秒后被看门狗复位。

固件现在在启动 ESP 加载器之前执行（`PlatformStopMtkWatchdog()`）：

```c
Mode = MmioRead32 (0x10007000);                      // TOPRGU WDT_MODE
MmioWrite32 (0x10007000, (Mode & ~1) | 0x22000000);  // 清 EN，带上解锁 KEY
gBS->SetWatchdogTimer (0, 0, 0, NULL);               // 顺带关掉 EDK2 自己的
```

修复后日志立刻从"停在 Exiting boot services"变成完整启动进系统。

### 7.2 USB 角色与 OTG 升压

- 固件阶段：要当 **host**（UEFI Shell / GRUB / USB 键盘），并调用 BQ24196
  打开 OTG 升压（对外输出 5V）
- Linux 阶段：DTS 里 `dr_mode = "peripheral"`，是 **device**（RNDIS/ECM 网卡、
  ACM 串口）

矛盾点：如果固件把 5V 升压一直开着，PC 端无法把手机当作 USB 设备枚举，
`/dev/gadget` 不会出现。所以固件注册了 ExitBootServices 回调，在交棒瞬间
清除 BQ24196 `REG01` 的 bit5（OTG_ENABLE），把端口交给 Linux 当 device。

---

## 8. rootfs 打包要点（踩过的坑）

打包 fnOS rootfs 时，`trimfs.tgz` 解包、`mke2fs -d` 建镜像这两步**必须以 root
运行**，否则镜像里所有文件属主都变成构建机用户，且 setuid 位丢失：

```
/etc           → 1001:Users        （应 root:root）
/etc/shadow    → 1001:Users        （应 root:shadow 0640）
/usr/bin/su    → 1001:Users -rwxr-xr-x  （应 -rwsr-xr-x，丢了 s）
/usr/bin/passwd→ 1001:Users -rwxr-xr-x  （同上）
```

后果：`su` / `passwd` / `mount` / `ping` 失效，`sshd` 因主机密钥属主不对拒绝
启动，systemd 单元（尤其 dbus 相关）拒绝启动 —— 表现为"能串口进系统，但 UI 和
SSH 都不在"。

修正：打包脚本用 `sudo` 运行，并在 `mke2fs` 之前执行

```sh
chown -R 0:0 "$ROOT"
chmod 4755 su passwd chsh chfn newgrp gpasswd mount umount
chmod 0640 /etc/shadow
```

**主线 `fnnas/build-rootfs-fnnas.sh` 的 CI 步骤同样没有 `sudo`**（而其 Debian
rootfs 步骤有），所以主线发布的飞牛镜像也带这个问题。

### 8.1 没有网络时不要阻塞启动

`10-usb0.network` 默认 `RequiredForOnline=yes`。`usb0` 只有插了电脑才有
carrier，所以单机开机时 `network-online.target` 永远不就绪，
`trim_open_gateway`、`trim_connect` 以及排在其后的 `sshd`、飞牛 UI 全部
卡在 `start running`：

```
JOB   UNIT                      TYPE  STATE
33386 apt-daily-upgrade.service start running
33772 trim_open_gateway.service start running
33924 trim_connect.service      start running
```

修正：追加

```ini
[Link]
RequiredForOnline=no

[Network]
ConfigureWithoutCarrier=yes
```

并去掉 `apt-daily-upgrade.timer`（首启会长时间占住一个 start job）。

### 8.2 串口免密登录

`ttyGS0`（USB ACM）是网络不可用时的唯一入口，必须免密：

```ini
# /etc/systemd/system/serial-getty@ttyGS0.service.d/zz-autologin.conf
[Service]
ExecStart=
ExecStart=-/sbin/agetty --autologin root --keep-baud 115200,57600,38400,9600 %I $TERM
```

> 不要改 `/usr/lib/systemd/system/serial-getty@.service` 模板本身 —— 它会影响
> 所有串口实例（包括本板未引出的 `ttyS0`），改坏后串口直接不出登录提示。

### 8.3 fnOS 私有模块

`trim_acl_shim.ko` 提供 `system.trim_acl` xattr 与 `/dev/trim-trashbin`，必须
对着**将要运行的内核**编译。打包时通过 `TRIM_ACL_KO` 传入，安装到
`/opt/fnnas/trim_acl_shim.ko` 并启用 `a3-trimacl-shim.service`。

---

## 9. 当前状态

| 阶段 | 状态 |
|---|---|
| LK → BootShim → EDK2 | ✅ |
| BDS → ESP → GRUB 菜单 | ✅ |
| GRUB 加载内核 + DTB（`devicetree` + `linux`）| ✅ |
| 内核挂载 p44 ext4 根文件系统（无 initrd）| ✅ |
| fnOS 用户态启动、串口登录 | ✅ |
| USB gadget 网络（RNDIS/ECM）+ SSH | ✅（`RequiredForOnline` 修好后）|
| 看门狗 | ✅ 固件已关（见 7.1）|
| 内核 6.18.58 启动（`a3_kernel=prod`）| ✅ 2026-12-02 |
| eMMC 提到 high speed（50 MHz / 43.2 MB/s）| ✅ 见 `docs/emmc-timing.md` |
| 打包属主 / setuid | ✅ 已修（见 8）|
| UEFI/GRUB 阶段 OTG 自动切换 | 🚧 见 `docs/usb-role.md` 第 4 节 |
| Linux 侧 OTG 自动切换（extcon）| 🚧 未打通，见 `docs/usb-role.md` 第 5 节 |

## 试新内核不把自己搞死

GRUB 只能发现"内核加载失败"（`linux` 返回错误），**发现不了"加载成功但随后 panic"**——后者
正是之前那次反复重启的原因：`linux` 已经返回成功，GRUB 的 `fallback` 不会触发。

因此改成"永不覆盖上一份内核"：

| 文件 | 谁写 | 用途 |
|---|---|---|
| `/boot/Image` | `install.sh` / rootfs 构建 | 菜单 **A**，当前内核 |
| `/boot/Image.prev` | 同上，安装前自动备份 | 菜单 **A2**，上一个内核 |
| `/boot/a3.dtb`、`/boot/a3.dtb.prev` | 同上 | 与上面两份内核配对 |
| ESP 上的 `a3-Image` / `a3.dtb` | CI | 菜单 A 在 `linux` 失败时的兜底 |

试新内核的流程：

1. 正常装（`install.sh` 或刷 rootfs）——旧内核自动变成 `/boot/Image.prev`
2. 开机；如果新内核 panic/黑屏，**重启后按方向键停在 GRUB 菜单**，用 `B)` 条目加载 ESP 上的
   `a3-menu.cfg`（里面写一条启动 `/boot/Image.prev` 的 entry），或直接把 `/boot/Image.prev`
   改名回 `/boot/Image`
3. 代价是一次重启，**不需要刷机、不需要拆机**

另外 CI 在打包前会用 QEMU virt 跑一次冒烟测试（`build.yml` 的
"Smoke-test the kernel on QEMU virt" 步骤）：QEMU 上没有 MT6771 的硬件，内核预期停在
`VFS: Cannot open root device`；只要打出了 `Linux version` 和 `Memory:` 就说明
EFI stub → 解压 → MMU → 串口 → initcall → VFS 整条早期路径是通的。
这一步失败时设备完全没被碰过。

## 为什么放弃了"标志位 + GRUB 自动回退"

试过一版：在 ESP 的 grubenv 里放 `a3trial`，`a3-try` 从用户态写 1，GRUB 读 1 →
启动 `/boot/new/Image` 前先 `save_env` 写回 0，这样坏内核只试一次。

真机上卡在最后一步。用内核参数把 GRUB 内部的值带出来（`a3diag_*`）后定位到：

```
a3diag_esp=hd1,gpt43      ESP 路径正确
a3diag_trial=0            load_env 读到了 1（随后被清零）
a3diag_save=FAIL          save_env 失败
```

`load_env` 能读，`save_env` 写不回去。原因在固件：

```c
/* Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771MmcHostDxe/Mt6771MmcHostDxe.c:1292 */
STATIC EFI_STATUS EFIAPI
A3BlkWriteBlocks (...)
{
  return EFI_WRITE_PROTECTED;      /* eMMC 块设备写操作是空壳 */
}
```

EDK2 的 eMMC 块设备驱动**不支持写**，所以 GRUB 的 `save_env` 永远失败。
而 `mBlkMedia.ReadOnly` 又是 0，GRUB 会先尝试写、再拿到 `EFI_WRITE_PROTECTED`。

结论：**在固件支持写之前，任何"GRUB 自己清标志位"的方案都不可能成立。**

写路径的其余部分其实都在（`SendCommand` 已处理 CMD24/CMD25、
`Mt6771MmcWriteBlockData`、`MsdcPioWrite` 的 FIFO 与完成等待），
缺的只是 `A3BlkWriteBlocks` 的函数体。**但目前不打算动固件**——写 eMMC 属于
一旦出错会损坏分区的操作，不值得为了一个试验标志位去冒这个险。

所以 ESP 先回到不带标志位的版本，回退机制保留两条不需要写盘的路：

| 机制 | 条件 |
|---|---|
| 菜单 A 的 `fallback` | `linux /boot/Image` **加载失败**时，同一次启动内改启动 ESP 上的内核 |
| 菜单 A2 | 手动选 `/boot/Image.prev`（上一份内核），需要实体按键可用 |

## 固件内按键：这条路的结论（2026-12-02）

结论：**这颗板子的 UEFI 里，把按键注册成控制台输入设备会让整个显示失效。二者不可兼得。**

不是猜的，是四次对照实测出来的：

| 版本 | 按键驱动 | 显示 |
|---|---|---|
| `run222` (`d74938b`) | 没有 | ✅ EDK2 标 + GRUB 菜单都正常 |
| `c65c769`..`22879b6` | 有（含 ConOut 诊断） | ❌ 黑屏，但系统能起来 |
| `91ed897` (`run533`) | 移出 FV | ✅ 恢复正常 |
| `423072f` (`run535`) | 有，但**删光所有 ConOut 写入、不写 ConIn 变量**，只剩 `InstallMultipleProtocolInterfaces` 带 `gEfiConsoleInDeviceGuid` | ❌ 又黑屏 |

最后一行是决定性的：把能删的全删了，只剩"把这个 handle 声明为控制台输入设备"，
依然黑屏。**所以病根是 console-in 注册本身，不是那些诊断打印。**

### 机制

`ConSplitterDxe` 在 `ConSplitterStart()` 里按 `gEfiConsoleInDeviceGuid` 用 `BY_DRIVER`
打开设备，把它的 `SimpleTextIn` / `SimpleTextInputEx` 加进 `TextInList` /
`TextInExList`。同一个合并层也持有 `TextOutList`——也就是往面板输出所走的那条路。

一旦这个 handle 进来，ConOut 那一侧就不再往屏上画了。具体是 ConSplitter 内部
状态被影响，还是 GPIO 采样路径（pin 20/94 每秒一次）间接干扰，现有手段无法进一步
二分——这台机器 EDK2 阶段**没有串口**（USB ACM 是内核 gadget，那时还不存在），
看不到固件内部到底停在哪。

### 所以现在的取舍

- **保留显示**：`a3.fdf` 里 `A3KeysDxe` 的 `INF` 保持注释，驱动源码留在树里、仍然
  编译（在 `a3.dsc` 的 Components 中），但**不进 FV**，DXE 不派发它。
- 音量键在 GRUB 菜单里**不可用**；要在菜单里选条目，用 USB 键盘（`A3UsbKbDxe`
  已有，`docs/otg.md` 记录过 USB host 栈可用）。

### 如果将来还想在固件里要按键

必须换实现方式，不能再走 `gEfiConsoleInDeviceGuid` 这条线。可行方向：

1. **不进 ConSplitter**：自己做 `SimpleTextInputEx` 但不装
   `gEfiConsoleInDeviceGuid`，然后由 `PlatformBootManagerLib` 在 BDS 阶段直接
   读取我们这个协议来驱动菜单——不借助控制台合并层。这需要改 BDS 的菜单交互，
   而 GRUB 自己的菜单读的是合并层，所以**对 GRUB 无效**，只能影响 EDK2 自己的
   BDS 界面。
2. **不做成控制台设备**：把按键当作独立功能（比如组合键触发某个动作），完全不碰
   console 栈。
3. 放弃固件层按键，改在**内核**里做（例如按键触发重启到某个槽位），那时显示已经
   交给 DRM，互不干扰。

第 3 条最干净，也最符合"不要在固件里堆功能"这个教训。

### GRUB 菜单条目（当前顺序）

| 条目 | 作用 |
|---|---|
| `A)` | 从根文件系统 `/boot/Image` 启动主力内核；`/boot` 里没有或加载失败时自动退回 ESP 里的 `a3-Image`（同一次启动内重试，不写盘）|
| `A1)` | **同一个 `/boot/Image`，但用纯主线设备树 `/boot/a3-padt00.dtb`**：那是 `make ARCH=arm64 dtbs` 直接产出的 `mt6771-oppo-a3-padt00.dtb`，没有经过 `Tools/fdt_merge.js` 的 LK 合并（没有 `chosen/atag,*`、没有 LK 的 reserved-memory carve-out）。诊断用条目：`default` 仍指向 `A)`，它起不来只需换一次菜单选择。命令行与 `A)` 逐字相同 |
| `B)` | **引导 ESP 上的东西**：先看有没有 `/a3-menu.cfg`（或 `/grub/a3-menu.cfg`、`/EFI/BOOT/a3-menu.cfg`），有就把它的条目当子菜单；**没有就直接引导 ESP 上的 `a3-Image` + `a3.dtb`**（与 `A)` 的回退分支同一条命令行）。镜像自带 `a3-menu.cfg.example` 作为模板 |
| `C)` | **从 eMMC 分区引导安装用的 ISO**（默认找 `/debian-arm64-DVD-1.iso`，无需 U 盘）|
| `D)` | **从 microSD 卡（`/dev/mmcblk1p1`）上的根文件系统启动**：内核和设备树仍取自 eMMC 的 `/boot`（与 `A)` 相同），只有 `root=` 指向卡。靠 `rootwait` 等 mtk-sd 枚举出卡；**故意不做回退** —— 卡不在时停在 `Waiting for root device`，断电重启即可回到菜单。`/dev/mmcblk1p1` 在本板稳定（eMMC 恒为 `mmcblk0`、SD 恒为 `mmcblk1`）；想按文件系统固定可换成 `root=PARTUUID=<blkid /dev/mmcblk1p1>` |
| `E)` | UEFI Shell（`exit` 回到固件菜单）|
| `F)` | 重启 |
| `G)` | 关机 |

`B)` 的用法：

```sh
# 挂载 ESP 后放文件（宿主机或设备上均可）
cp a3-menu.cfg /boot/a3-menu.cfg            # 设备上，若 ESP 挂在 /boot
# 或者刷镜像时：
mcopy -o -i esp.img a3-menu.cfg ::/a3-menu.cfg
```

`a3-menu.cfg` 里写的是普通 grub.cfg 片段（`menuentry { ... }`），支持启动 ESP 上的其它内核、
loopback 挂 ISO、或 `chainloader` 其它 EFI 程序。

---

## 10. 第二个 ESP 产物：rEFInd（`esp-refind.img`）

**一句话**：`esp-dvd.img` 一个字节都没改，还是 GRUB 在 `EFI/BOOT`；rEFInd 只存在于
另一个**并列**的产物 `esp-refind.img` 里。想用 rEFInd 就刷它，想回退就刷回
`esp-dvd.img`，两个文件互不依赖。

### 10.1 两个产物对照

| 文件 | 谁生成 | `\EFI\BOOT\BOOTAA64.EFI` | GRUB 在哪 | CI artifact |
|---|---|---|---|---|
| `esp-dvd.img` | `Tools/fetch-debian-dvd-esp.sh`（默认） | GRUB | `EFI/BOOT/BOOTAA64.EFI`（原位） | `esp-dvd-<n>` |
| `esp-refind.img` | 同上，加 `REFIND=1` | **rEFInd** | `EFI/grub/grubaa64.efi` | `esp-refind-<n>` |

两者内容除下面 6 个文件外完全相同（同一份 `grub.cfg`、同一个 `a3.dtb`、同一个
`a3-Image`，来自同一次构建）。ESP 大小仍是 `-s` 的 400 MiB，只多约 0.6 MiB（见 10.6）。

### 10.2 `esp-refind.img` 里的布局

```
/EFI/BOOT/BOOTAA64.EFI            rEFInd 0.14.2 (aarch64, 258,280 B)
/EFI/BOOT/refind.conf             rEFInd 实际读的配置（它自己的目录）
/EFI/BOOT/drivers_aa64/*.efi      文件系统驱动（见 10.5）
/EFI/refind/refind.conf           同一份配置的副本（人们习惯的位置）
/EFI/refind/drivers_aa64/*.efi     同一组驱动的副本
/EFI/grub/grubaa64.efi            原来的 GRUB（208 KB～几 MB，和 esp-dvd.img 里那个同一份二进制）
/boot/grub/grub.cfg               三份 grub.cfg 照旧：/boot/grub、/EFI/debian、/grub.cfg
/a3.dtb  /a3-Image  /Image  /initrd.gz  /a3-menu.cfg.example   照旧
```

为什么 GRUB 要挪位置：固件只认一个路径，`PlatformTryEspLoader()`
（`Silicon/MediaTek/MediaTekPkg/Library/PlatformBootManagerLib/PlatformBm.c:744`）
对每个 FAT 卷尝试打开 `\EFI\BOOT\BOOTAA64.EFI` 并 `LoadImage`+`StartImage`。
自动启动 rEFInd 只有这一个位置，所以 GRUB 必须让位。

### 10.3 rEFInd 菜单（三条，全部手写，不依赖自动发现）

| # | 菜单标题 | 内核 | 设备树 | 依赖 |
|---|---|---|---|---|
| 1 | `A3 fnOS: kernel from the rootfs /boot (same as GRUB entry A)` | rootfs 的 `/boot/Image`（`volume <p44 GUID>`） | `dtb=boot/a3.dtb` | ext4 驱动 |
| 2 | `A3 ESP kernel: released rollback image (/a3-Image + /a3.dtb)` | ESP 的 `/a3-Image` | `dtb=a3.dtb` | 只读 FAT，最稳 |
| 3 | `GRUB: original menu (A/A1/B/C/D/E/F/G)` | 不引导内核，`loader \EFI\grub\grubaa64.efi` | GRUB 自己用 `devicetree` | 只读 FAT |

- `default_selection "A3 fnOS"` → 超时后进 1（等价于现在 GRUB 的 `default=A`）
- `timeout 10`：无人按键 10 s 后自动启动默认条目；**按任意键能停在菜单**
- `textonly` **默认不写**：镜像是图形模式（图标行 + 图形菜单），开关是 ESP 上有没有
  `icons/` 目录而不是 conf 里某一项。上游 ARM64 移植的图形路径自己承认没在真机上测过，
  所以留了退路：`REFIND_TEXTONLY=1` 重新构建，或直接在 ESP 的 `refind.conf` 里加一行
  `textonly`（做法和风险见 `docs/refind.md` 3.1）
- `use_nvram false`：不往 NVRAM 写 rEFInd 自己的变量
- `scan_all_linux_kernels false` + `dont_scan_files + grubaa64.efi`：菜单里只有上面三条，
  不会出现 ESP 上那个装机器 `/Image`（没有 `root=`/`dtb=`，点了也起不来）

条目 1 的命令行和 GRUB 菜单 A 的那一行**逐字相同**（多了 `dtb=`），条目 2 和 GRUB
菜单 B / A 的回退分支相同。`Tools/check-refind-conf.js` 会解析 `mkesp.sh` 里的两段
配置并断言这一点，防止两边漂移。

### 10.4 aarch64 上 DTB 怎么传（这一节是本次集成的关键）

**rEFInd 不能传 DTB。** 0.14.2 的配置文件里没有任何 `dtb`/`devicetree`/FDT 相关的
token（`refind-bin-0.14.2/refind/refind.conf-sample` 与 `docs/refind/configfile.html`
全文检索 `dtb`/`FDT`/`device tree` 均为 0 命中），它能给的只有 `loader`/`initrd`/`options`。

**但我们的内核自己会加载 DTB**：

```
kernel/6.18/config.fragment:101   CONFIG_EFI_ARMSTUB_DTB_LOADER=y
work/linux-6.18.58/.config:1777   CONFIG_EFI_ARMSTUB_DTB_LOADER=y
work/linux-6.18.58/.config:574    CONFIG_EFI_STUB=y
```

`dtb=` 的实现链（内核源码，`work/linux-6.18.58/`）：

```
drivers/firmware/efi/libstub/fdt.c:254     efi_load_dtb(image, ...)     ← allocate_new_fdt_and_exit_boot()
drivers/firmware/efi/libstub/efistub.h:1099 handle_cmdline_files(image, L"dtb=", ...)
drivers/firmware/efi/libstub/file.c:190     handle_cmdline_files()
drivers/firmware/efi/libstub/file.c:110     find_file_option()  → 去掉前导 '/' 和 '\'
drivers/firmware/efi/libstub/file.c:82      efi_open_volume(image) → 打开【内核自己所在那个卷】
```

所以 `dtb=` 的路径语义是：**相对内核文件所在的那个卷的根目录**，不是相对 ESP，
也不是相对 rEFInd 所在目录。于是：

| rEFInd 条目里的内核 | 正确写法 | 实际打开的文件 |
|---|---|---|
| `\boot\Image`（rootfs，配 `volume <p44 GUID>`） | `dtb=boot/a3.dtb` | rootfs 的 `/boot/a3.dtb` |
| `\a3-Image`（ESP 根目录） | `dtb=a3.dtb` | ESP 的 `/a3.dtb` |

> ⚠️ **给 rootfs 内核写 `dtb=/a3.dtb` 是错的**：它会在 rootfs 根目录找 `/a3.dtb`，
> 而不是 ESP 上的那份，结果是 "Failed to load device tree!"，直接起不来。
> 两者写法上的区别只有一个 `boot/`，`refind.conf` 里已经按上表写死，
> `Tools/check-refind-conf.js` 也会检查（带 `volume` 的条目必须 `boot/a3.dtb`）。

另一个前提是 **Secure Boot 必须是关的**：`fdt.c:249` 里如果
`efi_get_secureboot() != efi_secureboot_mode_disabled`，`dtb=` 会被**静默忽略**并打印
`Ignoring DTB from command line.`。这块板子的固件里没有任何 SecureBoot 支持
（`Platform/`、`Silicon/` 下搜不到 `SecureBoot`/`SetupMode`），
`efi_get_secureboot_mode()` 读 `SecureBoot` 变量得到 `EFI_NOT_FOUND` →
`efi_secureboot_mode_disabled`（`include/linux/efi.h:1146`），所以 `dtb=` 生效。

**上机怎么确认**：启动时串口/屏幕上应出现

```
Using DTB from command line
```

而不是 `Using DTB from configuration table` / `Generating empty DTB` /
`Ignoring DTB from command line.`。前两者说明 `dtb=` 没被采用。

### 10.5 arm64 文件系统支持矩阵

依据：fork 的仓库树（GitHub trees API 全量列出 768 个 blob）、fork 内 0.14.2 自带的
`docs/refind/drivers.html`、`docs/refind/configfile.html`、`NEWS.txt`。

| 文件系统 | aarch64 驱动 | 大小 | `drivers_aa64/` 里 | 加载后 rEFInd 能扫 | 依据 |
|---|---|---|---|---|---|
| **FAT16/32（ESP）** | 不需要，用**固件自己的** FAT 驱动 | — | — | ✅ 一定能扫（rEFInd 靠固件的 SimpleFileSystem） | `a3.fdf` 里有 `FatPkg`；`drivers.html`："EFI systems normally boot from ... FAT"、"all EFI implementations can read FAT" |
| **ext2 / ext3** | `ext2_aa64.efi` | 21,928 B | ✅ 已放 | ✅ | 同一文档："it's called an ext2fs driver, it also works with ext3fs" |
| **ext4** | `ext4_aa64.efi` | 22,472 B | ✅ 已放 | ✅（默认条目靠它） | 同一文档的 Ext4fs 一节 |
| **Btrfs** | `btrfs_aa64.efi` | 60,904 B | ✅ 已放 | ✅ | 同一文档的 Btrfs 一节 |
| **ISO-9660** | `iso9660_aa64.efi` | 21,128 B | ✅ 已放 | ✅（能列 ISO 里的文件） | 同一文档的 ISO-9660 一节（注意：从 El Torito 内存盘启动时该驱动会拒绝访问光盘本身） |
| **HFS+** | `hfs_aa64.efi` | 23,112 B | ✅ 已放 | ✅ | 同一文档的 HFS+ 一节 |
| **ReiserFS** | `reiserfs_aa64.efi` | 24,360 B | ✅ 已放 | ✅ | 同一文档；上游已计划随内核移除该文件系统 |
| **NTFS** | ❌ **0.14.2 没有** | — | — | ❌ 不加驱动读不到，也就扫不到 | fork 的 `drivers_aa64/`、`drivers_x64/`、`drivers_ia32/` 三个目录在 0.14.2 里都**没有** ntfs；同一个 fork 的 `refind-bin-0.11.4/refind/drivers_aa64/ntfs_aa64.efi`（27,488 B）还有 |
| exFAT / XFS / JFS / ZFS / UDF … | ❌ 没有 | — | — | ❌ | `drivers.html`：这些要另找驱动（Pete Batard 的 efifs 项目等），rEFInd 只带上面几种 |

**"驱动放到 ESP 上会被自动加载吗？"——会。** 依据 `drivers.html`：

> "To install a driver, you must copy it ... to the `drivers` or `drivers_arch`
> subdirectory of the **main rEFInd installation directory**" …
> "When you reboot after installing drivers, rEFInd should **automatically detect
> and use the drivers** you install."

"主目录"就是 rEFInd 二进制所在的目录。rEFInd 在这块板子上位于 `EFI/BOOT`，
所以驱动正确位置是 **`EFI/BOOT/drivers_aa64/`**；同一份 `drivers.html` 也明确说
主目录"通常就是 `EFI/refind` 或 `EFI/BOOT`"，而 `configfile.html` 给出的配置文件
示例里就有 `/boot/EFI/BOOT/refind.conf`。为了不赌 rEFInd 到底认哪个目录，脚本把
**配置和驱动在两个目录里各放一份**（多 0.34 MiB，见 10.6），两处内容由脚本同一段
heredoc 生成，不会不一致。

**没有 ext4 驱动会怎样**：rEFInd 打不开 p44 这个卷，条目 1 报 `not found`，
默认启动失败（见 10.8 怎么救）。所以驱动是必需项，`REFIND_FETCH_DRIVERS=1`
在 CI 里是写死的。

### 10.6 体积增量（相对 `esp-dvd.img`）

| 项目 | 单个 | 份数 | 小计 |
|---|---|---|---|
| `refind_aa64.efi` | 258,280 B | 1（`EFI/BOOT/BOOTAA64.EFI`） | 258,280 B |
| `refind.conf` | 7,572 B（带 microSD 条目）<br>8,931 B（模板版） | 2（`EFI/BOOT` + `EFI/refind`） | 15,144 B |
| aa64 文件系统驱动 6 个 | 173,904 B | 2（两个 `drivers_aa64/`） | 347,808 B |
| 图标集（76 PNG + `licenses/`） | 633,340 B | 2（两个 `icons/`） | 1,266,680 B |
| **合计** | | | **1,887,912 B ≈ 1,844 KiB ≈ 1.80 MiB** |

占 400 MiB ESP 的 **0.45 %**；`-s` 不需要改（原表 617,804 B / 0.15 %，图形模式加的是
那 1.2 MiB 图标）。GRUB 不占额外空间（它只是从 `EFI/BOOT` 挪到 `EFI/grub`）。
`Themes/` 仍然一个字节都没放：主题（2.2 MB）不是 rEFInd 的默认外观，没下载；
**但 `icons/` 必须放** —— rEFInd 靠"有没有图标目录"决定进图形还是文本模式，
所以这 1.2 MiB 是图形模式的开关，不是装饰（`Tools/fetch-refind.sh` 默认就下）。

### 10.7 怎么构建、怎么刷、怎么回退

构建（本机或 CI 都行，**不需要 EDK2**，只需要 mtools / dosfstools）：

```sh
REFIND_FETCH_DRIVERS=1 Tools/fetch-refind.sh        # 一次：258 KB 二进制 + 174 KB 驱动 + 625 KB 图标（82 个请求），全部带 SHA-256 校验
REFIND=1 Tools/fetch-debian-dvd-esp.sh -o esp-dvd.img -c iso-cache
#   → esp-dvd.img（没变） + esp-refind.img
# 只画 rEFInd 版、不要 GRUB 版时：
# Tools/mkesp-refind.sh -g grubaa64.efi -A kernel-bundle/boot/Image -B kernel-bundle/boot/a3.dtb
```

刷机：和 `esp-dvd.img` 完全一样，写到 **cache 分区（p43，FAT32，上限
452,984,832 B）**，用 `.img` 或 `esp-refind.simg` 都行，分区名以你平时用的刷机脚本为准。

回退：刷回 `esp-dvd.img` 即可，不需要进系统、不需要拆机（见 10.8 路径 D）。

想换默认条目 / 超时（不用改脚本，构建时给环境变量）：

```sh
REFIND_DEFAULT=GRUB REFIND_TIMEOUT=3 REFIND=1 Tools/fetch-debian-dvd-esp.sh ...
```

也可以事后在设备上改 ESP 上的 `/EFI/BOOT/refind.conf`（`default_selection` 换成
`"GRUB"`、`timeout` 改成 3），或直接用 `TextEdit`/`edit` 在固件 Shell 里改。

### 10.8 应急：rEFInd 起不来怎么办（远程刷机必读）

先看固件的兜底行为（`PlatformBm.c` 的 `PlatformTryEspLoader`）：它逐个卷尝试
`LoadImage`+`StartImage` `\EFI\BOOT\BOOTAA64.EFI`；**`LoadImage` 失败（文件损坏/非 PE）
或 `StartImage` 返回错误时会继续试下一个卷，全都不行就落到固件内置的 UEFI Shell**
（`a3.fdf:229` 有 `ShellPkg/Application/Shell/Shell.inf`，`a3.fdf:244` 有 `UiApp`）。
注意：rEFInd **能启动但卡住/黑屏**（自己死循环）时，固件没有超时机制，只能断电重启。

按严重程度，四条路：

| 情况 | 现象 | 怎么做 |
|---|---|---|
| **A. 菜单出来了，默认条目报错** | rEFInd 列出三条，超时后条目 1 显示 `not found` / 加载失败 | 用 **USB 键盘**（`docs/otg.md`：OTG 线 ID 接地 + USB 键盘可用）按 `↓` 选到 `A3 ESP kernel` 或 `GRUB: original menu`，回车。理由：条目 2/3 只读 ESP 上的 FAT，没有额外依赖 |
| **B. rEFInd 完全起不来** | 黑屏 / 一行报错后停住 / 自己重启 | 断电重启，让固件走到内置 Shell（也会在 rEFInd 直接返回错误时自动落下）。在 Shell 里：`map -r` 找到 ESP，`fs0:` 进入，然后 `\EFI\grub\grubaa64.efi` —— 直接起 GRUB，等于原来的机器 |
| **C. 还能进 Linux** | 系统正常，只是 rEFInd 不听话 | 把 GRUB 复制回 `EFI/BOOT`，rEFInd 立即失效：`cp /mnt/esp/EFI/grub/grubaa64.efi /mnt/esp/EFI/BOOT/BOOTAA64.EFI`（cache 分区是 `/dev/mmcblk0p43`）。或者只改 `/mnt/esp/EFI/BOOT/refind.conf`：`default_selection "GRUB"`、`timeout 3` |
| **D. 彻底进不去** | 停电重启循环 / 什么都不显示 | 从 PC 用 fastboot 把 `esp-dvd.img`（或 `.simg`）刷回 cache 分区。这条不依赖设备里任何东西，只要 LK/fastboot 还能进 |

> **推荐的上机顺序**：第一次刷 `esp-refind.img` 时**手放在键盘上**（或先串口/OTG 准备
> 好），看到菜单再走开；确认能进系统后，再让 `timeout 10` 自己跑。
> 第一次开机就无人值守地刷 rEFInd 版，是最容易把自己关在门外的做法。

### 10.9 已知风险（如实列出）

| 风险 | 说明 / 缓解 |
|---|---|
| **rEFInd 图形在 ARM64 上没被测过** | 上游 `NEWS.txt`（ARM64 移植条目）："…I used QEMU … I couldn't get QEMU to create a video card, so I used a serial terminal, which means **the graphics features are untested**"。本项目现在**默认**就是图形模式（图标 + 图形菜单，`docs/refind.md` 3.1），赌的是它和 GRUB 走同一套 GOP；黑屏/花屏的退路是刷回 `esp-dvd-<n>.img`、或挂上 ESP 加 `textonly` 并删 `icons/`、或从固件内置 Shell 直接 `\EFI\grub\grubaa64.efi` |
| **默认条目依赖 ext4 驱动读 rootfs** | rEFInd 的 ext4 驱动文档自己写 "may not work with all ext4 filesystems"；`mke2fs` 新版本会默认开 `orphan_file` 等 incompat 特性，驱动可能拒绝该卷 → 默认条目失败。先查 `dumpe2fs -h /dev/mmcblk0p44 \| grep features`；真撞上就临时把默认改成 `GRUB`（条目 3 一定能起），或用 `tune2fs -O ^orphan_file`（需卸载） |
| **无人值守时默认条目失败 = 停在菜单** | rEFInd 没有"失败自动换下一条"的机制（`default_selection` 只是选谁高亮，不是回退链）。要最大安全就把默认换成 GRUB：`REFIND_DEFAULT=GRUB REFIND_TIMEOUT=3` |
| **多 5～10 s 开机时间** | rEFInd 超时 10 s + 扫描盘。按任意键立即停，回车立即启动默认条目；也可以把 `REFIND_TIMEOUT` 调小 |
| **不影响 `esp-dvd.img`** | `mkesp.sh` 里每一行 rEFInd 相关代码都在 `if [ -n "$REFIND" ]` 里（`Tools/check-refind-conf.js` 会断言），默认模式不新建目录、不新增文件；CI 缓存键已把 `Tools/fetch-refind.sh`、`Tools/mkesp-refind.sh` 纳入，不会命中旧缓存 |
| **不写盘** | rEFInd 用 `use_nvram false`；板上 eMMC 的 EDK2 块写本来就是空壳（`A3BlkWriteBlocks` 返回 `EFI_WRITE_PROTECTED`），见本文档"为什么放弃了标志位 + GRUB 自动回退" |
