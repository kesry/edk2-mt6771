# 启动流程与内核安装（A 方案：内核放在 rootfs 的 /boot）

## 1. 分区角色

| 分区 | 标签 | 文件系统 | 作用 |
| --- | --- | --- | --- |
| p35 | boot | (Android boot) | LK 加载的 boot.img，里面是 UEFI 固件 |
| p43 | cache | FAT32 | **ESP**：GRUB、设备树、安装器内核 |
| p44 | userdata (fnos-root) | ext4 | **rootfs**：内核与模块在 `/boot`、`/lib/modules` |

ESP 上的内容：

```
/EFI/BOOT/BOOTAA64.EFI   GRUB（来自 Debian ISO）
/boot/grub/grub.cfg      菜单
/EFI/debian/grub.cfg     同一份菜单（Debian 的 GRUB prefix）
/grub.cfg                同一份菜单（保险）
/a3.dtb                  我们的设备树
/Image                   安装器内核（可选，仅用于装机）
/initrd.gz               安装器 initrd（可选）
```

## 2. 启动链

```
LK → boot.img（伪内核 BootShim）→ EDK2
  → PlatformTryEspLoader 扫描 FAT，找到 \EFI\BOOT\BOOTAA64.EFI
  → GRUB 读菜单
  → 菜单 A：devicetree /boot/a3.dtb ; linux /boot/Image root=PARTUUID=…
  → 内核挂载 p44 → systemd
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
