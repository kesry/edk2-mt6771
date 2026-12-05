# WiFi 移植卡点记录（2026-12-05）

主线 6.18.58 + EDK2/UEFI，OPPO A3（PADT00，MT6771 + MT6631 A-die `0x0788`）。
目标：`wlan0` 起来，能扫描、能关联。

本文只记录**当前状态**和**卡点**，以及**已经排除了什么**，避免重复试错。
历史实验流水在 `test/a3-wifi-lab/experiments.md`（旧移植时期）。

---

## 1. 当前状态

| 阶段 | 状态 |
|---|---|
| CONSYS 平台驱动 probe | ✅ 完成 |
| 芯片 id 识别（`0x0788` / 平台 `0x6771`） | ✅ 完成 |
| `/dev/wmtdetect`、`/dev/stpwmt`、`/dev/wmtWifi` | ✅ 创建 |
| 模块初始化（common / BT / WLAN chrdev） | ✅ 完成 |
| wiphy 注册、`wlan0` 设备节点注册路径 | ✅ 完成（`Create wireless device success`）|
| CONSYS 上电（SPM 寄存器路径） | ✅ 完成 |
| ROM patch 下载 | ✅ 两个补丁都能下完（315 片 + 230 片）|
| **补丁应用后的 MCU** | ❌ **不再应答任何 WMT 命令** |
| WLAN 固件下载（`wlanAdapterStart` / `WIFI_RAM_CODE_6759`）| ❌ 从未到达 |
| `wlan0` 出现 | ❌ |

**一句话卡点**：补丁全部下发成功、MCU 还活着，但之后不再响应 WMT，
所以上电流程走不完，WLAN 固件加载从未开始。

---

## 2. 卡点的准确形态

最后几轮实测（`dea80cc` 之后）稳定复现：

```
ROMv4 header 50 bytes for chip 0x788
patch 0 of 2: final fragment flagged MIDDLE, window stays open
patch dwn:0 frag(315, 72) ok          <- 1_1 → 0xf0078000
patch dwn:0 frag(230, 284) ok         <- 1_0 → 0x00098000
init_table_3 fail(-1)                 <- WMT reset 无应答
cpupcr = 0x00001170                   <- ROM 空闲循环（MCU 活着）
WCIR (0x180f0000) = 0                 <- WLAN HIF 未就绪
```

关键点：

- `cpupcr = 0x1170` → MCU 在 **ROM** 里，不是在补丁代码里（说明补丁没被跳进去执行）
- `cpupcr = 0` / `0xF00B1C3E` 等其它值在别的配置下出现过（见第 4 节表格）
- 所有后续 WMT 命令（`set_mcuclk_table_4`、`set_chipid_script`、coex、校准）全部 2 秒超时

---

## 3. 已确认"不是问题"的部分（不要重复排查）

| 项目 | 结论 | 依据 |
|---|---|---|
| STP / BTIF 传输 | 正常 | 545+ 分片逐个 ACK，序列号严格对应 |
| CONSYS 供电与时钟 | **正常** | `cpupcr` 会变化；裸 ROM 能完整应答 reset + chipid |
| ROM 版本匹配 | 匹配 | `ic info: SOC_CONSYS.E1 (0x8a00/0x8a00, HWVER:0x8a00, patch_ext:_e1)` |
| 补丁文件内容 | 与原厂逐字节相同 | `vfw/` 对比 |
| `options` | 正确（含 `OPT_PATCH_CHECKSUM`）| `options = 0x28436b5` |
| 补丁序号 / 地址来源 | 与内核一致 | 驱动 `wmt_ctrl_get_patch_info()` 原样拷贝用户态 `addRess[4]` |
| 地址字节序 | 小端，正确 | 1_1 落点 EMI+0x78000 与文件逐字节吻合 |
| EMI 偏移宏 | **不是 shim** | `EXP_APMEM_*` 定义在 `mtk_wcn_consys_hw.h:171-175`，值真实 |
| EMI remap 代码 | 已编译且执行 | `consys_emi_set_remapping_reg`，日志有 dump |
| `pda_dl_patch_flag` | MT6771 不设置（=0，normal 模式正确）| 只有 6873/6853/6785/6779/6768 设 1 |
| `CFG_WMT_MULTI_PATCH` | =1，multi-patch 路径正确 | `wmt_ic_soc.c:74` |
| 平台文件与参考树差异 | **仅 `OPT_PATCH_CHECKSUM` 一位**（已修）| 全树对比 |

> 全树对比：connectivity 392 个文件，android10 与 android11 只差 4 个
> （`wmt_conf.c/.h`、`wmt_ic_soc.c`、`platform/mt6771.c`），全部已对齐。

---

## 4. 已经试过并失败的组合（不要再试）

| 实验 | 结果 | 结论 |
|---|---|---|
| 头长 28（厂商默认）| `EMI+0x78000 = 0x000081CC`（头部被当代码）| 错误 |
| 头长 30（28+2 校验和）| 同上，偏移 2 字节 | 错误 |
| **头长 50（48+2）** | 两片都能下完 | ✅ **正确，已保留** |
| 末片 flag 全用 0x3（厂商）| 补丁 1 落地即应用，补丁 2 地址命令被忽略 | 见下 |
| 末片 flag 非末片用 0x2（保持窗口）| 两片都下完，但 reset 无应答 | 见下 |
| 补丁后静默 150 ms | `cpupcr` 从 0x1170 变 0x16690，仍不应答 | 失败 |
| 补丁后 `mtk_wcn_stp_flush_context()` | 仍不应答 | 失败 |
| 每补丁后 reset（per-patch reset）| `init_table_3 fail` / `wmt reset: evt len err(rx:0, exp:5)` | **早期已试过，失败** |
| 交换两个补丁地址 | 两片都下完，`cpupcr=0` MCU 停住 | 失败 |
| 地址低字节不清零 | 补丁 2 下载失败（固件拒收地址命令）| 失败 |
| 反向下载顺序 | 无效果（驱动按每片声明的 `seq` 索引，与列表顺序无关）| 无效开关 |
| 只下 1_1 | 无固件断言，`cpupcr=0x19DE`（ROM），但上电完不成 | — |
| 只下 1_0 | 无固件断言，`cpupcr=0xF5C813F0`（未知区域）| — |
| 跳过补丁下载 | 裸 ROM 全通（证明环境健康），但 WLAN 固件加载仍需 MCU 应答 | 不可行（用户已确认）|
| `sw_init` 失败后继续 | 能继续，但后续命令仍超时，`wlanAdapterStart` 仍不出现 | 失败 |

---

## 5. 关键实测数据（供后续分析）

### 5.1 补丁文件结构（本地逐字节解出）

```
偏移 0..15   日期 ASCII "20200623094326a"
偏移 16..19  平台 "1803"
偏移 20..21  HwVer 0x008a
偏移 22..23  SwVer 0x008a
偏移 24..27  u4PatchAddr（低字节 = count<<4|seq：1_1=0x21，1_0=0x22）
偏移 28..31  u4PatchType
偏移 32..47  u4CRC[4]
偏移 48..49  校验和（1_1 为 7f ff）
偏移 50..    正文（1_1 首字 0x60500096）
```

| 文件 | 大小 | 正文（-50）| 分片 |
|---|---|---|---|
| `ROMv4_be_patch_1_1_hdr.bin` | 314122 | 314072 | 315（末片 72）|
| `ROMv4_be_patch_1_0_hdr.bin` | 229334 | 229284 | 230（末片 284）|

### 5.2 固件崩溃报告（早期、头长错误时）

STP 头校验失败时解析器会丢弃后续字节，已在 `stp_core.c` 加了"重同步后 dump 4 块"，
解出的固件报告：

```
<ASSERT> patch/sys
id=0x0 WMT , isr=0x0, irq=0xC, lr=0x9D954, sp=0x2097590
{assert_type=5} Dump=50 {ast_t=...} {LP=0xF00B497C} {ITYPE=0x3} {EVA=0xAE1AA} {PC=0x5090}
```

