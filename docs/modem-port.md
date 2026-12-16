# 移植 modem：现状、缺口与路线

> 状态（2026-12-14）：**调研完成；P0 已落地，用户态最小 daemon 已写好（Alpine）**。
> 内核驱动（`eccci` / `ccci_util`）尚未移植 —— 那是 S1/S2 的前提。
> 用户态侧见 `docs/modem-userspace.md`，daemon 见 `Tools/a3-ccci-mdinit/`。
>
> 已完成的：
> - **P0**：`Tools/fdt_merge.js` 现在把 `/chosen/ccci,modem_info_v2` 从 LK 的树里带过来了，
>   `Tools/check-dtb-modem.js` 断言整套 modem DT（属性解析、tag 地址 == mblock-15 基址、
>   load flag、三个 carve-out、`mdcldma@10014000` 的 reg/irq/clock），
>   `patch-bundle-dtb.sh` 在出包前跑它。
> - **S3/S4 的用户态部分**：`Tools/a3-ccci-mdinit/` 的 `ccci_mdinit`，静态 aarch64，
>   已用 gcc 12 `-Wall -Wextra -Werror` 编译验证，三种命令行模式在无驱动机器上行为正确。
>
> 本文记录从 android10 参考内核
> （`Winkmoon/android_kernel_xinran_oppo_mt6771` @ `ba49de4a`，Linux 4.14.336）里读出的
> 全部事实，以及在本仓库的 boot 链路上实测出的缺口。

## 0. 一句话结论

**LK 已经把 modem 加载好了，我们只丢了它交给内核的那一个 DT 属性。**

内核驱动（`eccci` 等，约 6.7 万行）要搬，但真正的工作量不在内核，在**用户态**：MTK 的
RIL 是闭源的，Linux 侧没有对应实现。

---

## 1. LK 侧：modem 已经完整工作了

### 1.1 LK 二进制里有完整实现

`android/lk.bin` 的可打印字符串里有：

```
md1img                                              ← 分区名
load modem image                                    ← 加载流程
[ccci] create modem arguments info DT OK            ← 往 DT 里写 modem_info
ccci,modem_info_v2                                  ← 交给内核的属性名
md1_phy_cap / md1_phy_cap_gear                      ← 写入的 tag
md_smem_cache / md_smem_ncache
ccci_tag_mem
platform/common/md/ccci_ld_md_sec.c                 ← 加载器源码路径
[ccci] modem already loaded in fastboot_init. no need load modem here
[ccci] recovery mode, no need load modem
```

也就是说：**读 `md1img` 分区 → 解压/校验 → 搬进预留内存 → 建 tag 表 → 把 tag 表地址写进
`/chosen/ccci,modem_info_v2`**，这一整套是 LK 做的，和我们无关，而且在我们这条
`LK → BootShim → EDK2 → rEFInd → Linux` 的链路里 **LK 仍然先跑**，所以它照样做。

### 1.2 LK 交出来的东西（从 `lk-vendor.dtb` 解码）

`/chosen/ccci,modem_info_v2`（48 字节，结构见 `ccci_util_lib_fo.c:75` 的
`struct _ccci_lk_info_v2`），**按小端**解读：

| 字段 | 值 | 含义 |
|---|---|---|
| `lk_info_base_addr` | `0x9d5e0000` | tag 表的物理地址 |
| `lk_info_size` | `0xb78` (2936) | tag 表占多少字节 |
| `lk_info_err_no` | `0` | 无错误 |
| `lk_info_version` | `3` | ≥ 2，走 v2 tag 格式（64 字节名字） |
| `lk_info_tag_num` | `25` | **25 个 tag** |
| `lk_info_ld_flag` | `0x1` | **MD1 镜像已成功加载** |
| `lk_info_ld_md_errno[4]` | `0,0,0,0` | 各 MD 加载均无错 |

> 注意字节序：属性里是 LK 直接 memcpy 的 ARM 原生小端数据。按大端读会得到
> `size=0x780b0000`、`version=50331648` 这种垃圾值。

### 1.3 LK 预留的内存（4 个 mblock）

从 `lk-vendor.dtb` 的 `/reserved-memory/` 读出：

| 节点 | compatible | 物理地址 | 大小 |
|---|---|---|---|
| `mblock-15-ccci_tag_mem` | `mediatek,ccci_tag_mem` | `0x9d5e0000` | 64 KB |
| `mblock-16-ccci` | `mediatek,ccci` | `0x8c000000` | 256 MB |
| `mblock-17-md_smem_ncache` | `mediatek,md_smem_ncache` | `0x88000000` | 1 MB |
| `mblock-18-ccci` | `mediatek,ccci` | `0x86000000` | 22 MB |

`mblock-15` 的地址和 `lk_info_base_addr` **完全一致**，互为印证。

`mblock-16` 是 modem 自己的 256 MB RAM，`mblock-18` 是 MD1 的 SMEM（AP↔MD 共享内存）。

---

## 2. 我们的链路：只缺一个属性

