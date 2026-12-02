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
2. 开机；如果新内核 panic/黑屏，**重启后按方向键停在 GRUB 菜单**，选
   `A2) Previous kernel from rootfs /boot/Image.prev`
3. 代价是一次重启，**不需要刷机、不需要拆机**

另外 CI 在打包前会用 QEMU virt 跑一次冒烟测试（`build.yml` 的
"Smoke-test the kernel on QEMU virt" 步骤）：QEMU 上没有 MT6771 的硬件，内核预期停在
`VFS: Cannot open root device`；只要打出了 `Linux version` 和 `Memory:` 就说明
EFI stub → 解压 → MMU → 串口 → initcall → VFS 整条早期路径是通的。
这一步失败时设备完全没被碰过。

## 内核进不去用户态时怎么自动回退

用**一次性试验位**，不需要键盘，也不需要 GRUB 写裸分区。

### 为什么不用 expdb 分区

GRUB 没有任何写裸扇区的命令（没有 dd 之类），`save_env` 是它唯一的写路径，而
`save_env` 只能写"它自己读出来的那个文件"。所以"GRUB 清空 expdb"做不到。

但 `save_env` 在 ESP 上**可以**工作——之前失败的原因是文件大小和簇大小不匹配：

```
grub-core/commands/loadenv.c
  check_blocklists(): if (total_length != grub_file_size (file))
                          return grub_error (GRUB_ERR_BAD_FILE_TYPE, "sparse file not allowed");
```

ESP 是 400 MB 的 FAT32，默认簇 4096 字节。一个 1024 字节的 grubenv 实际占 4096 字节，
`total_length`(4096) ≠ 文件大小(1024) → 直接失败。这就是当年 `a3_counter` 永远停在 2 的原因。

现在 `Tools/mkesp.sh` 用 `mkfs.vfat -F32 -s 8` 固定 4096 字节簇，并把 grubenv 写成**正好
4096 字节**（一个整簇），于是 blocklist 覆盖范围等于文件大小，`save_env` 可以工作。

### 为什么当年 `save_env -f` 也失败

不是 `-f` 的问题。老实现（commit `2401432`）写的是：

```
envsize=$(wc -c < "$ENVWORK")
while [ "$envsize" -lt 1024 ]; do printf '#' >> "$ENVWORK"; ...; done   ← 1024 字节
```

而 ESP 的簇是 **4096 字节**（`mkfs.vfat` 对 400 MB 卷的默认值，现在显式写成 `-s 8`）。
一个 1024 字节的文件在磁盘上占满 4096，于是 `check_blocklists()`：

```c
if (total_length != grub_file_size (file))     /* 4096 != 1024 */
    return grub_error (GRUB_ERR_BAD_FILE_TYPE, "sparse file not allowed");
```

`save_env` 在**写之前**就返回错误，值当然永远不动。现在 grubenv 正好 4096 字节（一个整簇），
`total_length` 与文件大小相等，这一关才过。

顺带确认 `-f` 在出厂 GRUB 里确实可用——从 `esp-dvd-510` 的镜像里直接读到这些字符串：

```
sparse file not allowed
invalid blocklist
environment block too small
Load variables from environment block file.
[-f FILE] [-s|--skip-sig] [variable_name_to_whitelist] [...]
```

`-f FILE` 在用法串里，`sparse file not allowed` 也在里面，说明 `loadenv` 模块是编译进去的，
两条错误路径都真实存在。

即便如此，入口 A 仍然把 `save_env` 的返回值当条件：**清不掉标志位就不启动试验内核**，
所以万一以后 `-f` 或 blocklist 再出问题，最坏结果是"试验槽永远不生效"，不会变成重启循环。

### 协议

