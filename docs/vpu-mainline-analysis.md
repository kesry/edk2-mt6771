# MT6771 硬件编解码在主线 6.18 上的完整分析（P0）

> 参考实现：`Winkmoon/android_kernel_xinran_oppo_mt6771` 分支 **android10**
> （本机出厂 Android 10 内核，MT6771）。
> 方针：**先定位清楚，再直接抄厂商代码，最后只改兼容层。**

---

## 1. 结论先行

MT6771 的硬件编解码不是"一份寄存器驱动"，而是三段式：

```
用户态 (ffmpeg / v4l2)  →  mtk-vcodec (V4L2, mainline 已有框架)
                              │  IPI 消息（共用 ABI）
                              ▼
                           VPU/APU 子系统（2 个 DSP 核 + 44 MB 固件）
                              │  固件由 LK 预载到 0x9d5f0000
                              ▼
                           VDEC 0x16020000 / VENC 0x17020000（固定功能硬件）
```

- **解码/编码的实际执行者是 VPU 固件**，AP 侧只做消息与缓冲区管理
  （`mtk_vcodec_fw_vpu.c`: `vpu_load_firmware()` / `vpu_ipi_send()`）
- 因此**必须先有 VPU 驱动**，编解码才有可能工作
- 主线已有 mtk-vcodec 与 VPU 的 fw 抽象，但**只支持 mt8173 的 VPU 代次**，MT6771 属于 2.0 代（APUSYS/IPU 架构）

---

## 2. 厂商侧文件清单（android10，按层）

### 2.1 VPU 子系统（`drivers/misc/mediatek/vpu/`）

| 文件 | 大小 | 作用 |
|---|---|---|
| `Makefile` | 1.8 KB | `obj-$(CONFIG_MACH_MT6771) += 2.0/` ⇒ **MT6771 用 VPU 2.0** |
| `Kconfig` | 632 B | `MTK_VPU_SUPPORT` 且 `select MTK_APUSYS_VPU` ⇒ 依赖 apusys 框架 |
| `2.0/vpu_drv.c` | **42.7 KB** | 主驱动：probe、DT 解析、核管理、算法注册、电源 |
| `2.0/vpu_drv.h` | 12.7 KB | 数据结构与对外 API（`vpu_*`）|
| `2.0/vpu_cmn.h` | 16.2 KB | 公共结构/日志/寄存器访问宏 |
| `2.0/vpu_algo.c` | 11.8 KB | 固件算法加载与参数交换 |
| `2.0/vpu_dbg.c` | 18.3 KB | 调试/日志 |
| `mt6771/vpu_hw.c` | **146.8 KB** | **本 SoC 的硬件操作主体**（核启动、MVA 映射、IPI、DVFS、DDR 交互）|
| `mt6771/vpu_hw.h` | 11.1 KB | MVA/固件布局常量（见 §3）|
| `mt6771/vpu_reg.c` / `.h` | 14.0 / 7.4 KB | 寄存器表（`CTRL_BASE_OFFSET 0x80000`、`DEBUG_BASE_OFFSET 0x90000`）|
| `mt6771/vpu_dvfs.h` | 2.1 KB | DVFS 结构 |
| `mt6771/vpu_profile.c/.h` | 9.2 / 15.2 KB | MET/性能剖析 |

### 2.2 编解码器侧（`drivers/media/platform/mtk-vcodec/`）

| 文件 | 大小 | 作用 |
|---|---|---|
| `mtk_vcodec_dec.c` | **88.7 KB** | V4L2 解码主体 |
| `mtk_vcodec_enc.c` | **87.0 KB** | V4L2 编码主体 |
| `mtk_vcodec_dec_drv.c` / `enc_drv.c` | 12.3 / 12.3 KB | 驱动注册、probe、pdata 选择 |
| `mtk_vcodec_util.c` / `.h` | 6.7 / 5.3 KB | fw 抽象选择、通用工具 |
| `vdec_vpu_if.c` / `.h` | 4.4 / 3.0 KB | **解码 → VPU 的 IPI 客户端** |
| `venc_vpu_if.c` / `.h` | 5.9 / 1.9 KB | **编码 → VPU 的 IPI 客户端** |
| `vdec_vcu_if.c` / `venc_vcu_if.c` | 16.8 / 15.0 KB | 另一种后端（VCU，较新平台，本机不用）|
| `vdec_ipi_msg.h` | 10.6 KB | 解码 IPI 消息 ABI（与主线**同源**，作者 PC Chen）|
| `venc_ipi_msg.h` | 14.5 KB | 编码 IPI 消息 ABI |
| `vcodec_ipi_msg.h` | 4.0 KB | 公共消息头 |
| `mt6779/` | — | pm/dvfs/irq/bw 的平台实现（MT6771 复用同一套结构，需按本机时钟表改）|
| `vdec/vdec_h264_if.c` 等 | — | 各编解码器 IF 层 |