### 2.1 实测 `a3.dtb`（`Tools/fdt_merge.js` 的输出）

用 `fdt_merge.js` 跑一遍 `a3-v186-tgpio.dtb` + `lk-vendor.dtb`，逐节点检查：

| 节点 | 在不在 | 说明 |
|---|---|---|
| `/reserved-memory/mblock-15-ccci_tag_mem` | ✅ | `fdt_merge` 会把 LK 的 reserved-memory 全部复制过来 |
| `/reserved-memory/mblock-16-ccci` | ✅ | 同上 |
| `/reserved-memory/mblock-17-md_smem_ncache` | ✅ | 同上 |
| `/reserved-memory/mblock-18-ccci` | ✅ | 同上 |
| `/mdcldma@10014000` | ✅ | 主 ccci 节点，`reg`（4 个基址）/`interrupts`（4 个）/`clocks`（8 个）/`mediatek,md_id`/`mediatek,cldma_capability` 都在 |
| `/md_ccif0@1020a000` | ✅ | CCIF 寄存器窗口 |
| `/mdcldmamisc@1021c800` | ✅ | 驱动 `of_find_compatible_node("mediatek,mdcldmamisc")` 要找它 |
| `/modem_temp_share@10018000` | ✅ | |
| **`/chosen/ccci,modem_info_v2`** | ❌ **丢了** | 见 2.2 |
| `/md_auxadc` | ❌ | 只在开 `CONFIG_MEDIATEK_MT6577_AUXADC` 时需要，可后补 |

### 2.2 为什么丢

`Tools/fdt_merge.js` 的 `wireChosenAtags()`（第 679 行起）**只复制 `atag,` 前缀的属性**：

```js
for (const [name, val] of theirs.props) {
  if (!name.startsWith("atag,")) continue;   // ← ccci,modem_info_v2 被这行跳过
  setProp(ours, name, val);
}
```

当初这么写是为了 `atag,devinfo`（VPU 用户态要读），没考虑 modem。

### 2.3 修法

`wireChosenAtags()` 里加一个白名单即可，约 3 行：

```js
const CARRY = ["ccci,modem_info_v2"];
for (const [name, val] of theirs.props) {
  if (!name.startsWith("atag,") && !CARRY.includes(name)) continue;
  setProp(ours, name, val);
}
```

**风险**：这个属性的值是**静态 dump** 的（`0x9d5e0000`），而 tag 表**内容**是 LK 每次启动
重写的。只要 LK 的 mblock 布局稳定（同一个 LK、同一台设备、配置不变），地址就不变 ——
这也正是我们 DTB 里其它 reserved-memory 地址的既有假设。若以后 LK 换版本导致布局漂移，
这个地址会失效，届时需要让固件在启动时读 LK 的 DTB 再覆盖（更大的改动）。

---

## 3. 内核侧：要搬什么

### 3.1 三个目录

| 目录 | 行数 | 文件数 | 作用 |
|---|---|---|---|
| `drivers/misc/mediatek/eccci/` | 58,273 | 156 | 主驱动：FSM、HIF（CCIF/CLDMA/DPMAIF）、port（字符/网络/RPC）、EE dump |
| `drivers/misc/mediatek/ccci_util/` | 6,982 | 16 | 读 LK 的 tag 表、MD 镜像加载工具、SIB、日志 |
| `drivers/misc/mediatek/ccmni/` | 2,243 | 4 | 网络数据通道（rmnet 的等价物） |
| **合计** | **~67.5k** | **176** | |

参考配置（`arch/arm64/configs/oppo6771_defconfig`，正是本机同族）：

```
CONFIG_MTK_PLATFORM="mt6771"
CONFIG_MTK_MD1_SUPPORT=12          # ulwctg = 4G/3G/2G 全模
CONFIG_MTK_ECCCI_DRIVER=y
CONFIG_MTK_ECCCI_C2K=y             # 电信 CDMA
CONFIG_MTK_COMBO=y                 # 已在我们的 connectivity 栈里
```

`MTK_ECCCI_DRIVER` 的依赖链：`MTK_CCCI_DEVICES`（`ccci_util/Kconfig` 的 menuconfig，
`default y`）→ `MTK_ECCCI_DRIVER` → `select MTK_NET_CCMNI`。

### 3.2 平台相关代码只有一份，已经在树里

`eccci/mt6771/` 目录完整存在：

```
ccci_config.h          MD_GENERATION=6293、MTU、skb pool 大小、EE dump 偏移
ccci_platform.c/h      ccci_platform_init()：从 DT 拿基址/中断、时钟、pinctrl
md_sys1_platform.c/h   MD1 专属：电源、复位、时钟、WDT、SRAM 配置
ccif_hif_platform.h    CCIF SRAM 大小、通道定义
cldma_reg.h            CLDMA 寄存器
modem_reg_base.h       各子系统基址
```

`Makefile` 按 `CONFIG_MTK_PLATFORM` 自动选目录，所以我们只要给 `CONFIG_MTK_PLATFORM="mt6771"`。

