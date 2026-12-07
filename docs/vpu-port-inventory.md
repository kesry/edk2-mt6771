# MT6771 硬件编解码 / VPU 厂商源码清点与移植依赖清单

> 本文是 **清点 + 依赖测绘**（inventory & dependency map），不是移植方案。
> 姊妹文档：`docs/vpu-port.md`（移植计划/兼容层）、`docs/vpu-mainline-analysis.md`（P0 总览）、
> `docs/vpu-p0-report.md`、`docs/vpu-plan.md`、`docs/vpu-p2-spec.md`。
> **本文修正了 `vpu-mainline-analysis.md` 的两处结论**（见 §0.4、§3.1），请以本文为准。
>
> 源码来源：`https://github.com/Winkmoon/android_kernel_xinran_oppo_mt6771` 分支 `android10`，
> 目标提交 `ba49de4a2bcb3234586bdcbd6442907b408f2d21`。
> 本机 partial clone：`/workspace/test/ref-a10`（工作树 HEAD 实际为 `8a55af5`，落后 3 个 commit；
> 差异核对见 `kernel/6.18/vpu/vendor/headers/ORIGIN.md`）。
> 落地位置：`kernel/6.18/vpu/vendor/`（1017 个文件，13,419,019 B）。
> 主线对照基准：本仓库内的 **linux-6.18.58 源码树** `work/linux-6.18.58`
> （下文所有「6.18 现状」都在该树上用 grep 实测，不是凭印象）。

---

## 0. 哪个驱动真正干活（结论 + 证据）

### 0.1 结论

1. **MT6771 上真正驱动 VDEC/VENC 的是 `drivers/misc/mediatek/videocodec/`
   （字符设备 `/dev/Vcodec`、`/dev/Vcodec2`，major 160），它直接读写
   VDEC/VENC 寄存器，不用固件、不用 IPI、不用 MVA。**
2. **`drivers/misc/mediatek/vpu/`（VPU 2.0，字符设备 `/dev/vpu`）是另一颗芯片：
   Xtensa DSP 核（0x19100000 / 0x19200000），和 VDEC/VENC 没有任何代码路径关系。**
   它跑 44 MB 固件、走 IOMMU(MVA)、用「寄存器邮箱」和核通信，**完全不依赖 apusys**。
3. **V4L2 的 `mtk-vcodec`（`drivers/media/platform/mtk-vcodec/`）在本机根本不会被编译**：
   `oppo6771_defconfig` 里没有 `CONFIG_MEDIA_SUPPORT`、也没有 `CONFIG_VIDEO_DEV`
   （`grep -c` = 0）⇒ V4L2 核心与 media core 都不编；`drivers/media/platform/Makefile:85`
   的 `obj-$(CONFIG_VIDEO_MEDIATEK_VCODEC) += mtk-vcodec/` 也没有被打开
   （该符号在全树的 defconfig 中**一次都没出现**）。
   而且厂商这棵 `mtk-vcodec` **连 `mt6771/` 平台目录都没有**
   （只有 `mt6768/mt6779/mt6785/mt6853/mt6873/mt6885`）。
4. 因此：**`vpu_load_firmware()` / `vpu_ipi_send()` 这两个符号在本机上不是任何人需要的
   接口**——它们属于「主线 mtk-vcodec（V4L2）+ 主线 mt8173 型 VPU」那套组合，
   与 MT6771 的两种硬件都对不上（见 §2）。

### 0.2 证据：videocodec 是 VDEC/VENC 的真驱动

| 事实 | 证据（`file:line`，路径相对 `drivers/misc/mediatek/`） |
|---|---|
| 直接访问 VDEC/VENC 寄存器基址 | `videocodec/mt6771/videocodec_kernel_driver.c:200` `#define VENC_BASE 0x17020000`；`:204` `#define VDEC_BASE_PHY 0x16000000`；`:237` `VDEC_MISC_BASE` |
| 从 DT 取寄存器基址 | 同文件 `:3446-3467` `of_find_compatible_node("mediatek,venc"/"mediatek,vdec"/"mediatek,vdec_gcon")` + `of_iomap()` |
| 平台驱动匹配 | `:3397` `{ .compatible = "mediatek,vdec_gcon" }`；`:3404` `static struct platform_driver vcodec_driver` |
| 字符设备 | `:94-96` `VCODEC_DEVNAME "Vcodec"` / `"Vcodec2"` / `VCODEC_DEV_MAJOR_NUMBER 160`；`:3212` `register_chrdev_region()`、`:3220` `cdev_add()`、`:3224/3245` `class_create()`、`:3231/3252` `device_create()` |
| ioctl ABI | `videocodec/mt6771/videocodec_kernel_driver.h:20-61`（magic `'M'`，`MFV_*`/`VCODEC_*` 共 40+ 命令）；分发在 `.c:1885/1902`（native）与 `:2696`（compat） |
| 中断 | `.c:3261` `request_irq(VDEC_IRQ_ID, video_intr_dlr, IRQF_TRIGGER_LOW, ...)`、`:3268` VENC 同理 |
| **没有** IPI / 没有固件 | `grep -rn 'ipi\|request_firmware\|firmware'` 在 `videocodec/` 内 **0 命中** |
| **没有** M4U/MVA | `grep -rn 'm4u\|MVA\|mva'` 在 `videocodec/mt6771/videocodec_kernel_driver.c` 内 **0 命中**（硬件直接用物理地址） |
| 内核 Kconfig | `arch/arm64/configs/oppo6771_defconfig:237` `CONFIG_MTK_VIDEOCODEC_DRIVER=y` |
| DT 节点齐全 | `arch/arm64/boot/dts/mediatek/mt6771.dts:2531` `vdec_gcon@16000000`、`:2559` `vdec@16020000`、`:2649` `venc@17020000` |

### 0.3 证据：VPU 是独立的 DSP 子系统

| 事实 | 证据 |
|---|---|
| 两个 DSP 核 | `arch/arm64/boot/dts/mediatek/mt6771.dts:2897` `vpu_core0@0x19100000`（`reg = <0 0x19100000 0 0x94000>`，GIC 292）、`:2993` `vpu_core1@0x19200000`（GIC 293） |
| 字符设备 | `vpu/2.0/vpu_drv.c:54` `#define VPU_DEV_NAME "vpu"`；`:1371` `alloc_chrdev_region()`、`:1390` `cdev_add()`、`:1568` `class_create(THIS_MODULE,"vpudrv")`、`:1575` `device_create()` |
| Kconfig | `arch/arm64/configs/oppo6771_defconfig:238` `CONFIG_MTK_VPU_SUPPORT=y` |
| 内核 Kconfig 关系 | `vpu/Kconfig:1-3`：`MTK_VPU_SUPPORT` 里 `select MTK_APUSYS_VPU`（**只是 Kconfig select，代码里 0 个 apusys 调用**，见 §3.1） |
| 与 codec 无关联 | `grep -rn 'vcodec\|mtk_vcodec\|VDEC\|VENC'` 在 `vpu/2.0/`、`vpu/mt6771/` 内无实质命中（只有寄存器/时钟名里的字符串巧合） |
| 客户 | 该驱动只对外提供 `/dev/vpu` 的 ioctl（uapi：`include/uapi/mediatek/vpu_ioctl.h`），**不导出任何内核符号**（`grep -rn EXPORT_SYMBOL vpu/2.0 vpu/mt6771` = 0）；用户态客户是 MTK 的 `libvpu`/相机算法，不是内核 codec |

### 0.4 44 MB 固件与 VDEC 的关系

**没有关系。** 44 MB 固件（`VPU_SIZE_BINARY_CODE = 0x02A10000`，
`vpu/mt6771/vpu_hw.h:39`）是 **Xtensa DSP 的程序镜像**，由 LK 预载到
`0x9d5f0000`（DT `bin-phy-addr`/`bin-size`，见 §5）；
VDEC/VENC 是固定功能硬件（`videocodec` 直接写寄存器），**不需要任何固件**。
`vpu-mainline-analysis.md` §1 把「编解码实际执行者是 VPU 固件」当作前提，
这个前提对 **MT6771 不成立**——那是 mt8xxx/MT6779+（VCU）平台的形态。

---

## 1. 文件表（`kernel/6.18/vpu/vendor/`）

总计 **1018 个文件 / 12,542,891 B ≈ 11.96 MiB**
（`du -sb` 口径 13,419,019 B；表内为「文件本体」字节，不含目录项）：

| 子树 | 文件数 | 字节 | 来源（android10 相对路径） |
|---|---:|---:|---|
| `vendor/vpu/` | 90 | 4,787,303 | `drivers/misc/mediatek/vpu/` |
| `vendor/videocodec/` | 29 | 346,822 | `drivers/misc/mediatek/videocodec/` |
| `vendor/mtk-vcodec/` | 100 | 864,255 | `drivers/media/platform/mtk-vcodec/` |
| `vendor/mtk-vpu/` | 3 | 30,284 | `drivers/media/platform/mtk-vpu/` |
| `vendor/apusys/` | 324 | 2,136,719 | `drivers/misc/mediatek/apusys/`（**未超 15 MB**） |
| `vendor/headers/` | 471 | 4,377,508 | 见 `vendor/headers/ORIGIN.md` |

