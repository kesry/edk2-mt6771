# VPU / VDEC P0 报告（源码查证结果）

> 结论先行：**MT6771 的 VDEC 由 VPU（DSP）跑固件驱动**，VPU 是 VDEC 的前置条件。
> 用户要求的"先 VDEC 后 VPU"在硬件上不成立，必须**先 VPU 后 VDEC**。

---

## 1. 证据链

### 1.1 厂商 VDEC 把活交给 VPU

`MotorolaMobilityLLC/kernel-mtk`（MTK 厂商树，`drivers/media/platform/mtk-vcodec/`）：

| 文件 | 内容 |
|---|---|
| `mtk_vcodec_fw_vpu.c:9` | `return vpu_load_firmware(fw->pdev);` |
| `mtk_vcodec_fw_vpu.c:46` | `return vpu_ipi_send(fw->pdev, id, buf, len);` |
| `mtk_vcodec_fw_vpu.c:89/93` | `rst_id = VPU_RST_ENC;` / `rst_id = VPU_RST_DEC;` |
| `vdec_ipi_msg.h` | `struct vdec_ipi_fb`、`DEC_MAX_FB_NUM`（帧缓冲消息） |

即：AP 侧只发 IPI 消息 + 管理缓冲区，**真正的解码由 VPU 固件执行**。

### 1.2 VPU 固件是 44 MB 的二进制，映射在 MVA 空间

`oppo-source/A91` `drivers/misc/mediatek/vpu/mt6771/vpu_hw.h`：

```
VPU_MVA_RESET_VECTOR    0x7DA00000
VPU_MVA_MAIN_PROGRAM    0x7DB00000
VPU_MVA_KERNEL_LIB      0x7DE00000
VPU_MVA_SHARED_DATA     0x7F500000
VPU_MVA_RESERVED_END    0x82600000
VPU_SIZE_BINARY_CODE    0x02A10000     ← 44,105,728 字节
```

`vpu_reg.h`：`CTRL_BASE_OFFSET 0x80000`、`DEBUG_BASE_OFFSET 0x90000`（相对核基址）。

### 1.3 与设备树完全对上

LK 树（`Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb`）：

```
vpu_core0@0x19100000   bin-phy-addr = 0x9d5f0000   bin-size = 0x2a10000
vpu_core1@0x19200000
```

厂商 DT（`vendor_mt6771.dts:2749`）电源域：

```
SCP_SYS_VPU_TOP, SCP_SYS_VPU_CORE0_DORMANT, SCP_SYS_VPU_CORE0_SHUTDOWN,
                 SCP_SYS_VPU_CORE1_DORMANT, SCP_SYS_VPU_CORE1_SHUTDOWN
```

`0x2a10000` 与 `VPU_SIZE_BINARY_CODE` **逐字节一致** —— 证明 LK 加载的就是这份固件，
位置 0x9d5f0000。

### 1.4 主线完全没有这套东西

- `mtk_vcodec_dec_drv.c:537` 只支持 `mt8173 / mt8183 / mt8192`，没有 mt6771
- 主线**没有任何 MTK VPU（DSP）驱动**

---

## 2. 因此路线只能是

```
VPU 驱动（加载固件、上电、MVA 映射、IPI 通道）
        ↓
mtk-vcodec（IPI 客户端，v4l2 接口）
        ↓
VDEC / VENC 硬件由固件操作
```

"用主线 mt8173 纯寄存器直编"这条路**不成立**，因为 MT6771 的解码流水在固件里。

---

## 3. P1 探测命令（需要在设备上跑）

在 UEFI Shell（GRUB 菜单 D）执行，把输出贴回来：

```
# VPU 核 0 / 核 1 寄存器
mm 0x19100000 -n 4
mm 0x19200000 -n 4

# 固件是否已由 LK 加载到 0x9d5f0000（看开头是否有 ELF/魔数）
mm 0x9d5f0000 -n 8
mm 0x9d5f0010 -n 4

# VDEC 主块与 gcon
mm 0x16020000 -n 4
mm 0x16000000 -n 4
```

判读：