### 3.3 4.14 → 6.18 的 API 障碍（实测计数）

| 已废弃/变更的 API | 出现次数 | 处理 |
|---|---|---|
| `ioremap_nocache()` | **106** | 5.6 起并入 `ioremap()`；机械替换 |
| `class_create(THIS_MODULE, name)` | 3 | 6.4 起只接受一个参数；机械替换 |
| `do_gettimeofday()` | 8 | 已删除；换 `ktime_get_real_ts64()` |
| `init_timer()` | 6 | 换 `timer_setup()` |
| `kernel_read()/kernel_write()` | 6 | 5.x 改过签名；逐个看 |
| `struct file_operations` 的 `.ioctl` | 12 | 换 `.unlocked_ioctl` + `compat_ioctl` |
| `WEXT`（`wireless_handlers`） | 1（仅 Kconfig `select`） | **代码里没用**，从 Kconfig 删掉即可（WEXT 在 5.19 移除） |

好消息：`get_fs()/set_fs()`、`mmap_sem`、`access_ok()` 老签名、`get_ds()` 都是 **0 处** ——
这个驱动树没有踩那几个最麻烦的坑。

还有一类非机械的问题：**`mt-plat` 头依赖**。`eccci` 引用了 13 个厂商平台头：

```
mtk_ccci_common.h (22 次)  sync_write.h (19)  aee.h (8)  upmu_common.h (6)
mtk_lpae.h (6)  mtk_boot_common.h (3)  mtk_secure_api.h (2)  mtk_battery.h (2)
env.h (2)  mtk_rtc.h  mtk_otp.h  mtk_meminfo.h  hw_watchpoint.h
```

其中 `aee.h`（异常引擎）、`mtk_lpae.h`、`mtk_secure_api.h`、`hw_watchpoint.h` 我们在 6.18 树里
**没有**，需要按 `kernel/6.18/connectivity/` 的做法裁剪或打桩。

---

## 4. 用户态：真正的硬骨头

### 4.1 内核只提供字符设备和网络口

`eccci` 注册的设备（`port_cfg.c` 的 `md1_ccci_ports[]`）：

| 设备 | 作用 |
|---|---|
| `/dev/ccci_ctrl` | 主控制口：ioctl（`CCCI_IOC_*`，见 `inc/ccci_core.h:110` 起） |
| `/dev/ccci_fs` | 文件系统 / 存储相关 |
| `/dev/ccci_ioctl0..4` | 厂商 ioctl 透传 |
| `/dev/ccci_rpc`、`/dev/ccci_rpc_k` | RPC 通道 |
| `/dev/ccci_aud`、`ccci_md_log_ctrl`、`ccci_it`、`ccci_mdl_monitor` 等 | 音频、日志、调试 |
| `ccmni0..ccmni20` | **网络接口**（数据业务，rmnet 的等价物） |

AT 通道（MD1 的 `ccci_at`）**不在静态表里** —— 它由用户态通过 IPC 机制动态申请
（`port_ipc.c`）。这正是 RIL 干的活。

### 4.2 Android 侧是谁在干

`mtk-ril`（`/vendor/lib64/libmtk-ril.so` + `mtk-ril` 守护进程）+ `ccci_mdinit`，**全部闭源**。
它们负责：

- 上电时序：`CCCI_IOC_POWER_ON_MD` → 等 `CCCI_IOC_GET_MD_STATE` 到 ready
- 建立 AT 通道，跑 3GPP 的 AT 命令（`AT+CFUN`、`AT+COPS`、`AT+CGDCONT`…）
- 数据业务：在 `ccmni*` 上建 rmnet 链路，走 `AT+CGACT` 之类的激活流程
- SIM：`CCCI_IOC_SIM_SWITCH`、SIM 类型探测
- 电量/温度上报：`CCCI_IOC_SEND_BATTERY_INFO`、`ID_GET_TXPOWER`

### 4.3 Linux 侧没有现成实现

这就是整个移植的真正成本：

- **没有**开源的 MTK RIL 可直接用在非 Android 上
- ModemManager / oFono 期望的是标准接口（QMI / MBIM / AT over tty），而 CCCI 是私有协议，
  中间需要一个"翻译层"
- 最小可用目标（能打电话/发短信/上网）都需要实现 AT 通道 + 数据通道 + SIM 管理

**可行的最小路径**（我建议的）：

1. 写一个极小的 C library / daemon：打开 `/dev/ccci_ctrl`，发
   `CCCI_IOC_POWER_ON_MD`，轮询 `CCCI_IOC_GET_MD_STATE`
2. 通过 IPC 申请 AT 通道，把它**桥接成一个 PTY**（`/dev/ttyGS_modem` 之类）
3. 之后 ModemManager 就能把这个 PTY 当普通 AT modem 用 —— **AT 命令是标准的 3GPP**，
   不需要重写
4. 数据业务再单独做：`ccmni0` 当成普通网卡，配合 `AT+CGACT` 拿到 IP，用 `ip` 命令配置
   （或者写个 NetworkManager 插件）

