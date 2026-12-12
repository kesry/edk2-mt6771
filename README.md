# edk2-mt6771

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


面向 **OPPO A3 / PADT00（MediaTek MT6771）** 的 EDK2 (UEFI) 固件移植，附带一棵 Linux 6.18 主线内核移植。

**中文** | [English](README.en.md)

> 这是**会刷进真机**的固件。没有验证过的恢复路径和 boot 分区备份，不要上机。

---

## 当前状态

最后核对：**2026-12-08**（HEAD `a218449`）。状态按"实机验证 / 仅编译 / 未开始"三档区分，不混用。

### 固件（EDK2 / UEFI）

| 项目 | 状态 | 证据 |
|---|---|---|
| 编译 + 打包 | ✅ CI 通过 | 首次全绿是 **run #11**（`45781982228`，2026-11-26），产出 `A3_UEFI.fd` 7,340,032 B 与 32 MiB boot.img（MTK DTB 头 + AVB 已嫁接） |
| 真机启动到 UEFI Shell | ✅ 已验证 | 自 **run #26** 起屏幕可见 Shell |
| 显示 | ✅ 已验证 | Shell 与 GRUB 菜单正常渲染 |
| 输入（USB 键盘） | ✅ 已验证 | 2026-11-28，run #122（commit `2ab1b44`），见 [docs/otg.md](docs/otg.md) |
| 输入（实体按键） | ✅ 已验证 | 2026-12-06，run 891，音量上/下 + 电源可在 GRUB 选系统，见 [docs/keys.md](docs/keys.md) |
| eMMC 读取 | ✅ 已验证 | 2026-11-28 build #152，`map -r` 列出全部 47 个 GPT 分区 |
| eMMC 写入 | ❌ **桩实现** | `Mt6771MmcHostDxe` 的 `A3BlkWriteBlocks` 直接返回 `EFI_WRITE_PROTECTED` |
| USB host（xHCI + VBUS） | ✅ 已验证 | xHCI 主机栈 + BQ24196 供 5V 可用 |
| UEFI CDC-ACM 串口控制台 | ⬜ 未开始 | 仅有骨架 `Mt6771UsbAcmDxe`，未进 FDF |

> 早期 run #18 的 `boot-uefi.img` 刷入后卡在原厂 logo，根因是 BootShim 的 arm64 Image 头不满足 LK 要求，
> 已在 `BootShim/BootShim.S` 修正（`code0=b _Start`、`text_offset=0x80000`、`image_size=0x257f000`）。
> 历史 run 记录见 [docs/ci/README.md](docs/ci/README.md)，该文件只记到 2026-11-26，之后未再更新。

### 内核（Linux 6.18.58）

| 项目 | 状态 | 证据 |
|---|---|---|
| 6.18.58 构建 | ✅ 通过 | `Tools/build-kernel.sh`，CI job `kernel` |
| 6.18.58 真机启动 | ✅ 已验证 | 2026-12-02 首次启动 |
| eMMC **HS400** | ✅ 已达 200 MHz | 2026-12-07（rev 36 / run #955）：`timing spec: 10 (mmc HS400)`，**184 MB/s**（HS200 为 108 MB/s），见 [docs/emmc-timing.md](docs/emmc-timing.md) |
| WiFi（MT6631） | ✅ 可用 | 2026-12-06：`wlan0` 上线，2.4/5 GHz 扫描与关联，NVRAM 提供 MAC，regdomain CN；完整流程与排错见 [docs/wifi.md](docs/wifi.md) |
| USB gadget（RNDIS + ACM） | ✅ 已验证 | 默认 gadget，`ttyGS0` autologin，SSH over USB |
| VPU / VDEC / VENC 编解码 | ❌ **不工作** | 模块可加载、`/dev/Vcodec` 存在，但所有寄存器窗口读回 `0x00000000`；SMI LARB 修复（`a218449`，2026-12-08）**尚未实机验证** |
| 显示 / 触控（Linux 侧） | ⬜ 未验证 | 面板驱动 `panel-a3-nt36672.c`、`simple-framebuffer` 与 NT36672A 触控驱动都已写，但没有任何文档记录 Linux 下亮屏或触控可用 |
| BT / GPS / FM | ⬜ 未验证 | 已编译，从未实测 |

### 已知未解决