> 注：`vdec_ipi_msg.h` 与主线 `drivers/media/platform/mediatek/vcodec/decoder/vdec/vdec_ipi_msg.h`
> 同源，说明**codec ↔ 固件的消息 ABI 主线已有**，缺的是"把消息送到 VPU 并在固件里执行"这一层。

### 2.3 硬件参数（来自 `mt6771/vpu_hw.h` / LK DTB）

```
VPU_MVA_RESET_VECTOR     0x7DA00000
VPU_MVA_MAIN_PROGRAM     0x7DB00000
VPU_MVA_KERNEL_LIB       0x7DE00000
VPU_MVA_SHARED_DATA      0x7F500000
VPU_MVA_RESERVED_END     0x82600000
VPU_SIZE_BINARY_CODE     0x02A10000      (44,105,728 B)
VPU_OFFSET_MAIN_PROGRAM_IMEM  VPU_SIZE_BINARY_CODE - 0xC0000
VPU_OFFSET_IMAGE_HEADERS      VPU_SIZE_BINARY_CODE - 0x30000
```

LK DTB 对应节点（`Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb`）：

```
vpu_core0@0x19100000: bin-phy-addr = 0x9d5f0000, bin-size = 0x2a10000
vpu_core1@0x19200000: 同上
```

⇒ **固件由 LK 预先加载到 0x9d5f0000**，`bin-size` 与 `VPU_SIZE_BINARY_CODE` 完全一致。

寄存器块（厂商 DT / `docs/vpu-plan.md` 已整理）：

| 模块 | 基址 | 中断 |
|---|---|---|
| VDEC main | 0x16020000 | GIC 250 |
| VDEC GCX/GCON | 0x16000000 | — |
| SMI LARB1 (VDEC) | 0x16010000 | 295 |
| VENC main | 0x17020000 | 247/248 |
| VENC GCON | 0x17000000 | — |
| SMI LARB4 (VENC) | 0x17010000 | — |
| VPU core0/1 | 0x19100000 / 0x19200000 | — |
| VPU control/debug（相对核基址）| +0x80000 / +0x90000 | — |

---

## 3. 主线 6.18 现状

| 能力 | 主线有没有 | 证据 |
|---|---|---|
| V4L2 编解码框架（mtk-vcodec）| ✅ 有 | `drivers/media/platform/mediatek/vcodec/{common,decoder,encoder}` |
| VPU fw 抽象（`vpu_load_firmware` / `vpu_ipi_send`）| ✅ 有 | `common/mtk_vcodec_fw_vpu.c:7,35` |
| VPU(DSP) 驱动 | ⚠️ **只有 mt8173** | `drivers/media/platform/mediatek/vpu/mtk_vpu.c:950-952` 仅 `mediatek,mt8173-vpu` |
| 编解码 SoC 支持 | ✅ mt8173/8183/8192/8186/8195/8188 | `mtk_vcodec_dec_drv.c:540-560`，**无 mt6771** |
| SCP remoteproc / rpmsg | ✅ 有 | `drivers/remoteproc/mtk_scp*.c`、`drivers/rpmsg/mtk_rpmsg.c` |
| APUSYS / IPU（MT6771 的 VPU 2.0 依赖）| ❌ **完全没有** | 主线无 `apusys`/`ipu_*` |

---

## 4. 差距清单（要做的事，按依赖顺序）

| # | 项 | 内容 | 来源（抄哪里）|
|---|---|---|---|
| 1 | **VPU 2.0 硬件层** | 核上电/复位、MVA 映射、DDR 交互、IPI 收发、看门狗 | `mt6771/vpu_hw.c`（146 KB，主体）+ `vpu_reg.c/.h` |
| 2 | **VPU 2.0 驱动层** | probe/DT、核管理、算法注册、日志 | `2.0/vpu_drv.c` + `vpu_cmn.h` + `vpu_algo.c` |
| 3 | **固件处理** | 校验 LK 预载的 44 MB（`bin-phy-addr`/`bin-size`），映射到 MVA 空间 | `vpu_hw.c` 中 `bin-phy-addr` 处理；**这一步决定要不要 request_firmware** |
| 4 | **IPI 传输** | AP↔VPU 消息通道（厂商走 apusys/ipi；主线无）| `vpu_hw.c` 里的 IPI 寄存器 + `drivers/misc/mediatek/apusys/`（需按最小集抄）|
| 5 | **vcodec 平台数据** | mt6771 的 `mtk_vcodec_pdata`：寄存器基址、时钟、IRQ、pm/dvfs 表 | `mtk-vcodec/mt6779/`（结构）+ 本机 DT 时钟名 |
| 6 | **DT 节点** | vcodec-dec/enc、vpu_core0/1、vdec_gcon、smi_larb1/4、reserved-memory（vpu_binary）| `lk-vendor.dtb` + `vendor_mt6771.dts` |
| 7 | **电源/时钟** | `MT_SCP_SYS_DIS/VDE/VEN`、`MT_CG_VDEC/VENC`、mtcmos-vde | 厂商 DT + `mtk-scpsys` 绑定 |
| 8 | **DVFS（可选）** | vcodec_dvfs / vpu_dvfs | `mt6779/vcodec_dvfs.c`、`vpu_dvfs.h` |