- `ITYPE=3` = Prefetch Abort
- `EVA=0xAE1AA` 落在补丁 1_0 区间（0x98000..0xD1F48）
- `LP=0xF00B497C` 落在补丁 1_1 区（0xf0078000+0x3C97C）

> 这些是**头长错误时期**的数据。头长修成 50 之后不再出现该断言，
> 但换成了"MCU 不应答"。

### 5.3 相关寄存器

| 寄存器 | 含义 | 观察值 |
|---|---|---|
| `0x18070160` | MCU cpupcr | 随配置变化：`0x1170`（ROM 空闲）、`0xF00B1C3E`（补丁体内）、`0`（停住）、`0x14F0E`（裸 ROM）|
| `0x180f0000` | WCIR（WLAN HIF 窗口）| 一直是 `0`，WLAN 从未就绪 |
| `0x1000632c` | CONN_PWR_CON | `0x10D`：PWR_ON/ON_2ND 置位、CLK_DIS 清零、复位释放 |

---

## 6. 唯一还没走过的路径

内核里有**两条补丁下载路径**，我们一直用第一条：

| 路径 | 头格式 | 地址来源 | 用过 |
|---|---|---|---|
| `mtk_wcn_soc_patch_dwn(index)`（multi-patch，`CFG_WMT_MULTI_PATCH=1`）| `WMT_PATCH` 28 字节 | **用户态提供** | ✅ 一直用 |
| **`mtk_wcn_soc_rom_patch_dwn()`**（`CFG_WMT_MULTI_PATCH=0`）| **`struct wmt_rom_patch` 48 + 2 = 50** | **文件自身** | ❌ 从未 |

第二条路径的特征与我们实测的**完全吻合**：

- 头长天然是 50 字节
- 地址来自文件自身，不依赖用户态
- 按驱动类型（BT/GPS/FM）逐个下载，而不是把两片塞进同一个下载窗口

对应原厂 `wmt_launcher` 里的另一套接口（已从二进制中逆向出）：

```
WMT_IOCTL_SET_ROM_PATCH_INFO
struct wmt_rom_patch_info { UINT32 type; UINT8 addRess[4]; UINT8 patchName[256]; }
字符串 "srh_rom_patch"、"rom patch type = [%d]"
```

**这条路要自己接线**（MT6771 平台文件里没有现成钩子，其它芯片有）：

| 其它芯片（mt6768/6785/6779/6853/6873）| MT6771 |
|---|---|
| `static INT32 consys_dl_rom_patch(UINT32 ip_ver, UINT32 fw_ver)` | **无** |
| `static VOID consys_set_dl_rom_patch_flag(INT32 flag)` | **无** |
| `INT32 rom_patch_dl_flag = 1;` | **无** |
| ops 里 `.consys_ic_set_dl_rom_patch_flag = ...` | **无** |
| 上电流程中调用 `consys_dl_rom_patch(consys_ver_id, consys_fw_ver)`（如 mt6768.c:749）| **无** |

所以这条路径不是"改个开关"，而是要**补一整套平台钩子**：

1. `mt6771.c` 增加 `rom_patch_dl_flag`、`consys_dl_rom_patch()`、`consys_set_dl_rom_patch_flag()`
2. 在 `mt6771.c` 的上电函数里（对应 mt6768.c:749 的位置）调用 `consys_dl_rom_patch()`
3. ops 结构体里加 `.consys_ic_set_dl_rom_patch_flag`
4. 同时让 WMT 的 multi-patch 路径不再执行（`OPT_DISABLE_ROM_PATCH_DWN` 或把 `patch_num` 置 0）
5. 用户态：`a3wcn` 实现 `srh_rom_patch` 应答（`WMT_IOCTL_SET_ROM_PATCH_INFO`，带 `type` 字段）

> **风险提示**：MT6771 的平台文件没有这套钩子，说明原厂这条芯片走的就是 multi-patch 路径。
> 走 ROM 路径属于**偏离原厂设计**的尝试，依据只有"头格式更吻合"这一点，不是强证据。
> 若下面几条强证据路径（见第 11 节）有进展，应优先走那些。

---

## 7. 原厂二进制逆向结论（`/workspace/test/android/extracted/bin/wmt_launcher`）

| 发现 | 说明 |
|---|---|
| `srh_patch` **和** `srh_rom_patch` | 两套询问，内核侧对应 `wmt_ctrl_get_patch_info` / `wmt_ctrl_get_rom_patch_info` |
| `WMT_IOCTL_SET_PATCH_INFO` → `{seq, addRess[4], patchName[256]}` | 与 `a3wcn` **完全一致** ✅ |
| `WMT_IOCTL_SET_ROM_PATCH_INFO` → `{type, addRess[4], patchName[256]}` | **未实现** ❌ |
| `patch info:0x%02x ×8` / `read patch info ×4` | 日志输出格式，非结构差异 |
| `/system/vendor/firmware/WMT.cfg` | 我们的 `/lib/firmware/WMT_SOC.cfg` 内容与原厂逐字节相同 ✅ |

---

## 8. 代码中所有可回退的实验开关

文件：`kernel/6.18/connectivity/wmt_drv/common_main/core/wmt_ic_soc.c`

| 开关 | 当前值 | 作用 |
|---|---|---|
| `A3_ROMV4_HDR_LEN` | **1** | 芯片 `0x0788` 用 50 字节头长（**必须保持 1**）|
| `A3_HOLD_DOWNLOAD_WINDOW` | 0 | 1=非末片末片用 flag 0x2 保持下载窗口 |
| `A3_PATCH_BEST_EFFORT` | 1 | 第 2 片失败不中断上电 |
| `A3_RESET_BEST_EFFORT` | 1 | `init_table_3` 失败不中断上电 |
| `A3_PER_PATCH_RESET` | **0** | 1=每补丁后 reset（**已实测失败，勿开**）|
| `A3_PATCH_SETTLE_MS` | 150 | 补丁后静默时长 |
| `A3_STP_RESYNC_AFTER_PATCH` | 1 | 补丁后 flush STP 上下文（与 per-patch reset 互斥）|
| `A3_SKIP_PATCH_DOWNLOAD` | **0** | 1=跳过补丁（**诊断用，勿留 1**）|
| `A3_SKIP_MCUCLK_TABLE_4` | 1 | 跳过 `set_mcuclk_table_4` |

`wmt_drv/common_main/core/wmt_core.c`：`A3_SW_INIT_BEST_EFFORT` = 1

用户态（`Tools/a3wcn`）环境变量开关：

| 变量 | 作用 |
|---|---|
| `A3WCN_PATCH_ONLY=<名字片段>` | 只声明一个补丁 |
| `A3WCN_PATCH_SWAP_ADDR=1` | 交换两个补丁地址（默认关）|
| `A3WCN_PATCH_RAW_ADDR=1` | 地址低字节不清零（默认关）|
| `A3WCN_PATCH_ORDER=reverse` | **无效**（驱动按声明 seq 索引，与列表顺序无关）|

---

## 9. 测试环境备忘

- 设备：OPPO A3，内核/用户态通过内核包 + `a3-wifi-userspace` 包安装
- **每次实验必须重启**：驱动把补丁表保存在内核态，同一次开机内多次 bringup 会复用上一次的
  `patch_num`/地址，导致实验无效（已因此白跑两轮）
- 实验前先 `systemctl disable --now a3-wifi.service`，避免服务抢先执行 bringup
- **连续推送会互相取消** CI（`cancel-in-progress`）；推送后应等最新一次运行结束
- git 推送经常超时：`git config http.version HTTP/1.1` 后可通，必要时 5~10 次重试
- dmesg 环形缓冲会被超时日志刷掉，早期日志用 `journalctl -k -b 0` 取

常用测试命令：

```sh
dmesg -C
timeout 200 a3wcn bringup -t 150s > /tmp/b.log 2>&1; echo "exit=$?"
journalctl -k -b 0 --no-pager | grep -iE "ROMv4 header|patch dwn|init_table_3|set_chipid|chunk after STP resync" | tail -14
busybox devmem 0x18070160 32     # cpupcr
busybox devmem 0x180f0000 32     # WCIR
ip link show wlan0
```