第 2 步的 PTY 桥接是**最有价值的一步**：它把"私有 CCCI"和"标准 AT"隔开，后面的活全是
标准件。

---

## 5. 分阶段计划

| 阶段 | 内容 | 产出 | 风险 |
|---|---|---|---|
| **P0** | `fdt_merge.js` 带上 `ccci,modem_info_v2`；`/md_auxadc` 补上 | `a3.dtb` 里有完整 modem DT | 极低，1 小时 |
| **P1** | 只搬 `ccci_util`（16 文件 / 7k 行），加一个自测模块读 tag 表并打印 | 证明"LK→DT→内核"这条链路通：能看到 25 个 tag、`md1_phy_cap`、SMEM 地址 | 低。依赖 `mt-plat` 头，需裁剪 |
| **P2** | 搬 `eccci` 骨架（`fsm/` + `hif/ccif` + `port/` 的 ctrl/char），先不搬 `ccmni` | MD1 能上电、CCIF 能握手、`/dev/ccci_ctrl` 出现 | 中。API 迁移 + 平台头 |
| **P3** | 搬 `ccmni` | `ccmni0` 网卡出现 | 中 |
| **P4** | 用户态：CCCI→PTY 桥 + ModemManager | 能收短信 / 打电话 / 上网 | **高**，工作量最大 |

建议按 P0 → P1 先走：P1 就能给出"到底通不通"的硬结论，成本只有几小时。

---

## 6. 验证点（每阶段怎么算成功）

**P0**

```sh
# 启动后
ls /proc/device-tree/chosen/ | grep ccci        # 应看到 ccci,modem_info_v2
hexdump -C /proc/device-tree/chosen/ccci,modem_info_v2
# 期望前 8 字节：00 00 5e 9d 00 00 00 00   （小端 0x9d5e0000）
```

**P1**（自测模块打印）

```
ccci_util: lk_info_base=0x9d5e0000 size=0xb78 tags=25 version=3 ld_flag=1
ccci_util: md1_phy_cap_size=0x... smem_cache=0x... smem_ncache=0x...
```

**P2**

```sh
ls /dev/ccci*                    # ccci_ctrl 等出现
dmesg | grep -i ccci             # FSM 状态机日志
cat /proc/ccci/md1_status        # 若能读到 ready，说明 CCIF 握手成功
```

**P3**

```sh
ip link | grep ccmni             # ccmni0 出现
```

---

## 7. 已知不确定点（动手前值得先查）

1. **MD1 镜像是否真的还在 flash 上**
   `md1img` 分区（`mmcblk0p21`，100 MB）存在，但刷过第三方系统后内容可能被动过。
   ```sh
   # 在设备上（有 root）
   dd if=/dev/mmcblk0p21 bs=1M count=2 2>/dev/null | hexdump -C | head
   # 看是否像 MTK 的 modem 镜像头
   ```
2. **modem 固件版本与 LK 是否匹配**
   LK 会校验；`lk_info_ld_flag=1` 说明我们手上这次 dump 是成功的。
3. **SIM 卡槽与 PMIC 的 SIM 电压控制**
   `CCCI_IOC_SIM_SWITCH` 走 PMIC，需要 `mt6358` 的 SIM LDO 驱动正常工作。
   我们的 PMIC 是 `mt6358`（`docs/pmic-mt6358.md`），基本可用但 SIM 相关没验证过。
4. **认证/校准数据**
   `nvdata`/`nvcfg` 分区里是射频校准数据。`modem_temp_share` 已启用，但校准数据的读取
   路径（`ccci_fs`）没验证。缺失会导致"能注册网络但无法通话"。

---

## 8. 参考

- 参考内核：`Winkmoon/android_kernel_xinran_oppo_mt6771` @ `android10` / `ba49de4a`（4.14.336）
  - 本地副本：`verify/a10/ref`（1.5 GB，深度 1 克隆）
- 关键源码位置
  - `drivers/misc/mediatek/ccci_util/ccci_util_lib_fo.c:75` — `struct _ccci_lk_info_v2`
  - `drivers/misc/mediatek/ccci_util/ccci_util_lib_fo.c:291` — `find_ccci_tag_inf()`
  - `drivers/misc/mediatek/ccci_util/ccci_util_lib_fo.c:1149` — `lk_info_parsing_v2()`
  - `drivers/misc/mediatek/eccci/mt6771/md_sys1_platform.c:120` — 平台初始化（DT 解析）
  - `drivers/misc/mediatek/eccci/port/port_cfg.c:56` — 端口表
  - `drivers/misc/mediatek/eccci/inc/ccci_core.h:110` — ioctl 定义
  - `arch/arm64/boot/dts/mediatek/mt6771.dts:1271` — `mdcldma@10014000` 节点
  - `arch/arm64/configs/oppo6771_defconfig` — 本机同族配置