> 注：`vendor/vpu/` 里有 3 份 **1,163,175 B 的重复测试固件头**
> `vpu/{2.0,3.0,vp6}/test/vpu_data_wpp.h`（共 3.3 MB，占 `vendor/vpu` 的 70%），
> 只是 DVT 测试数据，编译时不需要。

### 1.1 videocodec（本机真驱动，最优先）—— 29 个文件

| 文件 | 字节 | 行 | 角色 |
|---|---:|---:|---|
| `videocodec/Makefile` | 602 | 19 | `:14` `obj-y += videocodec_kernel.o`（**无条件编译**）；`:19` `obj-y += $(MTK_PLATFORM)/` |
| `videocodec/Kconfig` | 231 | 7 | `MTK_VIDEOCODEC_DRIVER`（`default n`，无依赖） |
| `videocodec/videocodec_kernel.c` | 2255 | 89 | 全内核共用：`pmem_user_v2p_video()`（手工走页表，`:41-88`），`:89` `EXPORT_SYMBOL` |
| `videocodec/videocodec_kernel.h` | 638 | 19 | 上面那个函数的声明 |
| `videocodec/mt6771/Makefile` | 1238 | 32 | 组装 `vcodec_kernel_driver.o`（见 §4.2） |
| `videocodec/mt6771/videocodec_kernel_driver.c` | **104,873** | 3673 | **主体**：probe/时钟/SMI/pm_qos/DVFS/IRQ/ioctl/mmap 全在这里（`:1885` native ioctl、`:2696` compat ioctl、`:3016-3089` mmap、`:3186` probe、`:3375` remove、`:3446-3467` DT 取址、`:3397` of_match） |
| `videocodec/mt6771/videocodec_kernel_driver.h` | 3984 | 71 | 40+ 个 ioctl 命令号（`:20-61`）；`:66-69` 两个 `extern` 声明（`mmsys_cg_check`、`smi_debug_bus_hanging_detect_ext2`，**调用处都已注释**，不会产生链接依赖） |
| `videocodec/mt6771/common/val/src/val.c` | 7140 | 264 | VAL 层公共函数；`:260` `do_gettimeofday()` |
| `videocodec/mt6771/common/drv/src/drv_base.c` | 10,550 | 393 | 驱动基类（无厂商外部依赖） |
| `videocodec/mt6771/common/drv/src/dvfs_v2.c` | 14,607 | 630 | 纯算法的 DVFS 计算；`:60` `do_gettimeofday()` |
| `videocodec/mt6771/common/drv/inc/{drv_api.h,dvfs_v2.h}` | 2846/1741 | 76/61 | 内部接口 |
| `videocodec/mt6771/common/hal/src/hal.c` | 994 | 45 | **不在编译列表里**（`mt6771/Makefile:14-18` 没有它） |
| `videocodec/include/**`（7 个 .h） | 46,658 | — | VAL/HAL 私有/公共类型与 API（`val_types_public.h:318,592` 里留了 `struct ion_handle *` 老字段，实际不走） |
| `videocodec/mt6885/**`（9 个文件：`videocodec_kernel_driver.c` 105,272 B 等） | 128,414 | — | MT6885 同结构另一份，**本机不用，仅供对照** |

### 1.2 VPU 2.0 驱动核心（`vendor/vpu/2.0/`，8 文件）

| 文件 | 字节 | 行 | 角色 |
|---|---:|---:|---|
| `vpu/2.0/vpu_drv.c` | 42,675 | 1714 | probe/DT 解析/字符设备/核管理/用户态 ioctl；`:1487-1497` 固件物理地址；`:1556` ION client |
| `vpu/2.0/vpu_drv.h` | 12,675 | 386 | 数据结构与对外函数声明（`vpu_*`，**无 EXPORT_SYMBOL**） |
| `vpu/2.0/vpu_cmn.h` | 16,200 | 600 | 公共宏/日志（`:526-532` `LOG_DBG/LOG_INF/LOG_WRN/LOG_ERR` → `pr_*`） |
| `vpu/2.0/vpu_algo.c` + `.h` | 11,816+1001 | 501+36 | 固件内算法表的解析/注册 |
| `vpu/2.0/vpu_dbg.c` + `.h` | 18,322+1175 | 861+46 | debugfs/proc 调试接口（`:59-70` `get_fs()/set_fs()`） |
| `vpu/2.0/Makefile` | 901 | 20 | `:20` `obj-$(CONFIG_MTK_VPU_SUPPORT) += vpu_drv.o vpu_algo.o vpu_dbg.o` |
| `vpu/2.0/test/vpu_data_wpp.h` | 1,163,175 | — | DVT 测试数据（可删） |

### 1.3 MT6771 硬件层（`vendor/vpu/mt6771/`，8 文件）

| 文件 | 字节 | 行 | 角色 |
|---|---:|---:|---|
| `vpu/mt6771/vpu_hw.c` | **146,802** | 5458 | **主体**：核上下电/复位、MVA 映射、固件校验、算法加载、请求排队、ISR、DVFS、dump |
| `vpu/mt6771/vpu_hw.h` | 11,056 | 291 | MVA 布局常量（`:26-36`）、`:39` `VPU_SIZE_BINARY_CODE=0x02A10000`、`:53-54` IMEM/header 偏移 |
| `vpu/mt6771/vpu_reg.c` | 14,033 | 346 | 寄存器描述表（`:22` 起 `INS_REG(x, CTRL_BASE_OFFSET+off, 4)`） |
| `vpu/mt6771/vpu_reg.h` | 7438 | 344 | `:19` `CTRL_BASE_OFFSET 0x80000`、`:20` `DEBUG_BASE_OFFSET 0x90000`、`:57-87` `VPU_CMD_*`/`VPU_STATE_*`、`:89+` 寄存器枚举、`:52` `mt_reg_sync_writel` |
| `vpu/mt6771/vpu_profile.c` + `.h` | 9182+15183 | 389+435 | MET/profiling（`:380-406` `MET_Events_*`） |
| `vpu/mt6771/vpu_dvfs.h` | 2052 | 60 | OPP 表（`:19-30` 525/450/416/364/312 MHz 及电流） |
| `vpu/mt6771/vpu.h` | 556 | 20 | 平台头（`#define MTK_VPU_CORE 2` 之类） |
| `vpu/mt6771/met_vpusys_events.h` | 4094 | 158 | MET trace 事件 ID |
| `vpu/mt6771/Makefile` | 998 | 23 | `:22-23` `obj-$(CONFIG_MTK_VPU_SUPPORT) += vpu_hw.o vpu_reg.o vpu_profile.o` |

### 1.4 VPU 其它代次（本机不编译，随树保留）

| 目录 | 文件数 | 字节 | 说明 |
|---|---:|---:|---|
| `vpu/3.0/` | 11 | 1,288,983 | MT6785 代（`vpu/Makefile:27` `obj-$(CONFIG_MACH_MT6785) += 3.0/`）；含 1.1 MB 测试数据 |
| `vpu/vp6/` | 24 | 1,525,680 | MT8168/VP6 代（`vpu/Makefile:14-18`）；有 `vpu_load_image.c`（`request_firmware_nowait`）和 `vpubuf-*.c`（dma-buf 框架） |
| `vpu/mt6768/` | 10 | 214,367 | MT6768 硬件层（和 mt6771 几乎同源，`vpu_hw.c` 145,624 B） |
| `vpu/mt6785/` | 18 | 298,142 | 含 `apu_dvfs.c`、`vpu_qos.c`、`vpu_dump.c` |
| `vpu/mt{6853,6873,6885}/` | 各 2 | 各 5088 | 只有 `Makefile` + `dummy.c` 占位 |
| `vpu/Makefile` `vpu/Kconfig` | 2 | 2455 | 见 §4.1 |

### 1.5 mtk-vcodec（V4L2，本机不编译）—— 100 文件 / 864,255 B

| 分组 | 文件数 | 字节 | 行 | 说明 |
|---|---:|---:|---:|---|
| `mtk-vcodec/` 根：`mtk_vcodec_dec.c` (88,731) / `mtk_vcodec_enc.c` (87,043) / `*_drv.c` / `mtk_vcodec_drv.h` / `mtk_vcodec_util.c` / `*_ipi_msg.h` / `*_vpu_if.c` / `*_vcu_if.c` | 27 | 339,990 | — | V4L2 编解码主体 + 三种后端（VPU/VCU/直连） |
| `mtk-vcodec/vdec/` | 4 | 77,716 | 2808 | H264/VP8/VP9/common 的 IF 层 |
| `mtk-vcodec/venc/` | 3 | 51,365 | 1760 | H264/VP8/common |
| `mtk-vcodec/{mt6768,mt6779,mt6785,mt6853,mt6873,mt6885}/` | 11×6=66 | 395,184 | — | 各 SoC 的 pm/dvfs/bw/intr 实现 —— **没有 mt6771** |
| `mtk-vcodec/Makefile` | 1 | 2327 | 70 | `:5` `obj-$(CONFIG_VIDEO_MEDIATEK_VCODEC)`；`:20-25`/`:36-40` `CONFIG_VIDEO_MEDIATEK_VPU` 才编 `*_vpu_if.o` |

