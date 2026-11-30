# VPU / VDEC 修复计划（MT6771，基于 Android 8 源码）

> 规则：**每一个寄存器、时钟、电源域、中断号都必须给出源码出处**（文件:行）。
> 允许先猜一个值，但必须立刻去源码验证；验证不了的就不写进代码。

---

## 0. 现状（已验证的事实）

### 0.1 我们的内核完全没有视频硬件支持

`kernel/6.12.115/patches` 里的 defconfig 只有 `CONFIG_MTK_IOMMU=y`，
**没有任何 MEDIA/V4L2/VCODEC 选项** —— 所以 `/dev/video*` 不存在，硬件解码无从谈起。

### 0.2 厂商设备树里的硬件布局（`vendor_mt6771.dts`）

| 节点 | 地址 | 中断 | 说明 |
|---|---|---|---|
| `vdec_gcon@16000000` | 0x16000000 | — | VDEC 时钟门控（syscon） |
| `smi_larb1@16010000` | 0x16010000 | GIC_SPI 295 | VDEC 的 SMI LARB |
| `vdec@16020000` | 0x16020000 (64 KB) | GIC_SPI 250 | VDEC 主块 |
| `vdtop@16020000` | 0x16020000 | — | 顶层 |
| `vld@16021000` / `vld_top@16021800` | | | 变长解码 |
| `mc@16022000` | | | 运动补偿 |
| `avc_vld@16023000` / `avc_mv@16024000` | | | H.264 |
| `vdec_pp@16025000` | | | 后处理 |
| `hevc_vld@16028000` | | | HEVC |
| `vp8_vld@16026800` / `vp6@16027000` / `vld2@16027800` | | | VP8/VP6 |
| **`mc_vmmu@16028000` / `pp_vmmu@16029000`** | | | **VDEC 自带 MMU（VMMU）** |
| `venc_gcon@17000000` / `smi_larb4@17010000` / `venc@17020000` | 0x17000000 起 | 247/248 | 编码器 |

时钟（`vdec_gcon` 节点）：
`MT_SCP_SYS_DIS`、`MT_SCP_SYS_VDE`、`MT_SCP_SYS_VEN`、`MT_CG_VDEC`、`MT_CG_VENC`。
SMI LARB1 时钟：`mtcmos-vde`、`vdec-vdec`、`vdec-larb1`。

保留内存：`mblock-12-vpu_binary` = 0x9d5f0000，42 MB（编码器/VPU 固件区）。

### 0.3 主线 6.12 支持哪些

`drivers/media/platform/mediatek/vcodec/decoder/mtk_vcodec_dec_drv.c:537`：

```
mediatek,mt8173-vcodec-dec
mediatek,mt8183-vcodec-dec
mediatek,mt8192-vcodec-dec
```

**没有 mt6771**。MT6771 的 VDEC 子块布局与 mt8173 高度相似（同样有 vld/mc/avc_vld/
avc_mv/vdec_pp/hevc_vld/vp8_vld），但厂商设备树多了 `mc_vmmu` / `pp_vmmu`
—— 说明这颗 SoC 的 VDEC 用的是**自己的 VMMU**，而不是走 SoC IOMMU。
这一点必须先用源码确认，不能想当然照搬 mt8173 的 `iommus` 写法。

---

## 1. 阶段划分

### P0 事实收集（只读，不改代码）

| 要拿到的东西 | 来源 |
|---|---|
| VDEC 寄存器定义（VDEC_GCON、VLD、MC、PP、VMMU） | 厂商 `drivers/misc/mediatek/vcodec/` 或 `drivers/media/platform/mtk-vcodec/` 头文件 |
| 初始化序列（时钟顺序、PD、VMMU 建立、复位） | 同上，`vdec_hal.c` / `vdec_drv_base.c` |
| 版本寄存器地址与期望值 | 同上，`VDEC_HW_VERSION` 之类 |
| 固件是否需要、从哪里加载 | 厂商 `vpu` 驱动 + `vpu_binary` 保留区 |

**完成判据**：产出一张"寄存器 → 地址/位 → 源码文件:行"的表格。

### P1 硬件可访问性验证（只读）

动作：在 UEFI Shell 里直接读 VDEC 版本寄存器（**不加载任何驱动**）

```
mm 0x16020000      # vdec 主块
mm 0x16000000      # gcon
```

判据：
- 读到 `0xFFFFFFFF` → 时钟/电源域没开，需要先开 PD+clock
- 读到非零且稳定的值 → 硬件在，可进入 P2
- 全 0 → 可能是 PD 未上电（同样先开 PD 再读）

这一步把"硬件到底在不在"与"驱动写不写"分开，避免写了半天驱动才发现是电源问题。

### P2 最小可加载驱动

两条路线，按 P0 结论二选一：

- **路线 A（优先）**：给主线 `mtk-vcodec-dec` 增加 `mediatek,mt6771-vcodec-dec`
  兼容项 + 对应 pdata（寄存器基址、时钟名、VMMU 处理），DT 按 mt8173 风格写节点。
- **路线 B**：把厂商 `vdec` 驱动从 4.4 移植成 out-of-tree 模块（工作量大，但行为与
  厂商一致）。