| 读数 | 含义 |
|---|---|
| `0x9d5f0000` 开头是 `7F 45 4C 46`（ELF）或非零 | LK 已加载固件 → Linux 可直接用，无需再找分区 |
| 全 `0x00000000` | 固件未加载，需要找分区/文件并自己加载 |
| `0x19100000` 全 `0xFFFFFFFF` | VPU 电源域未开（正常，Linux 侧要自己开） |

---

## 4. 工作量与风险（诚实评估）

| 项 | 说明 |
|---|---|
| VPU 驱动移植 | 厂商 4.4 驱动约 10 个文件、数千行，依赖 MTK 的 IOMMU/MVA、SCP 电源域、IPI 框架 |
| mtk-vcodec 移植 | 另一个数千行的 IPI 客户端 + v4l2 接口 |
| 固件 | 若 LK 已加载则省一大块；否则要定位分区并解析格式 |
| 风险 | 高。这套东西在主线没有任何对应实现，属于"从厂商树整体搬过来"级别 |

**现实建议**：先做 P1 读数，确认固件是否就位；如果固件在，移植 VPU 才有意义；
如果不在，还要先解决固件来源。无论哪种，这都不是"改几个寄存器"能完成的活。

---

## 5. 与之前计划的关系

原计划把 VDEC 放在前面、VPU 放最后；P0 查证后顺序必须反过来：

```
P1  VPU 探测（本报告第 3 节）
P2  VPU 驱动移植（上电 + 固件 + MVA + IPI 通道打通）
P3  mtk-vcodec 移植（v4l2 接口 + IPI 客户端）
P4  解码验证（ffmpeg v4l2m2m）
P5  编码（VENC，复用同一套 IPI 框架）
```

---

## 3. P1 实测读数（2026-12-07，设备 #955 内核，`busybox devmem`）

### 3.1 读数结果

| 地址 | 含义 | 读回值 |
|---|---|---|
| `0x19100000` | VPU core0 基址 | `0x00000000` |
| `0x19180000` | VPU core0 + `CTRL_BASE_OFFSET`(0x80000) | `0x00000000` |
| `0x19190000` | VPU core0 + `DEBUG_BASE_OFFSET`(0x90000) | `0x00000000` |
| `0x19200000` | VPU core1 基址 | `0x00000000` |
| `0x16000000` | VDEC GCX/GCON | `0x00000000` |
| `0x16020000` | VDEC main | `0x00000000` |
| `0x17000000` | VENC GCON | `0x00000000` |
| `0x17020000` | VENC main | `0x00000000` |

### 3.2 判读

- **不是 `0xFFFFFFFF`，也没有挂总线** ⇒ 这些 IP 的地址窗口是通的、总线正常
- **全部稳定读回 `0`** ⇒ IP 处于 **时钟门控 / MTCMOS 关闭**状态，寄存器还没法访问
- `cat /proc/iomem | grep -iE "vpu|vdec|venc"` **无输出** ⇒ 没有任何驱动认领这些窗口（预期，尚无驱动）

设备树里节点齐全（不需要动 DT）：

```
/proc/device-tree/：vdec@16020000  vdec_gcon@16000000  vdec_pp@16025000
                   venc@17020000  venc_gcon@17000000  venc_jpg@17030000
                   vpu_core0@0x19100000  vpu_core1@0x19200000
```

### 3.3 结论

**先开 MTCMOS 电源域和时钟，才谈驱动**。这与 `docs/vpu-port.md` §6 的第 1、2 条完全吻合。

---

## 4. 缺口 1/2 的落点：厂商的电源域其实是 `clk-mt6771-pg.c`（142 KB）

### 4.1 厂商怎么做的

厂商 DT 里电源域不是 `power-domains`，而是**时钟**：

