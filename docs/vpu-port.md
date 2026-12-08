# MT6771 硬件编解码：厂商驱动移植（分支 `vpu-port`）

> 起点：`docs/vpu-mainline-analysis.md`（P0 分析）。
> 参考实现：`Winkmoon/android_kernel_xinran_oppo_mt6771` 分支 `android10`，
> 当前 tip = `ba49de4a2bcb3234586bdcbd6442907b408f2d21`（"power: supply: restore R15 stock
> VOOC firmware filename"），即本机出厂内核那一套。
> 本机 clone `/workspace/test/ref-a10` 的工作树停在 `8a55af5`（比 tip 落后 3 个 commit），
> 已核对 `8a55af5..ba49de4` 的 diff：这 3 个 commit 只动 camera / power supply / m4u，
> 落在采集范围内的只有两个头文件（`ion/mtk/mtk_ion.h`、`m4u/2.4/m4u_v2_ext.h`），
> 已按 tip 覆盖，其余（`vpu/` `videocodec/` `apusys/` `media/`）两个 commit 完全相同。
> 逐文件来源见 `docs/vpu-port-inventory.md` §1 与 `vendor/headers/ORIGIN.md`。
> 方针：**原样拷厂商代码，差距全放在兼容层里**。

---

## 0. 先纠正 P0 分析里的一个事实错误

`docs/vpu-mainline-analysis.md` 的结论是"VDEC/VENC 由 VPU 固件执行，所以必须先有 VPU 驱动"。
**在 MT6771 上这不成立。** 证据全部来自同一棵厂商树：

| 证据 | 位置 | 说明 |
|---|---|---|
| 出厂 defconfig 没有 V4L2 | `arch/arm64/configs/oppo6771_defconfig` | 无 `CONFIG_MEDIA_SUPPORT`、无 `CONFIG_VIDEO_MEDIATEK_VCODEC`，`grep -c '^CONFIG_MEDIA_SUPPORT'` = 0 |
| 出厂 defconfig 打开的是这两项 | 同上:237-238 | `CONFIG_MTK_VIDEOCODEC_DRIVER=y`、`CONFIG_MTK_VPU_SUPPORT=y` |
| V4L2 那套根本没有 mt6771 平台目录 | `drivers/media/platform/mtk-vcodec/` 只有 `mt6768 mt6779 mt6785 mt6853 mt6873 mt6885` | `MTK_PLATFORM=mt6771` 无目录可编，所以在 MT6771 上 `mtk-vcodec` 编都编不出来 |
| `vdec_vpu_if.c` 只在 `CONFIG_VIDEO_MEDIATEK_VPU` 下参与编译 | `drivers/media/platform/mtk-vcodec/Makefile:19-24` | 而这项在 MT6771 上没开 |
| 真正跑的是这个 | `drivers/misc/mediatek/videocodec/mt6771/videocodec_kernel_driver.c`（3673 行） | 设备名 `"Vcodec"` / `"Vcodec2"`（:94-95），字符设备 `/dev/Vcodec`（:3212-3233） |
| 它是纯寄存器驱动 | 同上:200-245 | `VENC_BASE 0x17020000`、`VDEC_BASE_PHY 0x16000000`，`ioremap` 后直接 `writel`；全文没有 `ipi`/`firmware`/`request_firmware` |
| VPU 2.0 是另一个东西 | `drivers/misc/mediatek/vpu/2.0/` + `mt6771/` | 字符设备 `/dev/vpu`，算法请求队列（`vpu_drv.h` 的 port/algo/request 模型），44 MB 固件由 LK 预载 |

所以正确的分层是：

```
VDEC 0x16020000 / VENC 0x17020000   ← drivers/misc/mediatek/videocodec  (纯寄存器 + IOMMU)
VPU 0x19100000 / 0x19200000         ← drivers/misc/mediatek/vpu/2.0      (两个 DSP 核, 44 MB 固件, apusys/AI 用)
```

两者互不依赖：`vpu/2.0` 和 `vpu/mt6771` 里没有任何 `apusys` 调用（`grep -rn apusys` 为 0 命中），
所以 Kconfig 里 `select MTK_APUSYS_VPU` 只是"apusys 会消费 vpu"，不是"vpu 需要 apusys"——
**这套 VPU 驱动可以脱离 apusys 单独编**。

对后续路线的影响：

- `docs/vpu-mainline-analysis.md` §5 里"只要导出 `vpu_load_firmware`/`vpu_ipi_send` 给主线
  codec 用"这条路在 MT6771 上无效：主线 `mtk_vcodec_fw_vpu.c` 要的是 mt8173 那代 VPU 的 API，
  而 MT6771 的 VPU 2.0 是字符设备 + 算法队列，压根没有 IPI 接口（`grep -c ipi` = 0）。
- 想让 `ffmpeg -hwaccel v4l2m2m` 跑起来，要么给 `videocodec` 写一个 V4L2 前端，要么把厂商
  HAL/VAL/DRV 换掉重写。这是 P3 之后的事，见 §6。

---

## 1. 分支与工作流

```
vpu-port      本分支，从 wink-port@0afc826（P0 分析提交）拉出
main          未改动，一个字节都没碰
```

`vpu-port` 上新增的全部内容：

```
kernel/6.18/vpu/                    厂商驱动 + 兼容层（唯一新增目录）
kernel/6.18/patches/0003-a3-hwcodec.patch   内核树侧的两处 hook + MT6771 DT
Tools/build-kernel.sh               + 导入步骤、配置校验、patch 依赖检查
Tools/vendor-shim-test.sh           新增：只编这两个栈，几秒钟一轮
docs/vpu-port.md                    本文
docs/vpu-port-inventory.md          每个文件的来源与依赖清单
```

为什么驱动源码不进 patch 而进目录：9 MB 的厂商代码做 diff 没有可读性，CI 里也无法 review。
patch 只放"内核树自己需要改的东西"（`drivers/misc/Kconfig`、`drivers/misc/Makefile`、
MT6771 设备树），源码由 `Tools/build-kernel.sh` 拷进 `drivers/misc/mediatek-a3codec/`。
这和已经上线的 connectivity 栈是同一套做法（`kernel/6.18/connectivity/`）。

### 1.1 两个栈只以模块（`=m`）构建，随内核包一起安装、开机自动加载

这两个驱动的 `probe()` 会写时钟门控、MTCMOS 电源域、IOMMU 端口。这些时序**没有在本机验证过**，
所以它们不进 `Image`：进程内的部分一律不给。

```
CONFIG_MTK_A3_HWCODEC_VENDOR=y   只负责让内核进入这个目录（自身不编任何目标）
CONFIG_MTK_A3_VPU=m              → a3-vpu.ko
CONFIG_MTK_A3_VIDEOCODEC=m       → a3-videocodec.ko
```

`Tools/build-kernel.sh` 用 `scripts/config --module` 打开，并在 `olddefconfig` 之后
**强制校验** `CONFIG_MTK_A3_VPU=m` / `CONFIG_MTK_A3_VIDEOCODEC=m`，掉了就报错退出——
不存在"某次提交之后悄悄变成 `=y`"这种可能。CI #953 的日志里可以看到：

```
CONFIG_MTK_A3_HWCODEC_VENDOR enabled
CONFIG_MTK_A3_VPU=m
CONFIG_MTK_A3_VIDEOCODEC=m
LD [M]  drivers/misc/mediatek-a3codec/a3-vpu.ko
LD [M]  drivers/misc/mediatek-a3codec/a3-videocodec.ko
```

打包与加载走的是和 WiFi（`mt6631`/cfg80211 等）**同一条路**，不搞特殊目录：

```
build-kernel.sh: make modules_install  → bundle/lib/modules/<ver>/kernel/drivers/misc/mediatek-a3codec/*.ko
install.sh:      cp -a lib/modules/<ver> $R/lib/modules/ + depmod -b $R <ver>
开机:            udev 看到设备 modalias → modprobe → a3-vpu / a3-videocodec
```

之所以会被自动加载：两个驱动都带 `MODULE_DEVICE_TABLE(of, ...)`，而本机 DTS 里就有它们匹配的
节点 —— `mediatek,vpu_core0/1`（`vpu/2.0/vpu_drv.c:122`）、`mediatek,vdec_gcon` /
`mediatek,venc_gcon` / `mediatek,vdec` / `mediatek,venc`
（`videocodec/mt6771/videocodec_kernel_driver.c:3396`，DTS 因为是从厂商 DTB 反编译的，
这些节点原样保留）。`depmod` 建索引后，这是标准行为，不需要额外 `modules-load.d`。

**风险（实测前请知情）**：probe 现在会自己跑到失败为止。目前最可能的停点是时钟：
`vdec_gcon` 节点已经有 `MT_CG_VDEC`/`MT_SCP_SYS_VDE` 这些 clock-name，但主线没有 MT6771 的
时钟/电源域驱动（§6 第 1、2 条），所以 `devm_clk_get()` 会返回 `-EPROBE_DEFER`，
probe 推迟、不碰寄存器；等哪天时钟驱动补上，probe 就会真的开始编程 VDEC/VENC。
在那之前如果不想让它加载：

```sh
# 临时（开机参数）
modprobe.blacklist=a3-videocodec,a3-vpu
# 或者装好后写一次
printf 'blacklist a3-videocodec\nblacklist a3-vpu\n' > /etc/modprobe.d/a3codec.conf
```

`A3_HWCODEC=0 Tools/build-kernel.sh ...` 可以整块跳过（源码不拷、符号不开、目录不下降），
用于"怀疑是这两个 driver 导致的问题"时二分。

### 1.2 稳定内核不受影响

`drivers/misc/Makefile` 的下降是 `obj-$(CONFIG_MTK_A3_HWCODEC_VENDOR) += mediatek-a3codec/`，
即**条件下降**：patch 在树上但目录不在（或 `A3_HWCODEC=0`）时，kbuild 根本不会进这个目录，
开机路径与 main 完全一致。

---

## 2. 拷了什么

来源全部是 `Winkmoon/android_kernel_xinran_oppo_mt6771` @ `android10`，
原样拷贝、保留相对路径，逐文件清单与大小见 `docs/vpu-port-inventory.md`。

```
kernel/6.18/vpu/vendor/vpu/           drivers/misc/mediatek/vpu/            148 文件 / 4.8 MB
                                      2.0/ 是驱动核心，mt6771/ 是本 SoC 的硬件层
                                      另外 mt6768/mt6785/... 是别的 SoC，为了保持
                                      "原样"一起拷了，不参与编译
kernel/6.18/vpu/vendor/videocodec/    drivers/misc/mediatek/videocodec/     480 KB
                                      真正驱动 VDEC/VENC 的那个（见 §0）
kernel/6.18/vpu/vendor/mtk-vpu/       drivers/media/platform/mtk-vpu/       40 KB
                                      只是参考：mt8173 那代 VPU，主线已有同样的文件
kernel/6.18/vpu/vendor/mtk-vcodec/    drivers/media/platform/mtk-vcodec/    1.1 MB
                                      参考用：V4L2 前端长什么样，MT6771 不编
kernel/6.18/vpu/vendor/apusys/        drivers/misc/mediatek/apusys/         3.0 MB
                                      参考用：谁消费 VPU，本期不编
```

`header/`（厂商私有头）没有单独拷：它们在被拷目录的 `include/` 里，
或者由兼容层按需提供（§3）。

---

## 3. 兼容层

两个栈共用一套机制，各自目录互不干扰：

```
kernel/6.18/vpu/compat/common/include/      两边都用的东西
kernel/6.18/vpu/compat/vpu/include/         VPU 栈的影子头（ion.h / m4u.h / mach/mt_iommu.h ...）
kernel/6.18/vpu/compat/videocodec/include/  videocodec 栈的影子头（mt-plat/ / mach/mt_clkmgr.h ...）
kernel/6.18/vpu/compat/<stack>/objs.inc     需要独立 .o 的 shim
kernel/6.18/vpu/compat/<stack>/ccflags.inc  -I / -D
```