### 1.6 mtk-vpu（主线 mt8173 型 VPU 的厂商版）—— 3 文件 / 30,284 B

| 文件 | 字节 | 行 | 角色 |
|---|---:|---:|---|
| `mtk-vpu/mtk_vpu.c` | 24,411 | 955 | 提供 `vpu_load_firmware()` / `vpu_ipi_send()` 的唯一实现（见 §2） |
| `mtk-vpu/mtk_vpu.h` | 5803 | 190 | 对外 API 与 `enum ipi_id` |
| `mtk-vpu/Makefile` | 70 | 3 | `obj-$(CONFIG_VIDEO_MEDIATEK_VPU) += mtk-vpu.o` |

### 1.7 apusys（324 文件 / 2,136,719 B ≈ 2.04 MiB）—— **本机不编译**

| 子目录 | 文件数 | 字节 | 行 | 角色 |
|---|---:|---:|---:|---|
| `apusys/midware/` | 82 | 494,128 | 20359 | APU 中间层（`mtk_ipi` 就在这里：`midware/1.0/`、`1.1/`） |
| `apusys/power/` | 81 | 570,139 | 20753 | APU 电源/时钟/OPP（mt6853/mt6873/mt6885） |
| `apusys/vpu/` | 33 | 231,984 | 9287 | apusys 侧的 VPU 驱动（`4.0/`+`p1/`+`mt{6853,6873,6885}/`）**无 mt6771** |
| `apusys/mdla/` | 31 | 269,854 | 9969 | MDLA（AI 加速器） |
| `apusys` 其余互连/安全/EDMA/调试等 | 103 | 634,279 | — | 互连/QoS/安全/EDMA/调试等 |
| `apusys/Kconfig` `apusys/Makefile` | 2 | 4,472 | — | 见 §4.3 |

### 1.8 支撑头文件（`vendor/headers/`，471 文件 / 4,377,508 B，含 ORIGIN.md）

| 路径 | 文件数 | 字节 | 用途 |
|---|---:|---:|---|
| `headers/drivers/misc/mediatek/include/`（`mt-plat/` 根 + `mt-plat/mt6771/`） | 113 | 1,586,707 | `mtk_devinfo.h`、`mtk_smi.h`、`sync_write.h`、`dma.h`、`met_drv.h`、`mtk_secure_api.h`、`mt-plat/mt6771/include/mach/**`、`trustzone/**` |
| `headers/drivers/misc/mediatek/base/power/include/` | 177 | 1,380,683 | `mtk_vcorefs_manager.h`、`vcorefs_v3/**`、`mtk_spm*.h` 等 |
| `headers/drivers/misc/mediatek/cmdq/` | 60 | 379,248 | CMDQ/GCE（`v3/`、`v2/`、`mailbox/`、`kernel-headers/`） |
| `headers/drivers/misc/mediatek/smi/` | 26 | 159,505 | `smi_public.h`、`mmdvfs_mgr.h`、`mmdvfs_config_util.h` |
| `headers/drivers/misc/mediatek/m4u/` | 12 | 62,934 | `mt6771/m4u*.h`、`2.4/m4u*.h` |
| `headers/drivers/misc/mediatek/mmdvfs/` | 4 | 12,698 | `mmdvfs_pmqos.h` |
| `headers/drivers/staging/android/`（ion + uapi） | 50 | 434,837 | `ion.h`、`mtk/ion_drv.h`、`mtk/mtk_ion.h`、`uapi/ion.h` |
| `headers/drivers/iommu/` | 2 | 10,763 | `mtk_iommu.h`、`mtk_iommu_ext.h` |
| `headers/include/dt-bindings/`（clk/clock/memory/power/gce/mmc/pinctrl/iio/mfd/interrupt-controller） | 24 | 345,614 | `clock/mt6771-clk.h`（`:416` 含 `SCP_SYS_VPU_TOP` 等电源域 ID）、`gce/mt6771-gce.h`、`mmc/mt6771-msdc.h`、`pinctrl/mt6771-pinfunc.h`、`mfd/mt6358-irq.h` |
| `headers/include/uapi/` | 2 | 21,903 | `mediatek/vpu_ioctl.h`（`/dev/vpu` ABI）、`linux/mtk_vcu_controls.h` |
| `headers/ORIGIN.md` | 1 | — | 逐路径回映说明 |

---

## 2. 入口点（谁提供 `vpu_load_firmware` / `vpu_ipi_send`）

### 2.1 两个符号的唯一实现：主线型 `mtk-vpu`（mt8173 血统）

厂商树里这两个符号**只有一处实现**，就是 `drivers/media/platform/mtk-vpu/mtk_vpu.c`
（与主线 `drivers/media/platform/mediatek/vpu/mtk_vpu.c` 几乎逐字相同）：

```c
/* vendor/mtk-vpu/mtk_vpu.c:297，导出在 :365 EXPORT_SYMBOL_GPL */
int vpu_ipi_send(struct platform_device *pdev, enum ipi_id id, void *buf, unsigned int len);

/* vendor/mtk-vpu/mtk_vpu.c:536，导出在 :611 EXPORT_SYMBOL_GPL */
int vpu_load_firmware(struct platform_device *pdev);
```

- 声明：`vendor/mtk-vpu/mtk_vpu.h:118-120`、`:177`；
- 绑定：`.c:930` `{ .compatible = "mediatek,mt8173-vpu" }`、`:955` `mtk_vpu_driver`；
- 同一文件还导出 `vpu_ipi_register(:295)`、`vpu_wdt_reg_handler(:420)`、
  `vpu_get_vdec_hw_capa(:428)`、`vpu_get_venc_hw_capa(:436)`、
  `vpu_mapping_dm_addr(:455)`、`vpu_get_plat_device(:478)`。
- MT6771 的 DT 里**没有** `mediatek,mt8173-vpu` 节点，`oppo6771_defconfig` 也没有
  `CONFIG_VIDEO_MEDIATEK_VPU` → 这个驱动在本机**从不 probe**。

调用方（vendor 侧，也就是「codec 找 VPU 的两个口子」）：

| 调用点 | 内容 |
|---|---|
| `vendor/mtk-vcodec/vdec_vpu_if.c:86` | `err = vpu_ipi_send(vpu->dev, vpu->id, msg, len);` |
| `vendor/mtk-vcodec/venc_vpu_if.c:80` | `status = vpu_ipi_send(vpu->dev, vpu->id, msg, len);` |
| `vendor/mtk-vcodec/vdec_vpu_if.c:31` / `venc_vpu_if.h:19` | `#include "mtk_vpu.h"` |

主线上（6.18.58，实测）：

| 位置 | 内容 |
|---|---|
| `work/linux-6.18.58/drivers/media/platform/mediatek/vcodec/common/mtk_vcodec_fw_vpu.c:7-9` | `mtk_vcodec_vpu_load_firmware()` → `return vpu_load_firmware(fw->pdev);` |
| 同文件 `:35-38` | `mtk_vcodec_vpu_ipi_send()` → `return vpu_ipi_send(fw->pdev, id, buf, len);` |
| `.../mediatek/vpu/mtk_vpu.c:383,636` | 仍是 `EXPORT_SYMBOL_GPL(vpu_ipi_send)` / `(vpu_load_firmware)` |
| `.../mediatek/vpu/mtk_vpu.c:952` | 仍只支持 `{ .compatible = "mediatek,mt8173-vpu" }` |
| `.../vcodec/decoder/mtk_vcodec_dec_drv.c:540-560` | 平台表：mt8173/mt8183/mt8192/mt8186/mt8195/mt8188（**无 mt6771**） |

### 2.2 结论（对主线 codec 意味着什么）

- 主线 `mtk-vcodec` 要的是「mt8173 型 VPU」的 IPI 通道；
  MT6771 的 VPU 2.0 **既没有 IPI API，也不导出任何符号**（`EXPORT_SYMBOL` 命中 0），
  两者 ABI 完全不同（mt8173：`struct share_obj` + `IPI_VPU_INIT` 枚举 + 中断回调；
  MT6771：`VPU_CMD_*` 写寄存器 `FLD_XTENSA_INFO01` + 轮询状态机）。
  → **不能靠「把 vendor/vpu 编出来导出两个符号」接到主线 mtk-vcodec 上**，
  必须自己写一层把「IPI 消息」翻译成 MT6771 的寄存器邮箱命令（见 §7）。