---

## 5. 移植策略（照你的方针：抄 + 改兼容层）

### 路线（推荐）：把厂商 VPU 2.0 作为 **out-of-tree 模块** 移植，向上暴露主线 codec 需要的两个符号

主线 codec 只需要 VPU 侧提供：

```c
int vpu_load_firmware(struct platform_device *pdev);
int vpu_ipi_send(struct platform_device *pdev, int id, void *buf, uint32_t len);
```

（`common/mtk_vcodec_fw_vpu.c:9,38`）

所以兼容层的目标很明确：**让厂商 `vpu_hw.c`/`vpu_drv.c` 编译进 6.18，并导出这两个函数**。

### 需要改写的兼容层（逐项）

| 厂商依赖 | 主线 6.18 的替代 | 工作量 |
|---|---|---|
| `ion_client` / `ion_alloc`（`vpu_drv.h` 里 `my_ion_client`）| `dma_buf` / `dma-heap` | 中 |
| `apusys`（`MTK_APUSYS_VPU`、`ipu_conn/adl/vcore`、`mtk_ipi`）| **最小化替换**：直接操作 `vpu_hw.c` 里的 IPI 寄存器；不需要完整 apusys | 大（但只需抄 IPI 相关部分）|
| `mtk_iommu` / MVA 映射 | `iommu_map()`（主线 MTK IOMMU 已有）| 中 |
| `vcorefs` / `mtk_pmic`（DVFS）| 先固定频率（跳过 DVFS）| 小（先不做）|
| `MSDC/MET` 性能剖析 | 全部 `#if 0` 或空实现 | 小 |
| `MTK_LOGD/GPUD` 等日志宏 | `dev_info/dev_dbg` | 小 |
| `mt_get_chip_hw_ver()` / efuse | 固定返回（`vpu_drv.c` 用 `efuse_data`）| 小 |

### 分阶段（每阶段都有可验收判据）

| 阶段 | 目标 | 判据 |
|---|---|---|
| **P1** | UEFI Shell 读 VDEC/VENC/VPU 寄存器，确认电源域状态 | 能读到非 0xFFFFFFFF 的稳定值；记录到文档 |
| **P2** | VPU 驱动能 probe、能校验 LK 预载固件（head 校验/魔数）、能读核状态 | `dmesg` 无 timeout，打印固件头与核 ID |
| **P3** | `vpu_ipi_send/load_firmware` 导出，主线 codec 能 probe 出 `/dev/video0` | `ls /dev/video*`、`v4l2-ctl --list-formats-out` 看到 H264 |
| **P4** | H.264 解码跑通 | `ffmpeg -hwaccel v4l2m2m -c:v h264_v4l2m2m -i test.h264 -f null -` 帧数与 CRC 与软解一致 |
| **P5** | HEVC 解码 + H.264 编码 | 同上，编码出流可播放 |

---

## 6. 必须先验证的未知（P1 就做，避免白写代码）

1. **固件是否真的可用**：LK 预载到 0x9d5f0000 的 44 MB 是否带有效头（`VPU_OFFSET_IMAGE_HEADERS` 处）
2. **IPI 通道是哪一个**：厂商走 apusys；要确认 MT6771 VPU 是否也支持"裸寄存器 IPI"（`vpu_reg.h` 的 CTRL 区）
3. **VDEC/VENC 是否需要独立固件**：主线 mt8173 的 VDEC 是纯寄存器编解码；MT6771 若强依赖固件，则 P3 之后才能解
4. **电源域顺序**：`SCP_SYS_VPU_TOP/CORE0_DORMANT/CORE0_SHUTDOWN` 等，必须先上电再访问
5. **时钟表**：`clk_top_dsp_sel/dsp1/dsp2/ip`（LK DTB 里已有名字）

---

## 7. 下一步（按优先级）

1. 拉齐 P0 文件到本地：`vpu_hw.c`（146 KB）、`vpu_reg.c/.h`、`2.0/vpu_drv.c/.h`、`mtk-vcodec/mt6779/*`（用于 pdata 结构）
2. 从这些文件里提取：寄存器表、IPI 消息结构、时钟/电源依赖（逐条带 `文件:行`）
3. 在 `docs/vpu-plan.md` 的 P1 阶段做 UEFI Shell 读数
4. 按 §5 的顺序实现兼容层，先让 VPU probe 成功（不做编解码）