1. **eMMC 写保护区**：块 671744–11583487（`sec1`…`system`）与 `seccfg` 处于上电写保护，写入必然 `I/O error`。早期"HS200 间歇 I/O 错误"就是这个，不是驱动问题。**改 GPT 前务必备份 `pgpt`**（2026-12-07 已因改 GPT 导致过一次开不了机）。
2. **偶发整机 hang / RCU stall**：无串口可看，2026-12-07 才加上 hang/lockup detector，尚未捕获到现场。
3. **VPU / 编解码不可用**：寄存器仍全 0，无 V4L2 前端，从未成功解码过一帧。
4. **USB 角色切换不完整**：Linux 侧 extcon 路径不通，UEFI 侧运行时 host/device 切换未完成，ACM 串口控制台是空壳。
5. **Linux 显示与触控未验证**：屏幕不能当作存活指示。
6. **LK / kaeru 改机受阻**：卡在 `CONFIG_BOOTMODE_ADDRESS` 逆向，未构建、未刷入任何改过的 `lk.bin`。
7. **MT6771 在 EDK2 上游不存在**：本移植复用 `Silicon/MediaTek/MT8183Pkg`，寄存器级差异需逐项核对，不能假定一致。
8. **板级 DTS 尚未移植完**（`kernel/6.18/patches/0001-...` 里的 `mt6771-oppo-a3.dts`）：它是一份**残缺的**设备树，不是当前实际启动的那份。

   - 实际启动的是 `a3.dtb`（vendor DTB + LK carve-out 合并），属性齐全
   - 板级 DTS 里的 `mali@13040000` **缺 `clocks` 和 `mali-supply`**，且 `interrupt-names` 写成了大写 `"GPU"/"MMU"/"JOB"`
   - panfrost 要求小写 `"gpu"/"mmu"/"job"`，并且 `clk_get(NULL)` 是**必需**的
   - 也就是说：现在 GPU 能用完全靠 vendor DT；**一旦切到 `a3-mainline.dtb` 或其它由板级 DTS 生成的 DTB，GPU 会立刻失效**，症状是「莫名没有 `/dev/dri`」，很难查

   GPU 节点补全（参照 mainline 的 `mt8183.dtsi`）之前，不要把板级 DTS 当可用产物。
9. **飞牛不识别 GPU，「硬件加速」不可用**：`panfrost` 在 `card2` / `renderD128` 上工作正常（`/sys/class/drm/card2/device/uevent` 显示 `DRIVER=panfrost`），但飞牛的加速设备发现只认四条路径，我们一条都不满足：

   | 路径 | 依据（`/usr/trim/bin/ai_manager` 内） | 我们 |
   |---|---|---|
   | SoC 白名单 | `a311y3 rk3588 rk3582 rk3566 rk3568 rk3562 rk3572 rk3576` | 无联发科 |
   | PCI ID | `%04x:%02x:%02x.%d`、`json:"pciId"` | 无 PCI 设备 |
   | `clinfo`（OpenCL） | `Number of platforms` | **0 个平台**（panfrost 无 OpenCL，也没有 rusticl） |
   | 厂商私有节点 | `/dev/mali0`、`/sys/class/kgsl`、`/dev/rknpu3`、`/dev/adla0`、`/dev/kfd` | 全不存在 |

   结果：系统设置 → 硬件加速 → 提示「没有可用的硬件加速设备」，视频硬转码和 AI 推理都开不了。
   `ai_manager` 里的 `/dev/dri/renderD*` 是给运行时容器透传用的，**不是发现入口**。

   **这是飞牛侧限制，改内核无效**。作为对照：骁龙能识别是因为 Qualcomm 在白名单内（走 `/usr/share/qcom` + QNN）；RK3399 平台名虽不在白名单，但 lima 有 OpenCL，走通了 `clinfo` 分支。

   GPU 本身可用：容器透传 `/dev/dri/renderD128` 即可做 OpenGL ES / Vulkan 3D 加速。

---

## 目录结构