- 本仓库
  - `Tools/fdt_merge.js:679` — `wireChosenAtags()`（P0 要改的地方）
  - `Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb` — LK 的 DTB（属性来源）
  - `docs/kernel-6.18.md` — 内核输入清单
  - `kernel/6.18/connectivity/` — 厂商栈 vendor 的先例（可照抄目录结构）


---

## 11. 进度记录

### 2026-12-14 — P0 完成，最小 daemon 写好（Alpine）

**P0（DTB）**

| 改动 | 文件 |
|---|---|
| `CARRY_FROM_CHOSEN = ["ccci,modem_info_v2"]` | `Tools/fdt_merge.js:wireChosenAtags()` |
| 新增 DT 断言工具 | `Tools/check-dtb-modem.js` |
| 出包前校验（vendor 基线时致命，其他基线给提示） | `Tools/patch-bundle-dtb.sh` |

实测合并后的 `a3.dtb`：

```
OK   /chosen/ccci,modem_info_v2: base=0x9d5e0000 size=0xb78 version=3 tags=25 ld_flag=0x1
OK   tag list sits inside mblock-15-ccci_tag_mem (0x9d5e0000, 65536 bytes)
OK   /reserved-memory/mblock-16-ccci: 0x8c000000 (256 MB)
OK   /reserved-memory/mblock-17-md_smem_ncache: 0x88000000 (1 MB)
OK   /reserved-memory/mblock-18-ccci: 0x86000000 (22 MB)
OK   /mdcldma@10014000 has reg / interrupts / clocks / clock-names /
     mediatek,md_id / mediatek,cldma_capability
OK   /md_ccif0@1020a000, /mdcldmamisc@1021c800 present
----
a3.dtb: modem device tree complete
```

反向验证：未合并的 vendor blob 报 4 个缺失（符合预期）。

**用户态最小 daemon**

`Tools/a3-ccci-mdinit/a3-ccci-mdinit.c`（单文件，约 550 行）：

```
read  /sys/kernel/ccci/lk_md          → 读不到就明确报 "DTB 丢了 ccci,modem_info_v2"
open  /dev/ccci_monitor               → 独占，关闭即停 modem，所以全程持有
ioctl CCCI_IOC_DO_START_MD            → 内核 FSM 给 MD1 上电
poll  /sys/kernel/ccci/boot           → 等 md1:2 (MD_STATE_READY)，90 秒超时
open  /dev/ttyC0                      → AT 裸字节流
PTY   /dev/ttyGS_modem0               → 把 AT 桥到标准 tty
```

设计要点（都写进了源码注释）：

| 要点 | 原因 |
|---|---|
| 进程名必须是 `ccci_mdinit` | `ccci_fsm_ioctl.c:422` 的 `VALID_USER` 门禁，同时用 `PR_SET_NAME` 兜底 |
| 两侧都设 `cfmakeraw` | pty 默认会回显并改写 CR/LF，直接毁掉 AT 帧 |
| **不 poll monitor fd** | `dev_char_fops` 没有 `.poll`，poll 会一直报可读而 `read` 永久阻塞，daemon 立刻卡死 |
| 无驱动时退出 0 | 内核驱动是独立工作，镜像不该因此起不来 |

验证：

- `gcc 12 -static -O2 -Wall -Wextra -Werror` **零警告**，690 KB，`ET_EXEC`，无 `PT_INTERP`（完全静态）
- `--help` / `--status` / 无参数 三种模式在无 CCCI 驱动的机器上行为符合预期
- 镜像构建会检查 `e_machine == b700`，防跨编译出 x86_64 二进制

**还没做的**：内核驱动。S1（`cat /sys/kernel/ccci/lk_md` 看到 25 个 tag）需要
`ccci_util` 先移植进来 —— 见 §3。


### 2026-12-14 — S1 实现：modem 内存映射探针

**为什么不是直接搬 ccci_util**

S1 的验收点是"看到 LK 建的那 25 个 tag"。把 `ccci_util`（16 文件 / 7093 行，
4.14.336）整个搬进来当然也能达到，但它依赖 13 个 `mt-plat` 平台头（其中 5 个我们树里没有）、
用了 `vmap_reserved_mem()` 这类 4.14 才有的 API，而且没有本地内核源码树可以边改边编 ——
盲搬 7k 行大概率要耗掉好几轮 CI。

所以 S1 用 `kernel/6.18/ccci_probe/`（约 330 行）实现同一个验收点：读
`/chosen/ccci,modem_info_v2`、映射 tag 区、沿链走、把每个 tag 打出来。它顺带
**验证 tag 格式的解读是否正确** —— 那是后面搬 `ccci_util` 的前提。链路一旦证明通了，
探针就可以删掉。

**实现要点**

