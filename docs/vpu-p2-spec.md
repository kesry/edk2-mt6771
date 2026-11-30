# VDEC 启用规格（P2，MT6771 ≈ MT8183/MT6779）

> 所有地址、ID、compatible 都标注了出处。凡未验证的项单独列在"待实测"里。

## 1. 已核对的硬件对照

### 1.1 寄存器窗口（MT8183 主线 DT vs MT6771 厂商 DT）

| 子块 | 地址 | 大小 | MT8183 名称 |
|---|---|---|---|
| VDEC_MISC | 0x16020000 | 0x1000 | misc |
| VDEC_VLD | 0x16021000 | 0x800 | ld |
| VDEC_TOP | 0x16021800 | 0x800 | top |
| VDEC_MC | 0x16022000 | 0x1000 | cm |
| VDEC_AVCVLD | 0x16023000 | 0x1000 | ad |
| VDEC_AVCMV | 0x16024000 | 0x1000 | av |
| VDEC_PP | 0x16025000 | 0x1000 | pp |
| VP8_VD | 0x16026800 | 0x800 | hwd |
| VP6_VD | 0x16027000 | 0x800 | hwq |
| VP8_VL | 0x16027800 | 0x800 | hwb |
| VP9_VD | 0x16028400 | 0x400 | hwg |

中断：`GIC_SPI 250`（两边一致）。

### 1.2 周边

| 模块 | 地址 | IRQ | 主线 compatible |
|---|---|---|---|
| IOMMU/M4U | 0x10205000 | 166 | `mediatek,mt6779-m4u` |
| vdecsys（时钟门控） | 0x16000000 | — | `mediatek,mt6779-vdecsys` + `syscon` |
| SMI larb1 | 0x16010000 | 295 | `mediatek,mt6779-smi-larb` |
| VENC | 0x17020000 | 247 | （后续，P4）|

### 1.3 时钟（关键：ID 必须一致）

厂商 `include/dt-bindings/clock/mt6771-clk.h`：

```
/* VDEC_GCON */
#define VDEC_VDEC    1
#define VDEC_LARB1   2
```

主线 `include/dt-bindings/clock/mt6779-clk.h`：

```
#define CLK_VDEC_VDEC   1
#define CLK_VDEC_LARB1  2
```

**逐值相同** → 可以直接用 `clk-mt6779-vdec.c`。

门控寄存器布局也一致（厂商 `clk-mt6771.c`）：

```
VDEC_CKEN_SET   vdec_gcon + 0x0000
VDEC_CKEN_CLR   vdec_gcon + 0x0004
LARB1_CKEN_SET  vdec_gcon + 0x0008
LARB1_CKEN_CLR  vdec_gcon + 0x000C
VDEC_CG     0x1 /* inverse */
VDEC_LARB1_CG 0x1 /* inverse */
```

与主线 `clk-mt8183-vdec.c` 的 `vdec0_cg_regs{0x0,0x4,0x0}` / `vdec1_cg_regs{0x8,0xc,0x8}`
+ `mtk_clk_gate_ops_setclr_inv` 完全一致。

### 1.4 IOMMU 端口

MT8183（主线 `mt8183-larb-port.h`）：

```
M4U_PORT_HW_VDEC_MC_EXT      LARB1 port 0
M4U_PORT_HW_VDEC_PP_EXT      LARB1 port 1
M4U_PORT_HW_VDEC_VLD_EXT     LARB1 port 2
M4U_PORT_HW_VDEC_AVC_MV_EXT  LARB1 port 3
M4U_PORT_HW_VDEC_PRED_RD_EXT LARB1 port 4
M4U_PORT_HW_VDEC_PRED_WR_EXT LARB1 port 5
M4U_PORT_HW_VDEC_PPWRAP_EXT  LARB1 port 6
```

MT6771 的对应端口头文件在公开源码里没有（A91 的 `dt-bindings/memory/` 只有 mt8173），
**这一项列为待实测**：先按 MT8183 的 0..6 使用，若解码报 IOMMU fault 再调整。

## 2. 需要注入的设备树节点