---

## 10. 关键代码位置

| 内容 | 位置 |
|---|---|
| ROM patch 下载（multi）| `connectivity/wmt_drv/common_main/core/wmt_ic_soc.c` → `mtk_wcn_soc_normal_patch_dwn()` |
| ROM patch 下载（ROM 路径）| 同文件 → `mtk_wcn_soc_rom_patch_dwn()` |
| 上电主流程 | 同文件 → `mtk_wcn_soc_sw_init()` |
| 补丁信息提交给驱动 | `wmt_drv/common_main/core/wmt_ctrl.c:601` → `wmt_ctrl_get_patch_info()` |
| ROM 补丁信息 | 同文件 → `wmt_ctrl_get_rom_patch_info()` |
| CONSYS 上电控制（SPM）| `platform/mt6771.c` → `consys_hw_power_ctrl()` |
| 用户态 patch 提交 | `Tools/a3wcn/main.go` → `servePatch()` |
| 用户态 patch 解析 | `Tools/a3wcn/wmt/wmt.go` → `LoadPatchSet()` / `TargetAddress()` |

---

## 11. 下一步的优先级（按证据强度排序）

### 11.1 强证据：拿到一份可用系统的对照 trace

Winkmoon 的 android10 内核是**已知能起 WiFi** 的。有任何一条它的运行日志
（哪怕只有 patch 下载完成到 `WIFI_START` 之间那几十行），就能立刻定位分歧点：

- 它 patch 下载完成后，第一条 WMT 命令是什么、是否被应答
- MCU 的 `cpupcr` 落在哪
- 是否有额外的 STP 模式切换 / 延时 / 特殊命令

用户反馈"压根没日志"，所以这条当前不可用。

### 11.2 中等证据：补丁代码在等什么

现状是"MCU 活着但不服务 WMT"。可能的机制（都还没验证）：

- 补丁代码自身的 WMT/STP 任务未初始化，需要某个握手命令才能启动
- `1_0`（P patch，落 0x98000）没有真正落到可执行区，导致跳进去后任务没起来
- 需要 host 主动重新协商 STP（我们的 `flush_context` 只清了主机侧）

### 11.3 弱证据：走 ROM patch 路径

见第 6 节，需要补一整套平台钩子，且偏离原厂设计。

### 不建议再做

- 继续调补丁地址/头长/flag（第 4 节已全部覆盖）
- 试图绕过补丁直接驱动 WLAN（WLAN 固件加载同样需要 MCU 应答，用户已确认不可行）

---

## 12. 更正：50 字节头长的结论应被推翻（2026-12-05 补记）

本文第 2、5 节把 `A3_ROMV4_HDR_LEN=1`（50 字节头长）记为"已验证正确"。复核后这个结论**站不住**，
应以 `docs/WIFI_COMPLETE_SEQUENCE_AND_FIX.md` 的 stock 对齐结论为准（30 字节）。

理由：

1. 当时引用的旧移植记录**只引了他早期 `strip=50` 的段落**，而那段代码的**最终结论同样是 30**：

   ```
   [A3] 28 + 2 = 30 for 0x0788 - three sources agree, byte for byte.
   ... with 30 our payload starts
       00 00 00 00 00 00 00 00 3a 6f a8 bc 54 80 00 ff 50 04 7f ff  then 96 00 50 60
   which is exactly what the reference port read back from the MCU at 0xf0078000
   (+00 = 0, +04 = 0, +08 = 0xbca86f3a, +0c = 0xff008054, +10 = 0xff7f0450, +14 = 0x60500096)
   ```

2. stock android10 的 `mt6771.c` 同时设了 `OPT_NORMAL_PATCH_DWN_2` 和 `OPT_PATCH_CHECKSUM`，
   对应 `sizeof(WMT_PATCH) + BCNT_PATCH_BUF_CHECKSUM` = **30**，与参考移植读回的数据一致。

3. 实测也不支持"50 才能下完"：当前 `A3_ROMV4_HDR_LEN=0`（30 字节）的构建里，
   两片补丁同样都能下完（`frag(315, 92)` + `frag(230, 304)` 均 ok）。

**结论**：头长 30。本文第 4 节表格里"头长 50 = 正确"一行作废；
`A3_ROMV4_HDR_LEN` 应保持 **0**。

> 教训：引用旧记录时要看它的**最终结论**，不能只取与自己假设一致的段落。

---

## 13. 决定性证据：MCU 在补丁应用后 **core dump**（2026-12-05 补记，run #782 日志）

之前一直把 `cpupcr = 0x1170` 当作"ROM 空闲循环"。解码 STP 重同步后抓到的固件文本后，
真相是 **MCU 崩溃并进入 core dump**：

```
;;[CONNSYS]core dump start ..
, id=0x0 WMT , isr=0x0, irq=0xC, lr=0x9D954, sp=0x2097590, {isr_t=0}{asr_t=22833}
{sched_trace* [idx=6,sched_t=0x0,sched_s=2224] [idx=7,sched_t=...] }
```

随后主机侧联动：

```
[STP] stp_do_tx_timeout: **STP NoAck trigger firmware assert**
[WMT-CORE] wmt_core_set_coredump_state: set coredump state(2)
[WMT-CONSYS-HW] force_trigger_assert_debug_pin: ...
[STP] mtk_wcn_stp_coredump_start_ctrl: set f/w assert (1)
[STP] mtk_wcn_stp_assert_timeout_handle: EMI assert flag was set. To do coredump.
[wlan] glResetCallback: Whole chip reset start!
```

### 解读

| 字段 | 含义 |
|---|---|
| `;;[CONNSYS]core dump start` | 固件自己被触发 core dump（崩溃） |
| `lr=0x9D954` | 返回地址落在补丁 **1_0** 的区间（0x98000 + 0x5954）→ 崩溃发生在 1_0 的代码里 |
| `id=0x0 WMT , irq=0xC` | 一个 WMT 相关的异常/中断（id 0） |
| `cpupcr = 0x1170` | 崩溃处理循环，**不是** ROM 空闲 |

### 结论

**卡点性质改变了**：不是"主机命令顺序不对"，而是**打了补丁的固件自己崩了**。
主机侧无论怎么调整 reset/set_chipid/mcuclk 顺序都无法修复固件的崩溃。

崩溃点稳定出现在 `lr=0x9D954`（1_0 区内偏移 0x5954），且 `EVA=0xAE1AA`、`ITYPE=0x3`（取指异常）
在早期 50 字节头长的构建里也出现过——**两种头长都崩在同一处相邻位置**。

### 因此剩下的只有两类可能

1. **补丁内容/摆放不对**：1_0（P patch，落 0x98000）在 MCU 看来不是它期望的东西，
   或 1_1 期望在别处找到 1_0 的代码。
2. **固件前置条件不满足**：补丁代码启动时检查某项环境（时钟/EMI/PMIC/版本握手）失败并主动断言。

主机侧已知全部对齐 stock（30 字节头长、命令序列、ROM 版本、地址传递），
所以继续在主机侧调参的收益已经耗尽。

### 下一步建议（按可行性）

1. 拿到**任意一次 `;;[CONNSYS]core dump start` 之前**完整的主机命令序列 —— 目前 STP 日志能给出
   tx_seq 和最后一帧（本次为 `01 10 03 00` = WMT cmd 0x10，osc type），
   可以据此逐个跳过命令，定位是"哪条命令让补丁代码崩"。
2. 用 `mtk_wcn_stp_coredump_start_ctrl` / EMI coredump 机制把固件的 core dump 内容读出来
   （驱动已有该机制，`EMI assert flag was set. To do coredump.` 已打印），
   里面通常包含断言点/寄存器快照。
3. 若上述都不可行，只能回到"取得一份可用系统的对照日志"这一条强证据路径。

---

## 14. 固件断言的完整文本（2026-12-05，分解决定性证据）