- 本机真正需要移植的是 `videocodec`：它是**自包含的字符设备驱动**，不依赖任何 codec 框架，
  移植目标是「`/dev/Vcodec` 能开、能 ioctl、能 mmap」，不是 V4L2。

### 2.3 vendor codec 侧还会调的「system/reset/clock/memory」helper

`videocodec` 需要的外部（内核）符号，全量清单（这是它使能的**全部**外部接口，
比 VPU 侧干净得多）：

| 符号/头文件 | 出现处 | 归属 |
|---|---|---|
| `mt_reg_sync_writel`（`VDO_HW_WRITE` 宏） | `.c:91`；共 29 处 | `mt-plat/sync_write.h` |
| `mt_irq_set_sens()` / `mt_irq_set_polarity()` | `.c:3387,3390` + `.c:3391`（共 6 处） | `mach/mt_irq.h`（厂商私有） |
| `smi_bus_prepare_enable/disable_unprepare(SMI_LARB1/LARB4)` | `.c:567,635,670,701`（共 7 处 `smi_*`） | `smi_public.h` |
| `clk_prepare_enable/clk_disable_unprepare`（`MT_SCP_SYS_DIS/VDE/VEN`、`MT_CG_VDEC/VENC`） | `.c:560,569,576,632-637,663,672,679,698…`（12 处） | 标准 clk + MTK scpsys 以 clk 形式暴露 |
| `pm_qos_add/update_remove_request` | `.c:3342,3346,554,643,1842,1874…`（15 处） | 6.18 只剩 CPU 延迟类（见 §6） |
| `mmdvfs_qos_get_freq_steps` / `MMDVFS_*` 常量 / `mmdvfs_pmqos.h` | `.c:44,280,337,285-287`（5 处） | 厂商 MMDVFS |
| `request_irq/free_irq/enable_irq/disable_irq` | `.c:3261,3268,3276-3277,3375…`（12 处） | 标准 |
| `pm_runtime_enable/get/put/suspend` | `.c:3257,3258,3180-3181…`（8 处） | 标准 |
| `of_*`（`of_find_compatible_node`/`of_iomap`/`of_match`） | `.c:3446,3456,3466,3397`（15 处） | 标准 |
| `do_gettimeofday` | `common/drv/src/dvfs_v2.c:60`、`common/val/src/val.c:260` | **6.18 已删除**（§6） |
| `pmem_user_v2p_video`（自产自销） | `videocodec_kernel.c:41-88` + 19 处调用 | 本驱动内部 `EXPORT_SYMBOL` |
| `ioremap`/`remap_pfn_range`/`dma_alloc_coherent` | `.c:3447` 等、`.c:3080` | 标准 |

---

## 3. 依赖图（DEPENDENCY MAP）

统计口径：**只统计本机真正会编译的源文件**——
VPU 侧 = `vpu/2.0/*.{c,h}`(4+4) + `vpu/mt6771/*.{c,h}`(3+5) 共 16 个文件；
videocodec 侧 = `videocodec_kernel.c` + `mt6771/{videocodec_kernel_driver.c,.h}` +
`common/{val/src/val.c,drv/src/drv_base.c,drv/src/dvfs_v2.c,drv/inc/*.h}` 共 8 个文件。
「调用点」= 正则匹配次数（含宏展开处），「文件」= 至少命中 1 次的文件数。

### 3.1 VPU 侧（`drivers/misc/mediatek/vpu/**`，MT6771 构建集）

| # | 依赖组 | 文件 | 调用点 | 代表性 `file:line` |
|---|---|---:|---:|---|
| 1 | **MTK 日志宏**（`LOG_DBG/INF/ERR` → `pr_*`，`VPU_TAG`） | 7 | 512 | `2.0/vpu_cmn.h:526-532`（宏定义）、`mt6771/vpu_hw.c:2885`、`2.0/vpu_drv.c:1499`、`mt6771/vpu_hw.c:4486` |
| 2 | **MTK IOMMU / M4U / MVA** | 8 | 179 | `mt6771/vpu_hw.c:2345`（`vpu_map_mva_of_bin`）、`:2408` `m4u_alloc_mva()`、`:2371` `VPU_MVA_RESET_VECTOR`、`2.0/vpu_drv.c:1677` `m4u_register_fault_callback()`、`:1680` `mtk_iommu_register_fault_callback()`、`:1706` `mtk_iommu_unregister_fault_callback()` |
| 3 | **MET / profiling / trace** | 5 | 177 | `mt6771/vpu_profile.c:380,396`（`MET_Events_*`）、`mt6771/vpu_hw.c:816,835`（`vpu_trace_begin/end`）、`mt6771/vpu_profile.h:933`（`vpu_met_event_dvfs`） |
| 4 | **锁/等待/kthread/唤醒** | 4 | 125 | `mt6771/vpu_hw.c:2024`（`vpu_service_routine` 线程）、`:2040` `kthread_should_stop()`、`:2951` `kthread_create()`、`2.0/vpu_drv.c:1585` `wakeup_source_init()` |
| 5 | **时钟 / 电源域 / mtcmos / regulator / pm_qos** | 1（全在 `vpu_hw.c`） | 76（`pm_qos_*` 17、`clk*` 5、mtcmos 10） | `mt6771/vpu_hw.c:1048`（`PREPARE_VPU_MTCMOS`→`devm_clk_get`）、`:1055-1058`、`:631` `clk_set_parent`、`:3138-3145` `pm_qos_add_request(PM_QOS_MM_MEMORY_BANDWIDTH / PM_QOS_VCORE_OPP)`、`:639` `vcorefs_get_curr_vcore()` |
| 6 | **ION**（`ion_client_create`/`ion_import_dma_buf_fd`/`ion_free`） | 3 | 69 | `2.0/vpu_drv.c:300,308`（`ion_client_create`/`ion_import_dma_buf_fd`）、`:1556`、`mt6771/vpu_hw.c:2021` `ion_free()`、`:2849` |
| 7 | **efuse / chip-id / devinfo** | 3 | 14 | `mt6771/vpu_hw.c:2884` `get_devinfo_with_index(3)`、`:2886`、`2.0/vpu_drv.c:65,559,791`（`efuse_data` 决定核数量） |
| 8 | **debugfs / proc / sysfs** | 1 | 3 | `2.0/vpu_dbg.c:823,834`（`vpu_dev->debug_root`、`debugfs_create_file`） |
| 9 | **DT / of_*** | 4 | 40 | `2.0/vpu_drv.c:1487-1488`（`bin-phy-addr`/`bin-size`）、`:1513`（`mediatek,ipu_conn`）、`:1525` `irq_of_parse_and_map`、`mt6771/vpu_hw.c:1048`（多个 clock 名） |
| 10 | **apusys / IPI / uP** | **0** | **0** | —— 见下 |

**apusys 结论（重要，修正旧文档）**：在本机 VPU 构建集内，
`mtk_ipi|ipi_send|ipi_register|apusys|apu_*` 匹配 **0 个文件 / 0 个调用点**。
`vpu/Kconfig:3` 的 `select MTK_APUSYS_VPU` 只是把 `apusys/Kconfig` 里那个
「VPU driver」布尔选上（该符号唯一作用是 `select REMOTEPROC`），
而 `apusys/Makefile:21` 的 `obj-$(CONFIG_MTK_APUSYS_VPU) += vpu/`
又因 `apusys/vpu/Makefile:14` 的平台白名单
（`mt6885 mt6873 mt6893 mt6853`）**不包含 mt6771** 而整目录为空。
⇒ **VPU 2.0 完全可以脱离 apusys 编译/运行；apusys 不是运行时依赖，连编译依赖都不是。**

VPU 与 DSP 的实际通信方式（替代 IPI）：寄存器邮箱。

- `mt6771/vpu_reg.h:19` `CTRL_BASE_OFFSET 0x80000`，`:89+` 枚举里
  `REG_SPARE0..3`、`REG_EVENT_TRIG`、`REG_DONE_ST`、`REG_CTRL`、`REG_XTENSA_INT`、
  `REG_CTL_XTENSA_INT(_CLR)`、`REG_XTENSA_INFO00..20`；
- 命令字：`mt6771/vpu_reg.h:57-72` `VPU_CMD_DO_EXIT/DO_LOADER/DO_DECRYPT/PASS1_DL/
  PASS2_DL/D2D/SET_DEBUG/SET_MPU/SET_FTRACE_LOG/GET_SWVER/GET_ALGO/EXT_BUSY`，
  状态：`:74-87` `VPU_STATE_*`、`VPU_REQ_*`；
- 写命令：`mt6771/vpu_hw.c:3919`（`FLD_XTENSA_INFO01 ← VPU_CMD_DO_LOADER`）、
  `:4033`/`:4306`（`DO_D2D`）、`:4466`（`GET_ALGO`）、`:3473/3477/3518`（debug/ftrace）；