| 点 | 说明 |
|---|---|
| 属性读取 | `of_find_node_by_path("/chosen")` + `of_get_property("ccci,modem_info_v2")`，48 字节结构体按小端解 |
| tag 结构 | 76 字节：64 字节名字 + `data_offset`/`data_size`/`next_offset` 三个 u32 |
| 走链方式 | **跟 `next_offset` 走，不按 sizeof 步进** —— 记录大小不是步长 |
| 映射 | tag 区（mblock-15）**没有** `no-map`，所以是普通 reserved RAM、在 linear map 里，用 `memremap(WB)`；失败则退 `ioremap`，卸载时分别用 `memunmap`/`iounmap`（这两个不能混用） |
| 输出 | 启动时 `pr_info` 摘要 + 每个 tag 一行；`/proc/a3_ccci` 给完整 dump（控制台会滚掉） |
| 属性缺失 | `pr_err` 明说"DTB 丢了 ccci,modem_info_v2"，并指向本文档 |

**构建钩子**

不写成 patch：`build-kernel.sh` 的 patch 循环用 `patch -N`，不适用时只**跳过**，
hunk 漂移会导致模块静默不进构建。改成显式追加 + grep 校验：

```
== importing the modem map probe from kernel/6.18/ccci_probe ==
   hooked into drivers/misc/Kconfig
   hooked into drivers/misc/Makefile
   CONFIG_MTK_A3_CCCI_PROBE built in
```

任何一步没落实就 `exit 1`。

**验收命令**

```sh
# 1. 启动日志
dmesg | grep a3-ccci
# 期望：
#   a3-ccci: LK info: base=0x9d5e0000 size=0xb78 version=3 tags=25 errno=0 ld_flag=0x1 (property 48 bytes)
#   a3-ccci: tag 0  md1_phy_cap  size=... u32[0]=0x...
#   ...
#   a3-ccci: 25 of 25 tags read; full dump at /proc/a3_ccci

# 2. 完整 dump
cat /proc/a3_ccci
```

看到 `25 of 25 tags read` 就说明 **LK → DT → 内核** 整条链路是通的，
S1 完成，可以进 S2（搬 eccci）。


### 2026-12-15 — S1 在真机上通过

```
a3-alpine:~# dmesg | grep a3-ccci
a3-ccci: LK info: base=0x9d5e0000 size=0xb78 version=3 tags=25 errno=0 ld_flag=0x1 (property 48 bytes)
a3-ccci: tag 0  opt_md1_support  size=4  u32[0]=0x0000000c
...
a3-ccci: 25 of 25 tags read; full dump at /proc/a3_ccci
```

**LK → DT → 内核整条链路通了。** 25 个 tag 全部沿 `next_offset` 走完，没有提前断链，
说明对 tag 格式（76 字节记录、链式偏移）的理解是对的。

**数据与 DTB 的交叉验证**（三处独立吻合，不是"能读出来"而已）：

| tag | 解出来 | 与 DTB 的对应 |
|---|---|---|
| `ccb_info` | addr=0x86000000, size=0x01600000 (22 MiB) | `mblock-18-ccci` 0x86000000 / 22M ✓ |
| `smem_layout` | base=0x88000000, ap_md1_smem_size=0x100000 (1 MiB) | `mblock-17-md_smem_ncache` 0x88000000 / 1M ✓ |
| `hdr_tbl_inf` | base=0x8c000000, size=0x08000000 (128 MiB), md_id=0, errno=0, md_type=12 | `mblock-16-ccci` 0x8c000000 / 256M（MD1 占前 128M）✓ |

其余值得记的：

| tag | 值 | 含义 |
|---|---|---|
| `opt_md1_support` | 12 | Kconfig 里 12 = `ulwctg`（MD1 能力模式） |
| `opt_ps1_rat` | 0x3f | 全部 RAT 都开 |
| `md1img` | 0x02696e40 (40,463,424) | md1img 镜像文件大小，~38.6 MiB |
| `md1_chk` | 512 字节，开头 `43 45 48 43 4b 5f ...` | 头 4 字节按 u32 读是 0x43454843 = "CHEC" 被按小端存了；字符串是 `CHECK_HEADER`（LK 按大端 u32 写、内存里小端） |
| `retrieve0..4` | (addr, size) 对 | 5 段 `u64 array[2]`；`free_in_kernel=1` 表示 AP 可以回收 |
| `md_mpu_num` / `md_mpu_inf` | 11 / 264 字节 | 11 条 MPU 配置 × 24 字节，正好 264 ✓ |

`retrieve` 的 MD 视角偏移（`addr - 0x8c000000`）：
0x04ed0000 / 0x026a0000 / 0x027a0000 / 0x04e90000 / 0x08000000。

**下一步（S2）**：把 `ccci_util` + `eccci`（MT6771 子集约 3 万行）从 4.14 搬过来。
探针届时可以删掉 —— 它的价值已经兑现完了。


### 2026-12-15 — S2 第一步：ccci_util 移植完成

`ccci_util`（13 个文件 + 6 个 mt-plat 头 + 2 个补丁文件）已经从 4.14 树搬进来，
在 6.18 上**编译通过并链接进内核**（CI run 1259，kernel job success）。

**产出物验证**（从 CI 的 kernel-boot 包里查的，不是"CI 绿了就算"）：