三条规则：

1. **厂商代码原样不动**。缺什么头就在 `compat/<stack>/include/` 里放一个同名影子头，
   用 `-I` 排在厂商 include 之前。厂商的 `#include <m4u.h>` 因此拿到我们的实现。
2. **API 变了形状就用宏**（宏不会自我重入展开）。例如
   `class_create(THIS_MODULE, name)` → `class_create(name)`、
   `access_ok(type, addr, size)` → `access_ok(addr, size)`。
3. **必须改厂商代码时**，每处都记进 `compat/<stack>/VENDOR-EDITS.md`（文件:行、改了什么、
   为什么不能做成 shim）。只允许机械改动，不允许顺手修 bug、改风格。

每个 shim 到底"真的能跑"还是"只是编过"，逐条列在：

- `kernel/6.18/vpu/compat/vpu/README.md`
- `kernel/6.18/vpu/compat/videocodec/README.md`

---

## 4. 怎么编

### 4.1 只编这两个栈（开发用，秒级）

```sh
cd edk2-mt6771
./Tools/vendor-shim-test.sh vpu            # 或 videocodec / all
```

它把 `kernel/6.18/vpu/` 拷到 `/workspace/vendor-build/<stack>/`，用
`make ARCH=arm64 M=... modules` 编译。目录结构与真正导入后的
`drivers/misc/mediatek-a3codec/` 一致，所以相对 include 路径行为相同。

### 4.2 整内核 + 产物（真编）

```sh
. /workspace/toolchain/env.sh        # 本机没有系统 gcc，工具链从这里来
cd edk2-mt6771
Tools/build-kernel.sh              # 见 workflow/manual-build.md
```

产物里会多出：

```
lib/modules/<ver>/extra/a3-vpu.ko
lib/modules/<ver>/extra/a3-videocodec.ko
```

---

## 5. 当前状态

> shim 的逐条真假程度以 `compat/vpu/README.md`、`compat/videocodec/README.md` 为准，本节只给结论。

| 项 | 状态 |
|---|---|
| 工具链（本机无 root、无系统 gcc） | ✅ 可用，`/workspace/toolchain/env.sh`（gcc 12.2 aarch64，Debian deb 拼装） |
| 厂商源码入库存档 | ✅ 1018 个文件 / 12.5 MB，逐文件来源见 `docs/vpu-port-inventory.md` §1 |
| 兼容层 + 开发循环脚本 | ✅ `Tools/vendor-shim-test.sh`，一轮几秒 |
| VPU 2.0 栈编译（6 个 .c） | ✅ `./Tools/vendor-shim-test.sh vpu` 退出 0 |
| videocodec 栈编译（6 个 .c） | ✅ `./Tools/vendor-shim-test.sh videocodec` 退出 0 |
| 整内核 Image + 两个 .ko | ⏳ 交给 GitHub Actions 编译（本机按要求不做整核构建），见提交与 CI 运行记录 |
| 硬件实测（probe / 解码） | ❌ 未做，需要设备 |

> 说明：`vendor-shim-test.sh` 用 `KBUILD_MODPOST_WARN=1`。这不是绕过错误——没有跑过
> `make Image` 的树没有 `Module.symvers`，modpost 会把 `free_irq` 这种符号也报成 undefined。
> 编译错误仍然会让脚本失败；真正的链接检查交给 CI 的整核构建。

> CI 首轮（构建 #952，分支 `vpu-port`，commit `1bee29d`）的结论：
> **整核 `Image` 与两个模块都编过了**，失败点在 `modpost`，只有一个符号解析不了：
> `ERROR: modpost: "___pte_offset_map" [a3-videocodec.ko] undefined!`。
> 原因是厂商 `videocodec_kernel.c` 自己走 `current->mm` 的页表
> （`pte_offset_map()` 在 6.18 是宏，展开成未导出的 `___pte_offset_map`，
> 模块里用不了）。已按 `get_user_pages_fast()` + `page_to_phys()` 改写，
> 记在 `compat/videocodec/VENDOR-EDITS.md` #3；本地模块级编译已验证，
> 整核链接由下一轮 CI 验证。
## 6. 还差什么（诚实清单）

按"挡在哪一步"排序，全部来自看代码得到的结论，不是猜测：

1. **MT6771 没有电源域描述**。`drivers/pmdomain/mediatek/` 在 6.18 里没有 mt6771/mt6779
   的域表（`mtk-pm-domains.c` 的数据表里只有 mt6795/8167/8173/8183/8186/8188/8192/8195/8365）。
   VDEC 在 `SCP_SYS_VDE` 域里，VPU 在 `SCP_SYS_VPU_TOP/CORE0_*/CORE1_*` 域里。
   数据来源：厂商树没有 `mt_spm_mtcmos.c`（整棵 android10 树 79340 个文件里 `grep -i mtcmos`
   零命中），MTCMOS 是被当成**时钟**暴露的 —— `drivers/clk/mediatek/clk-mt6771-pg.c`
   加上设备树里那一串 `mtcmos_dis` / `mtcmos_vde` / `mtcmos_vpu_top` /
   `mtcmos_vpu_core0_dormant` / ... 的 clock-name（`mt6771-oppo-a3.dts` 的
   `vpu_core0@0x19100000` 与 `smi_larb1` 节点里都是这么写的）。
   主线要照这套写 `mt6771-pm-domains.h`，不能靠猜寄存器。
2. **MT6771 没有时钟驱动**。主线只有 `clk-mt6779-*`（`clk-mt6779-vdec.c` 的 ID 与 mt6771 逐值相同，
   `docs/vpu-p2-spec.md` §1.3 已经核对过）。这和兼容层里"按名字 `clk_get`"的做法是同一个缺口。
3. **VPU 的 MVA 是近似的**。兼容层把厂商的 `m4u_alloc_mva`（VPU 栈里 179 个调用点）
   落到了 DMA/IOMMU API 上：语义接近，但不是厂商那套 `m4u` 的 port/域模型。
   DSP 真要跑起来，这一层必须验证或重写。
   注意这条**只针对 VPU**：`videocodec` 完全没有 MVA/IOMMU 调用（`grep -c 'm4u\|MVA'` = 0），
   VDEC/VENC 用的是物理地址，用户态负责分配。
4. **固件位置未实测**。44 MB 系统镜像由 LK 放到 `0x9d5f0000`：`lk-vendor.dtb` 里确实有
   `bin-phy-addr = 0x9d5f0000` / `bin-size = 0x2a10000`（内核 DTS 里**没有**这两个属性，
   所以 `0003` 补丁必须补上，否则厂商 probe 直接 `-ENODEV`，见 `vpu/2.0/vpu_drv.c:1490`），
   但本机还没有在设备上 `mm 0x9d5f0000` 验证过。`0003` 同时把这块内存 `no-map` 保留起来
   （不保留的话页分配器会把固件踩掉）。
5. **没有 V4L2 前端**。`videocodec` 是字符设备 + 自己的 HAL/VAL/DRV，
   主线用户态（ffmpeg v4l2m2m、GStreamer）用不上。要么写前端把 V4L2 请求翻成
   `videocodec` 的 ioctl，要么重写。
6. **DSP 电源域顺序未验证**。UEFI Shell 的 P1 读数（`docs/vpu-p0-report.md` §3）
   仍然没做，这决定了 driver 里那段"先开 DIS/VDE 再碰寄存器"是不是对的。
7. **主线的 MT8183 VDEC 路线仍然不可用**：MT6771 的 VDEC 寄存器布局与 mt8183 几乎一致，
   但 `mtk-vcodec` 缺 mt6771 的 pdata、缺 VMMU 处理，而且（§0）本机固件世界里 VDEC 不经过固件。
   如果将来想走主线 V4L2，这是最干净的方向，但要先把 1/2 做掉。

---

## 7. 下一步

1. 设备上做 P1 读数（`mm 0x9d5f0000`、`mm 0x19100000`、`mm 0x16020000`），
   把 `docs/vpu-p0-report.md` §3 的表格填掉。
2. 补 mt6771 的 pm-domain 与时钟表（上面的 1/2），这是两个驱动能不能 probe 的前提。
3. `modprobe a3-videocodec`，看 probe 走到哪一步失败——失败信息就是下一个缺口。
4. 只有在 3 通了之后，才谈 V4L2 前端。

---

## 8. Phase 1：MTCMOS 电源门控作为时钟（2026-12-07）

P1 实测（`docs/vpu-p0-report.md` §3）显示 VPU/VDEC/VENC 所有窗口读回 `0x00000000` —— 不是坏地址，
是**电源域关着**。厂商把这套建模成"时钟"：`scpsys` 节点是 `#clock-cells` provider，驱动用
`devm_clk_get("MT_SCP_SYS_VDE")` + `clk_prepare_enable()`，**开时钟 = 开域**。

### 8.1 新增内容

```
kernel/6.18/vpu/vendor/scpsys/clk-mt6771-pg.c     142 910 B  原样拷贝（仅作参考，不参与编译）
kernel/6.18/vpu/vendor/scpsys/clk-mt6771-pg.h       1 930 B  原样拷贝（enum subsys_id）
kernel/6.18/vpu/vendor/scpsys/ORIGIN.md                      来源与"为什么不编译它"
kernel/6.18/vpu/compat/scpsys/a3-scpsys.c            522 行  兼容层实现（新代码）
kernel/6.18/vpu/compat/scpsys/include/dt-bindings/clock/mt6771-clk.h
                                                             SCP_SYS_* 的 DT id（DIS=3 VEN=6 VDE=13）
```

`a3-scpsys.c` 的做法：`compatible = "mediatek,scpsys"` 的平台驱动，把
`SCP_SYS_DIS / SCP_SYS_VEN / SCP_SYS_VDE` 注册成 `clk_hw` 门控时钟，enable/disable 时调用
**从厂商 `clk-mt6771-pg.c` 逐行抄来的 MTCMOS 序列**（`spm_mtcmos_ctrl_dis`:881、`_ven`:1468、
`_vde`:3124），每个常量都带 `clk-mt6771-pg.c:LINE` 出处注释。父域关系按厂商：`pg_ven`/`pg_vde`
的父是 `pg_dis`。

**唯一有意偏离**：厂商的等待是无界忙等（`while (spm_read(...) & mask);`），我们改成**带超时**
（5 ms，返回 `-ETIMEDOUT`）。理由：模块挂在启动路径上，无界等在设备上就是死机；文件头写明了这一点。

未实现（有意）：`SYS_VPU_TOP`、`SYS_VPU_CORE0/1_DORMANT/SHUTDOWN`、MFG/ISP/CAM/AUDIO/MD1/CONN。
一期只需要 VDEC/VENC 的三个域，没消费者的电源序列没人 review 就是纯粹的风险。

### 8.2 构建接线

| 位置 | 改动 |
|---|---|
| `kernel/6.18/vpu/Kconfig` | 新增 `config MTK_A3_SCPSYS`（tristate，位于 `if MTK_A3_HWCODEC_VENDOR` 内）|
| `kernel/6.18/vpu/Makefile` | `obj-$(CONFIG_MTK_A3_SCPSYS) += a3-scpsys.o`，`a3-scpsys-y := compat/scpsys/a3-scpsys.o`，`-I$(src)/compat/scpsys/include` |
| `Tools/build-kernel.sh` | `--module MTK_A3_SCPSYS`；`olddefconfig` 后校验 `CONFIG_MTK_A3_SCPSYS=m`；导入完整性检查加 `compat/scpsys/include` |

### 8.3 已验证

单文件编译（对已 prepare 的 6.18.58 树，`make M=... modules`）：

```
CC [M]  a3-scpsys.o
LD [M]  a3-scpsys.ko        (18 168 B)
```

首轮编译抓到一个真实错误：6.18 把 `struct clk_hw_onecell_data.hws` 从指针改成了**柔性数组**，
静态初始化会编译失败。已改为 `devm_kzalloc(..., struct_size(..., hws, SCP_NR_SYSS))`。