我们的 `a3.dtb` 来自厂商 v186 DTB（不是内核源码编译的），所以节点要通过
`Tools/fdt_merge.js` 注入，而不是改内核 DTS。

```
/ vdecsys@16000000        compatible = "mediatek,mt6779-vdecsys", "syscon"
                          reg = <0x16000000 0x1000>, #clock-cells = <1>

/ iommu@10205000          compatible = "mediatek,mt6779-m4u"
                          reg = <0x10205000 0x1000>, interrupts = <GIC_SPI 166 ...>
                          mediatek,larbs = <&larb1 ...>, #iommu-cells = <1>

/ smi_common@14002000     compatible = "mediatek,mt6779-smi-common"   ← 地址待确认
/ larb1@16010000          compatible = "mediatek,mt6779-smi-larb"
                          mediatek,smi = <&smi_common>, mediatek,larb-id = <1>
                          clocks = <&vdecsys 1>, <&vdecsys 2>  (vdec, larb1)

/ vcodec@16020000         compatible = "mediatek,mt8183-vcodec-dec"
                          reg = <11 段窗口>, reg-names = misc/ld/top/cm/ad/av/pp/hwd/hwq/hwb/hwg
                          interrupts = <GIC_SPI 250 ...>
                          iommus = <&iommu 0 ... 6>
                          clocks = <&vdecsys 1>, clock-names = "vdec"
                          power-domains = <&scpsys ...>        ← 待确认
```

## 3. 需要打开的内核选项

```
CONFIG_MEDIA_SUPPORT=y
CONFIG_MEDIA_PLATFORM_SUPPORT=y
CONFIG_VIDEO_MEDIATEK_VCODEC=y
CONFIG_VIDEO_MEDIATEK_VCODEC_VP8=y
CONFIG_V4L2_MEM2MEM_DEV=y
CONFIG_MTK_SMI=y            (drivers/memory/mtk-smi.c)
CONFIG_MTK_IOMMU=y          已有
CONFIG_COMMON_CLK_MT6779_VDEC=y
CONFIG_MTK_CMDQ=y            (mt8183 驱动可能需要)
```

## 4. 待实测项（不能靠猜）

| 项 | 怎么定 |
|---|---|
| `smi_common` 的基址 | 厂商 DT 里 `smi_common` 节点地址，或 `/proc/iomem` 对照 |
| VDEC 的 power-domain 句柄 | 厂商 DT 里 vdec 属于哪个 scpsys 域；主线 scpsys 驱动是否支持 MT6771 |
| IOMMU 端口号 | 先用 MT8183 的 0..6，看 dmesg 有无 `mtk-iommu` fault |
| mt8183 pdata 是否完全适用 | 实测 probe + `v4l2-ctl --list-formats-out` |

## 5. 验收标准

1. `dmesg` 出现 `mtk-vcodec-dec ... registered as /dev/video0`
2. `v4l2-ctl -d /dev/video0 --list-formats-out` 列出 H264
3. `ffmpeg -hwaccel v4l2m2m -c:v h264_v4l2m2m -i test.h264 -f null -` 不报 timeout

---

## 6. 对齐时发现的缺口：主线没有 MT6771 的电源域驱动

`drivers/pmdomain/mediatek/` 在 6.12 里只有这些 SoC 的域描述：

```
mt6795 / mt8167 / mt8173 / mt8183 / mt8186 / mt8188 / mt8192 / mt8195 / mt8365
```

`mtk-pm-domains.c` 的数据表里**没有 mt6771 / mt6779**；老的 `mtk-scpsys.c` 也只有
mt2701 / mt2712 / mt6797 / mt7622 / mt8173。

而 VDEC 位于 MTCMOS 电源域内（厂商 DT：`vdec_gcon` 的 clocks 里第一项就是
`<&scpsys SCP_SYS_VDE>`），只开时钟门是不够的。

### 结论

必须先补一份 MT6771 的电源域描述：

```
drivers/pmdomain/mediatek/mt6771-pm-domains.h   ← 新增
drivers/pmdomain/mediatek/mtk-pm-domains.c      ← 加一个 compatible 条目
```

数据来源必须是厂商源码，不能猜：