从 EMI core dump（索引头在 `0xbfc80000`，指向数据 `MCU 0xF0088400` → **AP `0xbfc88400`**）中
读出的完整断言行：

```
<ASSERT> patch/sys_patch_bin_t.c 2371 - H, 0x0, 0x0, 0x0, Dump=50 , rc=*
```

随后是本项目早已收集到的崩溃上下文：

```
, id=0x0 WMT , isr=0x0, irq=0xC, lr=0x9D954, sp=0x2097590
{isr_t=0}{asr_t=22833}
{sched_trace* [idx=6,sched_t=0x0,sched_s=2224][idx=7,sched_t=0x0,sched_s=2228][idx=8,...]}
```

以及固件各任务状态寄存器（全部相同）：

```
{WMT_ST=0x43415453}{BT_ST=0x43415453}{WIFI_ST=0x43415453}
{FM_ST=0x43415453}{GPS_ST=0x43415453}{FLP_ST=0x43415453}{CUR_TASK=0}{assert_type=5}
```

### 判读

| 字段 | 含义 |
|---|---|
| `patch/sys_patch_bin_t.c` | 断言在**补丁代码自身的"补丁二进制解析"模块**里 |
| `2371` | 该文件第 2371 行 |
| `H, 0x0, 0x0, 0x0` | 一个标记 + **三个本应非 0 的字段读成了 0** |
| `Dump=50` | dump 长度 50 |
| `rc=*` | 返回码未初始化 |
| `lr=0x9D954` | 位于补丁 **1_0** 区间（0x98000 + 0x5954） |

### 结论（这是全项目最硬的一条证据）

**1_1 里的解析器在安装 1_0 时，读不到 1_0 应该携带的头部字段（地址/类型/CRC），
拿到 0，于是在 `sys_patch_bin_t.c:2371` 断言。**

而当前实现对 1_0 也按 30 字节剥离头部：

| 偏移 | 内容 | 解析器是否需要 |
|---|---|---|
| 0..15 | 日期 | 否 |
| 16..19 | 平台 "1803" | 否 |
| 20..23 | HwVer/SwVer | 可能 |
| **24..27** | **u4PatchAddr**（1_0 = `22 80 09 00`）| **是** |
| **28..31** | **u4PatchType** | **是** |
| **32..47** | **u4CRC[4]** | **是** |
| 48..49 | 校验和 | 是 |
| 50.. | 正文 | — |

### 下一步实验（待做）

给 P 补丁（`index == 1`，即 1_0）**保留头部**，1_1（`index == 0`）保持 30：

| 方案 | payload 起点 | 保留内容 |
|---|---|---|
| **A（优先）** | `file[24]` | addr + type + CRC + 校验和 |
| B | `file[28]` | type + CRC + 校验和 |
| C | `file[0]` | 完整文件（需处理 5 字节命令头的缓冲预留）|

实现位置：`mtk_wcn_soc_patch_dwn(index)` 的头部剥离段，按 index 取不同 hdrLen。

---

## 15. 最新状态：固件崩溃已修复，MCU 恢复应答（2026-12-05 17:28，run #782+ 之后）

> **本节取代第 2、13、14 节的"卡点"描述**。第 13/14 节记录的是**已解决**的问题，保留作为依据。

### 15.1 已解决：固件在补丁应用后崩溃

**修复**：`mtk_wcn_soc_patch_dwn(index)` 里对 **P 补丁（index > 0，即 1_0）保留头部**，
payload 从 `file[24]` 开始（`A3_PPATCH_HDR_LEN = 24`），而 ROM 补丁（index 0，1_1）仍按 30 字节剥离。

**依据**：EMI core dump 里读出的断言

```
<ASSERT> patch/sys_patch_bin_t.c 2371 - H, 0x0, 0x0, 0x0, Dump=50 , rc=*
```

`sys_patch_bin_t.c` 是补丁代码里"解析并安装补丁二进制"的模块，`lr=0x9D954` 指向 1_0 区间。
它需要的 `u4PatchAddr`(24..27) / `u4PatchType`(28..31) / `u4CRC[4]`(32..47) / 校验和(48..49)
被 30 字节剥离全部丢掉 → 读到 0 → 断言。

**验证（实测对比）**：

| 指标 | 修复前 | 修复后 |
|---|---|---|
| 固件断言 `sys_patch_bin_t.c:2371` | 有 | **无** |
| 固件 core dump | 有 | **无** |
| `mtk_wcn_stp_assert_flow_get()` | 1 | **0** |
| STP TX 超时次数 | 多次 | **0** |
| `cpupcr` | `0x1170`（崩溃循环）| `0` |
| MCU 应答 WMT | **否** | **是** |

修复后的 STP 报文（每条命令都有回执）：

```
Tx 01 07 01 00 04          → Rx 02 07 01 00 00        WMT reset      ✅
Tx 01 10 03 00 0d 00 00    → Rx 02 10 01 00 00        osc type       ✅
Tx 01 02 04 00 10 03 e7 0e → Rx 02 02 01 00 00        set table      ✅
Tx 01 14 01 00 01          → ...
```

### 15.2 当前卡点：RF 校准超时

```
mtk_wcn_soc_do_calibration(4343): do calibration failed (-1)
mtk_wcn_soc_calibration(4395): calibration_table fail(-1)
mtk_wcn_soc_sw_init(1674): calibration failed
→ wmt_core_stp_init fail:-9 → WIFI turn on fail
```

**已按旧移植先例跳过**：`A3_SKIP_RF_CALIBRATION = 1`（`sw_init` 第 7 步）。

理由：校准需要 RF 前端按原厂方式供电/供时钟，本移植的 PMIC / clkbuf 层是空实现；
WLAN 固件加载与 probe 不依赖校准值。旧移植同样带这个开关。

### 15.3 当前完整开关表（`wmt_ic_soc.c` / `wmt_core.c`）

| 开关 | 值 | 状态说明 |
|---|---|---|
| `A3_PPATCH_HDR_LEN` | **24** | **本次关键修复**：P 补丁保留头部。设 0 回退统一剥离 |
| `A3_ROMV4_HDR_LEN` | **0** | 已废弃（50 字节结论被推翻，见第 12 节）|
| `A3_SKIP_MCUCLK_TABLE_4` | 1 | 跳过 `set_mcuclk_table_4` |
| `A3_SKIP_SET_CHIPID` | 1 | 跳过 `set_chipid_script` |
| `A3_SKIP_RF_CALIBRATION` | **1** | **本轮新增**：跳过 RF 校准 |
| `A3_PATCH_SETTLE_MS` | 0 | 自造延时，已关 |
| `A3_PER_PATCH_RESET` | 0 | 每补丁 reset，**已实测失败，勿开** |
| `A3_PATCH_BEST_EFFORT` | 0 | 关闭（曾掩盖失败）|
| `A3_RESET_BEST_EFFORT` | 0 | 关闭 |
| `A3_STP_RESYNC_AFTER_PATCH` | 0 | 关闭（flush 会打乱 seq）|
| `A3_HOLD_DOWNLOAD_WINDOW` | 0 | 关闭 |
| `A3_SKIP_PATCH_DOWNLOAD` | 0 | 仅诊断用，**勿留 1** |
| `A3_SW_INIT_BEST_EFFORT`（wmt_core.c）| 0 | 关闭 |

### 15.4 接下来的路径（按 `sw_init` 顺序）

```
✅ patch dwn（1_1 @30 字节 / 1_0 @24 字节头部）
✅ WMT reset（init_table_3）
⏭ set_mcuclk_table_4（跳过）
⏭ set_chipid（跳过）
✅ 后续 table 命令（已被应答）
⏭ RF 校准（跳过）
→ sw_init 返回 0 → WMT_STP_CONF_RDY
→ WIFI_write("1") → wmt func_on(WIFI)
→ wlanAdapterStart() → request_firmware("WIFI_RAM_CODE_6759")   ← 目标
→ wlan0 出现
```

若跳过校准后仍有步骤失败，它会在 dmesg 里自己报出来（现在 MCU 会应答，失败点都是真实的）。