> modpost 的 "undefined symbol" 警告是预期的：这棵工作树没有跑过整核 `make`，没有
> `Module.symvers`，用 `KBUILD_MODPOST_WARN=1` 即可（与 `Tools/vendor-shim-test.sh` 同因）。

### 8.4 下一轮验收

刷新的 CI 构建后：

```sh
dmesg | grep -i "MTCMOS gates as clocks"      # provider 注册成功
ls /sys/bus/platform/devices/*scpsys*/        # 有 driver 软链接
sudo busybox devmem 0x16020000 32             # 应变成非 0（VDEC 可访问）
dmesg | grep -i "a3-videocodec\|EPROBE_DEFER"  # probe 走到哪一步
```

### 8.5 首次上机结果与修正（2026-12-07，构建 #959）

| 观察 | 结论 |
|---|---|
| `a3_scpsys` / `a3_videocodec` 模块都加载了 | ✅ 打包/自动加载链路正常 |
| `/dev/Vcodec`、`/dev/Vcodec2` 都存在 | ✅ 厂商字符设备注册成功（启动时那条 `-EEXIST` 是两个节点同名注册重试的噪音，不致命）|
| `scpsys@10001000` 节点在活动 DT 里，compatible = `mediatek,scpsys`，reg 96 字节 = 6 段 | ✅ DT 侧不需要改 |
| 平台设备 `10001000.scpsys` 存在，但没有 driver 软链接 | ❌ probe 没成功 |
| `mmc`-style 手动 bind 后 dmesg：`error -EBUSY: can't request region for resource [mem 0x10001000-0x10001fff]`、`reg[0] infracfg` | ← **根因** |
| `devmem 0x16020000` 仍 `0x00000000` | 符合预期（域从未上电）|

**根因**：`devm_platform_ioremap_resource()` 会**独占**申请的地址区间，而 `reg[0] = 0x10001000`
已被主线的 `10001000.infracfg_ao` 驱动占用、`reg[5] = 0x14019000` 属于 SMI 驱动 → `-EBUSY`。
厂商驱动用的是 `of_iomap()`（只映射、不申请）。

**修正**：新增 `a3_map_reg()`，改用 `devm_ioremap()`（与厂商语义一致），并在注释里写明这个取舍：
我们确实会在别人也映射的窗口里写几个 MTCMOS/总线保护寄存器，偏移都在表中固定列出，
主线驱动在本 SoC 上不使用这些偏移。

> 另一条线上发现：`mtk-sd.c:806`（`msdc_reset_hw`）与 `mtk-sd.c:1145`（`msdc_set_mclk`）
> 使用 `readl_poll_timeout*` 的 `timeout_us = 0`，即**永不超时**；前者在关中断状态下轮询，
> 硬件一旦不复位就整机 stall。这是"偶发卡死"的首要嫌疑，待 pstore 证据确认后单独修。

---

## 9. Phase 2：VDEC/VENC 门控时钟（`a3-gcon`）

设备上 `ls /sys/kernel/debug/clk/` 只有 `pg_dis/pg_vde/pg_ven`（我们的）和 `mm_smi_*` 家族，
**没有 `MT_CG_VDEC` / `MT_CG_VENC` / `MT_CG_GALS_*`** —— 因为 DT 里 `vdec_gcon`/`venc_gcon` 是
`#clock-cells` provider，而主线没有任何驱动注册它们。所以即使电源域起来了，VDEC/VENC 寄存器
仍读 `0x00000000`。

### 9.1 新增

```
kernel/6.18/vpu/compat/gcon/a3-gcon.c   219 行  门控 provider（新代码）
```

表来自厂商 `clk-mt6771.c`，逐条带出处：

| 表 | 厂商位置 | 内容 |
|---|---|---|
| `a3_vdec_gates[]` | `clk-mt6771.c:1540-1578` | `VDEC_VDEC`(vdec_cken) shift0 @ regs 0x0/0x4/0x0；`VDEC_LARB1`(vdec_larb1_cken) shift0 @ 0x8/0xc/0x8 |
| `a3_venc_gates[]` | `clk-mt6771.c:1580-1602` | `VENC_GCON_LARB` shift0、`VENC_GCON_VENC` shift4、`VENC_GCON_JPGENC` shift8，regs 0x4/0x8/0x0 |

与主线 `clk-mt6779-vdec.c` 的 `vdec_clks[]` **逐个 gate 一致**（MT6771/MT6779 共用这套 VDEC/VENC 块）。

### 9.2 两个设计决定

1. **不用 `mtk_clk_register_gates()`**：它要求节点是 syscon regmap，并且要一个 `struct device`
   做错误打印；而 `vdec_gcon` 这个节点**已经是 vendored 编解码驱动绑定的平台设备**，我们不能
   再挂一个平台驱动抢它。所以自己用 `clk_hw_register()` + 复现 `mtk_clk_gate_ops_setclr_inv`
   的语义（set 寄存器关、clear 寄存器开、status 读 1 为关）。
2. **`module_init` 里用 `of_find_compatible_node()` 找节点并注册时钟**，不注册任何平台驱动
   → 与厂商用 `CLK_OF_DECLARE_DRIVER` 的目的一致：provider 与 consumer 共存。模块没有
   `module_exit`，因此不可卸载（正好避开先前 `rmmod` 导致的崩溃）。

### 9.3 接线

Kconfig `MTK_A3_GCON`（tristate）、Makefile `a3-gcon.o` + `compat/gcon/a3-gcon.o`、
`build-kernel.sh` 加 `--module MTK_A3_GCON` 与 `olddefconfig` 后的校验。

### 9.4 验收（下一个构建）

```sh
sudo modprobe a3-gcon
dmesg | grep -i "a3-gcon"                      # 期望: registered N gates for ...
ls /sys/kernel/debug/clk/ | grep -iE "vdec|venc"   # 期望: vdec_cken vdec_larb1_cken venc_larb venc_venc venc_jpgenc

# 上电顺序：域 → 门控
for c in pg_dis pg_vde pg_ven vdec_cken vdec_larb1_cken; do
  [ -d /sys/kernel/debug/clk/$c ] && echo 1 | sudo tee /sys/kernel/debug/clk/$c/clk_prepare_enable >/dev/null
done
sudo busybox devmem 0x16020000 32              # ★ 期望非 0
```

---

## 10. Phase 3：SMI LARB（`a3-smi`）—— 为什么寄存器一直读 0

### 10.1 卡点的真因

厂商的上电路径里，**在打开模块时钟之前**必须先让 LARB 通：

```c
/* videocodec_kernel_driver.c:567 (vdec) / :670 (venc) */
smi_bus_prepare_enable(SMI_LARB1, "VDEC");
```

而我们的 `compat/common/include/smi_public_union.h` 里它是 **inline no-op 存根**
（`compat/videocodec/README.md:62` 标为 "stub (functional gap #2)"）。LARB 没起来 ⇒ VDEC/VENC
没有到内存的通路 ⇒ **无论电源域和门控时钟开没开，寄存器窗口都读回 `0x00000000`**。
这就是 Phase 1/2 之后仍然全 0 的原因，不是复位问题。

### 10.2 抄了什么

```
kernel/6.18/vpu/vendor/smi/smi_drv.c        42 441 B  原样拷贝（参考，不编译）
kernel/6.18/vpu/vendor/smi/smi_reg.h         5 027 B  原样拷贝
kernel/6.18/vpu/vendor/smi/smi_public.h      1 507 B  原样拷贝
kernel/6.18/vpu/vendor/smi/mt6771/smi_conf.h 12 061 B 原样拷贝（每 LARB 配置值）
kernel/6.18/vpu/vendor/smi/mt6771/smi_hw.h   1 053 B  原样拷贝（子系统→LARB 映射）
kernel/6.18/vpu/vendor/smi/mt6771/smi_port.h 1 183 B  原样拷贝
```

`vendor/smi/ORIGIN.md` 写明为什么 `smi_drv.c` 不编译：它依赖厂商自己的 `smi_dev[]` 设备模型、
MMPROFILE、MMDVFS 钩子，在 6.18 上要一大层 shim。

### 10.3 实现（`compat/smi/a3-smi.c`，238 行）

复现厂商 `smi_bus_prepare_enable()`（`smi_drv.c:189`）的语义：

1. 从 DT 找 `smi_larbN` / `smi-common` 节点（`of_find_node_by_name` + `of_find_device_by_node`）
2. 用节点自己的 `clock-names` 批量 `clk_bulk_prepare_enable()`（`devm_clk_bulk_get_optional`）
3. 写每 LARB 的配置寄存器（值抄 `mt6771/smi_conf.h`）：
   - LARB1/2/4/5：`CMD_THRT_CON`(0x24)=`0x300246`，`SW_FLAG`(0x40)=`0x1`
   - LARB0/3/6：`SW_FLAG`=0x1
4. 引用计数（`users`），`smi_bus_disable_unprepare()` 归零时关时钟

导出与厂商**同名同签名**的符号，所以 vendored 编解码驱动**一行都不用改**：

```c
s32 smi_bus_prepare_enable(const u32 id, const char *user);
s32 smi_bus_disable_unprepare(const u32 id, const char *user);
s32 smi_debug_bus_hang_detect(const bool gce, const char *user);
s32 smi_sysram_enable(const u32 master_id, const bool enable, const char *user);
bool smi_mm_first_get(void);
```

`compat/common/include/smi_public_union.h` 里对应的 inline 存根已改为 **extern 声明**，
两个 vendor 栈（vpu / videocodec）都重新验证编译通过。

### 10.4 验收

```sh
sudo modprobe a3-smi
dmesg | grep -i "a3-smi"          # 期望每个 smi_larbN ready (N clocks)
sudo modprobe a3-scpsys power_on_at_probe=1
sudo modprobe a3-gcon enable_at_init=1
sudo busybox devmem 0x16020000 32   # ★ 期望非 0
```

若这次仍为 0，下一个嫌疑才是复位序列（厂商 `venc_break()` @`:784` 的 `VENC_SW_HRST_N`(0xA8)/
`VENC_SW_PAUSE`(0xAC)，以及 VDEC 侧 `VLD` 的 software reset @`:766`）。

### 10.5 治本：把依赖链放进厂商自己的上电路径

debugfs 的 `/sys/kernel/debug/a3-vpu/run` 只是**诊断工具**，不是修复。根因是厂商驱动的上电时序：

```
clk_prepare_enable(MT_SCP_SYS_DIS)          → 电源域（a3-scpsys）
smi_bus_prepare_enable(SMI_LARB1, "VDEC")   → LARB（a3-smi）
clk_prepare_enable(MT_SCP_SYS_VDE)
clk_prepare_enable(MT_CG_VDEC)              → 模块时钟（a3-gcon）
访问 VDEC 寄存器
```

`a3-smi` 提供的 `smi_bus_prepare_enable()` 正是厂商时序里的关键一环，**依赖必须在这里补齐**：
当 codec 请求某个 LARB 时，它的电源域和模块时钟必须已经就绪，否则 LARB 被使能进一个没时钟的块，
寄存器永远读 0。

所以 `a3-smi` 的 `smi_bus_prepare_enable()` 现在会：

1. `symbol_get(a3_scpsys_power_on)` → 给 DIS/VEN/VDE 上电
2. `symbol_get(a3_gcon_enable_all)` → 打开 VDEC/VENC 门控
3. 再开自己的 LARB 时钟 + 写 LARB 配置

用 `symbol_get()` 而不是直接依赖，保证模块在对方不存在时也能加载（纯 VPU 场景、或加载更早）。
结果：**vendored 编解码驱动自己就能按正确顺序上电**，不需要任何脚本、不需要 debugfs 触发、
不依赖模块加载顺序。debugfs 触发保留为诊断入口。

---