```
BootShim/                      拼在 UEFI FD 前面的汇编 shim（含 LK arm64 Image 头修正）
Common/edk2/                   tianocore/edk2 子模块（固定 gitlink）
Common/edk2-platforms/         tianocore/edk2-platforms 子模块（固定 gitlink）
Patches/                       构建期给 Common/edk2 打补丁的脚本
Platform/OPPO/A3Pkg/           平台包：DSC/FDF、PlatformBuild.py、startup.nsh、Blob/（DTB、ramdisk、原机 vbmeta）
Silicon/MediaTek/MT8183Pkg/    实际使用的 SoC 包（a3.dsc 引入）
Silicon/MediaTek/MediaTekPkg/  ★ 本移植的驱动都在这：Mt6771MmcHostDxe、Mt6771UsbHostDxe、
                               Mt6771VbusDxe、SimpleFbDxe、MT6358PmicDxe、KeypadDxe 等
kernel/6.18/                   当前内核移植：patches/、connectivity/、vpu/、config.fragment
kernel/6.12.115/               上一代板级补丁，保留对照
Tools/                         构建与打包脚本（build-kernel.sh、mkbootimg-a3.py、fdt_merge.js 等）
fnnas/kmod/                    fnOS rootfs 用的内核模块
docs/                          全部移植文档（见下方索引）
.github/workflows/build.yml    CI：build / esp / wifi-userspace / kernel / rootfs 五个 job
work/、out/、out-kernel/        构建产物，可删可重建（gitignore）
```

注意：**驱动不在 `A3Pkg` 里**。`Platform/OPPO/A3Pkg` 只放平台描述与二进制 blob，
所有 MT6771 驱动都在 `Silicon/MediaTek/MediaTekPkg/` 下；`Patches/` 会在构建时改写
`Common/edk2`，所以"改动只在 A3Pkg"的说法是不成立的。

---

## 参考项目

按用途分成三类，别混：**取代码**的会进仓库，**取事实**的只作为依据，**工具**不产出代码。

### 代码来源