### 15.5 排查工具（保留）

固件 core dump 读取方法（已验证可用）：

```sh
# 索引头在 AP 0xbfc80000：+0x14 = 数据所在的 MCU 地址，+0x18 = 长度
for off in $(seq 0 4 256); do busybox devmem $((0xbfc80000+off)) 32; done

# 数据区 = MCU 0xF0088400 → AP 0xbfc88400（MCU 0xf0000000 ↔ AP 0xbfc00000）
for off in $(seq 0 4 512); do busybox devmem $((0xbfc88400+off)) 32; done
```

把 u32 小端解成字节即可看到 `<ASSERT> ...` 全文。
**注意**：`dd | od -tc | grep -oE '[ -~]{6,}'` 抓不到——`od -tc` 在字节间插空格，应改用 devmem 循环。

---

## 16. 进展续：`sw_init` 已全部通过，卡在 `wmt_func_wifi_on` 的 WLAN probe 回调（2026-12-05 17:44，run #787）

### 16.1 已经走通的部分

跳过 RF 校准后，`sw_init` **完整跑完**（coex、co-clock 全部执行）：

```
104.92  skipping set_mcuclk_table_4
104.92  A3_SKIP_SET_CHIPID=1: skipping set_chipid_script
104.92  bt_tssi_from_wifi=3, bt_tssi_target=3815
104.94  A3_SKIP_RF_CALIBRATION=1: skipping RF calibration
104.95  coex_config_* （一批）
104.98  co-clock enabled.
104.98  [HIF-SDIO] wmt_func_ctrl: OPID(3) type(3) start     ← func_on(WIFI)
```

**注意**：`sw_init` 里原本会 `return -9` 的校准步骤已经跳过，所以这次是第一次真正进入
`wmt_func_wifi_on()`。

### 16.2 当前卡点（明确的主机侧 bug）

```
105.01  wifi_irq is not available
105.01  [WMT-FUNC][E] wmt_func_wifi_on(805): WMT-FUNC: null pointer mtk_wcn_wlan_probe
105.02  [WMT-CORE][E] opfunc_wlan_probe(3521): WMT-CORE: type(0x3) function on failed, ret(-2)
```

`mtk_wcn_wlan_probe` 是 WMT 与 WLAN 驱动之间的回调，由 **AHB 平台驱动**在 probe 时注册：

```
ahb.c: HifAhbPltmProbe()  →  rWmtCb.wlan_probe_cb = HifAhbProbe;
                          →  mtk_wcn_wmt_wlan_reg(&rWmtCb);
```

它没被调用，因为**编进来的是 SDIO HIF，不是 AHB HIF**。

### 16.3 根因：WLAN 驱动的 HIF 选择条件只匹配带引号的值

`wlan_drv_gen3/Makefile`:

```makefile
ifneq ($(filter "CONSYS_6797" "CONSYS_6759" "CONSYS_6758" "CONSYS_6775" "CONSYS_6771", $(CONFIG_MTK_COMBO_CHIP)),)
WLAN_CHIP_ID=MT6631     ← 选 AHB HIF
else
WLAN_CHIP_ID=MT6630     ← 选 SDIO HIF
endif
```

过滤器里的模式**带引号**，`$(CONFIG_MTK_COMBO_CHIP)` 的引号形态一旦不匹配就落到 else。

**实测证据**（构建日志）：编了 `hif/sdio/arm.o`、`hif/sdio/sdio.o`，
`ahb_sdioLike` **一次都没有**。

### 16.4 修复（`1fe9ce3`）

过滤条件同时接受带引号和不带引号的写法：

```makefile
ifneq ($(filter "CONSYS_6797" ... "CONSYS_6771" \
                CONSYS_6797 ... CONSYS_6771, $(CONFIG_MTK_COMBO_CHIP)),)
```

切到 AHB 后 `PLAT_DIR` 仍为空（`CONFIG_MTK_PLATFORM` 未导出），
所以刻意排除的 `plat_priv.c`（厂商 CPU/EMI API）不会被拉进来。

### 16.5 验证方法（构建层）

CI 构建日志里应该出现 `hif/ahb_sdioLike/ahb.o`，且 `hif/sdio` 不再出现：

```sh
grep -c ahb_sdioLike <kernel-job-log>
grep -c 'hif/sdio'    <kernel-job-log>
```

### 16.6 设备侧预期

刷入后的日志应出现：

```
[wlan] glRegisterBus: ... (AHB)
HifAhbPltmProbe                      ← 回调注册
→ wmt_func_wifi_on 不再报 null pointer
→ wlanAdapterStart() → request_firmware("WIFI_RAM_CODE_6759")
→ wlan0
```

如果 `HifAhbPltmProbe` 仍不出现，下一处要查的是 `platform_driver_register(&MtkAhbPltmDriver)`
是否执行（它在 `glRegisterBus()` 里，`ahb.c:219`）、以及 DT 的 `wifi@180f0000`
（`compatible = "mediatek,wifi"`，已确认与 `apwifi_of_ids` 匹配）。

---

## 17. 进展续：`wlanAdapterStart` 已执行，WLAN HIF 活了（2026-12-05 18:00，run #789）

### 17.1 修好 AHB HIF 之后的变化

| 指标 | #787（SDIO HIF）| #789（AHB HIF）|
|---|---|---|
| `HifAhbPltmProbe` | 无 | 有（AHB 平台驱动绑定）|
| `null pointer mtk_wcn_wlan_probe` | 有 | **消失** |
| `wlanAdapterStart` | 从未执行 | **执行** |
| `MCR_WCIR`(0x180f0000) | `0x00000000` | **`0x10000804`**（WLAN 块活了）|
| `wlan0` | 无 | 无（还差最后一步）|

**构建层证据**：`#789` 的 kernel 日志编了
`hif/ahb_sdioLike/{arm,ahb,sdio_bus_driver,ahb_cqdma}.o`，`hif/sdio` 为 0。

### 17.2 当前卡点：ROM 的 driver-own 握手

```
[wlan] wlanAdapterStart:(INIT ERROR) nicpmSetDriverOwn() failed!
```

`nicpmSetDriverOwn()`（`nic/nic_pwr_mgt.c:167`）的实现：

```c
#define MCR_WHLPCR              0x0004      /* AP 0x180f0004 */
#define WHLPCR_FW_OWN_REQ_SET   BIT(8)
...
while (1) {
    HAL_MCR_RD(prAdapter, MCR_WHLPCR, &u4RegValue);
    if (u4RegValue & WHLPCR_FW_OWN_REQ_SET) { ... break; }   /* 拿到 driver own */
    else if (超时/总线错误/NoAck)  { 失败 }
}
```

寄存器偏移与头文件一致（gen3 系列统一用 `include/nic/mt6630_reg.h`，原厂同样如此），
所以不是偏移写错，而是 **WHLPCR 的 own 位没有按预期变化**。

### 17.3 需要的现场数据

```sh
# WLAN HIF 寄存器窗口
for off in 0 4 8 c 10 14 18 1c 20 24; do
  printf "0x180f00%02x = " $off; busybox devmem $((0x180f0000+off)) 32
done
# CONSYS 侧
busybox devmem 0x18070000 32
busybox devmem 0x1000632c 32
```

判读：

| 观察 | 含义 |
|---|---|
| WHLPCR(0x180f0004) bit8 始终 0 且其它位也全 0 | WLAN 块的时钟/电源没开（需要在 CONSYS 侧补 WLAN 的 power/clock 位）|
| WHLPCR 有其它位在变但 bit8 不置 | ROM 在跑但 own 握手语义不对（查 MHCR/WFCR 相关位）|
| WCIR 的 bit 有变化 | WLAN 固件/ROM 状态机在推进 |

---

## 18. 根因定位：wifi 节点缺 `interrupts`（2026-12-05 18:30，对照 cosmo）

### 18.1 对照来源

`/workspace/test/cosmo-linux618`（同 SoC、WiFi 可用的主线移植）的板级 DTS：

`kernel/delta/arch/arm64/boot/dts/mediatek/mt6771-cosmo-communicator.dts`