## 11. 真正的总根因：时钟表用的是 MT6765 的，PLL 配到了错误寄存器

### 11.1 证据链（全部来自设备实测）

| 观察 | 数据 |
|---|---|
| 电源域 | `PWR_STATUS=0x80ffffdc` → DIS(bit3)/VEN(bit21)/VDE(bit31) **全部上电** |
| 门控 | `vdec_cken` / `vdec_larb1_cken` / `venc_larb` / `venc_venc` 全部 `enable_count=1`、状态 `Y` |
| SMI | `smi_larb1 (3 clocks)`、`smi_larb4 (4 clocks)`，LARB 使能成功 |
| **父时钟** | `mm_sel` → parent `mmpll_ck`，**rate = 0** |
| 寄存器 | VDEC main / VLD / VENC main 全部读 `0x00000000` |
| `devmem` 可靠性 | 读 `0x10006180` 得 `0xC0FFFFDE`（与我们驱动一致）⇒ **工具正常，读数可信** |
| 写读测试 | 写 1 到 `0x16021108`（VLD 软复位，厂商 `:767`）读回 0 ⇒ 写入不落地 |

### 11.2 根因

设备树里 `topckgen@10000000` 的 compatible 是 **`mediatek,mt6765-topckgen`**（LK 写入的），
所以绑定的是主线 **`clk-mt6765.c`**。而两颗芯片的 apmixedsys PLL 偏移完全不同：

| PLL | MT6765（`clk-mt6765.c:716+`）| MT6771（厂商 `clk-mt6771.c:1926+`）|
|---|---|---|
| mainpll | 0x023C | **0x0220** |
| univ2pll | 0x026C | **0x0230** |
| mfgpll | 0x024C | **0x0240** |
| msdcpll | 0x027C | **0x0250** |
| tvdpll | — | **0x0260** |
| **mmpll** | **0x025C** | **0x0270** |
| apll1 | 0x028C | **0x02A0** |

⇒ mt6765 驱动按 0x025C 去配 MMPLL，MT6771 的 MMPLL 在 0x0270，**PLL 永远锁不上** →
`mmpll_ck` rate 0 → `mm_sel` rate 0 → **VDEC/VENC 没有时钟输入** → 寄存器读 0、写入丢失。

这解释了本项目里所有"视频寄存器全 0"的现象，与电源域、SMI、门控都无关（那三层已经验证通过）。

### 11.3 修法（下一步，尚未实施）

不要手抄整张 PLL 表：主线与厂商的 `PLL()` 宏**参数顺序不同**（主线
`clk-mt6765.c:698` 本地宏为 `_id,_name,_reg,_pwr_reg,_en_mask,_flags,_pcwbits,_pcwibits,_pd_reg,_pd_shift,...`；
厂商 `clk-mtk-v1.h` 为 `_id,_name,_reg,_pwr_reg,_en_mask,_flags,_rst_bar_mask,_pcwbits,_pcw_reg,...`），
错一个参数就是 PLL 锁不上，而且会波及显示/GPU（`mm_smi_*` 一族目前靠 mt6765 表正常工作）。

正确做法（待做）：

1. 新增 `drivers/clk/mediatek/clk-mt6771-apmixed.c`：**照 `clk-mt6765.c` 的 apmixed 部分结构**，
   把 `plls[]` 换成厂商 `clk-mt6771.c:1926-1942` 的 8 个 PLL（偏移/标志逐项对齐），
   compatible 用 `mediatek,mt6771-apmixedsys`
2. `Tools/fdt_merge.js` 把 `apmixed@1000c000` 的 compatible 从 `mt6765-apmixedsys` 改成
   `mt6771-apmixedsys`（**只改 apmixed，topckgen 继续用 mt6765**，因为 `mm_smi_*`/显示已验证正常）
3. 验收：`cat /sys/kernel/debug/clk/mmpll_ck/clk_rate` 非 0 → 再读 `0x16020000` 应出现非 0

> 在此之前，所有"硬件不可用"的判断都要留余地：VDEC 从未被正确供时钟，**不能据此认为硬件坏**。

### 11.4 a3-apmixed 上机结果（2026-12-08）

```
[    5.824] a3-apmixed 1000c000.apmixed: MT6771 apmixedsys PLLs registered (6 PLLs)
mmpll_ck  clk_rate = 3150000611
mm_sel    clk_rate = 3150000611
```

PLL 注册成功、`mmpll_ck` 不再是 0。但注意两点：

1. **速率值是垃圾**（3.15 GHz）。反推：`26 MHz × 0x1E49D9 / 2^14 = 3.15 GHz`，说明
   `pcwbits` 的语义与厂商不一致（厂商 PLL 的 PCW 有效位是 14 位量级），所以**速率显示不可信**，
   但**寄存器确实被写入了**（见下）。
2. **VDEC 仍读 0**。

寄存器实测（`devmem`，已验证可靠）：

| 寄存器 | MMPLL | MSDCPLL（eMMC 正常工作的对照）|
|---|---|---|
| CON0 (`+0x270` / `+0x250`) | `0x3F800181` | `0x00000181` |
| CON1 (`+0x274` / `+0x254`) | `0x001E49D9` | `0x031D89D8` |
| PWR_CON0 (`+0x27C` / `+0x25C`) | `0x80000001` | `0x80000001` |

结论：**MMPLL 已使能且 PCW 已写入**（CON0 bit0=1、bit23=1；CON1 非 0），与 MSDCPLL 同构，
所以时钟树这一层基本到位；**VDEC 寄存器仍为 0 的原因不在 PLL**。

### 11.5 仍未解释的现象与下一步

`0x16000000`（gcon CKEN）读回 0（bit0=0 = 时钟已开，符合我们写入）、`0x16020000`（VDEC main）
仍全 0，且写 `0x16021108` 不落地。说明 VDEC 主块**仍不可访问**，候选原因（按优先级）：

1. **topckgen 那一层仍是 mt6765 的表**：`mm_sel` 的选择位/父表若与 MT6771 不同，硬件上可能并未把
   mmpll 接到 VDEC（CCF 显示的非 0 速率只是软件侧推算）
2. **VDEC 需要独立的 `vdec_sel` mux + 复位释放**，厂商 HAL 在上电后还有写序列
3. `vdec_cken` 的位定义在 MT6771 上可能不止 bit0

下一步（按顺序，都需要设备）：

```sh
# a) 确认 topckgen 侧 mm_sel 的选择位：读 CLK_CFG_0
sudo busybox devmem 0x10000040 32     # topckgen CLK_CFG_0（mt6765 定义）
# b) 对照 Android：让设备启动 Android，在 Android 里 dump 0x16000000/0x16020000
#    这是唯一能拿到"已知可用状态"的途径
```

> 记录一个判断：**在此之前，"VDEC 硬件坏"这个结论都不成立**——它从未在正确时钟下被访问过。

### 11.6 VDEC 主块不可访问：已排除的层次（2026-12-08）

设备实测，逐层排除：

| 层 | 证据 | 结论 |
|---|---|---|
| topckgen | `0x10000040` 读写正常；`mm_sel` 字段从 1 改成 0 生效（`01010102` → `01010002`）| ✅ 可访问 |
| VDEC gcon (`0x16000000`) | 写 `0x1` 到 `0x16000000` 后读回 `0x111`；写 `0x1` 到 `0x16000004` 后读回 `0x10` | ✅ **可读写，写入落地** |
| VDEC 主块 (`0x16020000`) | 写 `0xDEADBEEF` 读回 `0`；写 `0x1` 到 `0x16021108` 读回 `0` | ❌ **写入丢失** |
| VENC 主块 (`0x17020000`) | 同上 | ❌ 写入丢失 |
| MTCMOS | `PWR_STATUS=0xC0FFFFDE`、`PWR_STATUS_2ND=0xC0F07FDE`；`VDE_PWR_CON=0x00000E0D`、`VEN_PWR_CON=0x0000000D`、`DIS_PWR_CON=0x00000E0D` | 见下 |

`VDE_PWR_CON = 0xE0D` 解码：bit0 `PWR_RST_B`=1、bit2 `PWR_ON`=1、bit3 `ON_2ND`=1、
bit1 `PWR_ISO`=0、bit4 `PWR_CLK_DIS`=0、**bits[11:8] SRAM_PDN = 0xE**。

厂商 `clk-mt6771-pg.c` 里 VEN 的 `VEN_SRAM_PDN = (0xF << 8)`（4 个 bank，逐个清），
而 VDE/DIS 只声明 `(0x1 << 8)` 且上电序列只清 bit8 → 残留 `0xE`。曾据此假设"SRAM 未上电导致主块不可访问"，
于是手工把 `VDE_PWR_CON` 清成 `0x0D` 再测：

```
写 0x10006300 = 0x0000000D  → 读回 0x0000000D ✓
再写 0x16020000 = 0xDEADBEEF → 读回 0x00000000 ✗
```

**结论：SRAM_PDN 不是原因。** 主块不可访问与以下都无关：topckgen mux、gcon 门控、SMI LARB、
电源域 PWR_ON/RST_B、SRAM_PDN。

### 11.7 仍未排除（下一步方向）

1. **VDEC 主块需要独立的复位释放**：MTK VDEC 的 `VDEC_SW_RST` 可能不在 gcon，而在主块某个寄存器，
   而该寄存器本身需要"先释放总线复位"才能写（鸡生蛋），厂商可能是由 **LK/ABL 在 Android 启动时**
   完成的 —— 需要用 8.1 源码（`oppo-source/A3-8.1-kernel-source`）或 LK 源码交叉确认
2. **主块的 APB 时钟与 gcon 不同源**：gcon 在 DIS 域可访问，主块可能在 VDE 域且需要
   `vdec_sel`（厂商表里没有，但 8.1 可能有）
3. **地址映射差异**：MT6771 的 VDEC 主块基址是否真的 `0x16020000`（厂商 DT 如此，但值得用
   8.1 的 DTS 再核一次）

> 记录原则：以上三条都必须**从源码取证**再动手，不再靠寄存器试错。

### 11.8 与 A3-8.1 源码的交叉验证（2026-12-08）

来源：`oppo-source/A3-8.1-kernel-source` @ `master`（172 MB，含完整 `drivers/clk/mediatek/`）。

| 项 | android10 | **A3 8.1** | 差异 |
|---|---|---|---|
| `vdec_clks[]` 父时钟 | `"mm_sel"`，bit0 | `"mm_sel"`，bit0（`:1660-1665`）| **一致** |
| `mm_sel` mux | `CLK_CFG_0`，shift 8 / width 3 / upd bit1（`:762`）| 同（`:760`）| **一致** |
| `VDE_SRAM_PDN` | `(0x1 << 8)` | `(0x1 << 8)`（`:487`）| **一致** |
| `VEN_SRAM_PDN` | `(0xF << 8)`，逐 bank 清 | 同（`:449-454`）| **一致** |
| VDE 上电序列 | `PWR_ON`/`ON_2ND` → 等 STATUS → 清 `CLK_DIS`/`ISO` → 置 `RST_B` → 清 `SRAM_PDN` → 等 ACK | 完全相同（`:14-61` 段）| **一致** |

结论：**时钟与 MTCMOS 两个驱动在两份源码里是同一套**，我们照抄的实现没有偏差。
所以「VDEC 主块写不进去」的原因不在时钟/电源驱动，必须在**别处**：

1. **VDEC 驱动自身的上电/复位序列**：8.1 的 vcodec 驱动路径与 android10 不同
   （android10 的 `drivers/misc/mediatek/vcodec/mt6771/videocodec_kernel_driver.c` 在 8.1 树里 404），
   需要先定位 8.1 的实际路径再比对
2. **8.1 多出两个文件**：`drivers/clk/mediatek/clkdbg_mt6771.c`（18 899 B）与 `mt6771_clkmgr.c`（15 391 B）
   —— 后者是 MTK 的"时钟管理器"，可能包含 VDEC 主块所需的额外时钟/复位操作