- 核→AP 的响应：`mt6771/vpu_hw.c:1808` `isr_common_handler()`（读 `XTENSA_INFO*` 队列，
  `:1971/1976` `vpu0/1_isr_handler`）；寄存器读写宏 `vpu_reg.h:43-53`
  （`vpu_read_reg32`/`vpu_write_reg32` → `ioread32`/`mt_reg_sync_writel`）。

### 3.2 videocodec 侧（`drivers/misc/mediatek/videocodec/**`，MT6771 构建集）

| # | 依赖组 | 文件 | 调用点 | 代表性 `file:line` |
|---|---|---:|---:|---|
| 1 | **MTK 日志**（`pr_debug/pr_info` 直接调，无 `LOG_*` 宏） | 7 | 316 | `mt6771/videocodec_kernel_driver.c:3264,3266,3274`、`videocodec_kernel.c:51,56,63`、`mt6771/common/val/src/val.c` |
| 2 | **锁 / 信号量 / 等待队列** | 5 | 176 | `mt6771/videocodec_kernel_driver.c:3192-3208`（probe 里 6 把锁初始化）、`:1656`（`vcodec_waitisr`）、`:1061` `vcodec_lockhw` |
| 3 | **DVFS / EMI / OPP 记账**（含 `dvfs_v2.c` 纯算法） | 5 | 166 | `mt6771/common/drv/src/dvfs_v2.c:32,56`、`mt6771/videocodec_kernel_driver.c:333` `SendDvfsRequest()`、`:1031` `vcodec_venc_pmqos()`、`:1842` `pm_qos_update_request` |
| 4 | **pm_qos / mmdvfs** | 1 | 80（`pm_qos_*` 15、`mmdvfs_*` 5、其余为宏/结构体引用） | `.c:3342,3344,3346`（`pm_qos_add_request`，三路：EMI 带宽 / fine-step / 2 个实例）、`.c:554,1842,1874`、`.c:44`（`mmdvfs_pmqos.h`）、`.c:280`（`mmdvfs_config_util.h`） |
| 5 | **copy_to/from_user + compat_ioctl** | 1 | 34（+`compat_ptr/uptr` 37） | `.c:2310-2318`（`compat_uptr_t` 结构）、`:2400` `get_uptr_to_32()`、`:2429` `put_user(compat_ptr(p),…)`、`:2839`（compat→native 转发） |
| 6 | **IRQ** | 2 | 12 | `.c:3261,3268`（`request_irq`）、`:3276-3277`、`:3387,3390`（`mt_irq_set_sens`）、`:3391`（`mt_irq_set_polarity`） |
| 7 | **clk（含 scpsys 以 clk 暴露）** | 1 | 12 | `.c:560,569,576`（`MT_SCP_SYS_DIS/VDE`、`MT_CG_VDEC`）、`:632-637`、`:663,672,679`（VENC 侧）、`:698` |
| 8 | **pm_runtime / pm_domain** | 1 | 8 | `.c:3257-3258`（`pm_runtime_enable`）、`:3235`/`:3255`（`vcodec_device->pm_domain = &mt_vdec_pm_domain`）、`:812-830`（`mt_*_runtime_suspend/resume`） |
| 9 | **SMI（LARB）** | 2 | 7 | `.c:567,635`（`SMI_LARB1`=VDEC）、`:670,701`（`SMI_LARB4`=VENC）、`:59,68`（`smi_public.h`）、`:279`（`mtk_smi.h`） |
| 10 | **`mt_reg_sync_writel` / 直接寄存器** | 1 | 29（`VDO_HW_WRITE`） | `.c:91`（宏定义）、`:774-775`、`:199-204`（基址） |
| 11 | **ION**（仅遗留类型字段） | 2 | 2 | `videocodec/include/val_types_public.h:318,592`（`struct ion_handle *`，**无实际调用**） |
| 12 | **M4U / MVA** | **0** | **0** | 硬件直接用物理地址（用户态负责分配/映射，驱动只 `mmap` 与 `pmem_user_v2p_video`） |
| 13 | **MET / 安全 / MSDC / CMDQ / efuse** | **0** | **0** | 全无 |

> 结论：**videocodec 的外部依赖比 VPU 少一个量级**——没有 ION 分配、没有 M4U、
> 没有固件、没有 apusys、没有 MET。真正要垫的只有
> `sync_write.h`、`smi_public.h`、`mmdvfs_pmqos.h`/`mmdvfs_config_util.h`、
> `mt-plat/dma.h`、clk/power 名表、pm_qos 类、`mt_irq_set_*`、`do_gettimeofday`。

---

## 4. 最小可行编译配置（Kconfig / Makefile 门控逻辑）

### 4.1 VPU：要编哪些、谁门控

```
drivers/misc/mediatek/vpu/Makefile
  :23  PDIR = $(CONFIG_MTK_PLATFORM)            → mt6771
  :25  obj-y += $(PDIR)/                        → mt6771/ 无条件进 build（vpu_hw.o vpu_reg.o vpu_profile.o）
  :26  obj-$(CONFIG_MACH_MT6771) += 2.0/        → 2.0/ 由 CONFIG_MACH_MT6771 门控
  2.0/Makefile:20  obj-$(CONFIG_MTK_VPU_SUPPORT) += vpu_drv.o vpu_algo.o vpu_dbg.o
  mt6771/Makefile:22-23  obj-$(CONFIG_MTK_VPU_SUPPORT) += vpu_hw.o vpu_reg.o vpu_profile.o
```

⇒ 要让 `vpu_*` 全部编出来，最小集是 **`CONFIG_MACH_MT6771=y` + `CONFIG_MTK_VPU_SUPPORT=y`**
（后者会自动 `select MTK_APUSYS_VPU`，但如 §3.1 所述 apusys 目录对 mt6771 为空，等于无副作用）。

本机关闭/不需要的：`CONFIG_MTK_VPU_SUPPORT_DEBUG`（`vpu/Kconfig:11-14`，只加 debugfs/MET）、
`MTK_MDLA_SUPPORT`、`MTK_PERF_OBSERVER`、`CONFIG_MTK_QOS_V2`、FPGA 相关
（`vpu/Makefile:37-69` 一堆 `-D` 开关）。

必要条件（会直接决定编译成败的 include 路径，`2.0/Makefile:14-19`、`mt6771/Makefile:14-20`）：
`drivers/staging/android/ion`、`include/mt-plat`、`include/mt-plat/$(MTK_PLATFORM)/include`、
`m4u/$(MTK_PLATFORM)`、`smi/`、`vpu/2.0`、`base/power/include`、`drivers/devfreq`、`drivers/iommu`。

### 4.2 videocodec：要编哪些、谁门控

```
drivers/misc/mediatek/videocodec/Makefile
  :14  obj-y += videocodec_kernel.o         ← 无条件（只提供 pmem_user_v2p_video）
  :19  obj-y += $(subst ",,$(CONFIG_MTK_PLATFORM))/   → mt6771/
  mt6771/Makefile:14-18
        vcodec_kernel_driver-objs := videocodec_kernel_driver.o \
                                     common/val/src/val.o \
                                     common/drv/src/drv_base.o \
                                     common/drv/src/dvfs_v2.o
  mt6771/Makefile:21  obj-$(CONFIG_MTK_VIDEOCODEC_DRIVER) += vcodec_kernel_driver.o
```

⇒ 只要 **`CONFIG_MTK_PLATFORM="mt6771"` + `CONFIG_MTK_VIDEOCODEC_DRIVER=y`**，
5 个 .c 就全编（`hal.c` 不在列表里，不必编）。
`CONFIG_MTK_VIDEOCODEC_DRIVER` 的 Kconfig 定义极简（`videocodec/Kconfig:1-7`，`bool`、`default n`、无 `depends`），
所以**没有任何 Kconfig 依赖会挡住它**——挡它的全是**源码级头文件/API**。
`mt6771/Makefile:24-32` 的 include 路径：`videocodec/{include,include/kernel}`、
`mt-plat`、`mt-plat/mt6771/include/mach`、`m4u/mt6771`、`smi`、`mmdvfs`。

### 4.3 apusys：本机连目录都进不去

```
apusys/Makefile
  :14-20  obj-$(CONFIG_MTK_APUSYS_SUPPORT) += power/ reviser/ mnoc/ midware/ sample/ debug/ devapc/
  :21     obj-$(CONFIG_MTK_APUSYS_VPU)     += vpu/
apusys/vpu/Makefile:14
          ifneq (,$(filter $(strip $(MTK_PLATFORM)), mt6885 mt6873 mt6893 mt6853))   ← mt6771 不在名单
```

`oppo6771_defconfig` 里没有 `CONFIG_MTK_APUSYS_SUPPORT`（grep 无命中）⇒ 整个 apusys 不编译；
`MTK_APUSYS_VPU=y`（被 VPU 的 `select` 强制打开）只会让 `apusys/vpu/` 空跑一次 Makefile。