```dts
wifi@180f0000 {
	compatible = "mediatek,wifi";
	reg = <0 0x180f0000 0 0x1100>,   /* WIFI-HIF */
	      <0 0x10212180 0 0x006c>,   /* CQDMA */
	      <0 0x10001000 0 0x1000>,   /* INFRACFG_AO */
	      <0 0x180e0000 0 0x0070>;   /* CONN remap config */
	interrupts = <GIC_SPI 290 IRQ_TYPE_LEVEL_LOW>,
	             <GIC_SPI 118 IRQ_TYPE_LEVEL_LOW>;
	clocks = <&infracfg CLK_INFRA_CQ_DMA>;
	clock-names = "wifi-dma";
	hardware-values = <0x00000788>, <0x000a5800>, <0x000a5800>;
};
```

### 18.2 我们的 DTB 缺什么

`Tools/fdt_merge.js` 本地跑在厂商 blob 上的输出：

```
wifi nvram    : /lib/firmware/WIFI_NVRAM
wifi dma clk  : wifi-dma index 78 -> 49 (CLK_IFR_CQ_DMA)
wifi hif      : interrupts 290/118        ← 本次新增
consys wiring : vcn18/28/33
```

- `reg` 已经是 4 段（无需改）
- **`interrupts` / `interrupt-parent` / `hardware-values` 之前完全缺失**

### 18.3 为什么这就是当前卡点

AHB 驱动从该节点取**两个**中断（`ahb.c`）：

```c
irq_id     = irq_of_parse_and_map(node, 0);   /* HIF */
dma_irq_id = irq_of_parse_and_map(node, 1);   /* DMA */
```

没有 `interrupts` → 取不到 → `request_irq` 失败 → WLAN 中断无人处理。

而设备上的寄存器现场正好对应：

```
WHISR = 0x1E00  (bits 9..12，全在 WHISR_D2H_SW_INT = BITS(8,31))
WHIER = 0x1E00  (已使能，但没人服务)
WHLPCR = 0x00000000  (bit8 WHLPCR_IS_DRIVER_OWN 未置 → 固件仍持有)
WHCR = 0xA07F0000    (HIF 控制已编程，说明不是没初始化)
```

固件发来的 D2H 软件中断无人读 → 固件不交还所有权 → `nicpmSetDriverOwn()` 一直等到超时。

### 18.4 修复（`Tools/fdt_merge.js` 新增 `wireWifiHif`）

| 属性 | 值 |
|---|---|
| `interrupts` | `GIC_SPI 290 LEVEL_LOW`, `GIC_SPI 118 LEVEL_LOW` |
| `interrupt-parent` | 从树里找 `arm,gic-v3` 节点的 phandle |
| `hardware-values` | `0x0788`, `0xa5800`, `0xa5800` |
| `reg` | 仅当基线不足 4 段时才安装 cosmo 的 4 段 |

保留 `NO_CONSYS_WIRING=1` 的跳过语义（A/B 参考树用）。

### 18.5 只改 DTB，内核不变

这次改动**只影响 `/boot/a3.dtb`**，内核 Image 与上一版相同（`#789` 的代码）。
所以可以只替换 DTB，不必整包重刷：

```sh
# 新 bundle 里的 boot/a3.dtb
cp /boot/a3.dtb /root/a3.dtb.bak
cp <新包>/boot/a3.dtb /boot/a3.dtb
sync && reboot
```

### 18.6 预期

| 观察 | 含义 |
|---|---|
| `HifAhbPltmProbe` 之后出现 IRQ 申请成功 / `HifAhbISR` | 中断通了 |
| `nicpmSetDriverOwn()` 成功（不再报 INIT ERROR）| **driver-own 握手通过** |
| `request_firmware` / `WIFI_RAM_CODE_6759` | 开始下载 WLAN 固件 |
| `wlan0` | 目标达成 |

---

## 19. `request_irq` 返回 -EINVAL 的原因与修复（2026-12-05 18:22，run #792）

### 19.1 现场

DTB 里 `interrupts` 已经正确（`od` 验证）：

```
00 00 00 00  00 00 01 22  00 00 00 08     GIC_SPI 290 + IRQ_TYPE_LEVEL_LOW
00 00 00 00  00 00 00 76  00 00 00 08     GIC_SPI 118 + IRQ_TYPE_LEVEL_LOW
```

WLAN 驱动走到申请中断这一步：

```
[wlan] glSetHifInfo: HifRegPhyBase = 0x180f0000
[wlan] glBusSetIrq: Failed to request irq 44! (rc -22, flags 0x8)
[wlan] wlanProbe: Set IRQ error → wlanProbe failed
```

`-22` = `-EINVAL`。在 `__setup_irq()` 里对应 `!irq_settings_can_request(desc)`
（即该 IRQ 带 `IRQ_NOREQUEST`：映射存在但背后没有可服务的中断控制器动作）。

### 19.2 原因

`Tools/fdt_merge.js` 之前把 `interrupt-parent` 写成"树里第一个 `arm,gic-v3` 节点"的 phandle。
`irq_of_parse_and_map()` 因此走了一个**不能服务该线**的 domain：
能拿到号（44），但 `request_irq` 直接 -EINVAL。

### 19.3 修复

不再自己挑 GIC 节点：

- 如果 `consys@18070000` 有 `interrupt-parent` → **照抄它的 phandle**（consys 的中断是能用的）
- 否则**不写**该属性，让它像 consys 一样从根节点继承

合并输出：

```
wifi hif      : interrupts 290/118, parent inherited from root
```

### 19.4 注意：测试脚本里的 DTB 检查写错了

`grep -o 'interrupts' /sys/firmware/devicetree/base/wifi@180f0000/interrupts` 对二进制属性无效，
会误报"缺 interrupts"。正确检查方式是 `od`：

```sh
od -An -tx1 /sys/firmware/devicetree/base/wifi@180f0000/interrupts
test -e /sys/firmware/devicetree/base/wifi@180f0000/interrupt-parent && echo "有 parent" || echo "继承 root"
```

### 19.5 只改 DTB

`fdt_merge.js` 的改动只影响 `/boot/a3.dtb`，内核与 `baa0e5f`（含 rc 打印）相同。

### 19.6 预期

| 观察 | 含义 |
|---|---|
| `Failed to request irq` 消失 | 中断申请成功 |
| `HifAhbISR` / `DRIVER OWN` 出现 | 中断在服务，driver-own 推进 |
| `nicpmSetDriverOwn` 通过 | 握手成功 |
| `request_firmware` / `WIFI_RAM_CODE_6759` | 开始下载 WLAN 固件 |
| `wlan0` | 目标 |

若仍是 -EINVAL，则下一处要查的是 hwirq 290 在 mt6771 上是否真的属于 GIC（而需要
`mtk-gic-extend` / `sysirq` 之类的转发），而不是普通 SPI。

---

## 20. WLAN 子块阶段：driver-own 卡点的完整排查（2026-12-05）

### 20.1 已经走到的位置

```
✅ CONSYS 上电 / ROM patch / WMT 初始化（reset、tables、coex、co-clock）
✅ AHB HIF 平台驱动绑定（HifAhbPltmProbe）
✅ HIF 中断注册成功（irq 44 = GIC_SPI 290）
✅ WLAN net_device 创建、HifRegPhyBase=0x180f0000
✅ VCN33_WIFI 供电真的打开（a3: vcn33_wifi on=1）
❌ nicpmSetDriverOwn()：轮询 WHLPCR bit8 约 510 次仍拿不到
```

失败瞬间的寄存器快照（驱动内部打印，未受卸载影响）：

```
WCIR  = 0x00100788    CHIP_ID 0x0788 ✅  POR_INDICATOR ✅  WLAN_READY(bit21)=0
WHLPCR= 0x00000000
WHCR  = 0x00000000
WHISR = 0x00000000
WASR  = 0x00000000
```

### 20.2 已排除（都有实测依据，勿重复）

