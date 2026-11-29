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