### 4.4 本机 defconfig 现状（实测）

| 配置 | 值 | 位置 |
|---|---|---|
| `CONFIG_MTK_VIDEOCODEC_DRIVER` | `=y` | `arch/arm64/configs/oppo6771_defconfig:237` |
| `CONFIG_MTK_VPU_SUPPORT` | `=y` | `:238` |
| `CONFIG_ION` / `CONFIG_MTK_ION` | `=y` / `=y` | `:401` / `:402` |
| `CONFIG_MTK_SMI_EXT` `CONFIG_MTK_CMDQ` `CONFIG_MTK_CMDQ_V3` `CONFIG_MTK_CMDQ_MBOX` | `=y` | `:116` `:100` `:99` `:406` |
| `CONFIG_MEDIA_SUPPORT` / `CONFIG_VIDEO_DEV` | **都不存在**（`grep -c` = 0） | — |
| `CONFIG_VIDEO_MEDIATEK_VCODEC` / `_VPU` / `_VCU` | **不存在**（全树所有 defconfig 均无 `VIDEO_MEDIATEK_VCODEC`） | — |
| `CONFIG_MTK_APUSYS_SUPPORT` | **不存在** | — |

> 说明：`drivers/Makefile:116` 是 `obj-y += i2c/ media/`，所以 `drivers/media/` 目录
> **会**被进入；但 media-core 由 `drivers/media/Makefile:19` 的 `CONFIG_MEDIA_SUPPORT`
> 门控、V4L2 核心由 `:22` 的 `CONFIG_VIDEO_DEV` 门控、
> `mtk-vcodec/` 由 `drivers/media/platform/Makefile:85` 的 `CONFIG_VIDEO_MEDIATEK_VCODEC` 门控
> ——三者在本机全部为 n，因此**一个 .o 都不会生成**。

---

## 5. 固件与内存映射（VPU 侧）

### 5.1 驱动怎么找到固件：**不走 `request_firmware`，用 DT 的物理地址 + `ioremap_wc`**

```c
/* vpu/2.0/vpu_drv.c:1481-1497（probe 里，只在第一个核时执行） */
vpu_device->vpu_base[core] = (unsigned long) of_iomap(node, 0);
/* get physical address of binary data loaded by LK */
if (vpu_num_devs == 0) {
        uint32_t phy_addr, phy_size;
        if (of_property_read_u32(node, "bin-phy-addr", &phy_addr) ||
            of_property_read_u32(node, "bin-size", &phy_size)) {
                LOG_ERR("fail to get phy address of vpu binary!\n");
                return -ENODEV;                      /* ← 没有这两个属性，probe 直接失败 */
        }
        vpu_device->bin_base = (unsigned long)ioremap_wc(phy_addr, phy_size);
        vpu_device->bin_pa   = phy_addr;
        vpu_device->bin_size = phy_size;
}
```

- `vpu/2.0/`、`vpu/mt6771/` 里**没有任何 `request_firmware*`**（grep 0 命中；
  `request_firmware` 只出现在 `vpu/vp6/vpu_load_image.c:533`，那是 MT8168 的另一代）。
- 固件搬运 = **LK（little kernel）在 bootloader 阶段预载**，内核只做 `ioremap_wc` 后读。
- 之后 `mt6771/vpu_hw.c:2345` `vpu_map_mva_of_bin()` 把这段 PA 映射进 IOMMU/MVA 空间
  （`:2408` `m4u_alloc_mva()`，用 `vpu_hw.h:26-36` 的固定 MVA 布局：

  | 常量 | 值 | 位置 |
  |---|---|---|
  | `VPU_MVA_RESET_VECTOR` | `0x7DA00000` | `vpu_hw.h:26` |
  | `VPU_MVA_MAIN_PROGRAM` | `0x7DB00000` | `:29` |
  | `VPU_MVA_KERNEL_LIB` | `0x7DE00000` | `:32` |
  | `VPU_MVA_SHARED_DATA` | `0x7F500000` | `:35` |
  | `VPU_MVA_RESERVED_END` | `0x82600000` | `:36` |
  | `VPU_SIZE_BINARY_CODE` | `0x02A10000`（44,105,728 B） | `:39` |
  | `VPU_OFFSET_MAIN_PROGRAM_IMEM` | `bin - 0xC0000` | `:53` |
  | `VPU_OFFSET_IMAGE_HEADERS` | `bin - 0x30000` | `:54` |

### 5.2 这两个 DT 属性在本机 DT 里的位置（实测）

- **内核树里的 `mt6771.dts` 没有它们**：
  `arch/arm64/boot/dts/mediatek/mt6771.dts:2897-2991`（`vpu_core0@0x19100000`）只有
  `compatible/reg/interrupts/clocks/clock-names`；`:2993-2997`（`vpu_core1`）只有
  `compatible/reg/interrupts`。全树 `grep -rn 'bin-phy-addr' arch/arm64/boot/dts/` = 0 命中。
- **它们来自 LK 的 DT**：`Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb`（197,825 B）里
  能直接搜到两个参数值（大端）：
  - `0x9d5f0000` → 字节偏移 `0x8a70`、`0x233d4`
  - `0x02a10000` → 字节偏移 `0x8508`、`0x233dc`

  ⇒ `bin-phy-addr = 0x9d5f0000`、`bin-size = 0x2a10000`，与
  `VPU_SIZE_BINARY_CODE` 逐字节吻合（44 MB 固件由 LK 放到 `0x9d5f0000`）。
- **对移植的直接影响**：主线内核若照抄 vendor `vpu/2.0/vpu_drv.c`，
  必须在自己 DTS 的 `vpu_core0` 节点上补 `bin-phy-addr`/`bin-size`
  （或在 `reserved-memory` 里声明后由驱动读取/映射），否则 probe 一定 `-ENODEV`（`:1490`）；
  而且**内核侧没有第二个固件来源**（vendor 树里没有 44 MB 二进制，工程里也没找到）。

### 5.3 videocodec 侧：无固件、无保留内存

`videocodec` 只用 `of_iomap()` 拿三块寄存器（`.c:3446-3467`）+ `request_irq`；
buffer 由用户态分配后 `mmap` 进来（`.c:3033-3089` `remap_pfn_range`），
驱动用 `pmem_user_v2p_video()`（`videocodec_kernel.c:41-88`）把用户 VA 翻成 PA。
**没有任何 reserved-memory 或固件要求** ⇒ 移植摩擦远小于 VPU。

---

## 6. 内核版本接触点（4.14 → 6.18，逐条对着 `work/linux-6.18.58` 实测）

「6.18 现状」列的每一行都在 `work/linux-6.18.58` 上 grep 过。
★ = 会**直接编译失败**，无法用宏绕过。

### 6.1 videocodec（优先）