| 仓库 | 用途 |
|---|---|
| [linux-mediatek/edk2-mtk](https://github.com/linux-mediatek/edk2-mtk) `next` @ `fdb0ef92` | 整个 EDK2 基础树（选分支的理由见 [docs/porting.md](docs/porting.md) §1） |
| [tianocore/edk2](https://github.com/tianocore/edk2)、[edk2-platforms](https://github.com/tianocore/edk2-platforms) | 上游子模块，按 gitlink 固定 |
| [kesry/mainline-linux-mt6771](https://github.com/kesry/mainline-linux-mt6771) | 板级补丁的源头；DT / 帧缓冲 / LK 启动约束等事实；fnOS rootfs 构建仍会拉取 |
| [Winkmoon/android_kernel_xinran_oppo_mt6771](https://github.com/Winkmoon/android_kernel_xinran_oppo_mt6771) | `android10` @ `ba49de4a`：VPU 2.0 与 VDEC/VENC 驱动逐路径 vendor 进 `kernel/6.18/vpu/vendor/`（每个目录有 `ORIGIN.md`）；`android11` 是 WiFi 的已知可用参照 |
| cosmo-linux618（本地 `/workspace/test/cosmo-linux618`，非公开 URL） | **6.18.58 内核基线**，以及 `kernel/6.18/connectivity/` 这整套 CONSYS/WMT/STP/ROM patch/BTIF 栈的来源 |

### 事实来源（不取代码）

| 仓库 | 取到什么 |
|---|---|
| [oppo-source/A3-8.1-kernel-source](https://github.com/oppo-source/A3-8.1-kernel-source) | 出厂内核：MT6370 的 VBUS/OTG 时序、MSDC HS400 的厂商 autok 顺序与寄存器值 |
| [oppo-source/A91](https://github.com/oppo-source/A91) | MT6771 VPU 寄存器与固件布局 |
| [huawei-mediatek-devs/android_kernel_huawei_kobe2](https://github.com/huawei-mediatek-devs/android_kernel_huawei_kobe2) `lineage-18.1` | 完整厂商 connectivity 栈（gen3/connac）的目录与接线 |
| [MotorolaMobilityLLC/kernel-mtk](https://github.com/MotorolaMobilityLLC/kernel-mtk) | `mtk-vcodec` 把解码交给 VPU 固件这一事实 |

### 工具 / 其他

| 项目 | 用途 |
|---|---|
| [R0rt1z2/kaeru](https://github.com/R0rt1z2/kaeru)（AGPL-3.0） | LK 载荷注入与探测工具，据此得到 LK 加载基址 `0x57000000` 等 16 个地址 |
| fnOS（`trimfs.tgz` release） | rootfs 用户态基线，`fnnas/kmod/` 是配套模块 |
| Debian arm64 DVD-1 ISO | ESP/GRUB 载荷来源 |

> 早先 README 里"参考了若干在 MT6771 设备树上跑 MT8183 UEFI 代码的项目"这句**查无实据**，已删除。
> 仓库内唯一的 MT8183 血缘就是 `edk2-mtk` 自带的 `Silicon/MediaTek/MT8183Pkg`。

---

## 构建

前置依赖与详细步骤见 [docs/build.md](docs/build.md)。

```sh
# 固件（OTG：xHCI 主机栈；USB_MODE=ACM 则出 CDC-ACM 版本）
./build.sh -s -t RELEASE OPPO/A3Pkg

# 内核 6.18.58 + 板级补丁 + connectivity
./Tools/build-kernel.sh
```

产物：

| 路径 | 内容 |
|---|---|
| `Build/a3/RELEASE_CLANG38/FV/A3_UEFI.fd` | EDK2 固件（7,340,032 B，`FD_BASE 0x50000000`） |
| `Build/a3/RELEASE_CLANG38/FV/A3_UEFI.fd.shimmed.gz` | 加 BootShim 并压缩 |
| `Build/boot-uefi-otg.img` | 可刷入 boot 分区的镜像，32 MiB，MTK DTB 头 + AVB |
| `Build/boot-uefi-acm.img` | 同上，`USB_MODE=ACM` 时产出 |
| `out-kernel/a3-kernel-boot.tar.gz` | Image、`a3.dtb`、config、System.map、模块、`install.sh` |
| `out-rootfs/a3-rootfs-uefi.simg` | fnOS rootfs（8 GiB 稀疏） |

CI 里每个 job 各自上传 artifact：`mt6771-uefi-<n>`、`boot-uefi-<n>`、`esp-dvd-<n>`、
`esp-refind-<n>`、`a3-wifi-userspace-<n>`、`kernel-boot-<n>`、`rootfs-uefi-<n>`、`*-log-<n>`。

`esp-dvd-<n>` 和 `esp-refind-<n>` 是**两个并列的 ESP 产物**，不是升级关系：
前者是 GRUB 在 `EFI/BOOT`（一直以来的、已验证路径），后者把 rEFInd 放在
`EFI/BOOT`、GRUB 退到 `EFI/grub`。刷哪个都行，互不影响，详见
[docs/boot-flow.md 第 10 节](docs/boot-flow.md)。

启动链：`LK → boot.img (BootShim) → EDK2 → GRUB → /boot/Image + a3.dtb → rootfs`，
详见 [docs/boot-flow.md](docs/boot-flow.md)。

---

## 重刷系统后恢复旧存储池

**场景**：只重刷了 userdata（系统）分区，`/vol1` 上的数据还在，但进系统后飞牛看不到存储空间，
或者 WebUI 报「挂载点已存在」，拒绝创建存储池。

**原因**：飞牛把数据卷放在 `RAID → LVM(trim_*) → ext4` 上。重刷只换了系统分区，
数据分区和它的 LVM 元数据都还在，但：

1. 重刷后 `/etc` 是全新的，飞牛数据库里没有任何存储池记录；
2. 逻辑卷处于**未激活**状态，`/vol1` 根本不存在；
3. 如果 md 阵列也没被 udev 自动组装，`vgs` 连卷组都看不到。

**修复**：在设备上以 root 执行 [`Tools/a3-fix-vol1.sh`](Tools/a3-fix-vol1.sh)。

```sh
# 1. 把脚本传到设备（USB 串口 ttyGS0 / SSH / U 盘均可）
# 2. 以 root 执行
sh a3-fix-vol1.sh
```

脚本会按顺序做五件事，**全程不格式化任何东西**：

| 步骤 | 做什么 |
|---|---|
| 1 | 装 `/usr/local/sbin/a3-vol1-mount`（卷管理的唯一实现） |
| 2 | 组装 md 阵列 → 重扫 LVM → `vgchange -ay` → **探测文件系统类型** → 挂到 `/vol1` |
| 3 | 装并启用 `a3-vol1-mount.service`，让开机自动执行同样步骤 |
| 4 | 触发 ACL shim，让 `system.trim_acl` 立刻生效 |
| 5 | 补建丢失的家目录（重刷会重写 `/etc/passwd`） |

成功后 `ls /vol1` 应能看到旧数据。若 WebUI 仍报挂载点冲突：

```sh
systemctl stop trim_main && systemctl start trim_main
```

### 手动排查

如果脚本失败，它会打印 `mdstat` / `pvs` / `vgs` / `lvs` / `lsblk` 的完整状态。按这个顺序看：

```sh
cat /proc/mdstat          # 阵列有没有组装起来
vgs; lvs                  # 卷组/逻辑卷在不在
blkid /dev/trim_*/0       # 文件系统类型
dmesg | tail -30          # 挂载失败的真正原因
```

| 现象 | 含义 | 处理 |
|---|---|---|
| `/proc/mdstat` 里没有 `md*` | RAID 没组装 | `mdadm --assemble --scan` |
| `vgs` 为空 | PV 不可见（阵列没起来，或数据盘没接上） | 先解决上一条 |
| 有 VG 没 LV | LVM 元数据异常 | `lvs` 细查，必要时 `vgcfgrestore` |
| `mount` 报 `Unknown parameter 'trimacl'` | 兼容层没生效 | 见下 |
| `mount` 报 `bad superblock` | 文件系统损坏 | `e2fsck -n` 先只读检查 |

`trimacl` 是飞牛私有挂载参数（`CONFIG_FS_TRIM_ACL`），主线内核不认，会**直接拒绝挂载**。
兼容方式是开机脚本 `a3-fnnas-fixes` 把 `/usr/bin/mount` 换成过滤该参数的 wrapper。
确认它在位：

```sh
ls -l /usr/bin/mount /usr/bin/mount.orig     # 两个都应存在
head -3 /usr/bin/mount                        # 应是过滤脚本，不是 ELF
```

### 关于镜像本身

镜像**故意不预置任何卷管理单元**。`/vol1` 存不存在取决于用户自己的数据分区，
一个会自己激活 LVM、自己挂载卷的 rootfs 会和飞牛存储管理器抢动作
（结果就是它认为挂载点被占用，从而拒绝接管存储池）。

镜像只预置 `a3-trimacl-shim.path`：`/vol1` 一出现就应用 ACL 兼容层——
无论它是开机挂上的、WebUI 新建的，还是重刷后用 `a3-fix-vol1.sh` 恢复的。

---

## 文档索引

| 主题 | 文档 |
|---|---|
| 移植总记录、分支选择、硬件事实 | [docs/porting.md](docs/porting.md) |
| 构建 | [docs/build.md](docs/build.md) |
| 启动链、GRUB、分区布局 | [docs/boot-flow.md](docs/boot-flow.md) |
| eMMC / HS400 / 写保护区 | [docs/emmc-timing.md](docs/emmc-timing.md) |
| PMIC 型号 / regulator | [docs/pmic-mt6358.md](docs/pmic-mt6358.md) |
| microSD（MSDC1）| [docs/sdcard.md](docs/sdcard.md) |
| rEFInd 引导管理器 | [docs/refind.md](docs/refind.md) |
| 内核 6.18 组装与 DTB 策略 | [docs/kernel-6.18.md](docs/kernel-6.18.md) |
| WiFi（MT6631 / CONSYS） | [docs/wifi.md](docs/wifi.md) |
| VPU / 编解码 | [docs/vpu-port.md](docs/vpu-port.md)、[docs/vpu-p0-report.md](docs/vpu-p0-report.md) |
| USB（host / role / ACM） | [docs/otg.md](docs/otg.md)、[docs/usb-role.md](docs/usb-role.md)、[docs/usb-acm.md](docs/usb-acm.md) |
| 实体按键 | [docs/keys.md](docs/keys.md) |
| ACPI 表：现状盘点与实现清单 | [docs/uefi-acpi.md](docs/uefi-acpi.md) |
| LK / kaeru | [docs/kaeru.md](docs/kaeru.md) |
| 凭据与安全 | [docs/security.md](docs/security.md) |
| CI 历史 | [docs/ci/README.md](docs/ci/README.md) |

---

## 许可

BSD-2-Clause，继承自基础仓库，见 `LICENSE`。
`Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771MmcHostDxe/` 为 GPL-2.0-only；
`kernel/6.18/vpu/vendor/` 下的厂商代码沿用各自原始许可。