3. **LK**：Android 启动时 LK 会初始化 VDEC（至少给它上电/复位），Linux 侧从没做过对应动作

下一步：定位 8.1 的 vcodec 驱动与 `mt6771_clkmgr.c`，重点找 **VDEC 主块的复位/时钟使能写序列**。

### 11.9 8.1 仓库是**部分**源码，拿不到 vcodec（2026-12-08）

探测结果：

| 路径 | 结果 |
|---|---|
| `drivers/misc/mediatek/` | 只有 `vpu/`，**没有 `vcodec/`** |
| `drivers/media/platform/` | 33 项，**没有任何 mtk/mediatek 目录** |
| `drivers/media/` | 18 项，同样无 |
| `drivers/clk/mediatek/` | 完整（`clk-mt6771.c` 82 947 B、`clk-mt6771-pg.c` 144 877 B、`clkdbg_mt6771.c`、`mt6771_clkmgr.c`）|

也就是说 `A3-8.1-kernel-source` 只公开了**时钟子系统**（和 VPU），媒体/编解码驱动没有开源。
`mt6771_clkmgr.c` 里也**没有任何 VDEC/VENC 字样**（`grep -c VDEC` = 0）。

结论：**"VDEC 主块需要什么才能被访问"这个信息，公开源码里没有**。已收集到的静态证据到此为止：

- android10 与 8.1 的时钟、MTCMOS 完全一致（§11.8）
- 厂商 vcodec 驱动的上电只做「时钟 + SMI」，没有主块复位写序列（`videocodec_kernel_driver.c:540-590`）
- 8.1 的媒体驱动未公开

### 11.10 因此只剩两条路

1. **动态取证**：让 Android 跑一次（用现有 `vendor.img`/`system.img` 恢复 Android 分区即可，不必等官方包），
   在 Android 里 dump `0x16000000`/`0x16020000`，拿到"已知可用状态"作参照。
   风险：恢复 Android 会动分区（`pgpt` 已验证可救）。
2. **直接走 B（用户态 HAL）**：把 android10 的 `vendor/mediatek/proprietary/hardware/vcodec`（HAL/VAL）
   移植过来，用真正的解码流程去触发硬件。这条路**不依赖寄存器可读性**——硬件只在收到完整解码请求时
   才需要寄存器，而 HAL 的初始化本身会做该做的事。如果 VDEC 主块真的需要某个我们不知道的写序列，
   HAL 里会有。

> 建议走 2：它是产品目标的必经之路，且顺带回答"寄存器为什么读 0"——如果 HAL 跑起来能解码，
> 说明那只是"空闲时读 0"的正常行为。

### 11.11 突破：厂商 H264_HAL_ResetHW 序列让 VDEC 主块活了（2026-12-08）

设备实测输出（`a3-vdec-lockhw`，非破坏性版本之前的最后一次）：

```
== H264_HAL_ResetHW (vendor sequence)
   reset: vld+f4 after 50000 polls = 0
misc after reset: [00]=de801ee0 [04]=00000010 [08]=ffffffff [0c]=ffffffff
                  [10]=ffffffff [14]=ffffffff [18]=ffffffff [1c]=ffffffff
```

对照之前：执行该序列前 `misc` 全为 `0x00000000`。

**关键判据**：`MISC+0x004 = 0x00000010` 正是序列第 15 步写入的值，
说明**写入落地且被保持** —— VDEC 主块可访问了。

结论修正（三条之前判断是错的）：

1. **VDEC 主块不需要 `VCODEC_LOCKHW` 就能被编程**。之前推断"只有 LOCKHW 会
   `pm_runtime_get_sync → vdec_power_on`，所以必须先上电"，这一段仍然正确，
   但主块的可访问性并不依赖它。
2. **缺的那一环是厂商的 15 步复位序列**（子代理从 `libvcodecdrv.so` 反汇编得到，
   `H264_HAL_ResetHW` @0x3d99c + `H264_HAL_InitVDecHW` 的 MISC+0x160 额外一步）。
   之前单独写第 3/12 步（`0x16021108`）无效，是因为缺少前后文。
3. `vld+0xf4` bit15 轮询 50000 次仍未置位 —— 说明 VLD 侧还有状态未就绪，
   但主块已可写，这条 poll 不阻塞后续。

**事故记录**：该序列执行后，工具写了 `0xdeadbeef` 到 `MISC+0x000` 做"可访问性探针"，
而此寄存器此时已是活的控制寄存器（`0xde801ee0`：时钟使能/复位释放/互联配置），
写入把块卡死，看门狗复位了设备。**已改为非破坏性判据**：回读序列自己写入的
`SYS+0x018`、`MISC+0x0ec`、`MISC+0x004`，不再向未知控制寄存器写垃圾值。

### 11.12 里程碑：VDEC 主块确认可编程（2026-12-08，实机）

```
== H264_HAL_ResetHW (vendor sequence)
   reset: vld+f4 after 50000 polls = 00000000
misc after reset: [00]=00800000 [04]=00000010 [08]=ffffffff ...
== readback of what the sequence wrote (non-destructive)
   SYS+0x018   = 00000001   (step 13 wrote 0x1)
   MISC+0x0ec  = 00000001   (step 14 wrote 0x1)
   MISC+0x004  = 00000010   (step 15 wrote 0x10)
   MISC+0x000  = 00800000   (step 5 masked/rebuilt this)
== verdict: BUS ALIVE - the block accepted and kept the writes
```

四个寄存器写入后全部原值读回，无一丢失；设备未重启。序列前同一批寄存器全为
`0x00000000`，且该结果已**三次复现**（`0xde801ee0` 与 `0x00800000` 取决于此前 MISC 值）。

**结论**：VDEC 主块（`0x16020000`）可编程性已确认，**不需要 `VCODEC_LOCKHW`**。

### 11.13 访问规则（踩出来的，必须遵守）

这块硬件在"半初始化"状态下**只有部分窗口可访问**，访问其它窗口会 stall 总线 →
关中断下 RCU stall → 看门狗复位。已发生的三次事故：

| 事故 | 动作 | 后果 |
|---|---|---|
| 1 | 写 `MISC+0x000 = 0xdeadbeef`（"可访问性探针"）| 块卡死 → 重启 |
| 2 | 同上（旧二进制）| 同上 |
| 3 | 序列后**遍历** `VLD+0x00..0x1c` | 总线 stall → 重启 |

**规则**：

1. 只回读**序列自己写入过**的寄存器（`MISC+0x004/0x0ec`、`SYS+0x018`），
   不向任何控制寄存器写测试值
2. `VLD+0xf4` 的单字轮询是安全的（序列内部就在轮询它），但**不要遍历 VLD 窗口**
3. 序列执行后 `vld+f4` bit15 仍为 0 → VLD 侧尚未就绪，后续解码需要 HAL 继续配置

### 11.14 32 位 vs 64 位（ELF 头实测）

从 `vendor.img` 直接读 ELF 头：

| 文件 | 位宽 | 架构 |
|---|---|---|
| `/lib/libvcodecdrv.so`（VAL/DRV 主体，1 MB）| **32-bit** | ARM(32) |
| `/lib/libh264dec_sa.ca7.so`（H.264 解码 HAL）| **32-bit** | ARM(32) |
| `/lib/libvcodec_utility.so`（唯一 open `/dev/Vcodec`）| 32-bit | ARM(32) |
| `/lib64/libvcodec_utility.so` | 64-bit | AArch64 |
| `/lib64/libhevce_sb.ca7.android.so`（**HEVC 编码**）| 64-bit | AArch64 |

⇒ **VDEC 解码栈只有 32 位**，必须在 armhf 用户态里跑；而 **VENC(HEVC) 有 64 位 HAL**，
可能反而是更短的路径（待核实其依赖）。

### 11.15 工作规则：不在本机构建（2026-12-09）

本仓库的构建**一律在 CI 完成**，本机（aarch64 沙箱）只做静态分析与镜像提取。

原因：
- 本机没有系统编译器，装一套要解若干 .deb，且此前多次出现 aarch64/amd64 混装、缺 libc 头（`bits/wordsize.h`）等问题
- 内核/工具链构建耗时长、产物无意义（设备需要的是 CI 产出的 bundle/artifact）
- 本机残留的 gcc、objdump、harness 与 core dump 会污染工作区（`/workspace/work` 已增长到 304 MB）

允许：
1. `node` 解析 `vendor.img`/`system.img`（ext4）提取文件
2. 现成 `objdump`/`readelf` **只读** ELF（`-h/-p/-d/-s`，看 `.dynamic`、`.dynsym`），不编译任何代码
3. 阅读仓库源码与文档

禁止：
1. 编译任何 C 代码（包括"最小验证程序"）
2. 运行厂商二进制或自制 harness
3. 在本机装 gcc 工具链

> 例外：给设备用的验证工具（如 `Tools/a3-vdec-lockhw.c`）由 CI 的 `build` job 交叉编译并作为
> `a3-tools-<run>` artifact 发布，本机不编译。

### 11.16 厂商二进制的可行性结论（2026-12-09，静态分析）

完整报告：`/workspace/work/VENDOR-BIN-REPORT.md`。结论摘要：

**(1) `/lib64/libhevce_sb.ca7.android.so` 是软件 HEVC 编码器，不是硬件编码**

- NEEDED 仅 7 个（`libcutils liblog libvcodec_oal libc++ libdl libc libm`），**无 binder/HIDL/ion/gralloc**
- 未定义符号 37 个，**没有** `open/ioctl/mmap/ion_*`，strings 无 `/dev/*`、无寄存器物理地址
- 内容是 CABAC/变换/去块 + `hevce_encode_sub_{slice,wpp,mad}_thread` ⇒ **纯 CPU 实现**
- 入口 `GetHEVCEncoderAPI` → 10 项 vtable（偏移已全部解出），参数表、回调契约、内存需求
  （1280×720 需 10,767,804 B）齐全
- 需要 3 类 shim：`LIBC`/`LIBLOG` 版本标签、24 个 bionic/OAL 符号（19 个 `VCodecPthread_*` +
  `VCodecOAL*` + `__android_log_print`）、空 stub 的 `libc++.so`/`libcutils.so`
- **注意**：pthread 结构体尺寸 bionic 与 glibc 不同（mutex 4 vs 40 B），必须"侧表+索引"适配，
  不能 1:1 转发
- 产品事实：`media_codecs_mediatek_video.xml` 的 `<Encoders>` 里**没有 HEVC 编码组件**，
  全镜像只有 32 位 `libvcodecdrv.so` 引用它，**没有任何 64 位消费者** ⇒ 发货但无人加载

**(2) VDEC 必须 32 位用户态，且不能与 64 位进程混跑**

| 路线 | 结论 |
|---|---|
| libhybris 式同进程双 libc | **不可行**：vendor 栈是 ELF32 ARM，宿主进程必须整体 32 位 |
| 32 位 chroot + bionic + harness | **机制可行**：`CONFIG_COMPAT=y`✓、驱动有 `vcodec_unlocked_compat_ioctl`✓、ARM32 bionic linker 能跑✓；**工作量 2～4 周** |

主要阻塞：① **6.18 无 userspace ION**（`/dev/ion` 不存在，`CONFIG_DMABUF_HEAPS` 未开）→ 需
`ion_*` → 驱动 `VCODEC_ALLOC_NON_CACHE_BUFFER`(0x22) 的 shim；② compat 层依赖已被内核删除的
`compat_alloc_user_space()`；③ bionic `libc.so` 依赖 `ld-android.so`

### 11.17 同 SoC 的先行者：leonidy-85/t1100-ubuntu（MT6771，Linux 6.12）

**这是目前找到的最有价值的参考项目**（同 SoC、同主线、已走过我们正在走的路）：

| 项目 | 内容 | 价值 |
|---|---|---|
| `atzandrew/cosmo-linux618` | Cosmo Communicator（MT6779）6.18 移植 | ❌ 无任何 vpu/vcodec 代码 |
| **`leonidy-85/t1100-ubuntu`** | **Fplus T1100（MT6771/MT8788）Linux 6.12** | ✅ **73 个编解码相关文件** |