```dts
scpsys: scpsys@10001000 {
    compatible = "mediatek,scpsys";
    reg = <0 0x10001000 0 0x1000>, <0 0x10006000 0 0x1000>, ...;   /* 含 SPM 0x10006000 */
    #clock-cells = <1>;
};

vdec_gcon: vdec_gcon@16000000 {
    clocks = <&scpsys SCP_SYS_DIS>, <&scpsys SCP_SYS_VDE>, <&scpsys SCP_SYS_VEN>,
             <&vdec_gcon VDEC_VDEC>, <&venc_gcon VENC_GCON_VENC>;
    clock-names = "MT_SCP_SYS_DIS", "MT_SCP_SYS_VDE", "MT_SCP_SYS_VEN", ...;
};
```

所以厂商驱动（包括我们已 vendor 进来的 `videocodec`）都是 `devm_clk_get("MT_SCP_SYS_VDE")` 然后
`clk_prepare_enable()` —— **"开时钟"其实等于"开电源域"**。

实现文件（android10 树，本地 `ref-a10` 是稀疏克隆所以没有）：

| 文件 | 大小 | 作用 |
|---|---|---|
| `drivers/clk/mediatek/clk-mt6771-pg.c` | **142 910 B** | MTCMOS 电源门控 + SPM 上电/掉电序列 |
| `drivers/clk/mediatek/clk-mt6771-pg.h` | 1 930 B | `enum subsys_id` |
| `drivers/clk/mediatek/clk-mt6771.c` | 76 367 B | 主时钟控制器（topckgen/infra 等）|

关键常量（`clk-mt6771-pg.h`）：

```c
enum subsys_id {
    SYS_DIS = 2, SYS_VEN = 5, SYS_VDE = 11,
    SYS_VPU_TOP = 12, SYS_VPU_CORE0_DORMANT = 13, SYS_VPU_CORE0_SHUTDOWN = 14,
    SYS_VPU_CORE1_DORMANT = 15, SYS_VPU_CORE1_SHUTDOWN = 16, ...
    NR_SYSS = 20,
};
```

DT binding 侧的名字/ID：`include/dt-bindings/clock/mt6771-clk.h`
（`SCP_SYS_VDE = 13` 等，与上面 enum 不是同一套编号——**驱动里两者要分别对应**）。

SPM 电源寄存器（`clk-mt6771-pg.c:149-190`，`spm_base` + 偏移）：

```
VDE_PWR_CON      SPM_REG(0x0300)
VEN_PWR_CON      SPM_REG(0x0304)
VPU_TOP_PWR_CON  SPM_REG(0x0324)
VPU_CORE0_PWR_CON SPM_REG(0x033C)
VPU_CORE1_PWR_CON SPM_REG(0x0340)
```

上电/掉电函数（含 MTCMOS 序列 + bus protect，全部可原样抄）：

| 函数 | 行号 |
|---|---|
| `spm_mtcmos_ctrl_dis(int state)` | 881 |
| `spm_mtcmos_ctrl_ven(int state)` | 1468 |
| `spm_mtcmos_ctrl_vpu_top(int state)` | 2136 |
| `spm_mtcmos_ctrl_vpu_core0_dormant/_shut_down` | 2273 / 2427 |
| `spm_mtcmos_ctrl_vpu_core1_dormant/_shut_down` | 2575 / 2732 |
| `spm_mtcmos_ctrl_vde(int state)` | 3124 |

注册方式是 `of_clk_add_provider` + `clk_onecell_data`（`clk-mt6771-pg.c:4085-4118`），
即**每个子系统一个 gate clock**。

### 4.2 主线需要补什么

1. 一个 `compatible = "mediatek,scpsys"` 的**时钟 provider**，把 `SYS_DIS/SYS_VEN/SYS_VDE`
   （以及可选的 `SYS_VPU_TOP/CORE0/CORE1`）暴露成名为 `MT_SCP_SYS_*` 的 gate clock
2. gate 的 enable/disable 直接调用**厂商原样的 `spm_mtcmos_ctrl_*()` 序列**
   （`spm_write` → `writel`，`spm_base` 来自 DT 第 2 个 reg = `0x10006000`）
3. 可选：`SYS_DIS` 是 VDEC/VENC 的父域，必须先开（厂商 `vdec_gcon` 的 clock 顺序就是这个意思）

这样厂商 `videocodec` 不动一行代码，`devm_clk_get()` 就能拿到时钟，probe 才能走到碰寄存器。
