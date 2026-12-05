# 以 android10 为基准的 WiFi 移植复查（2026-12-05 起）

## 基准声明

**行为基准 = `Winkmoon/android_kernel_xinran_oppo_mt6771`，分支 `android10`**

| 项 | 值 |
|---|---|
| 参考 SHA | `8a55af5f08539d93f355c31961c91780675d35b9` |
| 本地稀疏检出 | `/workspace/test/ref-a10`（54 MB，仅 connectivity / btif / clkbuf_v1 / mt-plat/mt6771 / pmic）|
| 分支关系 | android10 比 android11 **领先 76 个提交**（GitHub 仓库页）|

**规则**：本移植与基准的差异分三类，必须写入下表并附证据。

| 类别 | 含义 | 处理 |
|---|---|---|
| A | 主线 6.18 API 适配 | 保留（只改 API，不改行为）|
| B | 有实测日志证据的修复 | 保留，证据必须引在本文件 |
| C | 其余行为改动（猜测 / 历史遗留） | **回退为基准代码** |

## 工具

```sh
Tools/ref_diff.sh                 # 全部子树：文件清单 + 归一化 diffstat
Tools/ref_diff.sh wmt_drv         # 单个子树
Tools/ref_diff.sh --ids btif      # 标识符级差异：只看真正的 API/寄存器差异
```

`--ids` 是必需手段：本移植对若干文件做过整体重排/重缩进，纯行数差异会淹没真实差异。

## 阶段 0/1 结果：结构对照

| 子树 | 文件数（我们 / 基准）| 仅我们有 | 仅基准有 |
|---|---|---|---|
| `wmt_drv` | 114 / 114 | 无 | 无 |
| `wlan_drv_gen3` | 198 / 196 | `os/linux/gl_cfg80211_compat.c`、`include/gl_cfg80211_compat.h` | 无 |
| `common`（适配层）| 4 / 4 | 无 | 无 |
| `btif` | 12 / 12 | `Kbuild` | `Makefile` |
| `clkbuf_v1/mt6771` | 无（空桩）| — | `mtk_clkbuf_hw.c`（完整驱动）|

**结构结论**：目录布局与 android10 一致（都用 `connectivity/wmt_drv/`）；
差异只在 (a) 我们新增的 2 个 cfg80211 兼容文件，(b) 我们的 `btif/` 是**重写版**，
(c) 我们完全没有 clkbuf 驱动（用空桩替代）。

## 阶段 2 已定位的实质差异

### 2.1 BTIF：**DMA cache 维护整段丢失**（高优先级，疑为抖动真因）

基准 `btif_dma_plat.c` 的 TX 路径（约 895–925 行）在把数据 memcpy 进 vFIFO 后：

```c
/*make sure all data write to memory area tx vfifo locates*/
mb();
#ifdef CONFIG_ARM64
__dma_flush_area((void *)p_buf, buf_len);
#endif
```

RX 路径在 `mtk_btif.c:1150`：

```c
__dma_unmap_area((void *)p_buf, buf_len, DMA_FROM_DEVICE);
```

**我们两处都没有**：全树搜不到 `__dma_flush_area` / `__dma_unmap_area` / `dma_sync_single_*` /
`dma_map_single`。也就是 BTIF DMA 的 TX 不清 cache、RX 不失效 cache。

后果与本项目症状吻合：
- 补丁下载主要靠 TX + 少量 ACK，短时间窗口内 cache 尚未被挤出 → 能跑通；
- 固件握手 / driver-own 依赖 RX 读到 DMA 写入的真实数据 → **命中旧 cache 行则读不到**，
  表现为「同一份代码有时成功、有时失败」（#805 成功 / #806、#807 失败）。

**待实施修复（类别 A，6.18 等价写法）**：

```c
/* TX: 让设备看到刚写入的内存 */
dma_sync_single_for_device(btif_dev, virt_to_phys(p_buf), buf_len, DMA_TO_DEVICE);
/* RX: 让 CPU 看到设备写入的内存 */
dma_sync_single_for_cpu(btif_dev, virt_to_phys(p_buf), buf_len, DMA_FROM_DEVICE);
```

需先确认 vFIFO 的物理地址与 `virt_to_phys()` 的一致性（若走 `dma_alloc_coherent` 则无需维护，
但当前代码未见 coherent 分配，按需要维护处理）。