| 厂商用法（`file:line`） | 6.18 现状 | 处理建议 |
|---|---|---|
| ★ `class_create(THIS_MODULE, "Vcodec")` `.c:3224`、`:3245`（VPU 侧同样：`vpu/2.0/vpu_drv.c:1568`） | `class_create()` **只剩 1 参**（`include/linux/device/class.h:226`） | 去掉 `THIS_MODULE` |
| ★ `static int vcodec_remove(struct platform_device*)` `.c:3375` | 6.18 `platform_driver.remove` 返回 **void**（`include/linux/platform_device.h` 结构体） | 改 `void`，`return 0` 删掉 |
| ★ `do_gettimeofday(&tv)` `common/drv/src/dvfs_v2.c:60`、`common/val/src/val.c:260` | **已删除**（`include/linux/timekeeping.h` 无该符号） | `ktime_get_ts64()`/`ktime_get_ns()` |
| ★ `#include <asm/sizes.h>` `.c:62` | **arch/arm64 已无此头** | 改 `<linux/sizes.h>` |
| ★ `mt_irq_set_sens()/mt_irq_set_polarity()` `.c:3387,3390,3391`（6 处） | 厂商私有，6.18 无 | 删掉；电平/极性由 DT `interrupts` 属性 + `IRQF_TRIGGER_LOW` 表达（`.c:3263,3270` 已带） |
| ★ `pm_qos_add_request(&req, PM_QOS_VCORE_OPP / PM_QOS_MM_MEMORY_BANDWIDTH / …)` `.c:3342,3344,3346`、`mt6771/vpu_hw.c:3138-3145` | 6.18 `include/linux/pm_qos.h` **只有 CPU 延迟类**，这些类是 MTK 私补的 | 改成自己的 DVFS/QoS shim，或 `dev_pm_qos` + 空实现 |
| ★ `#include <mmdvfs_pmqos.h>` `.c:44`、`<mmdvfs_config_util.h>` `.c:280`、`mmdvfs_qos_get_freq_steps()` | 6.18 无 MMDVFS | 提供空壳头 + 返回固定 OPP |
| ★ `smi_bus_prepare_enable/disable_unprepare()` `.c:567,635,670,701`、`#include "smi_public.h"` `.c:59,68`、`<mtk_smi.h>` `.c:279` | 6.18 无 MTK SMI 框架（改用 `mtk-smi` + `iommu`/DMA API） | 提供 `smi_public.h` shim（空实现或 map 到 mainline smi） |
| ★ `#include <mt-plat/dma.h>` `.c:37`、`"mt-plat/sync_write.h"` `.c:40`、`mt_reg_sync_writel` `.c:91`（29 处） | 6.18 无 | 提供兼容头：`mt_reg_sync_writel` = `writel` + `wmb()` |
| `vcodec_device->pm_domain = &mt_vdec_pm_domain` `.c:3235`、`:3255` | ✔ `struct device.pm_domain` 仍存在（`include/linux/device.h:628`） | 可直接编（但 `struct dev_pm_domain` 的字段语义要核） |
| `pgd_offset/pud_offset/pmd_offset/pte_offset_map/pte_unmap` `videocodec_kernel.c:61-82` | ✔ `pte_offset_map(pmd, addr)` 2 参仍可用（`include/linux/mm.h:3286`）；`pgd_bad` 仍在（`include/linux/pgtable.h:1292`） | 可编；但 `PHYS_MASK` 用法要核（arm64 现在在 `asm/sparsemem.h`/`crash_reserve.h` 出现，`asm/memory.h` 亦有） |
| `remap_pfn_range()` `.c:3080`、`pgprot_noncached()` `.c:3075` | ✔ | 直接可用 |
| `compat_uptr_t` / `compat_ptr()` `.c:2310-2318,2429` | ✔（`include/asm-generic/compat.h:46`） | 直接可用 |
| `register_chrdev_region`/`cdev_alloc`/`cdev_add`/`device_create` `.c:3212-3254` | ✔ `cdev_alloc` 仍在（`include/linux/cdev.h:25`） | 直接可用 |
| `request_irq(…, (irq_handler_t)handler, IRQF_TRIGGER_LOW, …)` `.c:3261,3268` | ✔ | 直接可用 |
| `of_find_compatible_node`/`of_iomap` `.c:3446-3467` | ✔（`of_iomap` 仍存在） | 可直接用；建议后续改 `of_address_to_resource`+`ioremap` |
| `struct file_operations`（`.unlocked_ioctl/.open/.flush/.release/.mmap/.compat_ioctl`）`.c:3091-3102` | ✔ 字段名未变 | 直接可用 |
| `copy_from_user/copy_to_user` `.c:34 处` | ✔（`access_ok` 在 5.0 已变 2 参，本文件未直接用） | 直接可用 |
| `pm_runtime_enable/get/put` `.c:3257-3258` | ✔ | 直接可用 |
| `clk_prepare_enable/clk_disable_unprepare/devm_clk_get` | ✔ 标准 API | 直接用；但 `MT_SCP_SYS_DIS/VDE/VEN` 这些 **scpsys 以 clk 名暴露**的时钟在主线是 `mtk-scpsys` 电源域，需重映射或自制 clk 名 |
| `mt6797/…`? — 无 | — | — |

### 6.2 VPU 侧（若也要移植）

| 厂商用法（`file:line`） | 6.18 现状 | 处理建议 |
|---|---|---|
| ★ `set_fs(KERNEL_DS)/get_fs()` `vpu/2.0/vpu_dbg.c:59,60,70` | **5.10 起删除**（只剩 `set_fs_root/pwd`） | 重写 debug dump 的读内存路径（`copy_from_kernel_nofault`/`probe_kernel_read`） |
| ★ `wakeup_source_init(&ws, name)` `vpu/2.0/vpu_drv.c:1585`、`vpu/mt6771/vpu_hw.c:2925,2928` | **已删除**；6.18 只有 `wakeup_source_register(dev, name)` **返回指针**（`include/linux/pm_wakeup.h:98`）。`struct wakeup_source` 定义还在（`:43`），但不再支持静态初始化 | 把 `struct wakeup_source vpu_wake_lock[2]` 改成指针数组 + `wakeup_source_register()`；`__pm_stay_awake/__pm_relax`（`:2236,2291`）本身还在，可保留 |
| ★ `getnstimeofday(&now)` `vpu/mt6771/vpu_hw.c:3516` | **已删除** | `ktime_get_ts64()` |
| ★ `#include "helio-dvfsrc-opp.h"` `vpu/mt6771/vpu_hw.c:58`（**无守卫**，`ENABLE_PMQOS` 在 `:56` 被强制开） | 6.18 无；**vendor 树里也没有这个头**（`ORIGIN.md`「缺失」） | 必须自己造空壳；实测其符号（`vcorefs_get_curr_vcore/ddr`）其实来自 `mtk_vcorefs_manager.h`，空壳可行 |
| ★ `m4u_alloc_mva/m4u_create_client/m4u_register_fault_callback/mtk_iommu_register_fault_callback` `vpu/mt6771/vpu_hw.c:2408` 等（11 处）、`vpu/2.0/vpu_drv.c:1677,1680,1706` | 6.18 无 M4U（只有 `drivers/iommu/mtk_iommu.c`） | 用 `iommu_map()`/DMA API 重写 `vpu_map_mva_of_bin()` |
| ★ `ion_client_create/ion_import_dma_buf_fd/ion_free` `vpu/2.0/vpu_drv.c:300,308,1556`、`vpu/mt6771/vpu_hw.c:2021,2849`（69 处） | 6.18 **已删 ION** | 换 dma-buf / dma-heap |
| ★ `get_devinfo_with_index(3)` `vpu/mt6771/vpu_hw.c:2884` + `<mtk_devinfo.h>` | 6.18 无 MTK efuse 框架（有 `nvmem`） | shim 成常量（决定核数的那 2 bit，`vpu/2.0/vpu_drv.c:559,791`） |
| ★ `devm_clk_get(&pdev->dev, #clk)` `vpu/mt6771/vpu_hw.c:1042-1090`（`PREPARE_VPU_MTCMOS`/`PREPARE_VPU_CLK` 两个宏，共 **45** 个时钟/电源域名，与 `mt6771.dts:2946-2990` 的 `clock-names` 一一对应） | 名字是 MTK vendor dt-binding；主线 `mtk-scpsys` 用另一套 | 需要重写 DT 和取值逻辑 |
| `kthread_create/kthread_should_stop/kthread_stop` `vpu/mt6771/vpu_hw.c:2951,2957,2040,3181` | ✔ API 未变 | 直接可用 |
| `pm_qos_*` / `vcorefs_get_curr_vcore/ddr` `vpu/mt6771/vpu_hw.c:639,846,1173,5323` | 同 6.1 | 同上 |
| `ioremap_wc/of_property_read_u32/irq_of_parse_and_map` `vpu/2.0/vpu_drv.c:1495,1487,1525` | ✔ | 直接可用 |
| `mt_reg_sync_writel` `vpu/mt6771/vpu_reg.h:52` | 6.18 无 | 同 6.1 的 shim |
| `MET_* / trace_VPU__* / vpu_trace_begin` `vpu/mt6771/vpu_profile.c` 等 | 6.18 无 MET 框架（`<linux/trace_events.h>` 有，但 `VPU_MET_READY` 的生成头没有） | `#if 0` 或空实现 |
| `struct platform_driver` 的 `probe(int)/remove(int)` | probe ✔；remove 必须改 void | 同 6.1 |

### 6.3 已经**不需要**担心的（实测仍存在）

`platform_driver.suspend/resume`（legacy，`pm_message_t`）仍保留；
`struct platform_driver.driver_managed_dma` 新增字段不影响老代码；
`of_device_id`、`devm_*`、`seq_file`、`debugfs_create_*`、`sysfs`、`kobject`、
`mutex/semaphore/completion/wait_event`、`do_div`、`sg_alloc_table`、`dma_map_sg` 均未变。

---

## 7. 判断：apusys/IPI shim 有多难？能不能直接用寄存器 IPI 代替？

**结论：不需要 apusys shim，成本比想象的低得多；但也不能靠「寄存器 IPI」把 VPU 接到主线
mtk-vcodec 上——那条路本来就不该走。**

理由（全部有证据）：

1. **VPU 2.0 根本没用 apusys。** MT6771 构建集里 `mtk_ipi|ipi_*|apusys|apu_*` 匹配
   0 文件 / 0 调用点（§3.1 第 10 行）。`vpu/Kconfig:3` 的 `select MTK_APUSYS_VPU`
   只是打开 `apusys/Kconfig` 里一个仅 `select REMOTEPROC` 的布尔，
   而 `apusys/vpu/Makefile:14` 的平台白名单 `mt6885 mt6873 mt6893 mt6853`
   **不含 mt6771**，`obj-$(CONFIG_MTK_APUSYS_SUPPORT)` 在本机 defconfig 里根本没开。
   ⇒ apusys 既不是编译依赖也不是运行依赖。旧文档
   （`vpu-mainline-analysis.md` §2.3/§5「厂商走 apusys/ipi」）是错的。