`t1100-ubuntu` 里有的东西：

```
vendor/vcodec/                    厂商驱动移植（与我们 vendor/videocodec 同源）
  PORT-NOTES.md  PORT-DIFF.txt    移植日记与 diff
  compat/                         smi_public.h / mmdvfs_pmqos.h / mt-plat/dma.h 等 stub
  tools/                          ★ 用户态工具：ionshim.c、omx_decode2.c、
                                    omx_probe.c、nc_test.c、ioctl_trace、parse_hook
docs/vdec-plan.md / vdec-handoff.md / vdec-vld-hang-*.md / vdec-larb1-*.md
  vcodec-bringup.md / adr/0004-scp-proven-vcodec-track.md
patches/0080-enable-scp-and-vdec.patch
patches/0081-vcodec-larb1-mmu-bypass.patch
patches/0082-vcodec-poll-dec-done.patch
```

**他们踩到的坑与我们高度重合**：VDEC 主块不可访问、`LOCKHW`、LARB1、VLD 挂死、ION 缺失。
但他们比我们多走了几步：`LOCKHW ret=0` ✓、`VCODEC_ALLOC_NON_CACHE_BUFFER` 用 `alloc_pages`
返回真实 PA ✓、mmap 加 `pgprot_writecombine` 解决 SIGBUS ✓、ION shim 用 **memfd** 实现 ✓、
32 位 harness 跑起来了 ✓。

**他们的最终结论（`docs/vdec-handoff.md`，2026-11-23）——这条最重要**：

> 厂商 userspace 路径仍然缺三个内核子系统：**SMI 端口编程、GED、BWC/EMI**，
> 每个在 mainline 都没有。表现是：VDEC 不吃码流（`Fail to parse Slice header`，IRQ 400 = 0），
> HAL 3/4 次 SIGSEGV（`Failed to open ged device`、`Open SMI(/dev/MTK_SMI) failed`、
> `BWC: Failed to switch SMI/EMI profile`）。
>
> **建议改走 mainline 路线（路线 B）**：给 `mtk-vcodec-dec` 补 DT 节点（不带 SCP），
> 用户态用 V4L2 stateless 解码（GStreamer `v4l2slh264dec`、mpv `--hwdec=v4l2request`）。
> 好处：SMI/IOMMU/时钟/电源都在主线，不需要任何厂商 HAL。

### 11.18 据此修正我们的路线

此前 `docs/vpu-plan.md` 把"路线 A = 主线 mtk-vcodec"列为优先、后因 P0 分析认为
"VDEC 由 VPU 固件驱动"而改走 vendor 移植。**P0 的结论已被证伪**（§0 的更正），
而 t1100 项目用实践验证了同一判断：

| 路线 | 代价 | 风险 |
|---|---|---|
| 厂商 userspace（`libvcodecdrv.so` + OMX）| 需补 SMI 端口/GED/BWC 三个内核子系统 | 未知还有多少层；他们已卡住 |
| **mainline V4L2 stateless（`mtk-vcodec-dec`）** | DT 节点 + pdata + V4L2 前端 | 需确认 MT6771 VDEC 能否不带 SCP 固件工作 |
| 我们已完成的 vendor 内核驱动 | 已验证主块可编程 | 单独不足以解码 |

**下一步首选**：按 t1100 的建议做"受限实验"——给 `mtk-vcodec-dec` 加 MT6771 的 DT 节点与
pdata，用 `v4l2-compliance` + 短视频验证；失败再回到 vendor 路线补 SMI/GED/BWC。

### 11.19 更正：t1100 项目**就是同一颗芯片**（其硬件文档自述）

`docs/hardware.md` 原文：

```
# Железо: Fplus T1100 (MT6771 / MT8788)
| Маркировка | MT6771V/C (/proc/device-tree/model), mediatek,mt6771 |
| Идентичность | MT8788 = MT6771 = Helio P60/P70 — один кристалл (TSMC 12nm FinFET) |
| CPU | 4× Cortex-A73 + 4× Cortex-A53 (big.LITTLE), aarch64 |
```

即：**MT8788、MT6771、Helio P60、Helio P70 是同一颗 die 的不同商品名**（平板 SKU 叫 MT8788）。
所以"它那台是不是 P70"和"能不能抄"是两件事 —— **SoC 层面同源，`vendor/vcodec/mt6771/` 直接适用**；
差异只在外围（面板、触控、音频 codec、机型 DTS）。

他们的 DTS 参考文件也印证：`refs/stock-mt6771.dts`、`refs/mt6771-next/mt8788-fplus-t1100.dts`、
`patches/0001-arm64-dts-mediatek-add-minimal-MT6771-SoC-description.patch`。

### 11.20 更正：他们的结论是"走 mainline SCP + mtk-vcodec-dec"，不是单纯"改走 V4L2"

读 `docs/adr/0003` 与 `docs/adr/0004` 后修正 §11.17 的表述：

| ADR | 内容 |
|---|---|
| **0003**（已被取代）| 硬件解码**推迟**：主线 `mediatek,mt8183-vcodec-dec` 需要 rproc（`mediatek,scp`/`mediatek,vpu`）提供 `AP_IPIMSG_DEC_*` 服务，而**原厂 SCP 固件 `scp_a`(p21) 里完全没有 `vdec`/`codec`/`h264`/`hevc`/`vp9` 字样**；SCP 块本身与 MT8183 相同（`0x10500000`、IRQ 174、tinysys+IPI v02），VDEC 寄存器也与 MT8183 相同（`0x16020000…`、IRQ 250）|
| **0004**（生效，2026-11-20）| **SCP 路线已证明**：主线 `mtk_scp` 能让 MT8183 固件在 MT6771 上跑起来，`mtk-vcodec-dec` 正在 probe |

他们列过的四条路（含否决理由）：

| 方案 | 否决/状态 |
|---|---|
| 直接用 `mt8183-vcodec-dec` | 需要 SCP 固件里的 vdec IPI 服务，原厂 `scp_a` 没有 |
| 自写 VDEC 驱动（移植厂商 VAL）| 无 TRM、无用户态源码，数周高风险 |
| GPU 解码（panfrost/Mali-G72）| 无视频块，Vulkan Video 不支持 |
| **软解** | 当前实用方案（1080p 舒适，4K 代价高）|

⇒ **对我们最有价值的两份材料**：他们的 `docs/vcodec-bringup.md`、`docs/scp-bringup.md` 与
`patches/0001/0002`（MT6771 SoC + 板级 DTS）。若能复用，主线解码比厂商 HAL 路线短得多。

### 11.21 芯片是否同代：实测比对结果（2026-12-09）

担心是合理的（MT6771 有多个 SKU/修订），所以做了两项硬比对：

**(1) VDEC 硬件块：完全相同**

他们原厂 DTS（`refs/stock-mt6771.dts`）与我们的 `lk-vendor.dtb`：

| 项 | t1100 | 我们 |
|---|---|---|
| `vdec_gcon@16000000` reg | `0x16000000` len `0x1000` | 同 |
| clock-names | `MT_SCP_SYS_DIS/ VDE/ VEN, MT_CG_VDEC, MT_CG_VENC` | 同（顺序亦同）|
| `vdec@16020000` reg | `0x16020000` len `0x10000` | 同 |
| `vdec@16020000` interrupts | `<0 0xfa 8>` = **GIC SPI 250 level-low** | 同（IRQ 250）|
| `vdtop@16020000` / `venc@17020000` | 存在 | 同 |

⇒ **VDEC/VENC 寄存器窗口、中断、时钟名逐项一致**，属同一硬件块。板上差异只在外围
（面板、触控、audio codec、eMMC 布局）。

**(2) 厂商内核驱动：不是同一版本**

| | t1100 | 我们 |
|---|---|---|
| 来源 | `oppo-source/android_kernel_oppo_mt6771` 分支 `oppo/mt6771_r_11`（Android **11**）| `Winkmoon/...` 分支 `android10` |
| 行数 / 大小 | **3928 行 / 109 361 B** | **3685 行** |
| md5 | `38dea903…` | `eb0c49d4…` |

⇒ **驱动是两代**。这很可能解释了一个关键差异：他们 `LOCKHW ret=0` 成功，我们一直是
`255 (VAL_RESULT_INVALID_ISR)` 超时。**值得直接 diff 两个版本的 `vcodec_lockhw()`**，
看 Android 11 版是否修掉了锁/ISR 的处理。

### 11.22 下一步（由 §11.21 直接得出）

1. 把 Android 11 版 `videocodec_kernel_driver.c` 拉下来，与我们的 android10 版
   **只 diff 电源/锁/ISR 部分**
2. 若差异确实是修复，则把我们 vendored 的驱动换成 Android 11 版（同样走 compat 层，接口未变）
3. 同时吸收他们的 `vendor/vcodec/tools/ionshim.c`（memfd 实现）与
   `patches/0080/0081/0082`（SCP+VDEC 使能、LARB1 MMU bypass、DEC done 轮询）

### 11.23 Android10 vs Android11 驱动：差异是**表面**的（实测）

| 版本 | 行数 | 大小 | md5 |
|---|---|---|---|
| android10（我们现在 vendored）| 3685 | 73 685? | `eb0c49d4…` |
| **android11 原版**（`oppo-source/android_kernel_oppo_mt6771` @ `oppo/mt6771_r_11`）| 3682 | 105 315 | `7ea5d802…` |
| t1100 移植版 | 3928 | 109 361 | `38dea903…` |

android10 → android11 的实质差异只有 **69 行**，且全是无关紧要的：
`u4Temp{Dec,Enc}ISRCount` 局部变量、`(void)(eVideoSetEvent(...))` 类型修饰。
**没有任何针对 `vcodec_lockhw()` / 电源 / ISR 的修复。**

⇒ **换驱动版本解决不了我们的 `LOCKHW=255`**，我之前那个推测是错的。

### 11.24 **真正的宝藏：t1100 对驱动的移植改动**（+246 行）

diff `t1100_vc.c` vs android11 原版，关键改动如下（这正是我们缺的东西）：

| 改动 | 作用 | 对我们的意义 |
|---|---|---|
| **`vcodec_lockhw_kernel()` / `vcodec_unlockhw_kernel()`** | 新增**内核侧**锁 API，绕开用户态那套等待事件协议 | ★ 直接解决我们 `LOCKHW=255` |
| **`vcodec_vdec_genpd_get()`** | 用 **genpd（电源域）**做 VDEC 上电，替代 `clk_prepare_enable(MT_SCP_SYS_DIS/VDE)` | ★ 我们把电源域做成 clock，他们做成了 genpd |
| `vdec_power_on: no VDEC genpd (%d), not touching clocks` | 没拿到 genpd 时**不碰时钟**（否则会踩坏）| 安全策略 |
| `VCODEC_IRQ_ENABLE(id)` 加 `if (id > 0)` | IRQ 未申请时不要 `enable_irq` | 我们 probe 时 IRQ 可能无效 |
| `VCODEC_CLK_ENABLE(c)` 判空 | 时钟为 NULL 时跳过 | compat 层时钟可能解析失败 |
| `vcodec_nc_alloc()/vcodec_nc_free()` | NC 缓冲用 `alloc_pages` 拿**真实物理地址** | ION 缺失时的替代 |
| `vcodec_compat_lockhw/pwr_user/waitisr/frame_info` | 32 位 compat ioctl 的逐字段转换 | 32 位用户态必需 |
| `vcodec_class_create()` | class 创建包裹 | 我们为 `-EEXIST` 打过类似补丁 |
| 删除 `vcodec_remove()`、`get_uptr_to_32()` | 模块不可卸载 | 与我们的处理一致 |

