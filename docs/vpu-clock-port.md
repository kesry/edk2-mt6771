# MT6771 时钟移植到主线 6.18（clk-mt6771）

> 参考实现：`Winkmoon/android_kernel_xinran_oppo_mt6771` @ `android10`
> `drivers/clk/mediatek/clk-mt6771.c`（2767 行）与 `clk-mt6771-pg.c`（4576 行），
> 已原样入库到 `kernel/6.18/vpu/vendor/clk/`。

## 0. 为什么必须移植，而不是打补丁

板上跑的是**厂商二进制 DTB**（`Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb` + `Tools/fdt_merge.js`），
里面节点的 compatible 是厂商自己的命名：

```
topckgen@10000000   compatible = "mediatek,mt6765-topckgen"   ← 唯一带型号的
apmixed@1000c000    compatible = "mediatek,apmixed"           ← 厂商通用名
scpsys@10001000     compatible = "mediatek,scpsys"
vdec_gcon@16000000  compatible = "mediatek,vdec_gcon"
```

厂商驱动用的是**通用名**（`CLK_OF_DECLARE_DRIVER(mtk_topckgen, "mediatek,topckgen", ...)`、
`"mediatek,apmixed"`、`"mediatek,vdec_gcon"`），所以 Android 上这些节点由 `clk-mt6771.c` 接管。

主线没有这些通用名的驱动，唯一能抢到的是 **`clk-mt6765.c`**（因为 topckgen 节点的 compatible 恰好是
`mt6765-topckgen`）。而 MT6765 与 MT6771 的时钟布局**不同**，实测已确认两处：

| 项 | MT6771（厂商）| MT6765（主线，当前生效）|
|---|---|---|
| MMPLL CON0 | **0x0270**（`clk-mt6771.c:1941`）| 0x025C（`clk-mt6765.c:716`）|
| `mm_sel` 位段 | CLK_CFG_0 **bits[10:8]**，update bit 1（`:762`）| CLK_CFG_0 **bits[18:16]**，update bit 2（`:376`）|
| `mm_sel` 父表 | clk26m, mmpll_d7, syspll_d3, univpll_d2_d2, syspll_d2_d2, syspll_d3_d2 | clk26m, mmpll_ck, syspll1_d2, syspll_d5, syspll1_d4, univpll_d5, univpll1_d2, mmpll_d2 |

结果：**时钟框架认为 mm_sel 有速率（软件按错误父表推算），硬件上 VDEC/VENC 的时钟 mux 却从未被正确设置**，
所以视频寄存器一直读 0、写入不落地。这不是能用参数绕过的问题，必须把 MT6771 的时钟表移植进来。

## 1. 移植规模（实测统计）

| 表 | 条目数 | 说明 |
|---|---|---|
| PLL | 9 | apmixedsys，含 mmpll/mainpll/univ2pll/apll1/2 等 |
| MUX | **42** | topckgen 的选择器（含 mm_sel / img_sel / cam_sel / vdec_sel ...）|
| FACTOR | **71** | PLL 分频派生时钟（mmpll_d7 等）|
| GATE | 数十 | topckgen/infracfg/各子系统门控 |
| CLK_OF_DECLARE_DRIVER | 14 | topckgen / infracfg_ao / apmixed / audio / camsys / imgsys / mfgcfg / mmsys_config / vdec_gcon / venc_gcon / ipu_conn / ipu_adl / scpsys ... |
| 源文件 | 2767 行 | 加上 `clk-mt6771-pg.c` 4576 行（MTCMOS，已单独移植为 `a3-scpsys`）|

## 2. 宏映射（关键：两边参数顺序不同）

厂商宏来自 `clk-mtk-v1.h`，主线宏在 `drivers/clk/mediatek/clk-mtk.h`：

| 厂商 | 主线等价 |
|---|---|
| `PLL(id, name, con0, pwr_con0, en_mask, flags, rst_bar_mask, pcwbits, pcw_reg, pcw_shift, tuner_reg, tuner_en_reg, tuner_en_bit)` | `struct mtk_pll_data`（**必须用 designated initializer**，位置参数顺序不同）|
| `MUX_CLR_SET_UPD(id, name, parents, reg, set_reg, clr_reg, shift, width, upd_shift, upd_reg, upd_bit)` | `struct mtk_mux`（`.ops = &mtk_mux_clr_set_upd_ops`，`.set_ofs/.clr_ofs/.upd_ofs/.upd_shift`）|
| `FACTOR(id, name, parent, mult, div)` | `struct mtk_fixed_factor` + `mtk_clk_register_factors()` |
| `GATE_*(id, name, parent, shift)` | `struct mtk_gate` + `mtk_clk_register_gates()`（`mtk_clk_gate_ops_setclr_inv` 等）|

> 之前的 `a3-apmixed` 就是因为用了 designated initializer 才没被顺序问题坑到；
> **移植时必须全部沿用这个写法**。

## 3. 分阶段（每阶段可独立验证）

| 阶段 | 内容 | 验收 |
|---|---|---|
| C1 | `clk-mt6771.c` 的 **apmixed**（9 个 PLL）| `mmpll_ck` 速率合理（400 MHz 量级，不是 3.15 GHz）|
| C2 | **topckgen 的 mm/img/vdec/venc 相关 mux + 其父 factor** | `mm_sel` 的字段与厂商一致；`0x10000040` bits[10:8] 符合预期 |
| C3 | **vdec_gcon / venc_gcon 门控**（替换 `a3-gcon` 手写表）| `vdec_cken` 由 CCF 正常管理 |
| C4 | topckgen 其余 mux + infracfg 门控（**接管整个 topckgen**）| 显示/GPU/SMI 仍正常（回归验证）|
| C5 | 其余子系统（audio/cam/img/mfg/mmsys/ipu）| 按需 |

**注意 C4 的风险**：一旦让 MT6771 驱动接管 topckgen，就必须提供显示/GPU 正在用的全部时钟，
否则会出现"GPU 突然没有 `/dev/dri`"这类难查的问题。所以 C4 必须做完整回归。

## 4. DTB 侧（必须配合）

`Tools/fdt_merge.js` 里把 topckgen 节点的 compatible 从 `mediatek,mt6765-topckgen` 改成
`mediatek,mt6771-topckgen`（或厂商通用名 `mediatek,topckgen`），否则 mt6765 驱动仍会先抢到。
**这一步必须与 C2/C4 同批生效**，不能单独改（否则 topckgen 无驱动，显示立刻挂）。