### 2.2 wlan_drv_gen3：若干文件存在行为差异（待逐项判定）

归一化后差异最大的文件：

```
92  os/linux/gl_proc.c          (多半是 proc 接口 API 适配，待确认)
50  os/linux/gl_cfg80211.c
49  os/linux/gl_kal.c
47  os/linux/gl_init.c
36  os/linux/hif/ahb_sdioLike/ahb_pdma.c
36  os/linux/hif/ahb_sdioLike/ahb_cqdma.c
31  os/linux/gl_p2p.c
26  os/linux/hif/ahb_sdioLike/ahb.c
19  nic/nic_pwr_mgt.c            (我们加的寄存器 dump)
18  include/config.h             (开关差异，需逐项对照)
```

`include/config.h` 已知与基准不同的一项：`CFG_OVERRIDE_FW_START_ADDRESS`
（基准 `0`，我们改成了 `1`）。该改动属类别 C，需重新证明或回退。

### 2.3 wmt_drv：我们的自造开关（全部属类别 C，待逐项判定）

`wmt_ic_soc.c` 481 行、`mt6771.c` 356 行、`mtk_wcn_consys_hw.c` 79 行差异几乎全部来自这些开关：

```
A3_ROMV4_HDR_LEN / A3_HOLD_DOWNLOAD_WINDOW / A3_PER_PATCH_RESET / A3_PATCH_SETTLE_MS
A3_STP_RESYNC_AFTER_PATCH / A3_PATCH_BEST_EFFORT / A3_RESET_BEST_EFFORT
A3_SKIP_PATCH_DOWNLOAD / A3_SKIP_MCUCLK_TABLE_4 / A3_SKIP_SET_CHIPID
A3_SKIP_RF_CALIBRATION / A3_PPATCH_HDR_LEN / A3_STP_ENABLE_FULL_MODE / A3_STP_SET_READY
A3_SW_INIT_BEST_EFFORT / A3_WIFI_PROBE_SETTLE_MS / A3_WIFI_PROBE_RETRIES
a3_wlan_rails_on / a3_conn_bus_protect_release / PMIC writer / TOP2 有界等待
```

其中**有证据的仅两项**（类别 B，保留）：

| 开关 | 证据 |
|---|---|
| `A3_PPATCH_HDR_LEN`（P 补丁保留头部）| 固件断言 `patch/sys_patch_bin_t.c:2371` 消失，固件不再 core dump |
| `A3_STP_SET_READY` | 加入后 `nicpmSetDriverOwn` 首次成功（count=15），此前恒为 510+ 失败 |

其余按计划逐个回退/重新证明。

### 2.4 clkbuf：基准有完整驱动，我们只有空桩（类别 C）

`clkbuf_v1/mt6771/mtk_clkbuf_hw.c` 在基准中负责 `CLK_BUF_CONN → XO_WCN`。
我们 `include/mtk_clkbuf_ctl.h` 里 `clk_buf_ctrl()` 是空 inline，且**调用点被 `co_clock_type` 挡住**
（基准也是 `return 0`，说明基准靠驱动 probe 时的默认状态）。

## 下一步（按计划顺序）

1. **修 2.1（BTIF DMA cache）** — 类别 A，最可能解释抖动，且不改变行为设计。
2. 逐项处理 2.3 的类别 C 开关，恢复基准行为；保留两个类别 B 开关。
3. 回退 `CFG_OVERRIDE_FW_START_ADDRESS` 到基准值，重新验证 FW 启动。
4. 处理 clkbuf（2.4）：优先移植基准驱动的最小必要部分，而不是继续自己写寄存器。
5. 每步走「构建 → 刷机 → 单次 bringup → 阶段标记核对」，结果追加到本文件。

## 阶段标记（验收表）

```
CONSYS power on → ROM patch dwn（两片 ok）→ init_table_3 ok → sw_init 完成
→ STP ready → DRIVER OWN → nicInitializeAdapter → FW download end
→ Ready bit asserted → wlan0 → iw dev wlan0 scan
```

## 阶段 3：空桩补齐（按 android10 实现）

### 3.1 clkbuf / XO_WCN（已实现）

基准 `clkbuf_v1/mt6771/mtk_clkbuf_hw.c` 中 `case CLK_BUF_CONN` 的 `onoff == 1` 分支是三步：