| 假设 | 排除依据 |
|---|---|
| **WLAN_READY=0 是卡点** | ❌ **误判**：`wlan_lib.c:627` "Waiting for Ready bit.." 是 `wlanAdapterStart` **第 5 步**，即**固件下载之后**才等待。driver-own 阶段为 0 属正常 |
| **缺 WF_OWN 中断** | 中断已注册（`irq 44`），`WHISR` 全 0 说明固件没发任何消息 |
| **VCN33 供电没开** | `a3: vcn33_wifi on=1` |
| **VCN18 没开** | 主线是 `MT6358_REG_FIXED`（无 SW 使能位），且 CONSYS 明显有电（ROM 在跑、`cpupcr=0x1BE0`）|
| **CONN bus protect 未释放** | `conn prot before/after = 0x001f9098`，bit13/14 从未置位 |
| **WiFi PALDO 未打开** | 已补（`a3: wifi paldo on=1 (3.3V)`），但**参照移植里该函数同样是 `#if 0` 且其 WiFi 可用** → 非必要条件 |
| **CQDMA 门控** | 已补 `infra_cqdma` 门控（`infracfg_ao+0xa4` bit27）|
| **AHB HIF 没编进来** | 构建日志确认编了 `hif/ahb_sdioLike/{ahb,arm,sdio_bus_driver,ahb_cqdma}.o` |
| **A-die chip id = 0** | 参照平台（mt6768）同样没有 `consys_ic_adie_chipid_detect` 钩子，非本项目特有问题 |

### 20.3 当前最强线索：STP 在 WLAN func on 之前**未就绪**

`#800` 日志里 `wlanProbe` 之前紧邻的三行：

```
72.324 [STP] mtk_wcn_stp_psm_enable: STP Not Ready, Dont do Sleep/Wakeup
72.327 [HIF-SDIO] mtk_wcn_wmt_func_ctrl: OPID(3) type(3) start     ← WIFI func on
72.346 [WMT-FUNC] wmt_func_wifi_on: wmt wlan func on before wlan probe
```

`stp_core.c:1667` 的判定：

```c
if (mtk_wcn_stp_is_ready() && mtk_wcn_stp_is_enable() &&
    (btif_fullset_mode || uart_fullset_mode || sdio_mode))
```

即使 STP 模式已设 0x23（BTIF full），仍报未就绪 → 说明 `mtk_wcn_stp_is_ready()` 或
`is_enable()` 为假。**下一步要确认是哪一个为假、由谁置起**：
`mtk_wcn_stp_set_ready()` / `mtk_wcn_stp_set_enable()` 的调用时机（应在 `sw_init` 完成、
`WMT_CTRL_STP_CONF_RDY` 之后）。

### 20.4 参照移植（cosmo）的可信度说明

`/workspace/test/cosmo-linux618` 在同款 MT6771 上 WiFi 可用（`wlan0` 注册、`iw scan` 成功），
其 `session-log.md:1092` 记录：

> patches 1_1 (seq 1, 00 80 07 f0) 和 1_0 (seq 2, 00 80 09 00) 下载完成，
> `WIFI_RAM_CODE_6759` 运行，`wlan0` 注册，`iw dev wlan0 scan` 列出 10-14 个 BSS。

且其 `consys_hw_wifi_vcn33_ctrl()` 与本文档 20.2 所述一样是 `#if 0`，
说明**它没有依赖任何额外电源步骤**——差异只能出在 STP/WMT 的状态或 gen3 驱动版本。

---

## 21. 突破：driver-own 通过、固件下载完成（2026-12-05，#805）

### 21.1 关键修复：补上 STP ready 标志

`mtk_wcn_stp_psm_enable()` 要求三条件（`stp_core.c:1667`）：

```
is_ready() && is_enable() && (btif_fullset / uart_fullset / sdio)
```

- `is_enable()` 与 full 模式**一直是真的** —— 补丁阶段 545 个分片逐个 ACK 就是证明
- 唯一为假的是 **`is_ready()`**，而 `mtk_wcn_stp_ready()` 只能经
  `wmt_ctrl_stp_conf_ex(WMT_STP_CONF_RDY)` 到达，其唯一上游 `_wmt_soc_mode_ctrl()`
  被 `pda_dl_patch_flag` 挡住（MT6771 永不设置）

**修复**（`98510ba`）：在补丁阶段之后直接发 `WMT_STP_CONF_RDY`（纯主机侧标志，不向芯片发东西）。
开关 `A3_STP_SET_READY`。

### 21.2 效果：driver-own 通过、固件下载完成

```
[wlan]nicpmSetDriverOwn: DRIVER OWN, status=1 count=15          ← ✅ 15 次轮询即拿到
[wlan]nicInitializeAdapter: Chip ID[6771] Version[E1]
[wlan]nicTxInitialize: Init PID pool mach:64 size:512
[wlan]kalFirmwareOpen: Open FW image /lib/firmware/WIFI_RAM_CODE_6759 success
[wlan]wlanAdapterStart: FW download end                        ← ✅ 固件下载完成
```

对比 #800（同一阶段）：

| 指标 | #800 | #805 |
|---|---|---|
| `nicpmSetDriverOwn` | 轮询 510 次失败 | **15 次成功** |
| 固件下载 | 从未开始 | **完成** |

### 21.3 新卡点：固件下载完成但**不置 READY**，邮箱 0x2

```
[wlan]wlanAdapterStart: Waiting for Ready bit timeout, Device to Host MailBox 0x2
[wlan]glResetTrigger: ... FW Ver DEC[0.0] HEX[0.0], Driver Ver[0.0]
```

`WCIR = 0x1000F004`（READY 位仍未置）。

### 21.4 根因与修复：固件启动地址被丢弃

`wlanAdapterStart()` 从 DT 读取两个地址（`wlan_lib.c:568-576`）：

```c
of_property_read_u32_index(node, "hardware-values", 1, &u4FwLoadAddr);
of_property_read_u32_index(node, "hardware-values", 2, &u4FwStartAddr);
prRegInfo->u4LoadAddress = u4FwLoadAddr;
prRegInfo->u4StartAddress = u4FwStartAddr;
```

随后发送 Wi-Fi Start 命令时却是（`wlan_lib.c:619-623`）：

```c
#if CFG_OVERRIDE_FW_START_ADDRESS
	wlanConfigWifiFunc(prAdapter, TRUE, prRegInfo->u4StartAddress);
#else
	wlanConfigWifiFunc(prAdapter, FALSE, 0);      ← 读到的启动地址被丢弃
#endif
```

而 `config.h:591` 里 `CFG_OVERRIDE_FW_START_ADDRESS = 0` → 启动地址恒为 0，固件下载后**从不启动**。

DT 里 `hardware-values` 已经是 `<0x00000788>, <0x000a5800>, <0x000a5800>`
（HW code、FW 载入地址、**FW 启动地址**，取自 cosmo 的 MT6771 wifi 节点）。

**修复**：`CFG_OVERRIDE_FW_START_ADDRESS = 1`。

> 注：cosmo 文档里 "`WIFI_RAM_CODE_6759` 是给 4.4 host 代码编译的、`MT6631` 会改变固件下载命令布局"
> 这条警告**已排除**：我们的 `nic_init_cmd_event.h` 与参照树**完全一致**（186 行、内容相同）。

---

## 22. 新卡点：固件启动竞态 + 参考资料核对（2026-12-05 晚）

### 22.1 #805 与 #806：同一份代码，相反结果

| | #805 | #806 |
|---|---|---|
| `co-clock enabled` | 36.250 | 36.251 |
| `wlan func on before wlan probe` | 36.28 | 36.279 |
| `nicpmSetDriverOwn` | **count=15 → DRIVER OWN，适配器初始化、固件下载完成** | **count=514 → 超时** |

代码相同（`A3_STP_SET_READY=1`、`CFG_OVERRIDE_FW_START_ADDRESS=1`），相隔 30 ms，结果相反
→ **driver-own 是与 WLAN 侧自身启动的竞态**。