| 需要的信息 | 厂商出处 |
|---|---|
| 每个域的 MTCMOS 控制寄存器与位 | `drivers/misc/mediatek/base/power/mt6771/mt_spm_mtcmos.c` |
| 域的依赖关系（VDEC 依赖 DISP） | 同上 `mt6771_mtcmos_pdn_table` |
| 域内的时钟 | 厂商 DT `scpsys` 节点 + `clk-mt6771` |

### 修正后的 P2 步骤

```
P2.1  取厂商 mt_spm_mtcmos.c，导出 MT6771 的域表（VDEC 及依赖的 DISP）
P2.2  写 mt6771-pm-domains.h + 在 mtk-pm-domains.c 注册 compatible
P2.3  注入 DT 节点：spm/power-controller、vdecsys、iommu、smi_common、larb1、vcodec
P2.4  开内核选项，构建
P2.5  实测：dmesg probe、v4l2-ctl 格式列表、ffmpeg 解码
```

### 为什么不能先跳过电源域

可以先做一次"仅时钟"的探测（P2.3 里先不写 `power-domains`），
用 `a3_peek` 读 `0x16020000` 判断硬件是否上电：

- 读到合理值 → 说明该域默认已开，可以先跑通驱动再补 PD
- 读到 `0xffffffff` / 全 0 → 必须先把 PD 驱动做出来

这一步是**低成本、高信息量**的验证，优先做。

---

## 7. 修正：MT6771 的 VDEC 是纯寄存器硬件（找到厂商驱动本体）

之前依据 Motorola 树（MT6xxx 新平台）判断"VDEC 走 IPI/VPU"，**对 MT6771 不成立**。

厂商源码实际路径（之前搜错了目录名，是 `videocodec` 不是 `vcodec`）：

```
kernel-4.4/drivers/misc/mediatek/videocodec/
├── videocodec_kernel.c
├── include/
└── mt6771/
    ├── videocodec_kernel_driver.c     ← 3538 行，MT6771 VDEC/VENC 驱动
    ├── videocodec_kernel_driver.h
    └── common/
```

`videocodec_kernel_driver.c` 的上电序列（574–591 行）：

```c
clk_prepare_enable(clk_MT_SCP_SYS_DIS);   /* MTCMOS DIS */
clk_prepare_enable(clk_MT_SCP_SYS_VDE);   /* MTCMOS VDE */
clk_prepare_enable(clk_MT_CG_VDEC);       /* VDEC 门控 */
```

全文没有 `ipi` / `vpu` / `request_firmware` 命中 → **MT6771 的 VDEC 不需要固件，
也不需要协处理器**，与 MT8183 同类。

### 这带来两个后果

1. **主线 mt8183 驱动是对的方向**（寄存器窗口、时钟 ID、IOMMU 端口都核对过）
2. **电源域必须解决**：厂商把 `SCP_SYS_DIS` / `SCP_SYS_VDE` 当作"时钟"来开，
   而主线没有 MT6771 的 pm-domain 描述 —— 这是唯一剩下的硬缺口

### 低成本验证（优先做）

不写任何驱动，直接读 VDEC 寄存器：

```sh
insmod /lib/modules/6.12.115/extra/a3_peek.ko addr=0x16020000 count=8 mmio=1
insmod /lib/modules/6.12.115/extra/a3_peek.ko addr=0x16000000 count=4 mmio=1
dmesg | tail -20
```

| 读数 | 含义 |
|---|---|
| 合理值（非 0xffffffff、非全 0）| 该域默认已上电 → 可以先跑通驱动再补 PD |
| 0xffffffff 或全 0 | 必须先把 MT6771 的 pm-domain 做出来 |

`a3_peek.ko` 在 `#242` 的 `kernel-boot-242` 产物里（`tools/a3_peek.ko`）。

> 注意：这是 MMIO 读，域未上电时**有小概率挂总线**，需要重启。可接受再做。

### 另外找到的电源域数据源

`drivers/clk/mediatek/clk-mt6771-pg.c`（厂商）里就是 MT6771 的电源门控表，
写 `mt6771-pm-domains.h` 时以它为准（而不是靠猜寄存器）。