```c
pmic_config_interface(PMIC_DCXO_CW00_CLR, 0x3, PMIC_XO_EXTBUF2_MODE_MASK, SHIFT);
pmic_config_interface(PMIC_DCXO_CW00_SET, xo2_mode_set[mode_sel], MASK, SHIFT);  /* mode = 0，手动 */
pwrap_dcxo_en_flag |= DCXO_CONN_ENABLE;
clkbuf_writel(DCXO_ENABLE, pwrap_dcxo_en_flag);
```

常量（均取自基准树）：

| 名称 | 值 | 来源 |
|---|---|---|
| `MT6358_DCXO_CW00_SET` / `_CLR` | `0x78a` / `0x78c` | `mt-plat/mt6771/include/mach/upmu_hw.h` |
| `PMIC_XO_EXTBUF2_MODE_MASK` / `SHIFT` | `0x3` / `3` | 同上 |
| `DCXO_ENABLE` | pwrap `0x1000d000 + 0x184` | `clkbuf_v1/mt6771/mtk_clkbuf_hw.c:34` |
| `DCXO_CONN_ENABLE` | `BIT(1)` | `clkbuf_v1/mt6785/...:70`（同字段）|

**实现**：`common/connectivity_build_in_adapter.c` 的 `connectivity_export_clk_buf_ctrl()` 对
`CLK_BUF_CONN` 执行上述三次写（PMIC 用 `mtk_wcn_consys_pmic_update_bits()`，pwrap 用 ioremap），
并打印 `dcxo_enable` 读回值。

**调用点**：`consys_clock_buffer_ctrl()` 在原代码里被 `co_clock_type != 0` 挡住（基准同样是 0），
因此在 `a3_wlan_rails_on()` 里直接调用一次（带 `static bool` 去重），确保上电时执行。

### 3.2 BT/WIFI 共用 3.3V 轨（已实现）

`mt6771.c` 的 BT/WIFI v3.3 分支原本调用两个空桩：

```c
hwPowerOn(MT6351_POWER_LDO_VCN33_BT, VOL_3300 * 1000, "wcn_drv");   /* 空 inline */
mt6351_upmu_set_rg_vcn33_on_ctrl(1);                                /* 空 inline */
```

改为真实实现：`regulator_enable(reg_VCN33_BT/VCN33_WIFI)` + PMIC 硬件模式
（`0x1d1e` bit1 = 1、`0x1d24` bit1 = 0），并打印两路 regulator 的 `is_enabled`。
下电路径对称处理。

### 3.3 其余空桩的处置

| 桩 | 结论 |
|---|---|
| `pmic_set_register_value()` / `pmic_get_register_value()` | 无调用者（mt6771 相关代码在 `#if 0` 内）→ 保留空实现，我们的路径改用 `mtk_wcn_consys_pmic_update_bits/read` |
| `clk_buf_get_xo_en_sta()` | 全树无调用者 → 保留 |
| `mtk_wcn_cmb_stub_audio_ctrl()` | 仅 BT SCO，与 WLAN 无关 → 保留 |
| `mtk_lpae.h` `enable_4G()` | 主线走通用路径，无需 4G 模式 → 保留 |

### 3.4 本轮未做的（按计划留待 A/B）

`CFG_OVERRIDE_FW_START_ADDRESS` 基准为 `0`，我们为 `1`（类别 C）。
本轮不一起改，避免与 BTIF cache + clkbuf 三处改动互相掩盖；待本轮验证后再单独 A/B。

## 阶段 3b：DCXO 写入被证伪，改为 SPM PWRON 配置（2026-12-06）

### 3b.1 实测：给 DCXO 置 bit1 会让 CONSYS 失联

按基准 `clk_buf_ctrl(CLK_BUF_CONN)` 三步实现后（`#826`）：

```
155.72  a3: clk_buf_conn(1) dcxo_enable=0x00000003     ← bit1 置起成功
155.84  TOP2 ack did not assert
160.11  wmt_core_hw_check: get hwcode (chip id) fail (-3)
160.11  wmt_core_stp_init: hw_check fail:-2
        STP btif write fail, len(11), written(0)
        WCIR=0  cpupcr=0                                  ← CONSYS 完全失联
```

而写入**之前**该寄存器已经是 `0x1`（bit0 已置）——**XO 本来就是开的**。
再叠加 bit1 之后 CONSYS 反而死掉。