**结论：应该直接吸收 t1100 的驱动移植版**（`38dea903…`），而不是继续维护我们自己的
android10 + compat 层。他们的改动正是"在 mainline 上把它跑起来"所需的全部内容，且已在
同 SoC 上实机验证过（`LOCKHW ret=0`、NC 分配拿到真实 PA、mmap 加 `pgprot_writecombine` 解决 SIGBUS）。

### 11.25 关键对比：他们卡在 SMI，而我们恰好做完了 SMI

读 `PORT-NOTES.md`（已存档到 `docs/reference/t1100-vcodec-PORT-NOTES.md`）后，两边进度可精确对照：

| 能力 | t1100（他们）| 我们 |
|---|---|---|
| 驱动 probe / `/dev/Vcodec` | ✅ | ✅ |
| VDEC 电源域 | ✅ **genpd**（`vcodec_vdec_genpd_get`，DT `power-domains = <0x47 0x0a>`）| ✅ 但做成 **clock**（`a3-scpsys`）|
| 内核侧锁 API | ✅ `vcodec_lockhw_kernel()`，compat `LOCKHW ret=0` | ❌ 用户态 ioctl 返回 255 超时 |
| NC 缓冲（真实 PA）| ✅ `alloc_pages` | ❌ 未做 |
| mmap 寄存器窗口 | ✅ 加 `pgprot_writecombine` 解决 SIGBUS | ✅ 已验证可读写 |
| **SMI `smi_bus_prepare_enable`** | ❌ **仍是 stub**（他们自己写明）| ✅ **已实现**（LARB 时钟 + `CMD_THRT_CON`/`SW_FLAG` 配置）|
| **VDEC 复位序列** | ❌ 未做（只有 HAL 内的） | ✅ **已实现并实测有效**（`MISC+0x004` 读回 `0x10`）|
| IRQ | ⚠️ 注册了 IRQ 400 但**计数为 0**（硬件不产生中断）| ❌ 未处理 |
| 解码出帧 | ❌ `Fail to parse Slice header` | ❌ |

**他们的工作假设原文**：

> "VDEC 不开始工作（或无法读比特流），是因为 **SMI/LARB 路径未启用** 和/或
> 寄存器窗口在电源域关闭时被写入。在继续挖 HAL 之前，需要先检查 `vdec_power_on`
> 之后 VDEC 寄存器的非零值。"

而我们**已经把这两条都做完了**：`a3-smi` 真正打开了 LARB1（时钟 + 配置寄存器），
`a3-gcon` 的厂商复位序列让 `MISC` 从全 0 变成有效值并保持。

⇒ **两边的缺口正好互补**，这是本项目当前最有价值的结论。

### 11.26 采纳计划（方案 A：跟 genpd）

1. **驱动层**：采用他们的 `vendor/vcodec/`（3928 行移植版 + `compat/` + 内核侧锁 API），
   替换我们现有的 android10 + compat 层
2. **电源域**：把 `a3-scpsys` 从"时钟 provider"扩展为**同时注册 genpd**
   （VDEC/VENC 域），供 `vcodec_vdec_genpd_get()` 使用；MTCMOS 序列保持不变
3. **SMI**：保留我们的 `a3-smi`（比他们 stub 强），接到他们驱动的 `smi_bus_prepare_enable()` 上
4. **VDEC 复位**：保留 `a3-gcon` 的 `vdec_reset` 序列，在 `vdec_power_on()` 之后执行
5. **IRQ**：VDEC 用 **GIC SPI 250**（他们搞到的 400 是 sysirq 映射后的结果，需核对
   `mtk-vcodec-dec` 是否占用；我们没启用那个驱动，所以 IRQ 250 应可独占申请）
6. 验收顺序：`LOCKHW ret=0` → 寄存器非零 → IRQ 计数 > 0 → 一帧 YUV

### 11.27 构建通过：#1021（2026-12-09）

`a3-scpsys.ko`、`a3-gcon.ko`、`a3-smi.ko`、`a3-videocodec.ko` **全部编译并链接成功**，
无 error（仅 `-Wmissing-prototypes` 警告，属既有风格问题）。

CI 抓出的两处 6.18 API 差异（已修，`194cc4e`）：

| API | 6.12（t1100）| **6.18** | 修法 |
|---|---|---|---|
| `pm_genpd_init()` | 第二参 = 父域 | 第二参 = **`struct dev_power_governor *`** | 传 `NULL`，父子关系改用 `pm_genpd_add_subdomain()` |
| `dev_pm_domain_attach()` | `bool power_on` | **`u32 flags`** | 传 `PD_FLAG_NO_DEV_LINK`（随后自己 `pm_runtime_get_sync`）|

**教训**：t1100 的代码是 6.12 的，搬到 6.18 必须逐个核对签名 —— 这次是靠 CI 才发现的，
本机无编译器；已把"推送前静态自检"写进目标纪律。

### 11.28 实机验证步骤（下次刷机后）

```sh
# 1) 电源域是否注册
dmesg | grep -E "a3-scpsys: registered|a3-scpsys-vde"
#   期望: a3-scpsys: registered 3 power domains (DIS, VDE, VEN)

# 2) 驱动是否走 genpd 上电
dmesg | grep -E "VCODEC.*genpd|vdec_power_on"
#   期望: [VCODEC] VDEC genpd on

# 3) 上电后寄存器是否本来就非零（不再需要手工跑复位序列）
sudo ./a3-vdec-lockhw
#   看 == before LOCKHW 的 misc 行：若已非 0，说明 genpd 上电成功

# 4) LOCKHW 是否仍为 255
#   若仍 255，下一步采用 t1100 的内核侧锁 API（vcodec_lockhw_kernel）
```

### 11.29 诊断版构建通过：#1023（2026-12-09）

`a3-scpsys.ko` / `a3-gcon.ko` / `a3-smi.ko` / `a3-videocodec.ko` 全部编译成功，bundle 已打包。

本次加入的诊断（`746f39c`）：

| 位置 | 输出 | 用途 |
|---|---|---|
| `vcodec_unlocked_ioctl` 入口 | `[VCODEC] ioctl cmd=0x........ arg=0x...` | 判断 cmd 是否到达驱动、是否命中 case |
| LOCKHW case | `[VCODEC] LOCKHW enter arg=...` / `LOCKHW ret=...` | 拿到 `vcodec_lockhw()` 的真实返回值 |
| UNLOCKHW case | 同上 | 同上 |
| `long ret;` → `long ret = 0;` | — | 未命中 case 时不再返回栈上垃圾值 |

**待验证的假设**：`255` 不是 `vcodec_lockhw()` 能产生的值（它只返回 `0` / `-EFAULT` / `-ERESTARTSYS`），
而三个不同 ioctl 都返回 255，更像"cmd 未命中任何 case → 返回未初始化的 `ret`"。
诊断日志会直接给出答案。

### 11.30 实机验证步骤（刷 #1023 的包）

```sh
# 1) 电源域
dmesg | grep -E "a3-scpsys: registered|a3-scpsys-vde"
# 期望: a3-scpsys: registered 3 power domains (DIS, VDE, VEN)

# 2) 驱动上电
dmesg | grep -E "VCODEC.*genpd|vdec_power_on"
# 期望: [VCODEC] VDEC genpd on

# 3) ioctl 真相（关键）
sudo ./a3-vdec-lockhw
dmesg | grep -E "\[VCODEC\] (ioctl cmd|LOCKHW|UNLOCKHW)"
```

判读：

| 现象 | 结论 | 下一步 |
|---|---|---|
| 有 `ioctl cmd=0x40044d0d` + `LOCKHW enter`，`ret=0` | ✅ 锁成功 | 继续 IRQ 与解码 |
| 有 `ioctl cmd=...` 但 **没有** `LOCKHW enter` | cmd 未命中 case | 核对内核头与工具常量的编译期取值 |
| 连 `ioctl cmd=` 都没有 | 不是我们的驱动在处理该 fd | 查 `/proc/devices` 与 `/dev/Vcodec` 的 major |

### 11.31 DTB 接线真正生效（#1026 / `897b245`）

连续两个 bug 让前两版 bundle 的 DTB **根本没有** power-domains 和 interrupts：

| # | bug | 后果 |
|---|---|---|
| 1 | 缓存键只含 `kernel/**`、`fnnas/kmod/**`、`Tools/build-kernel.sh` | 改 `Tools/fdt_merge.js` 不触发重建，bundle 从缓存取旧 DTB |
| 2 | 两个接线调用写在 `main()` 的 `return 0;` **之后**，且位置在 `serialize()` **之后** | 即使执行也写不进 DTB（死代码）|

修法：`fdt_merge.js` 的两处调用移到 `fs.writeFileSync(outP, serialize(ours))` **之前**；
缓存键加入 `Tools/fdt_merge.js`、`Tools/patch-bundle-dtb.sh`。

CI 实证（build 日志）：

```
   vdec_gcon -> power-domain 1 (VDE)
   venc_gcon -> power-domain 2 (VEN)
   vdec_gcon -> SPI 250
   venc_gcon -> SPI 247
merged 22 region(s), skipped 3 duplicate(s); reserved-memory now has 25 children
```

⇒ 从 #1026 起，bundle 里的 `a3.dtb` 才真正带上：`#power-domain-cells`、`vdec_gcon` 的
`power-domains`/`interrupts`、`venc_gcon` 的对应属性。

**教训（已写进目标纪律）**：改 DTB 生成脚本必须**验证它出现在构建日志里**，
不能只看"代码已提交"。前两轮就是被这个静默失效拖住的。

### 11.32 NC 缓冲分配器（关键缺口，`5ac0c47`）

发现：**64 位 ioctl 分发里 `ALLOC_NON_CACHE_BUFFER` / `FREE_NON_CACHE_BUFFER` 是空 case**
（`case ...: { } break;`），而 32 位 compat 路径是转发到同一个函数的 —— 所以**两条路径都是死的**。

后果：用户态只能用自己的内存（足够读寄存器，**不够解码**，因为解码需要硬件能访问的比特流/工作缓冲）。

实现（照 t1100）：

```c
dma_alloc_coherent(dev, size, &pa, GFP_KERNEL)   →  内核 VA + 真实物理地址
Add_NonCacheMemoryList(kva, pa, size, 1, &tid)   →  让 pmem_user_v2p_video() 之后能反查
链表按 kva/pa 双向索引                            →  free 能找到
```

同时把 1 MiB 分配/释放测试加进 `Tools/a3-vdec-lockhw.c`（ioctl `0x40044d22` / `0x40044d23`），
这样实机一跑就能验证。

### 11.33 构建状态

| run | commit | 结果 |
|---|---|---|
| #1026 | `897b245` | ✅ DTB 接线首次真正生效（power-domains + SPI 250/247）|
| #1029 | `5ac0c47` | ✅ NC 分配器编译通过 |
| #1030 | `cbd5156` | ✅ 工具带 NC 测试，artifact 已出 |

### 11.34 实机验证清单（刷 #1030 的包 + `a3-tools-1030`）

```sh
dmesg | grep -E "a3-scpsys: registered|VDEC genpd|req success"
sudo ./a3-vdec-lockhw
dmesg | grep -E "\[VCODEC\] (ioctl cmd|LOCKHW|NC )"
```

期望（首次同时具备电源域 + 中断 + NC 分配）：

```
a3-scpsys: registered 3 power domains (DIS, VDE, VEN)
[VCODEC] VDEC genpd on
[VCODEC] ioctl cmd=0x40044d0d arg=0x...
[VCODEC] LOCKHW enter arg=...
[VCODEC] NC alloc size=1048576 va=... pa=...
== ioctl(ALLOC_NON_CACHE_BUFFER 1 MiB) = 0 va=... pa=...
```

### 11.35 内核锁旁路参数 `lock_kernel`（`1c441de`，构建 #1033 通过）

`vcodec_lockhw()` 用 `DecHWLockEvent` 串行化：**首次**调用跳过等待直接授予；之后每次都要等
"解锁方"发来的唤醒事件。单客户端（没走厂商 open 序列）会卡在等待上，返回
`VAL_RESULT_INVALID_ISR` —— 这正是工具一直报的值。