**修复**（`8e03fb9`）：`wmt_func_wifi_on()` 调用 probe 前加 `A3_WIFI_PROBE_SETTLE_MS = 200`
的稳定窗口，并打印该延时（便于从日志判断这次落在竞态哪一侧）。

### 22.2 参考资料核对：Winkmoon `3f7eaa1..2b9f136`

这批提交只改 2 个文件（+17/−6），实质内容三条，**我们树上均已具备**：

| 内容 | 状态 |
|---|---|
| `init_table_3` 移出 per-patch 循环（先下完所有补丁再 reset）| ✅ 已对齐，注释一致 |
| `consys_get_options()` 增加 `OPT_PATCH_CHECKSUM` | ✅ 已有 |
| PDA 路径注释 | 文案 |

前一个提交 `3f7eaa1` 的两点：

| 内容 | 我们的情况 |
|---|---|
| 加载 `WMT_SOC_<Project>.cfg`（OPPO 按项目号发布），缺失时回退 `WMT_SOC.cfg` | **设备上不存在项目号文件**：`/lib/firmware/WMT_SOC.cfg`（166 B）唯一 → 无需改动 |
| 末片补丁事件重试（3 × 20 ms，理由"最后一片会让固件写 patch 区，响应可能晚于正常 RX 窗口"）| ✅ 已有 `retry last patch evt` |

### 22.3 已最终排除的清单（累计）

补丁头长/地址/flag、每补丁 reset、STP flush、settle 旧值、`set_mcuclk_table_4`、
`set_chipid`、RF 校准、AHB HIF 未编译、HIF 中断、VCN33 供电、VCN18（REG_FIXED）、
CONN bus protect、WiFi PALDO（参照树同为 `#if 0`）、A-die chip id（参照平台同样无钩子）、
固件下载命令布局（`nic_init_cmd_event.h` 两树一致）、项目号 WMT 配置（设备无该项目文件）。

### 22.4 当前唯一未验证项

`8e03fb9` 的 200 ms 稳定窗口是否足以让 driver-own 稳定成功。若仍偶发失败，下一步是把
`nicpmSetDriverOwn` 的失败改成**重试整个探测**（而不是单次 516 ms 轮询）。

---

## 23. 更正：vendor 分区**确实**带项目号 WMT 配置（2026-12-05）

### 23.1 我上一轮的错误

我只看当前根文件系统（`/lib/firmware/WMT_SOC.cfg` 唯一）就下了"不存在项目号配置"的结论。
实际应看**原厂 vendor 分区镜像** `/workspace/test/android/vendor.img`。

### 23.2 实测：vendor 分区 `/firmware/` 里有整套项目号配置

```
WMT_SOC.cfg            166 B   （通用，与我们部署的逐字节相同）
WMT_SOC_17061.cfg      145 B
WMT_SOC_17174.cfg      145 B
WMT_SOC_17175.cfg      145 B
WMT_SOC_17197.cfg      157 B
WMT_SOC_17331.cfg      144 B
WMT_SOC_18011.cfg      145 B
WMT_SOC_18311.cfg      145 B
WMT_SOC_18611.cfg      145 B
WMT_SOC_19531.cfg      190 B
```

内容差异**只在 coex / tssi / 天线交换**三类字段：

| 字段 | 通用 | 项目文件差异 |
|---|---|---|
| `coex_wmt_ext_component` | 无 | 0 或 1 |
| `bt_tssi_from_wifi` | 3 | 17197 为 7 |
| `bt_tssi_target` | 3815 | 17175 为 3791 |
| `wifi_ant_swap_mode` / `wifi_main_ant_polarity` | 0 / 0 | **仅 19531 为 1 / 1** |

### 23.3 本机项目号与结论

`vendor.img` 中 `ro.separate.soft` 附近出现的值为 **18539** 与 **19031**，
而 firmware 目录里**没有** `WMT_SOC_18539.cfg` 或 `WMT_SOC_19031.cfg`
→ 按 stock 的"项目文件缺失则回退 `WMT_SOC.cfg`"逻辑（`3f7eaa1` 的实现），
**本机 stock 用的就是通用 `WMT_SOC.cfg`**，与我们的部署一致。

**结论**：当前使用通用配置是正确的；项目文件的差异是 coex/tssi/天线，与 WLAN 固件启动无关。
若后续 WLAN 起来但射频表现异常（如天线接反、TSSI 偏差），再按项目号换用对应文件测试
——**不要现在盲换**，`19531` 会打开天线交换，选错反而出问题。

### 23.4 方法论教训

判断"某文件/配置是否存在"时，要看**原厂分区镜像**（`debugfs -R "ls -l /firmware" <img>`），
而不是当前运行系统的 `/lib/firmware`。后者是本移植部署的结果，不是原厂事实。

---

## 24. TOP2（A-die 电源域）不 ack：当前唯一未解的核心问题（2026-12-05 夜）

### 24.1 已确认的事实链

| 项 | 状态 | 证据 |
|---|---|---|
| PMIC 寄存器可写 | ✅ | `a3: vcn33 hw mode (0x418[14]=1) ret 0`（#813/#814）|
| DT `pmic` phandle | ✅ | 合并输出 `consys pmic : phandle 0x64` |
| CONN 域上电 ack（SPM+0x180 bit1）| ✅ 置起 | 日志无 `power on ack not set` |
| **TOP2 ack（SPM+0x32C bit30）** | ❌ **永不置起** | `TOP2 ack did not assert (PWR_CON=0x0000010d)` |
| WLAN driver-own | ❌ 512 次轮询超时 | 重试 5 次全失败（#814）|

`PWR_CON = 0x10D` = bit0(RST) + bit2(PWR_ON) + bit3(PWR_ON_S) + bit8（非我们写入，硬件/其他路径置位）。
TOP2 ack 位（bit30）始终为 0。

### 24.2 与参考实现的核对（`mt6771.h` 权威寄存器表）

```
SPM + 0x32C  TOP1_PWR_CTRL   bit0 RST / bit1 ISO_S / bit2 PWR_ON / bit3 PWR_ON_S / bit4 CLK_CTRL
                             bit30 = TOP2 ack（TOP2 ack_s 同位置，另一寄存器）
SPM + 0x180  CONN power ack, bit1
SPM + 0x184  CONN power ack_s, bit1
SPM + 0x000  PWRON_CONFG_EN（注释建议值 0x0b160001）
TOPCKGEN + 0x2a4  TOPAXI_PROT_EN, mask bit13|bit14
TOPCKGEN + 0xF00  CONSYS_AP2CONN_OSC_EN
AP_RGU  + 0x018   CPU_SW_RST
```

参考里这两处 ack 是**无限等待**（`while (value == 0)`），即 stock 硬件上 TOP2 ack **必然置起**
→ 我们的板子上不置起是**硬件状态差异**，不是代码差异。

另核对：`consys_hw_spm_clk_gating_enable()` 在参考与我们的树里**都只有注释、无实现**（不是差异点）。

### 24.3 当前最强假设：A-die 没有时钟

A-die（MT6631，承载 WLAN/BT/GPS）需要 **XO 时钟**才能启动。而本移植：

- `mtk_clkbuf_hw.c` 的 `CLK_BUF_CONN → XO_WCN → PMIC_RG_SRCLKEN_IN3_EN` 整条路径是**空实现**
- PMIC 侧没有 clkbuf 驱动（主线没有）

没有 XO → A-die 不启动 → TOP2 不 ack → WLAN 永远"报得出 ID、永远不 ready"。
这与观测完全一致，也解释了为什么"CONN 域有电但第二级不 ack"。

### 24.4 已加入诊断（`mt6771.c`）

在 `consys_hw_wifi_vcn33_ctrl()` 里读取并打印：

```
a3: ap2conn_osc=0x........      ← TOPCKGEN+0xF00，A-die 晶振使能
```

若该值为 0 或缺少 CONN 相关位 → 证实 24.3 的假设，下一步用**已打通的 PMIC 写通路**
启用 MT6358 的 SRCLKEN_IN3（时钟缓冲），或在 TOPCKGEN 里直接置 AP2CONN_OSC_EN。