**结论**：`dcxo_enable` bit1 不是"把 XO 交给 CONN"的位（或语义相反）。XO 不是本问题的原因，
TOP2 不 ack 另有他因。该项已改为默认关闭（`A3_CLK_BUF_CONN_IMPL 0`），实现保留待查。

### 3b.2 新线索：SPM `PWRON_CONFG_EN` 从未被写

`consys_hw_spm_clk_gating_enable()` 在**参考与我们的树里都只有一行注释**：

```
/*turn on SPM clock gating enable PWRON_CONFG_EN 0x10006000 32'h0b160001 */
```

stock 依赖 bootloader 已经写好；主线不走那条路，于是 SPM 的 power-on 配置一直是未使能状态。
而 `PWRON_CONFG_EN` 正是让 SPM 电源序列器能够真正驱动一个域的前提——这解释了
「CONN 域 ack 能置起，但第二级 TOP2 永远不 ack」。

**已实现**（`A3_SPM_PWRON_CONFG`）：向 `0x10006000` 写 `0x0b160001`，并打印写入前后的值：

```
a3: spm pwron_confg before=0x........ after=0x0b160001
```

### 3b.3 下一步判据

| 观察 | 结论 |
|---|---|
| `TOP2 ack` 消失 | **SPM power-on 配置是缺失环节**，A-die 域起来 → driver-own 应通过 |
| `TOP2` 仍不 ack | 继续按计划核对 `consys_ic_hw_reset_bit_set` / `ahb_clock_ctrl` 在 mt6771 上的实际实现（基准里这两个钩子有真实代码，逐行比对）|
| CONSYS 再次失联 | 该值/地址不适用于 MT6771，立即回退并把 `before` 值作为基线记录 |

### 3b.4 SPM 配置也被排除（`#827`）

```
a3: spm pwron_confg before=0x00000003 after=0x00000001
```

`before = 0x3` → **bootloader 早已配好**；我们写入 `0x0b160001` 反而把寄存器改成了 `0x1`。
所以 SPM power-on 配置不是缺失环节，且该写入有害 → **已关闭**（`A3_SPM_PWRON_CONFG 0`）。

### 3b.5 DCXO 实验改为启动参数（免重编译）

把三种变体做成 `module_param`：

| `a3_clk_mode` | 行为 |
|---|---|
| `0`（默认）| 什么都不做 |
| `1` | 仅置 `DCXO_ENABLE` bit1 |
| `2` | 仅改 `CW00` 的 `XO_EXTBUF2` 模式字段 |
| `3` | 两者都做（= `#826` 让 CONSYS 失联的组合）|

启动参数形如 `a3_clk_mode=1`。这样**一次构建可以验证多个假设**，每次只需重启。

同时日志会打印 `dcxo mode=N cw00=0x........`（写入前的 CW00 值），这是判断 DCXO 实际模式的关键读数。

### 3b.6 电源也被排除，并新增 HIF 读写工具（`#832` 之后）

把三路 A-die 供电强制切到软件模式并使能后：

```
a3: rails sw force vcn18=0x00000001 vcn33=0x00000001 vcn28=0x00000001 op_en=0x00000001
TOP2 ack did not assert      ← 仍然不置起
```

**结论**：A-die 三路电源确认为 ON，`topaxi_prot=0`、`conn_ack` 置起、`pwron_confg=0x3`，
但 TOP2 ack 依旧为 0，WLAN 侧依旧不交所有权。

同时已知 **`WCIR` 能读出 A-die 的 `CHIP_ID=0x0788`**，说明 A-die 的总线是活的。
因此"电源/总线"方向已全部排除；剩下的是 **WLAN HIF 自身的初始化握手**——
host 侧 `WHLPCR` 读回全 0（主机从未写过任何位），而 A-die 侧也没有推进。

新增工具 `/proc/a3_wlan_reg`（运行时可读写 HIF 窗口，免构建验证）：

```sh
cat /proc/a3_wlan_reg                 # dump 0x00..0x3c
echo "4 1" > /proc/a3_wlan_reg        # WHLPCR = INT_EN_SET
echo "c a07f0000" > /proc/a3_wlan_reg # WHCR
```

下一步用它逐位试探 HIF 初始化序列，找出 A-die 在等哪一个位。
