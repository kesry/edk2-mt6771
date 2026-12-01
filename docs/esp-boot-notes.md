# ESP 启动与自动兜底：踩过的坑

这份文档记录 ESP 菜单、GRUB 配置和自动兜底机制上实际发生过的问题。
每条都来自设备上的真实故障，不是推测。

---

## 1. 当前设计

ESP 是一个 FAT32 分区（分区标签 `cache`，文件系统标签 `A3ESP`），内容：

```
/EFI/BOOT/BOOTAA64.EFI        从 Debian ISO 提取的 grubaa64.efi
/EFI/debian/grub.cfg          ← 同一份配置
/boot/grub/grub.cfg           ← 同一份配置
/boot/grub/grubenv            ← 启动计数（1024 字节，'#' 填充）
/a3-Image                     已知可用的回退内核（从 release 下载）
/a3.dtb                       对应的设备树
/Image, /initrd.gz            Debian 安装器（条目 B/C 用）
/EFI/debian, /boot/grub 之外的 dtb：a3-otg.dtb / a3-host.dtb / a3-slow.dtb
```

菜单条目（grub.cfg 内的定义顺序即索引顺序）：

| 索引 | 标题 | 用途 |
|---|---|---|
| 0 | `A) A3 kernel from rootfs /boot (no initrd)` | 手动：跑 `/boot/Image`，缺失时回退 ESP 内核 |
| 1 | `A2) A3 kernel, keep framebuffer console (nomodeset)` | 手动：面板不亮时用 |
| 2 | `B) Installer: /Image + /initrd.gz on ESP` | Debian 安装器 |
| 3 | `C) Install from a Debian DVD ISO on the eMMC` | 从 ISO 安装 |
| 4 | `E) Boot with USB host mode` | USB 主机模式 |
| 5 | `D) UEFI Shell` | shell |
| 6 | `A3 auto boot (test kernel, ESP fallback after 2 failures)` | **自动：正常入口** |

最后一条是自动入口：`default` 指向它，而且它也是最后一条，
所以**即使 `default` 解析失败、GRUB 回落到最后一条，也仍然落在它上面**。

---

## 2. 故障记录

### 2.1 Debian 镜像站返回错误页

`cdimage.debian.org` 返回 500 / 德文错误页，`esp` job 连续失败。

修复：`Tools/fetch-debian-dvd-esp.sh` 遍历多个镜像（官方、清华、中科大、FAU、Rackspace），
目录发现、ISO 下载、SHA256SUMS 都逐个尝试。

### 2.2 `mcopy` 静默失败

`mcopy` 在非交互 shell 里遇到已存在的目标文件会**拒绝覆盖并静默返回 1**，
`set -e` 直接让脚本退出，日志里什么都没有。

修复：所有拷贝用 `mcopy -o`，并加 `|| { echo ...; exit 1; }` 让失败可见。

### 2.3 内核缺 FAT 支持

`mount -t vfat` 报 `unknown filesystem type 'vfat'`。

修复：`CONFIG_FAT_FS` / `CONFIG_VFAT_FS` / `CONFIG_MSDOS_FS`。

### 2.4 内核缺 NLS codepage（`bad superblock`）

补了 FAT 之后，`mount -t vfat` 变成报 `bad superblock`，
**连一个刚用 `mkfs.vfat -F 32` 生成的 50 MB 干净镜像也挂不上**。

原因：`CONFIG_NLS_CODEPAGE_437` 没编。vfat 挂载时必须加载 codepage，
缺了就以 `bad superblock` 失败（错误信息有误导性）。

修复：`CONFIG_NLS_CODEPAGE_437` / `CONFIG_NLS_ISO8859_1` / `CONFIG_NLS_UTF8`。

### 2.5 `load_env`/`save_env` 读写的不是我们 seed 的文件

`mkesp.sh` 预置 `/boot/grub/grubenv`，但 GRUB 的 `load_env`/`save_env`
**无参数时使用 `$prefix/grubenv`**，而 Debian 的 `grubaa64.efi` 内建
`prefix=/EFI/debian`。于是计数写在 `/EFI/debian/grubenv`，
我们 seed 的文件永远是 0 —— 这解释了"镜像里明明是 0 却进回退条目"。

修复：显式传 `-f /boot/grub/grubenv`。

### 2.6 sparse 刷入保留旧数据

`fastboot flash cache esp-dvd.simg` 只写非零块。新文件系统里属于空闲空间的块
（包括上一轮 `save_env` 写过的 `/EFI/debian/grubenv`）不会被覆盖，
旧计数残留。

修复思路：优先用 `dd` 刷 `.img`（写满整个分区）；同时在取用回退时把计数清零。

### 2.7 数字形式的 `default` 不生效

`set default=0` 和 `set default=6` 都导致选中**最后一条**条目。
这台设备的 GRUB 不按数字索引解析 `default`。

修复：把自动入口放在最后一条，并让 `default` 指向它的标题。
无论标题匹配成功还是失败，结果都落在同一条上。

### 2.8 grub.cfg 里的 `$()` 会让 GRUB 起不来

为了在屏幕上显示计数，写了一条：

```grub
echo "A3: ... esp_kernel=$([ -f /a3-Image ] && echo yes || echo no)"
```

`$( )` 里嵌 `[ ]` 测试，这份 GRUB 解析不了，**整份配置加载失败，
设备停在 GRUB 阶段无法启动**。

修复：删除该行。**grub.cfg 里禁止出现 `$()` 和反引号。**

### 2.9 音量键在 GRUB 里不可用

设备上的**音量上/下键无法在 GRUB 菜单里移动选中项**，实测无效。
GRUB 的 EFI 终端使用固件提供的 `ConIn`，音量键没有被映射成 UEFI 按键，
所以菜单等于不可操作。

**根因已在 2026-12 定位**（见 `docs/keys.md` 第 7、8 节）：`A3KeysDxe` 只装了
`EFI_SIMPLE_TEXT_INPUT_PROTOCOL`，而 GRUB 2.12 读的是
`EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL`，ConSplitter 又只把带 Ex 协议的设备加进
`TextInExList` —— 这个实例对 GRUB 完全不可见。另外 `MtkGpioDxe.GpioGetDir()`
读错寄存器（读 DIN 而不是 DIR，且极性相反），电平判定恒为"按下"。两者都已修。

影响：**不能依赖人工选条目**。远程调试时尤其如此。
因此：

- `default` 必须能正确解析；
- 自动入口必须放在"GRUB 解析失败会回落到"的位置（最后一条）；
- 兜底必须全自动，不能要求按键。

手动选择目前只能靠：USB OTG 键盘（条目 E 的 USB host 模式），或串口控制台。

---

## 3. 修改 grub.cfg 的硬性检查清单

每次改完，**推送前**必须在本地验证：

1. `if` 与 `fi` 数量相等（去掉注释行后统计，最终嵌套深度为 0）
2. 没有 `$(` 、没有反引号
3. 每个 `menuentry` 的花括号配对
4. `set default="..."` 的字符串与某个 `menuentry` 的标题**逐字节一致**
5. 自动入口仍然是**最后一条**

前 4 条可以用脚本静态检查；第 5 条靠 review。

---

## 4. 调试时可用的不依赖挂载的手段

- `dd if=/dev/mmcblk0p43 of=... bs=1M` 把 ESP 整盘取下来，
  用 FAT 解析直接读 `grubenv` 和 `grub.cfg` —— 不需要内核支持 vfat
- GRUB 的命令行（`c`）在本设备上**无法用音量键进入**，不能作为远程手段