```
System.map:  98 个 ccci 符号
  get_lk_load_md_info / ccci_common_sysfs_init / ccci_util_broadcast_init
  ccci_sib_init / ccci_util_fo_init / ccci_util_init
config:      CONFIG_MTK_A3_CCCI_UTIL=y  CONFIG_MTK_A3_CCCI_PROBE=y
Image 字符串: ccci,modem_info_v2 / ccci_dump / ccci_log / ccci_sib / ccci_md_sta / LK Load MD
```

**4.14 → 6.18 的 API 漂移清单**（每一处都是 CI 编译报错逼出来的，按出现顺序）：

| 4.14 写法 | 6.18 写法 | 说明 |
|---|---|---|
| `#include <asm/memblock.h>` | 删掉 | arm64 没这个头了；代码也没调用 memblock_* |
| `proc_create(..., &file_operations)` | `struct proc_ops` | 5.6 起 proc_create 只收 proc_ops（`broad_cast_fops` 是字符设备，保持 file_operations） |
| `poll()` 返回 `unsigned int` | `__poll_t` | 4.16 起 |
| `kobj_type.default_attrs` | `default_groups` + `attribute_group` | 5.x 起；这棵树把 incompatible-pointer-types 当错误 |
| `struct timeval` | `struct __kernel_old_timeval` | 内核头里没有 timeval 了；布局相同（两个 long），ioctl ABI 不变 |
| `struct compat_timeval` | `struct old_timeval32` | y2038 改造；32 位 compat 路径，两个 s32 |
| `rtc_time_to_tm()` | `rtc_time64_to_tm()` | |
| `__inval_dcache_area(addr,size)` | `dcache_inval_poc(start,end)` | arm64 缓存维护改成起止地址 |
| `class_create(THIS_MODULE, name)` | `class_create(name)` | 6.4 起 |
| `vmap_reserved_mem(phy,size,prot)` | `ioremap_wc(phy,size)` | 已删除；调用方都用 `iounmap`，所以映射类型必须匹配 |
| `ioremap_nocache()` | `ioremap()` | 5.4 合并 |
| `do_gettimeofday()` | `ktime_get_real_ts64()` | 5.5 删除；加了 `ccci_gettimeofday()` 小helper |

**两个平台钩子**（放在 `ccci_platform_stubs.c`，不是改每个调用点）：
- `get_boot_mode()` → 返回 `NORMAL_BOOT`（这块板没有 META/ADVMETA 模式）
- `aed_md_exception_api()` → 只打日志（没有 AEE 收集 coredump）
- 另外 `ccci_debug_enable` 默认值 3（`CCCI_LOG_CRITICAL_UART`），
  eccci 的 `ccci_core.c` 搬进来后**必须删掉这个定义**，否则重复定义

**踩到的坑**：Makefile 里的 include 路径手写成了 `mediatek/ccci-util`（斜杠），
而实际目录是 `mediatek-ccci-util`（连字符）—— 头文件直接找不到。改成 `-I$(src)`。

**下一步（S2 第二步）**：搬 `eccci`。MT6771 子集约 3 万行：
`fsm/` 8k、`hif/`（ccif+cldma，不要 dpmaif）5.8k、`port/` 9.7k、`mt6771/` 2.7k、
`udc/` 1k、顶层 ~1.5k。搬进来后 `/dev/ccci_monitor`、`/dev/ttyC0` 才会出现，
`ccci_mdinit` 也才能真正启动 modem。


### 2026-12-16 — S2 完成：eccci 移植进内核

`eccci`（MT6771 子集，34 个 .c，约 3.6 万行）已经编译并链接进 6.18 内核
（CI run 1274，kernel job success）。

**产出物验证**：

```
System.map:  257 个 ccci 符号
  ccci_modem_probe / ccci_fsm_init / fsm_sys_init / ccci_port_init
config:      CONFIG_MTK_A3_CCCI_PROBE=y  CONFIG_MTK_A3_CCCI_UTIL=y  CONFIG_MTK_A3_ECCCI=y
Image 字符串: ccci_monitor / ttyC0 / ccci_ctrl / ccci2_monitor / driver_modem
             / ccci_mdinit / CCCI_IOC
```

**搬进来的**：顶层 4 个（ccci_core/ccci_bm/ccci_modem/modem_sys1）、`fsm/` 11 个、
`hif/`（cldma + ccif + ringbuf）、`port/` 12 个、`udc/`、`mt6771/`。

**没搬的**：dpmaif（mt6873+ 的数据通路，MD_GENERATION 6293 用 CLDMA+CCIF，
ccci_hif.c 的运行时分支里仍会引用，所以在 stubs 里给了空实现）；
modem_sys3.c / C2K；ccci_auxadc.c；mixdev；net_speed_monitor.c（要 DVFSRC/QoS 平台头）。

**API 漂移（除 ccci_util 已经踩过的那些）**：