2. **AP↔DSP 的通道本来就在寄存器里**：`vpu_reg.h:19` 的 `CTRL_BASE_OFFSET 0x80000`
   + `:57-87` 的 `VPU_CMD_*`/`VPU_STATE_*` +
   `vpu_hw.c:3919/4033/4466` 对 `FLD_XTENSA_INFO01` 写命令 +
   `vpu_hw.c:1808` ISR 读回 `XTENSA_INFO*` 队列。这就是「裸寄存器 IPI」，
   它**已经在 vendor 代码里实现好了**，不需要 apusys 参与。
3. **但主线 mtk-vcodec 的 IPI ABI 与它不兼容**：主线要的是
   `vpu_ipi_send(pdev, enum ipi_id, void *buf, len)`（mt8173 的 `share_obj` 协议），
   而 MT6771 的邮箱是「命令字 + MVA 共享内存」模型。把前者翻译成后者的工作量
   远大于**根本不用主线 codec**：MT6771 上 VDEC/VENC 由 `videocodec`
   直接驱动寄存器（§0），没有固件参与，`/dev/Vcodec` 就是最终形态。
4. 因此真正要写的是两件互不相关的事：
   - **必做（低成本）**：把 `videocodec` 移植成 out-of-tree 模块 →
     垫 4 个兼容头（`mt-plat/dma.h`、`sync_write.h`、`smi_public.h`、
     `mmdvfs_*/mmdvfs_pmqos.h`）+ pm_qos 类 + `mt_irq_set_*` + `do_gettimeofday`
     + `class_create`/`remove` 签名。**约 10 个接触点、5 个文件**（§6.1）。
   - **可选（高成本，且与编解码无关）**：把 `vpu/2.0`（DSP）当独立驱动编起来，
     需要 ION→dma-buf、M4U→iommu_map、efuse、vcorefs、MET、
     `wakeup_source_init`、`set_fs` 全套替换（§6.2），
     并且要解决「44 MB 固件只有 LK 预载、内核树里没有二进制」的供给问题（§5.2）。
     它的收益是 `/dev/vpu`（AI/相机算法），**不是 H.264 解码**。

> 一句话给决策者：**先把 `videocodec` 弄起来（这是能看出画面的那条路），
> VPU 2.0 属于第二阶段、且和编解码无因果关系；apusys 可以直接不移植。**

---

## 附录 A：统计口径与复现命令

```bash
# 厂商树采集（partial clone 扩展 sparse-checkout）
cd /workspace/test/ref-a10
git sparse-checkout add drivers/misc/mediatek/{vpu,videocodec,apusys,include,base,m4u,smi,mmdvfs,cmdq,met_drv,devinfo}
git sparse-checkout add drivers/media/platform/{mtk-vcodec,mtk-vpu} drivers/{iommu,staging/android} arch/arm64/{configs,boot/dts}
git log --oneline -1      # → 8a55af5（比目标 ba49de4 落后 3 个 commit）

# 依赖计数（示例）
grep -oE 'm4u_[a-z_]+|mtk_iommu_[a-z_]+|mva|MVA' vpu/2.0/*.c vpu/mt6771/*.c | wc -l
```

## 附录 B：已知缺口（本次清点未覆盖 / 需下一步确认）

1. **44 MB 固件本体**：vendor 树与工程里都没有二进制；只有 LK dtb 里的地址/大小。
   要跑 VPU 必须有设备上 `/dev/block/by-name/…` 或 LK 分区里的原件（或用厂商
   `vpu_*.bin` 打包）。→ 未验证。
2. `MTK_PLATFORM`、`PROJECT_DTB_NAMES` 等 **Makefile 变量来自 kernel 顶层的
   `mediatek/config/<project>/ProjectConfig.mk`**，本次未采集该文件；
   `vpu/Makefile:58-69`、`videocodec/Makefile:16-20` 的门控依赖它。
3. `mt6771.dts` 的 **时钟/电源域 DTS 名字 → 主线 `mtk-scpsys` 的映射表**未列（属 P2 阶段工作）。
4. videocodec 的 **ioctl 参数结构**（`MFV_*` 入参 layout，用户态 ABI）未逐条展开；
   需要时从 `.c:1885-2280` 与 `include/uapi` 侧补齐（vendor 无 uapi 头，ABI 只在 .c 内定义）。

## 附录 C：`vendor/vpu/` 全量文件清单（路径 / 字节 / 行数）

```
  bytes  lines  path (相对 kernel/6.18/vpu/vendor/vpu)
    901     20  2.0/Makefile
1163175  14559  2.0/test/vpu_data_wpp.h
  11816    501  2.0/vpu_algo.c
   1001     36  2.0/vpu_algo.h
  16200    600  2.0/vpu_cmn.h
  18322    861  2.0/vpu_dbg.c
   1175     46  2.0/vpu_dbg.h
  42617   1711  2.0/vpu_drv.c
  12675    386  2.0/vpu_drv.h
    915     25  3.0/Makefile
1163175  14559  3.0/test/vpu_data_wpp.h
  14619    624  3.0/vpu_algo.c
   1001     36  3.0/vpu_algo.h
  18235    676  3.0/vpu_cmn.h
   7470    318  3.0/vpu_dbg.c
   1204     47  3.0/vpu_dbg.h
  51707   2084  3.0/vpu_drv.c
  14255    444  3.0/vpu_drv.h
   5306    254  3.0/vpu_pool.c
   2904    106  3.0/vpu_pool.h
    632     19  Kconfig
   1823     70  Makefile
   1178     25  mt6768/Makefile
   4087    158  mt6768/met_vpusys_events.h
    556     20  mt6768/vpu.h
   2052     60  mt6768/vpu_dvfs.h
 145624   5397  mt6768/vpu_hw.c
  11056    291  mt6768/vpu_hw.h
   9182    389  mt6768/vpu_profile.c
  15183    435  mt6768/vpu_profile.h
  13915    339  mt6768/vpu_reg.c
   7438    344  mt6768/vpu_reg.h
    998     23  mt6771/Makefile
   4094    158  mt6771/met_vpusys_events.h
    556     20  mt6771/vpu.h
   2052     60  mt6771/vpu_dvfs.h
 146802   5458  mt6771/vpu_hw.c
  11056    291  mt6771/vpu_hw.h
   9182    389  mt6771/vpu_profile.c
  15183    435  mt6771/vpu_profile.h
  14033    346  mt6771/vpu_reg.c
   7438    344  mt6771/vpu_reg.h
   1550     38  mt6785/Makefile
  29965   1122  mt6785/apu_dvfs.c
   2753    106  mt6785/apu_dvfs.h
   2291     98  mt6785/apu_dvfs_sysfs.c
   4145    157  mt6785/met_vpusys_events.h
    556     20  mt6785/vpu.h
   2589     92  mt6785/vpu_cfg.h
  12642    625  mt6785/vpu_dump.c
   3137    153  mt6785/vpu_dump.h
   3786    107  mt6785/vpu_dvfs.h
 159590   6240  mt6785/vpu_hw.c
  11496    299  mt6785/vpu_hw.h
   8985    382  mt6785/vpu_profile.c
  14824    448  mt6785/vpu_profile.h
  12158    527  mt6785/vpu_qos.c
   1440     54  mt6785/vpu_qos.h
  14744    363  mt6785/vpu_reg.c
   7395    344  mt6785/vpu_reg.h
    510     14  mt6853/Makefile
    482     13  mt6853/dummy.c
    510     14  mt6873/Makefile
    482     13  mt6873/dummy.c
    510     14  mt6885/Makefile
    482     13  mt6885/dummy.c
   1151     26  vp6/Makefile
1163175  14559  vp6/test/vpu_data_wpp.h
  15729    660  vp6/vpu_algo.c
   1017     36  vp6/vpu_algo.h
 130135   4874  vp6/vpu_cmn.c
  27722   1042  vp6/vpu_cmn.h
  12256    512  vp6/vpu_dbg.c
   1107     44  vp6/vpu_dbg.h
  55127   2255  vp6/vpu_drv.c
  16060    628  vp6/vpu_load_image.c
   1038     30  vp6/vpu_load_image.h
   1834     48  vp6/vpu_platform_config.h
   9832    389  vp6/vpu_profile.c
  14824    448  vp6/vpu_profile.h
   7197    303  vp6/vpu_utilization.c
   1214     41  vp6/vpu_utilization.h
  13790    572  vp6/vpubuf-core.c
   4228    147  vp6/vpubuf-core.h
  19377    831  vp6/vpubuf-dma-contig.c
    812     26  vp6/vpubuf-dma-contig.h
   5397    245  vp6/vpubuf-dma.c
   9655    398  vp6/vpubuf-ion.c
   3642    124  vp6/vpubuf-memops.c
   1169     40  vp6/vpubuf-memops.h
```