新增参数（**默认关闭**）：

```
options a3-videocodec lock_kernel=1
```

强制每次调用都走"首次"路径：跳过握手、直接授予、执行 `pm_runtime_get_sync()`，日志打印
`[VCODEC] LOCKHW: handshake skipped (lock_kernel)`。

**为什么默认关闭**：多解码器场景下这个握手正是防止两个客户端同时占用硬件的机制。它只是
bring-up 开关，不是修复。

### 11.36 一次性取证命令（刷 #1033 后）

```sh
# 三个参数打开，然后重启
printf 'options a3-videocodec lock_kernel=1\noptions a3-gcon vdec_reset=1\n' \
  | sudo tee /etc/modprobe.d/a3-vcodec.conf
sudo reboot
```

开机后**一条命令**产出全部证据：

```sh
sudo ./a3-vdec-lockhw
```

它现在会依次打印：寄存器 dump → genpd 是否上电 → LOCKHW 真实返回 → NC 分配 VA/PA →
**`/proc/interrupts` 里的 codec 中断行与计数**。

把整段输出发回来即可判定：

| 关键行 | 含义 |
|---|---|
| `a3-scpsys: registered 3 power domains` | 电源域注册成功 |
| `[VCODEC] VDEC genpd on` | genpd 上电走到 |
| `[VCODEC] LOCKHW: handshake skipped` + `ret=0` | 锁授予成功 |
| `[VCODEC] NC alloc size=1048576 va=... pa=...` | 分配器可用（PA 应为真实地址）|
| `/proc/interrupts` 里有 vdec 行 | IRQ 注册成功；计数 >0 才说明硬件真的中断 |

### 11.37 冲突排查（静态，2026-12-09）

| 检查项 | 结果 | 影响 |
|---|---|---|
| `CONFIG_VIDEO_MEDIATEK_VCODEC` | **未启用** | 主线 `mtk-vcodec-dec` 不会占用 IRQ 250，我们可以独占申请 |
| `CONFIG_MTK_IOMMU=y` | 启用 | VDEC 走 IOMMU；t1100 的 DT 里 `video-codec` 节点没有 `iommus`，说明 VDEC 可不用 IOMMU（用物理地址直通）|
| `CONFIG_MTK_SCPSYS=y` + `_PM_DOMAINS=y` | 启用 | 主线 scpsys 存在，但**不匹配**我们 DTB 里的 `mediatek,scpsys` 通用 compatible，所以我们的 `a3-scpsys` 是唯一 provider ✓ |
| `CONFIG_MTK_SCP=m` | 模块 | SCP 可用（t1100 用它证明过 MT8183 固件能在 MT6771 跑）|
| mmap 实现 | `pgprot_noncached` + `remap_pfn_range` | 正确（NC 缓冲不需要 writecombine 的额外处理）|
| DTB 中 `mediatek,vdec` 节点 | **不存在**（只有 `mediatek,vdec_gcon`）| 主线 vcodec 驱动不会误绑定 ✓ |

⇒ 内核侧无已知冲突；IRQ 250、genpd、NC 分配、mmap 四条路径在代码与 DT 上都已就绪，**只等实机证据**。

### 11.38 备选路线（主线 V4L2 stateless）可行性核查（静态，2026-12-09）

如果厂商 HAL 路线在实机上失败，备选是 t1100 的 ADR 0004 路线：主线 `mtk_scp` + `mtk-vcodec-dec`
+ 用户态 V4L2 stateless 解码器（GStreamer `v4l2slh264dec` / mpv `--hwdec=v4l2request`）。核查如下：

| 检查项 | 结果 | 结论 |
|---|---|---|
| 主线驱动是否存在 | ✅ `drivers/media/platform/mediatek/vcodec/decoder/` 完整（`mtk_vcodec_dec_drv.c` 等）| 代码在树里 |
| 匹配的 compatible | `mediatek,mt8183-vcodec-dec`（`:544`）| 需要 DT 节点用这个 compatible |
| 我们的内核配置 | **`CONFIG_MEDIA_SUPPORT is not set`** | 整个 media 子系统未启用 → 需要新增 config |
| SCP 固件里是否有 vdec 服务 | ❌ `vendor.img` 里**没有任何 scp 固件文件**；t1100 的 ADR 0003 也确认原厂 `scp_a` 固件**不含** `vdec`/`h264`/`hevc` 字样 | ⚠️ **这是硬阻塞** |

**分析**：

1. `mtk-vcodec-dec` 的 MT8183 路径要求 rproc（`mediatek,scp`）提供 `AP_IPIMSG_DEC_*` 服务；
2. 原厂 MT6771 的 SCP 固件（`scp_a` 分区）没有这些服务；
3. t1100 的 ADR 0004 声称"SCP 路线已证明"，但那份固件很可能是从其他来源（MT8183 设备）取的，
   而**我们手上没有这样的固件**（`vendor.img` 里没有 scp 文件，`scp_a` 分区未备份）。

⇒ **备选路线当前不可行**，除非取得含 vdec IPI 服务的 SCP 固件。因此**厂商 HAL 路线仍是唯一可行路线**，
这也提高了先验证内核侧（本目标的第 1 部分）的价值。

补充：`a3-gcon` 的 VDEC 复位序列 + `a3-smi` 的 LARB 使能，恰好是厂商 HAL 路线里 t1100 缺失的
两块 —— 所以我们的组合是**唯一同时具备这两块**的实现。

### 11.39 关键逻辑 bug：电源域与时钟此前是**互斥**的（`3d469c1`，构建 #1039 通过）

我上一轮把 `vdec_power_on()` 改成：

```c
ret = vcodec_vdec_genpd_get();
if (ret) {                       /* ← 只有 genpd 失败才开时钟 */
    VCODEC_CLK_ENABLE(...DIS/VDE/VDEC);
}
```

**这是错的**，而且错得很隐蔽：

| 层 | 作用 |
|---|---|
| genpd（MTCMOS）| 把块从掉电状态唤醒 |
| 时钟门（`MT_CG_VDEC`）| 让寄存器总线能应答 |

两者**必须同时**使能。原写法在最理想情况下（genpd 成功）恰好**跳过时钟**→ VDEC 门控仍关闭
→ 寄存器读 0 —— 正是我们折腾了十几轮的症状，被"修复"重新引入。

已改为 t1100 的顺序（**两者都做**）：

```c
vcodec_vdec_genpd_get();                    /* 域：出 MTCMOS */
VCODEC_CLK_ENABLE(clk_MT_SCP_SYS_DIS);      /* 时钟：让总线应答 */
smi_bus_prepare_enable(SMI_LARB1, "VDEC");  /* SMI 总线 */
VCODEC_CLK_ENABLE(clk_MT_SCP_SYS_VDE);
VCODEC_CLK_ENABLE(clk_MT_CG_VDEC);          /* ← 关键门控 */
```

**教训**：把"兜底路径"当成"替代路径"是这类移植最常见的错误 —— 兜底逻辑在正常路径下不执行，
于是最该做的动作被跳过，而症状与"完全没做"无法区分。

### 11.40 第二个 bug：genpd 释放不平衡（`ec29e79`，构建 #1040 通过）

同样是"逐行对照 t1100"发现的：`vdec_power_off()` 开头**无条件**调用
`vcodec_vdec_genpd_put()` —— 每次下电都释放引用，即使还有别的使用者。

后果：
- `pm_runtime_get_sync()` / `pm_runtime_put_sync()` **不成对**
- 域可能在客户端仍在使用的状态下被断电

修法：移入 refcount 分支，仅当 `gu4VdecPWRCounter` 归零才释放（与 t1100 位置一致）。
下电顺序保持：**先关时钟，再关域**（上电是域→时钟，下电是时钟→域）。

### 11.41 方法论结论（值得固化）

前 11 轮里我反复在"猜 + 试"，收效很低；这两个 bug 都是**逐行对照 t1100 的同名函数**找出来的：

| 轮次 | 方法 | 产出 |
|---|---|---|
| 11 | 对照 `vdec_power_on()` | 域/时钟被写成互斥 → 门控永不开 |
| 12 | 对照 `vdec_power_off()` | genpd 释放不平衡 |

⇒ 后续所有厂商驱动改动都应先做这种逐函数对照，而不是读一遍"大概结构"就动手。
两人独立移植同一驱动，差异点恰恰是最容易出错的地方。

### 11.42 时钟改为可选 + 逐个打印（`f7aeed3`，构建 #1041 通过）

原厂 probe 把**每一个**时钟都当必需：第一个 `devm_clk_get()` 失败就 `return PTR_ERR()`，
整个驱动 probe 失败 → **没有 `/dev/Vcodec`**，后面所有测试都无从谈起。

现在的做法（t1100 同款）：

```c
VCODEC_GET_CLK_OPT(&dev->dev, clk_MT_CG_VDEC, "MT_CG_VDEC");
/* 打印: [VCODEC] clock MT_CG_VDEC      ok
 *       [VCODEC] clock MT_SCP_SYS_VDE  unavailable (-517)   ← -EPROBE_DEFER 等 */
```

五个时钟全部改为可选获取 + **`pr_info` 逐个打印结果**（`pr_debug` 在本内核被编译掉，
这正是我们一直缺的诊断）。同时所有 enable/disable 统一走 NULL 安全包装
（编码器路径原本还是裸 `clk_prepare_enable`，缺时钟会直接解引用 NULL）。

**这条改动可能是本轮最关键的**：如果 probe 一直因为某个时钟名解析失败而整体失败，
那 `/dev/Vcodec` 根本不存在，而工具里的 ioctl 返回 255 就解释得通了 —— 现在 dmesg 会直接列出
哪些时钟名解析成功、哪些失败、错误码是什么。

### 11.43 时钟解析链核实：按索引，不是按名字（静态，2026-12-09）

一度怀疑"驱动请求 `MT_CG_VDEC` 而我们注册的是 `vdec_cken`，名字对不上导致 probe 失败"。
**核查后否定**：

`devm_clk_get(dev, name)` 的解析方式是 —— 用 `name` 在 **DT 的 `clock-names`** 里定位序号，
再用**同位置的 `clocks` 条目**（phandle + 参数）向 provider 取时钟。provider 注册时用的**名字无关紧要**，
**索引（参数）才关键**。

我们的 DT（`mt6771-oppo-a3.dts:2896-2897`）：

```
clocks      = <0x2e 0x03  0x2e 0x0d  0x2e 0x06  0x48 0x01  0x49 0x02>;
clock-names = "MT_SCP_SYS_DIS" "MT_SCP_SYS_VDE" "MT_SCP_SYS_VEN" "MT_CG_VDEC" "MT_CG_VENC";
```

| 名字 | provider | 索引 | 我们 provider 里的对应项 |
|---|---|---|---|
| MT_SCP_SYS_DIS | 0x2e（scpsys）| 3 | `SCP_SYS_DIS` |
| MT_SCP_SYS_VDE | 0x2e | 13 | `SCP_SYS_VDE` |
| MT_SCP_SYS_VEN | 0x2e | 6 | `SCP_SYS_VEN` |
| MT_CG_VDEC | 0x48（**vdec_gcon 自己**）| 1 | `VDEC_LARB1`（厂商同名映射，索引一致）|
| MT_CG_VENC | 0x49（venc_gcon）| 2 | 对应项 |

⇒ **索引与厂商 DT 一致，解析链没有问题**，`pg_dis`/`vdec_cken` 这些名字只是我们内部标识，
不影响消费者。

**结论**：probe 失败假说被排除。剩下真正待验证的是实机上 `vdec_power_on()` 执行后寄存器是否非零，
以及中断是否注册成功 —— 这必须靠设备输出，本机无法再进一步。

（记录这条的意义：避免下一轮又去"修名字"这种看着像问题、实际无影响的地方。）