| 4.14 写法 | 6.18 写法 |
|---|---|
| `return atomic_set(...)` | `atomic_set(...); return 0;`（5.x 起返回 void） |
| `del_timer()` | `timer_delete()` |
| `from_timer()` | `timer_container_of()` |
| `hrtimer_init(t, clk, mode); t->function = fn;` | `hrtimer_setup(t, fn, clk, mode);` |
| `wakeup_source_init(&x, name)` | `wakeup_source_register(NULL, name)` + 字段改指针（共 4 处） |
| `vma->vm_flags \|= VM_IO` | `vm_flags_set(vma, VM_IO)`（6.3 起只读） |
| `gpio_set_debounce(gpio, ms)` | `gpiod_set_debounce(gpio_to_desc(gpio), ms)` |
| `platform_driver.remove` 返回 int | 返回 void（6.11 起） |
| `struct timespec`（ccmni.h） | `struct timespec64` |

**6.18.58 和 v6.18 tag 不一样的地方**（stable 回移了，差点踩坑）：

```c
// v6.18 tag
struct syscore_ops { int (*suspend)(void); void (*resume)(void); ... };
extern void register_syscore_ops(struct syscore_ops *);

// v6.18.58（实际用的）
struct syscore_ops { int (*suspend)(void *data); void (*resume)(void *data); ... };
struct syscore { struct list_head node; const struct syscore_ops *ops; void *data; };
extern void register_syscore(struct syscore *);
```

**教训**：查内核 API 签名要查 **gregkh/linux 的 stable tag**（`v6.18.58`），
不是 `torvalds/linux` 的 `v6.18` tag —— 两者在 stable 回移后会不一样。

**平台 BSP 的替身**：`ccci/include/` 下 12 个最小 stub 头（mt-plat/env.h、
mt-plat/mtk_battery.h、mach/mtk_pbm.h、mtk_clkbuf_ctl.h、mtk_vcorefs_manager.h、
mtk_spm_sleep.h、soc/oppo/mmkey_log.h、memory/mediatek/emi.h、ccmni.h ...），
对应实现在 `ccci/ccci_platform_stubs.c`，每个都写了 vendor 那边原本做什么、
为什么这里可以是 no-op。

**关掉的特性**：`FEATURE_SCP_CCCI_SUPPORT`（需要 SCP IPI 驱动，modem 启动不依赖它）。

**真机验证（下一步）**：

```sh
ls /sys/kernel/ccci/          # lk_md boot version ... 应该都在
ls -l /dev/ccci_monitor /dev/ttyC0
cat /sys/kernel/ccci/boot     # md1:0（还没启动）
ccci_mdinit --status
ccci_mdinit                   # 启动 MD1 并把 AT 桥到 /dev/ttyGS_modem0
```

注意 OpenRC 服务 `ccci-mdinit` 目前**不在默认运行级别**（之前驱动没在时加的），
要手动 `rc-service ccci-mdinit start`。

### 2026-12-16 深夜 — S2 真机验证通过

刷 run 1277 的 alpine rootfs 后：

```
[    0.873] [ccci0/util]get smem dfd size fail ...      <- 这些是本次没搬的 SIB/dump 区块，正常
[    1.521] [ccci1/mcd]md1 get infra-cldma-bclk failed   <- 时钟取不到，预期（见下）
[    1.976] a3-ccci: LK info: base=0x9d5e0000 size=0xb78 version=3 tags=25 errno=0 ld_flag=0x1

/sys/kernel/ccci/lk_md = LK Load MD:[Enabled](0x00000001)
                         LK load MD success!
/dev/ccci_monitor  234,0
/dev/ttyC0         511,3
/sys/kernel/ccci/boot = md1:0
ccci_mdinit --status: monitor present / AT channel present
```

驱动 probe 成功，MD1 已进入 ccci 的电源管理（尚未启动）。

**为什么 mudem 的 8 个时钟取不到**：这块 SoC 主线没有 mt6771 时钟驱动，
`/mdcldma@10014000` 里的 `clocks` 是厂商编号（`<&infracfg_ao 55>` 等），而
`infracfg_ao` 被 clk-mt6765 绑定、索引体系不同，`of_clk_hw_onecell_get()` 会返回
NULL 的 clk_hw，时钟核心无条件解引用 → probe 时 panic。

两层处理：
1. `fdt_merge.js` 生成 DTB 时删掉该节点的 `clocks`/`clock-names`，
   `check-dtb-modem.js` 断言它们必须缺失；
2. `md_cd_get_modem_hw_info()` 的 DT 时钟查找由 `CONFIG_MTK_A3_CCCI_DT_CLOCKS`
   控制，默认关闭——这样即使有人刷到旧 DTB 也不会崩。

`clk_prepare_enable(NULL)` / `clk_disable_unprepare(NULL)` 在
`include/linux/clk.h` 里都有 NULL 保护，所以拿不到时钟时这些调用是空操作。
这些门控本来就开着（LK 加载 md1img 时开的，命令行有 `clk_ignore_unused`）。

**教训**：painc 时先确认刷的是不是那一版包。这次前两轮"还是老问题"是因为刷了
上一版镜像，不是修复没生效。