| 角色 | 动作 |
|---|---|
| `Tools/mkesp.sh` | 生成 4096 字节的 `/boot/grub/grubenv`，初始 `a3trial=0` |
| 运行中的系统 | `a3-try` 把 `a3trial` 那个字节从 `0` **原地改成** `1`（`Tools/a3-try.sh`） |
| **GRUB 菜单 A** | `a3trial=1` → **先清零并 `save_env`**，然后启动 `/boot/new/Image`；否则启动 `/boot/Image`；`/boot/new/Image` 不存在也启动 `/boot/Image` |

**清零发生在交出控制权之前**，所以哪怕新内核在第一行 C 代码就挂，标志位也已经是 0，
下一次开机必然回到 `/boot/Image`。这就是"进不去也能自己回退"。

### a3-try 只写一个字节

`a3trial=0` 里的那个 `0`，就是文件里的一个字节：

```sh
off=$(grep -abo 'a3trial=' "$ENVF" | head -1 | cut -d: -f1)
printf '1' | dd of="$ENVF" bs=1 seek=$((off + 8)) conv=notrunc
```

不重建 envblk、不建临时文件、不改文件大小——因为 GRUB 的 `save_env` 要求文件的
**分配大小 == 文件长度**（`check_blocklists`），任何让文件大小变化或碎片化的写法都可能
把这条弄坏。

写之前把能查的都查一遍，任一不过就报错退出、**一个字节都不写**：

| 检查 | 不过时 |
|---|---|
| 文件存在 | 提示重刷 ESP |
| 前 24 字节是 `# GRUB Environment Block` | 提示重刷 ESP |
| 文件大小是整簇（4096 的整数倍） | 提示重刷 ESP |
| 有 `a3trial=` 条目 | 提示重刷 ESP |
| 值是 `0` 或 `1` | 提示重刷 ESP |
| 值后面紧跟换行 | 提示布局不符，重刷 ESP |

**老 ESP（1024 字节 grubenv）会被拒绝，不会自动修。** 半修好的 envblk 比没武装更糟。


### 试验槽需要哪两个文件

```
/boot/new/Image     新内核（必须有，否则 GRUB 清掉标志位后照样启动 /boot/Image）
/boot/new/a3.dtb    配对的设备树（可选）
```

设备树的回退顺序（`Tools/mkesp.sh` 菜单 A）：

```
/boot/new/a3.dtb  →  /boot/a3.dtb  →  ($a3esp)/a3.dtb
```

**不能直接掉到 ESP 那棵树**：ESP 上的 `a3.dtb` 是配 6.12 的，拿来启动 6.18 只会失败。
所以 `a3-try --status` 会把这两个文件都报出来：

```
trial kernel /boot/new/Image present
trial dtb    /boot/new/a3.dtb missing, GRUB will use /boot/a3.dtb
```

另外 cmdline 会标明启动的是哪个槽，`dmesg | grep a3_kernel` 一看就知道：

| 槽 | `a3_kernel=` |
|---|---|
| `/boot/Image`（已知可用） | `prod` |
| `/boot/new/Image`（试验） | `test` |
| ESP 上的 6.12（兜底） | `rollback` |
| `/boot/Image.prev` | `prev` |

### 用法

```sh
# 1. 装新内核（install.sh 会把这次的构建放进试验槽）
#    /boot/Image       已知可用，不动
#    /boot/new/Image   这次的构建

# 2. 先只读确认（不改任何东西）
a3-try --status
a3-try --selftest     # 验证设备上的 grep/dd/od 可用

# 3. 预演一次，再确认一个字节都没动
a3-try --dry-run
a3-try --status

# 4. 真正武装并重启
a3-try
reboot

# 5. 新内核没起来 → 断电重开 → 自动回到 /boot/Image
a3-try --status       # 应已回到 a3trial 0
```

`--status` 的输出长这样，四条都要对：

```
esp          /dev/mmcblk0p43
grubenv      4096 bytes, cluster 4096 bytes
signature    # GRUB Environment Block
a3trial      0 (byte 33)
trial slot   /boot/new/Image present
```

第一次装（`/boot/Image` 还不存在）时，install.sh 会把这次构建直接当成 `/boot/Image`，
避免没有可回退的内核。