判据：`probe` 成功、`/dev/video0` 出现、`dmesg` 无 timeout、`v4l2-ctl -d /dev/video0
--list-formats-out` 能看到 H264。

### P3 解码验证

用一段已知的 H.264 文件（小分辨率、短时长）：

```
ffmpeg -hwaccel v4l2m2m -c:v h264_v4l2m2m -i test.h264 -f null -
```

判据：无 `timeout`、帧数正确、输出 CRC 与软解一致。

### P4 编码器 / VPU 固件（可选，最后做）

`venc@17020000` + `vpu_binary` 保留区。固件加载路径与格式必须从厂商驱动取，
不能靠猜。

---

## 2. 风险与预期收益（先说清楚）

- **fnOS 的 mediasrv 不会自动用上**：它按 RK MPP 那套写死（我们一直用软解 + LD_PRELOAD
  屏蔽 `/dev/dri`、`/dev/dma_heap`）。VPU 修好后的直接受益者是
  `ffmpeg` / `GStreamer` / `v4l2-ctl` 这类通用工具，以及后续自建转码。
- **P2 路线 A 可能失败**：若 VMMU 与 mt8173 的 IOMMU 模型差异过大，就只能走路线 B。
  P1 的读数 + P0 的寄存器表会提前给出答案，避免白写。
- **每一步都可回退**：DT 节点与驱动都放在 `kernel/6.12.115/patches` 与
  `Platform/OPPO/A3Pkg` 里，出问题删掉补丁即可，不影响启动链路。

---

## 3. 下一步

1. 拉厂商 vcodec 源码（`oppo-source/A91` kernel-4.4），产出 P0 寄存器表
2. 用 UEFI Shell 做 P1 读数
3. 按 P0/P1 结论决定 P2 走 A 还是 B

---

## 4. P0 初步结果（已查证）

### 4.1 厂商 VDEC 驱动走 IPI，不是纯寄存器

MTK 4.19/4.14 厂商树的 `drivers/media/platform/mtk-vcodec/` 里有
`vdec_ipi_msg.h`（`struct vdec_ipi_fb`、`DEC_MAX_FB_NUM` 等），说明解码请求是
**通过 IPI 发给 MCU/协处理器**执行的，AP 侧只做消息与缓冲区管理。

意义：
- 若 MT6771 的 VDEC 必须依赖 MCU 固件，则**不能**简单照搬主线 mt8173 的纯寄存器驱动
- 若硬件本身自带完整解码流水（mt8173 那样），IPI 只是厂商的软件架构选择，
  主线直接编程仍然可行

**这个判断必须靠 P1 的实测读数来定，不能靠推测。**

### 4.2 A91 公开源码里没有 VDEC 驱动

已探测（均 404）：

```
kernel-4.4/drivers/misc/mediatek/vcodec
kernel-4.4/drivers/misc/mediatek/vdec
kernel-4.4/drivers/media/platform/mtk-vcodec
```

但**有** VPU 驱动：

```
kernel-4.4/drivers/misc/mediatek/vpu/{1.0,2.0,mt6771}
   mt6771/vpu_reg.c, vpu_hw.c, vpu_dvfs.h, met_vpusys_events.h ...
```

所以 VDEC 的参考实现要从别的 MT6771/MT6779 公开树取（如
`MotorolaMobilityLLC/kernel-mtk`、realme/UMIDIGI 的开源包）。

### 4.3 VPU 是 DSP 核，不是视频解码器

LK 树（`lk-vendor.dtb`）里的定义：

```
vpu_core0@0x19100000   compatible = "mediatek,vpu_core0"
    bin-phy-addr = 0x9d5f0000
    bin-size     = 0x2a10000 (44 MB)
    clock-names  = clk_top_dsp_sel, clk_top_dsp1_sel, clk_top_dsp2_sel, clk_top_ip...
vpu_core1@0x19200000   compatible = "mediatek,vpu_core1"
```

也就是说：

| 模块 | 地址 | 性质 |
|---|---|---|
| VDEC | 0x16020000 | 固定功能视频解码硬件 |
| VPU | 0x19100000 / 0x19200000 | DSP 核 + 44 MB 固件（`vpu_binary` 保留区） |

两者完全独立，VPU 修好**不会**让视频解码变快；VDEC 修好也不会启用相机 AI。

### 4.4 据此调整的阶段

| 阶段 | 内容 | 判据 |
|---|---|---|
| P0 | 从其他 MT6771/MT6779 公开树取 `mtk-vcodec` 的 VDEC 寄存器头 + 初始化序列 | 产出寄存器表（含源码出处） |
| P1 | UEFI Shell 直接读 `0x16020000`/`0x16000000`，同时读 `0x19100000` 的 VPU 核 | 判定"硬件是否可独立驱动" |
| P2 | 按 P1 结论选路线 A（主线直编）或 B（移植厂商 IPI 驱动 + 固件） | `/dev/video0` 出现 |
| P3 | 解码验证（ffmpeg v4l2m2m） | 帧正确、无 timeout |
| P4 | VENC 编码（`venc@17020000`） | 编码出流 |
| P5 | VPU DSP：固件加载 + 核启动（`vpu_core0/1`） | 核能跑起来（先不追求算法） |
