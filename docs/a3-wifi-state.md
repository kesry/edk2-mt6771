# A3 WiFi 状态与决策树

最后更新：commit `44c2c38`（build #671）

## 当前状态（有日志证据）

| 环节 | 状态 | 证据 |
|---|---|---|
| CONSYS 上电 | ✅ | `WCIR=0x00100788`（strip=50 时）、`SPM=0x10d` |
| ROM 补丁投递 | ✅ | `skipping 30 header bytes`、`EMI+0x78014=0x60500096`、315/230 分片与 t1100 一致 |
| 补丁应用 | ⚠️ | strip=30 时 MCU 跳转（`cpupcr` 离开 ROM）；strip=50 时不跳转 |
| 补丁后 WMT 应答 | ❌ | 6 个 init 表全失败、`osc_type: evt len err(rx:0)` |
| WLAN HIF 窗口 | ❌ | `WCIR=0x10000804`、`WHLPCR=0` |
| driver own | ❌ | `LP fail, Timeout(516ms)`、count≈512 |

**核心矛盾**：t1100 补丁后**丢 MCIF 但 STP 仍活**；我们**连 STP 都丢**。

## 已排除（均有源码或文档依据）

- 补丁投递形态：分片数 315/230 与 t1100 完全一致，EMI 逐字节吻合
- 双重剥离头部：28 字节扣减在 PDA 路径，本芯片不走
- 上电流程：与 cosmo 等价（仅多一个非致命 top2 ack）
- 芯片类型判定：与厂商完全相同（0x0788 → SOC）
- `opfunc_func_on`：与厂商逐行一致
- EMI MPU / EMI 重映射：与厂商逐字节一致
- `WMT_SOC` 配置：vendor 里 10 个变体全部 `co_clock_flag=1`，我们用对了
- `WIFI_START` 路径：已是厂商的 `override=0 addr=0`
- 初始化表序列：与 cosmo 一致
- 补丁版本校验：`wmt_core_patch_check` 从未被调用
- 补丁加密/压缩：熵 6.37 bits/byte，未加密
- 缺失步骤：函数级 diff 只缺 4 处，均不碰 WLAN HIF

## 已修复的真实 bug

| # | bug | 影响 |
|---|---|---|
| 1 | strip 值写进 `#if A3_T1100_PATCH_MODE` 分支（不生效） | 多轮测试跑的都是 strip=50 |
| 2 | 启动窗口内多余的 MCR 读取（t1100 0040/0035 明确要求关闭） | 干扰 READY 窗口 |
| 3 | `wmt_core_stp_resync()` 把 STP 模式设回 MAND | 主机 FULL / 芯片 MAND 不一致 |
| 4 | FULL 模式是芯片侧属性，MCU 复位后可能丢失 | 已提供 `reassert_full` 验证 |

## 运行时配置（`/lib/firmware/A3_WMT.conf`）

| 键 | 默认 | 含义 |
|---|---|---|
| `patch_strip` | 0(=30) | 补丁头跳过字节数；候选 28/30/32/48/50 |
| `skip_mcuclk4` | 1 | 跳过 `set_mcuclk_table_4` |
| `reset_mode` | 2 | 补丁后复位：0 无 / 1 SPM partial / 2 CPU 热复位 |
| `stp_resync` | 1 | 补丁后重建 STP |
| `launcher_pwr_on` | 0 | 开机即上电打补丁 |
| `patch_count` | 0 | 只投前 N 个补丁 |
| `quiet_ms` | 0(=150) | 每补丁后静默时长 |
| `per_patch_reset` | 1 | 补丁之间做 WMT 复位 |
| `settle_ms` | 0 | 补丁集合后、首条命令前等待 |
| `stp_full_mode` | 1 | resync 恢复的模式（1=FULL） |
| `reassert_full` | 0 | resync 后重发 FULL 模式序列 |

切换器：`/tmp/a3-try.sh <0-20>`

## 决策树（按日志结果）

### A. 段 0 显示 `runtime tune` 缺失或全为默认
→ 配置文件没被读取。查 `/lib/firmware/A3_WMT.conf` 是否存在、`wcn-launcher: tune:` 行。

### B. 段 1 显示 `sw-init-start` 就是 garbage
→ 与补丁无关，是上电/时钟问题。下一步查 `consys_hw_power_ctrl` 与 PMIC 上电时序。

### C. `after-patch-0` alive、`after-patch-1` garbage
→ **第二个补丁（带 FRAG_LAST 触发跳转）杀死窗口**。
下一步：`patch_count=1` 确认；若确认，对比 1_0 与 1_1 的头字段，考虑只投 1_1。

### D. `after-reset-N` 才变 garbage
→ **复位杀死窗口**。下一步：`reset_mode=0` 对比；若成立，改用在复位后重新投递补丁。

### E. `reassert_full: ret 0`（序列全部成功）
→ **证明 MCU 活着，只是 STP 模式不一致** → 这就是根因。
下一步：把 `reassert_full` 设为默认，然后直奔 READY。

### F. 补丁后 init 表恢复应答（fail 计数降到 0）
→ WMT 通道打通。看段 5 是否 `DRIVER OWN status=1`、段 6 `WCIR=0x00100788`。
- 是 → 直奔 READY/WIFI_START
- 否 → MCIF 路径问题，查 `wlanAdapterStart` 与 `nicpmSetDriverOwn`

### G. strip=50 时走到 `Ready bit timeout`
→ 这是 t1100 §81 的状态（无补丁 → POR 不清）。需要补丁生效才能清 POR。
下一步：不要在这条路上继续，回到 C/D/E。

### H. 出现 `Ready bit asserted` / `wlan0`
→ 成功。接着做 `iw dev wlan0 scan`，然后处理 NVRAM/MAC 与 regulatory。

## 关键参考位置

- 参考移植日志：`/tmp/wpl.md`（t1100，5642 行），关键节：§66 补丁落地、§70 热复位、§75 SPM partial、§83 STP 后 MCIF 死、§84.4 诊断计划、§86 所有权、§97 静默构建
- cosmo 文档：`/workspace/test/cosmo-linux618/docs/wifi-stock.md`
- 厂商源码：`/tmp/vendor_wmt_ic_soc.c`、`/tmp/vendor_mt6771.c`、`/tmp/vendor_wmt_core.c`、`/tmp/vendor_wmt_detect.c`
- vendor 固件：`/workspace/test/android/vendor.img` → `/firmware/`
