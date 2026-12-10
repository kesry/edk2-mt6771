# WiFi：MT6771 + MT6631（CONSYS）驱动手册

这份文档只写**怎么让 WiFi 正确跑起来**，以及从厂商 4.4 代码搬到主线 6.18 时踩过的坑。
历史过程、失败实验的完整流水、逆向细节不在本文；它们在同一次整理里从 `docs/` 删除，
需要时看 git 历史（`git log --diff-filter=D -- docs/`）。

状态（2026-12）：`wlan0` 可用，2.4 GHz / 5 GHz 都能扫到并连上，MAC 与 cal 来自本机
NVRAM，监管域 CN。判据是设备日志，不是"驱动加载成功"。

---

## 1. 这块硬件为什么不能"加载一个驱动就出 wlan0"

```
MT6771 (AP)
 └── CONSYS 子系统 @0x18070000
      ├── 电源/时钟（SPM、CONN_PWR_CON、XO_WCN、PMIC VCN18/28/33）
      ├── BTIF —— AP ↔ A-die 的数据通道（DMA，本板时钟 btifc/apdmac）
      ├── WMT  —— 控制通道：上电、打 ROM patch、下发命令、下载固件
      └── MT6631 A-die —— WiFi/BT/GPS/FM 射频与基带，固件跑在它自己的 MCU 上
```

要出 `wlan0`，必须先**用 WMT 把 A-die 的 MCU 叫起来**（上电 → 打 ROM patch → 复位 →
时钟/芯片号/校准 → 建 STP），再由 WLAN 驱动（gen3）通过 AHB HIF 拿 ownership、下载
`WIFI_RAM_CODE_6759`、发 Wi-Fi Start，最后才注册 netdev。中间任何一步失败，现象都是
"没有 wlan0"，非常容易误判成驱动没编。

主线没有这套厂商栈，所以本仓库做了两件事：

| 部分 | 位置 | 做法 |
|---|---|---|
| 内核侧 | `kernel/6.18/connectivity/` | 导入厂商 connectivity 树（wmt_drv / btif / wmt_chrdev_wifi / wlan_drv_gen3）+ 6.18 适配 |
| 用户态侧 | `Tools/a3wcn/` | 复刻 Android 的 `wmt_loader` + `wmt_launcher`（只做 ioctl/read/write，不依赖 Android 库） |

上层（`wpa_supplicant` / NetworkManager）用发行版自带，不需要 wificond，也不需要
`/mnt/vendor/nvdata` 被内核读。

---

## 2. 交付物清单

### 2.1 `/lib/firmware`（由内核 boot 包安装，不在用户态包里）

| 文件 | 大小 | 用途 |
|---|---|---|
| `WMT_SOC.cfg` | 166 B | WMT 全局配置（coex / co_clock / TSSI / 天线交换）。**本机用通用版是对的**：vendor 里的 `WMT_SOC_17061…19531` 是其它项目号，本机项目号没有对应文件，stock 同样回退通用版；`19531` 会打开天线交换，别乱换 |
| `ROMv4_be_patch_1_1_hdr.bin` | 314122 B | ROM patch，seq 1，落 `0xf0078000`（EMI 窗口） |
| `ROMv4_be_patch_1_0_hdr.bin` | 229334 B | P patch，seq 2，落 `0x00098000`（MCU 地址空间） |
| `WIFI_RAM_CODE_6759` | 480736 B | WLAN 固件（gen3 分段格式，magic `MTKE`）。文件名是 6759，不是 6771：`gl_kal.c` 把 0x6758/0x6771/0x6775 都映射到 0x6759 |
| `APRDEB_WIFI` | 1026 B | 本机 NVRAM 记录（MAC、国家码、TX 功率表、5G 能力位）。**每台机器不同**，安装脚本不覆盖已有的 |
| `regulatory.db` + `.p7s` | — | 监管数据库，cfg80211 模块在根文件系统就绪后读 |

`WIFI_NVRAM` / `WIFI_CUSTOM` / `A3_WMT.conf` 是旧移植留下的，当前代码不读它们
（NVRAM 只经 `WR-BUF:NVRAM` 进驱动），不必安装。

### 2.2 内核与用户态

| 产物 | 位置 |
|---|---|
| 内核 `Image` + `a3.dtb` + 模块 | 内核 boot 包（`/boot`、`/lib/modules/<ver>`） |
| `/usr/sbin/a3wcn`、`a3-wifi.service` | `Tools/wifi-userspace/`（独立包，装完即启用） |

---

## 3. 设备树：缺一项就停在半路

启动用的 DTB 是从厂商 blob 合并出来的（`Tools/fdt_merge.js`），**不要手改 blob 之外的东西**，
也不要指望厂商 blob 里这些属性是对的——它按厂商驱动的形状写，主线驱动认不出来。

### 3.1 `consys@18070000`

| 属性 | 值 / 要求 | 缺了会怎样 |
|---|---|---|
| `compatible` | `"mediatek,mt6771-consys"` | 平台驱动不 probe，`mtk_wcn_get_consys_ic_ops()` 落空桩，chip id 读成 0 |
| `reg` / `interrupts` / `memory-region` | 厂商 blob 已有 | — |
| `pmic` | 指向 `mt6358-pmic` 的 phandle | `mtk_wcn_get_regmap()` 打印 `get pmic_node fail`，之后**所有 PMIC 写被静默丢弃**（包括让 SPM 接管 VCN33 的那步） |
| `vcn18-supply` / `vcn28-supply` / `vcn33-supply` | 指向 regulator 节点 | 驱动里 `reg_VCN18/28/33` 为 NULL，`regulator_enable()` 全被 `if (reg_X)` 跳过，CONSYS 在缺电状态下跑 |

### 3.2 regulator 容器（最容易踩的一处）

主线 `mt6357-regulator.c` 认的是**连字符名字、容器叫 `regulators`**：

```dts
&mt6358_pmic {
	regulators {
		ldo-vcn18      { /* 原 phandle 保留 */ regulator-always-on; };
		ldo-vcn28      { regulator-always-on; };
		ldo-vcn33-wifi { regulator-always-on; };
	};
};
```

厂商 blob 里是容器 `mt6358regulator` + 下划线子节点 `ldo_vcn18` / `ldo_vcn28` /
`ldo_vcn33_wifi`（后者还没有 `compatible`），**一个都对不上**，所以每个 rail 都拿不到，
日志会是三条 `Regulator_get VCN_1V8/VCN_2V8/VCN33 fail`。

三条硬规则：

1. **克隆**而不是改名：树里别处已按 phandle 引用这些节点，改名会让引用悬空。
2. 新旧节点 phandle 相同时**必须删掉旧的三份**，否则 `of_find_node_by_phandle()` 拿到旧的，等于没修。
3. 三个节点都要 `regulator-always-on`。否则 `regulator_late_cleanup()` 会在**启动末期**
   把它们当"没人用"关掉——屏幕停在 `vcn28: disabling`，USB gadget 还在枚举（RNDIS 可见）
   但用户态服务全没起来。厂商把 vcn18/vcn28 写成 `regulator-fixed`（关不掉），语义相同，
   所以这是等价做法，不是规避。

`mt6358regulator` 容器和其余 39 个子节点要**保留**：`msdc` 的 `vmmc/vqmmc`、`ufshci` 的
`vcc` 还按 phandle 引用 `ldo_vmch/ldo_vmc/ldo_vemc`，整棵删会让 SD/UFS 失去电源。

### 3.3 `wifi@180f0000`

```dts
wifi@180f0000 {
	compatible = "mediatek,wifi";
	reg = <0 0x180f0000 0 0x1100>,      /* WIFI-HIF */
	      <0 0x10212180 0 0x006c>,      /* CQDMA */
	      <0 0x10001000 0 0x1000>,      /* INFRACFG_AO */
	      <0 0x180e0000 0 0x0070>;      /* CONN remap */
	interrupts = <GIC_SPI 290 IRQ_TYPE_LEVEL_LOW>,
	             <GIC_SPI 118 IRQ_TYPE_LEVEL_LOW>;
	clocks = <&infracfg CLK_INFRA_CQ_DMA>;
	clock-names = "wifi-dma";
	hardware-values = <0x00000788>, <0x000a5800>, <0x000a5800>;
};
```

| 项 | 说明 |
|---|---|
| `interrupts`（两个） | AHB 驱动 `irq_of_parse_and_map(node, 0/1)` 取 HIF 与 DMA 中断。缺了则固件发来的 D2H 中断无人服务，`nicpmSetDriverOwn()` 一直等到超时（512 次轮询） |
| `interrupt-parent` | **不要自己挑 GIC 节点**。树里第一个 `arm,gic-v3` 未必能服务这两条线：能拿到 irq 号但 `request_irq()` 返回 `-EINVAL`。做法是照抄 `consys` 的 phandle；它没有该属性就不写，让节点像 consys 一样从根继承 |
| `hardware-values` | 三个数：HW code、固件**载入**地址、固件**启动**地址。第三个必须真实存在（`0xa5800`），它决定 Wi-Fi Start 传什么 |
| `clocks` | 厂商旧编号 `78` 主线不认（`of_clk_hw_onecell_get: invalid index 78`），要改成 `CLK_INFRA_CQ_DMA`（本板映射为 49 / `CLK_IFR_CQ_DMA`） |
| `reg` 4 段 | 与厂商一致即可；不足 4 段的基线才需要补 |

### 3.4 其它

- `btif@1100c000`：`compatible = "mediatek,btif"`，时钟名 `btifc` / `apdmac`（`btif_plat.c` 按名字取）。
  这个节点厂商 blob 里本来就有，一般不用动。
- `reserved-memory`：`consys-reserve-memory` 2 MB `no-map` 就够。**不需要** `mediatek,wifi-reserve-memory`——
  本机厂商 DTS 里根本没有它，`gWifiRsvMemPhyBase[0x0]` 是正常状态，不是故障。
- 合并脚本的检查点（每次改完 DTB 必看）：

```
consys pmic    : phandle 0x64
wifi hif       : interrupts 290/118, parent inherited from root
consys wiring  : vcn18-supply=0x79 vcn28-supply=0x7c vcn33-supply=0x89
```

---

## 4. 内核配置：内建 / 模块的划分是硬约束

### 4.1 Kconfig 与模块划分

| 项 | 值 | 为什么 |
|---|---|---|
| `CONFIG_MTK_COMBO` | `y` | `wmt_drv/Makefile` 把**整个目标文件列表**包在 `ifneq ($(CONFIG_MTK_COMBO),)` 里；为空时一个 .o 都不编，表现为链接期几百个 `mtk_wcn_*` 未定义 |
| `CONFIG_MTK_COMBO_CHIP` | `"CONSYS_6771"`（带引号） | 厂商 Makefile 用 `$(filter "CONSYS_6771", $(CONFIG_MTK_COMBO_CHIP))` 选平台文件和 HIF |
| `CONFIG_MTK_COMBO_CHIP_CONSYS_6771` | `y` | 上面那个字符串符号的 default 条件 |
| `CONFIG_MTK_BTIF` | `y` | 给 `stp_btif.o` 用；没有它 `mtk_wcn_consys_stp_btif_tx()` 走 `__weak` 空实现，**STP "发送成功"但一个字节都没出去** |
| `CONFIG_CFG80211` | `m` | 见 4.3 |
| `CONFIG_MTK_WCN_CONSYS/_GEN3/_BT_HCI` | 关 | 旧手工移植树的符号，新树不看 |

内建 / 模块的划分：

| 组件 | 形式 | 原因 |
|---|---|---|
| `wmt_drv`、`wmt_chrdev_wifi`、`btif`、`bt_drv`、`gps_drv`、`fmradio_drv` | `obj-y` 内建 | 它们互相引用未导出符号，模块化过不了 modpost；`wmt_drv` 还必须先于任何用户态动作建出 `/dev/wmtdetect` |
| `wlan_drv_gen3` | `obj-m`（`wlan_drv_gen3.ko`） | 引用 `cfg80211` 符号，而 `cfg80211=m` |
| `cfg80211` | `m` | 见 4.3 |

两个厂商 Makefile 陷阱各踩过一次，都值得记：

- 全局 `export CONFIG_WLAN_DRV_BUILD_IN=y` 会让 `wlan_drv_gen3` 一直走内建分支，
  于是模块引用 cfg80211 符号全部变成 vmlinux 链接错误。现在这个变量只在
  `wmt_drv` / `wmt_chrdev_wifi` 内部声明。
- `export CONFIG_WLAN_DRV_BUILD_IN=y<TAB># 注释` 会把值变成 `"y\t"`，`ifeq (...,y)` 判定为假，
  两个本该内建的模块变成模块。注释必须单独一行。

### 4.2 必须钉死的 make 变量

| 变量 | 值 | 不钉的后果 |
|---|---|---|
| `MTK_PLATFORM_WMT` / `TARGET_BOARD_PLATFORM_WMT` | `mt6771` | `wmt_drv/Makefile` 用它们拼 `common_main/platform/$(CONNSYS_PLATFORM).o`；为空则**平台层整天不编**，所有平台函数落到 `__weak` 桩，运行期表现是"什么都没发生"（chip id 0、无 `/dev/stpwmt`） |
| `WLAN_CHIP_ID` | 由 `CONFIG_MTK_COMBO_CHIP` 推导（gen3 的 Makefile 自己处理） | 推导失败会**静默**退到 `MT6630`/SDIO HIF，链接期一堆 `mtk_wcn_hif_sdio_*` 未定义 |

本移植的做法：`wmt_drv/Makefile` 里 `CONNSYS_PLATFORM` 默认 `mt6771`、**无条件**加入
`platform/mt6771.o`，并用 `$(warning)` 把三个变量打进构建日志。不要依赖构建系统传进来的变量。

### 4.3 为什么要 `CONFIG_CFG80211=m`

cfg80211 在自己的初始化里用 `request_firmware()` 读 `regulatory.db`。内建时这个初始化是
`late_initcall`，**早于根文件系统挂载**，加载必然失败：

```
cfg80211: failed to load regulatory.db
```

后果不是"少个数据库"而是：监管域恒为 world，5 GHz 全部变成 PASSIVE-SCAN，主动扫 5 GHz 直接
`-EINVAL`，`iw reg set CN` 也无效。做成模块后由 udev/modprobe 在根文件系统就绪后加载，
数据库就能读到；CQ 命令行的 `cfg80211.ieee80211_regdom=CN` 才真正生效（那是只读
`module_param`，只能在启动参数里给，ESP 的四个菜单项都带着它）。

### 4.4 两个驱动源码开关

| 开关 | 值 | 说明 |
|---|---|---|
| `CFG_OVERRIDE_FW_START_ADDRESS`（`wlan_drv_gen3/include/config.h`） | `1` | 驱动从 DT 读到的固件启动地址**必须**真的传给 Wi-Fi Start。为 0 时读到地址却在发送时传 0，固件下载完成后永远不启动，表现为 READY 位不置、mailbox 停在 0x2/0x38 |
| `MTK_MET_PROFILING_SUPPORT`（`wlan_drv_gen3/Makefile`） | `no` | 模块形式下 `kallsyms_lookup_name` 不再导出（5.7 起），它只服务 MET 跟踪输出，关掉即消除引用，数据通路不受影响 |

### 4.5 构建自检（没有这两行说明配错了）

```
CC .../wmt_drv/common_main/platform/mt6771.o      # 平台层进了编译
CC .../wlan_drv_gen3/os/linux/hif/ahb_sdioLike/ahb.o   # 是 AHB HIF，不是 hif/sdio
```

`CONFIG_MTK_COMBO` / `MTK_BTIF` / `CFG80211=m` 要在 `make olddefconfig` **之后**用
`scripts/config` 显式设置并 grep 断言。改 `work/` 下的解包副本不算数——CI 从来不读它。

---

## 5. 供电与时钟（A-die 能起来的前提）

A-die 要工作，除了 VCN18/28/33，还需要 **XO 时钟缓冲**和正确的 VCN33 模式：

| 项 | 做法 | 依据 |
|---|---|---|
| VCN33 硬件模式 | 写 MT6358 `0x1d1e` bit1 = 1、`0x1d24` bit1 = 0，让 SPM 能驱动这路轨 | 厂商注释里的真实寄存器；写在 `mt6771.c` 的 BT/WIFI 3.3 V 分支 |
| XO_WCN（`CLK_BUF_CONN`） | 三步：PMIC `DCXO_CW00_CLR=0x78c` 清 `XO_EXTBUF2_MODE`（mask 0x3 shift 3）→ `DCXO_CW00_SET=0x78a` 写 mode 0 → `pwrap 0x1000d000+0x184` 置 `DCXO_ENABLE` bit1 | `clkbuf_v1/mt6771/mtk_clkbuf_hw.c`。核心代码只在 `co_clock_type != 0` 时调它，本板是 0（stock 靠 clkbuf 驱动 probe 的默认值），所以在 `a3_wlan_rails_on()` 里直接调一次 |

两个**不要做**（都试过，都有害）：

- 不要重写 SPM `PWRON_CONFG_EN`（`0x10006000`）：bootloader 已经配好（读回 `0x3`），
  写入 `0x0b160001` 反而把它改成 `0x1`。
- 不要给 `DCXO_ENABLE` 置 bit1：写之前该寄存器已是 `0x1`（XO 本来就开），叠加 bit1 后
  CONSYS 直接失联（`wcIR=0`、`cpupcr=0`、`hw_check` 失败）。实验入口保留为
  `a3_clk_mode=1/2/3`，默认 0。

---

## 6. 用户态契约（a3wcn 复刻的两个原厂程序）

原厂上电链是三个只做 ioctl/read/write 的程序，不需要 HAL、不需要 binder：

| 原厂 | 复刻 | 节点 | 干什么 |
|---|---|---|---|
| `wmt_loader` | `a3wcn load` | `/dev/wmtdetect` | 读 chip id、告诉驱动、触发整个 connectivity 模块初始化 |
| `wmt_launcher` | `a3wcn serve` | `/dev/stpwmt` | 设 STP 传输模式；应答内核的 `srh_patch` |
| `wlan_assistant` | `a3wcn nvram` | `/dev/wmtWifi` | 把 1024 字节 NVRAM 喂进驱动 |
| `libwifi-hal` | `a3wcn on` | `/dev/wmtWifi` | 阻塞写 `"1"`，完成上电+打补丁+probe |

### 6.1 节点不是模块加载后就有的

`wmt_drv` 加载只建 `/dev/wmtdetect`。`/dev/stpwmt`、`/dev/wmtWifi` 由 `WMT_init()` / `WIFI_init()`
创建，而它们**只有** `COMBO_IOCTL_DO_MODULE_INIT` 能触发。所以"modprobe 完等 `/dev/wmtWifi`
出现"永远等不到——这是最容易被写成错误服务脚本的一步。

### 6.2 `/dev/wmtdetect`：顺序不能换

```
GET_SOC_CHIP_ID → SET_CHIP_ID → MODULE_CLEANUP → DO_MODULE_INIT → GET_ADIE_CHIP_ID
```

| ioctl | 编号（arm64） | 备注 |
|---|---|---|
| `COMBO_IOCTL_GET_CHIP_ID` | `0x80047700` | |
| `COMBO_IOCTL_SET_CHIP_ID` | `0x40047701` | |
| `COMBO_IOCTL_GET_SOC_CHIP_ID` | `0x80047703` | 返回 `PLATFORM_SOC_CHIP = 0x6771` |
| `COMBO_IOCTL_DO_MODULE_INIT` | `0x80047704` | 一次性，内部有 `init_before` 守卫 |
| `COMBO_IOCTL_MODULE_CLEANUP` | `0x80047705` | **nr 5**；nr 8 是 `DO_SDIO_AUDOK`，调错会跑 SDIO autok |
| `COMBO_IOCTL_GET_ADIE_CHIP_ID` | `0x80047709` | A-die 存活检查，最后一步 |

两个 chip id 千万别混：`0x6771` 是用户态要传的那个（`do_wlan_drv_init()` 的 gen3 case 列表里
有它，其它值会落到 `default` 选 **gen4**，本板没编，表现为静默无 wlan0）；`0x0788` 是驱动内部从
`0x18070008` 读回的 CONSYS 硬件码，只用于比较，不从 ioctl 出来。

### 6.3 `/dev/stpwmt`：先设模式，再应答

- `WMT_IOCTL_SET_STP_MODE = 0x4004a005`，参数是打包值：
  `bits[3:0]` 传输（3 = `STP_BTIF_FULL`）、`bits[7:4]` FM（2 = 公共接口）、`bits[15:8]` 波特率。
  原厂传 **`0x23`**。漏掉这步 `hifType` 保持 0 = UART，命令"发出去"但一个字节都不写。
- `WMT_IOCTL_SET_LAUNCHER_KILL`：告诉驱动本进程可以随时死，别把残留 STP 状态当故障。
- 命令通道**不是 ioctl**：内核用 `wmt_ctrl_ul_cmd()` 把 ASCII 命令放进 `cCmd` 并
  `wait_for_signal_timeout(6 s)`，用户态必须 `poll()` → `read()` → `write("ok")`。
  `read()` 不阻塞，用阻塞读会 100% CPU 空转且永远看不到命令。

会出现的命令只有 `srh_patch`（本板必现）、`srh_rom_patch`（本板不走）、`open_stp`/`close_stp`/
`baud_*`（仅 UART）、`update_patch_version`（可能，回 `ok` 即可）。

`srh_patch` 的应答是**补丁清单**，不是文件内容：

```
WMT_IOCTL_SET_PATCH_NUM   0x4004a00e   int(2)      只能设一次，0<n≤10
WMT_IOCTL_SET_PATCH_INFO  0x4008a00f   struct ×2   凑满 n 次才发布
   struct { UINT32 dowloadSeq; UINT8 addRess[4]; UINT8 patchName[256]; }  /* 264 B，无填充 */
```

文件名与目标地址都来自补丁头，不看文件名排序：

| 文件 | 头 byte24 | count/seq | 目标地址（低字节清零） | 先下 |
|---|---|---|---|---|
| `ROMv4_be_patch_1_1_hdr.bin` | `0x21` | 2 / **1** | `0xf0078000`（EMI） | ✅ |
| `ROMv4_be_patch_1_0_hdr.bin` | `0x22` | 2 / **2** | `0x00098000`（MCU） | 后 |

`byte24` 的低半字节是 seq、高半字节是 count；它同时是地址的最低字节，所以地址必须清零低字节。

### 6.4 `/dev/wmtWifi`

| 动作 | 语义 |
|---|---|
| `write("1")` | `mtk_wcn_wmt_func_on(WIFI)`：上电 → 打补丁 → WLAN probe。**阻塞几十秒**，按 60 s 预算，不要按 1 s |
| `write("0")` | `func_off` |
| `write("WR-BUF:NVRAM" + data)` | 把 NVRAM 交给驱动。`data` 长度必须**正好 1024** |

NVRAM 是这条链上最反直觉的一条：驱动**不读文件**。`kalCfgDataRead16()` 只是从内存
`g_aucNvram` 拷贝（读文件的分支被 `#if 0` 掉了），而 `g_aucNvram` 只由上面的写填。
所以那种"把 nvdata 分区挂到 `/mnt/vendor/nvdata` 让内核去读"的思路是无效的。

尺寸：`nvdata` 分区里的 `WIFI` 是 1026 字节（记录 + 2 字节尾标记），驱动要
`CFG_FILE_WIFI_REC_SIZE = 1024`（`CFG_SUPPORT_PCC=1` → `EXTEND_NVRAM_SIZE=1024`）。
发 1026 会被 handler 拒掉，`write` 得到 `-ENOTSUPP(524)`，然后 `fgNvramAvailable` 始终为 0，
表现为 MAC 随机、`NVRAM WARNING: Err = 0x01` 被当成 BSS、5 GHz 打不开——所以 a3wcn 在
发之前截到 1024 字节。被拒是**警告**而不是致命错误：驱动用默认值也能上电，只是降级。

### 6.5 bringup 的完整顺序与重试

```
a3wcn load       GET_SOC_CHIP_ID → SET_CHIP_ID(0x6771) → MODULE_CLEANUP → DO_MODULE_INIT
a3wcn serve      SET_STP_MODE(0x23) → SET_LAUNCHER_KILL → poll/read/write("ok") 常驻
a3wcn nvram      write("WR-BUF:NVRAM" + 1024 B)
a3wcn on         write("1")，等 wlan0 出现
```

重试放**用户态**，每次间隔 5 秒、最多 3 次。原因是失败之后 WMT 和 WLAN 驱动会自己做整芯片
复位（约 3 s，重新下补丁、重跑 `sw_init`），而那个复位**只在请求失败之后才开始**。
在驱动里重试只会重新探测刚失败的状态，还会占满 WMT worker 的预算，把 func-on 半路拆掉
（`opId(32) completion timeout`）。所以内核侧 `A3_WIFI_PROBE_RETRIES 0`、
`A3_WIFI_PROBE_SETTLE_MS 0`、`A3_OWN_WINDOW_MS 512`。

### 6.6 开机服务

systemd 用 `Tools/wifi-userspace/a3-wifi.service`，OpenRC 用同一目录下的
`a3-wifi.openrc`（fnOS 走 systemd，Alpine 一类走 OpenRC）。两者做同一件事，
改了一个要同步另一个，否则会变成"只在某个发行版上起不来"的 WiFi bug：

- `WantedBy=multi-user.target`、`After=local-fs.target systemd-udevd.service`。
  上电要几十秒，不该卡 sysinit；NetworkManager 同在 multi-user，wlan0 晚几秒出现没关系。
- `ExecStartPre=modprobe -q cfg80211` / `modprobe -q wlan_drv_gen3`（wlan 驱动依赖 cfg80211）。
- `ExecStart=/usr/bin/timeout 200 /usr/sbin/a3wcn bringup -f /lib/firmware -t 150s`
  ——`-t` 是 `flag.Duration`，**必须带单位**；写成 `-t 150` 会让单元每次在参数解析阶段
  就以 status=2 失败，而且看起来像"WiFi 起不来"。
- `AssertPathExists=/lib/firmware/WMT_SOC.cfg`：固件缺失要报错，不能静默跳过。

OpenRC 没有 `ConditionPathExists`，等价检查放在 `start_pre()`/`start()` 里，缺设备时
`ewarn` 后正常返回；它**故意不声明 `provide net`**——wlan0 只是上网的一条路，usb0 是另一条，
声明了会让 sshd 之类去等几十秒的上电、而这步在 NVRAM 缺失时本来就可能失败。

---

## 7. 完整时序（这一节是排查时的对照表）

```
[内核启动] wmt_detect_driver_init → /dev/wmtdetect
a3wcn load  → DO_MODULE_INIT → WMT_init() → /dev/stpwmt + /dev/wmtWifi
a3wcn serve → SET_STP_MODE 0x23
a3wcn nvram → 1024 B 进驱动
write("/dev/wmtWifi","1")
  → opfunc_pwr_on: CONSYS 上电（CONN_PWR_CON、SPM ack、EMI remap）
  → wmt_core_stp_init → wmt_core_hw_check：读 CONSYS 硬件码 0x0788，选 SOC ic ops
  → mtk_wcn_soc_sw_init()
       srh_patch（用户态回 SET_PATCH_NUM + 2×SET_PATCH_INFO）
       patch(1_1) 315 片 → patch(1_0) 230 片，每片一个 ACK，末片必须真的收到
       init_table_3：一次 WMT reset（只一次，在两片都下完之后）
       set_mcuclk_table_4：三条 MCU 时钟命令
       STP ready 标志（纯主机侧，不发给芯片）
       set_chipid：01 02 05 00 11 71 67 00 00
       efuse / ext component / BT TSSI / 天线交换
       mtk_wcn_soc_calibration：RF 校准（失败会以 -9 中止上电）
       coex（在本板上排在校准之后）/ osc type / strap
       co-clock enabled
  → wmt_func_wifi_on → AHB HIF probe（HifAhbPltmProbe）
  → nicpmSetDriverOwn：WHLPCR bit8 置起（正常 15~21 次轮询）
  → nicInitializeAdapter：Chip ID[6771] Version[E1]
  → kalFirmwareOpen：/lib/firmware/WIFI_RAM_CODE_6759
  → FW download end（480 KB）
  → A3 wifi-start: status=0 loadAddr=0x000a5800 startAddr=0x000a5800
  → WCIR bit21 WLAN_READY
  → wlan0 注册
```

用户态侧看这一段就够：

```
DRIVER OWN, status=1 count=15
FW download end
A3 wifi-start: status=0 loadAddr=0x000a5800 startAddr=0x000a5800
wlan0 is up
```

---

## 8. 验证

```sh
# 1. 节点与模块
ls -l /dev/wmtdetect /dev/stpwmt /dev/wmtWifi
lsmod | grep -E 'cfg80211|wlan_drv_gen3'      # 这两个是模块
grep -E 'CONFIG_MTK_COMBO=|CONFIG_MTK_BTIF=|CONFIG_CFG80211=' /boot/config-$(uname -r)

# 2. 服务
systemctl status a3-wifi --no-pager
journalctl -u a3-wifi -b --no-pager | tail -30

# 3. 上电链
journalctl -k -b --no-pager | grep -iE \
 'Regulator_get|CONSYS-HW|WMT-CORE|srh_patch|patch dwn|init_table_3|set_mcuclk_table_4|set chipid|calibration|co-clock|HifAhbPltmProbe|nicpmSetDriverOwn|WIFI_RAM_CODE|FW download|wifi-start|WLAN_READY' \
 | tail -60

# 4. 接口与射频
ip -br link show wlan0
iw dev wlan0 info
iw reg get                       # 期望 country CN
iw dev wlan0 scan | grep -E 'freq|SSID' | head
iw dev wlan0 scan freq 5180 5200 5220 5240 | head   # 5 GHz（regdom=CN 后应当允许 active scan）

# 5. NVRAM 生效（MAC 不是随机、不是 00:0a:xx）
ip link show wlan0 | grep ether
```

分阶段判据：

| 观察 | 说明 |
|---|---|
| `/dev/wmtdetect` 有，其它两个没有 | `wmt_drv` 在，但 `DO_MODULE_INIT` 没跑（或 `mt6771.o` 没编） |
| `GET_SOC_CHIP_ID` 返回 0 | 平台层没编（见 4.2），不是芯片坏了 |
| 两片补丁都 `ok`，`init_table_3` 失败 | 补丁载荷/头长不对，或 STP 序号错位（见 9.3） |
| `nicpmSetDriverOwn` 轮询 512 次 | HIF 中断、STP ready 或 A-die 电源/时钟三选一 |
| `FW download end` 后 READY 不置 | `CFG_OVERRIDE_FW_START_ADDRESS` 或 `hardware-values` 的启动地址 |
| `wlan0` 有、连不上、日志刷 `Reject this connecting request` | 驱动遗留的 connected 状态（见 9.4） |
| 只有 2.4 GHz | NVRAM 没喂/尺寸错/国家码为空 |

---

## 9. 4.4 → 6.18 的坑

分三类。**第一类是静默的**，代价最大：不报错，只是"什么都没发生"。

### 9.1 构建与配置的静默陷阱

| # | 坑 | 现象 | 正确做法 |
|---|---|---|---|
| 1 | 厂商 Makefile 用 `ifneq ($(CONFIG_MTK_COMBO),)` 包住整个目标列表 | 一个 .o 都没编，链接期成百个 `mtk_wcn_*` 未定义 | 确认 `CONFIG_MTK_COMBO=y`，并在构建日志里 grep `wmt_drv/` 有 CC 行 |
| 2 | `$(filter "CONSYS_6771", …)` 的模式**带引号** | 平台文件不编，或被静默换成 MT6630/SDIO HIF | 字符串符号带引号，或干脆无条件加入目标文件 |
| 3 | `VAR := $(TARGET_BOARD_PLATFORM_WMT)` 之类全空 | `platform/$(VAR).o` 变成 `platform/.o`，整层丢失 | 默认值 + `$(warning)` 打进日志 + 无条件加入 |
| 4 | `export VAR=y<TAB># 注释` | 值变成 `"y\t"`，`ifeq` 判假，内建/模块划分反了 | 注释单独一行 |
| 5 | `defconfig` 不在 git 里（由补丁生成 `work/` 副本） | 改了配置但 CI 从没看过，模块为空 | `scripts/config --file $SRC/.config` + `olddefconfig` + grep 断言，失败 `exit 1` |
| 6 | 内建代码引用模块符号 | `ld`/`modpost` 报一整屏 `cfg80211_*` 未定义 | `cfg80211=m` 时 WLAN 驱动必须 `=m` |
| 7 | 模块引用未导出符号 | `modpost: "kallsyms_lookup_name"/"vfs_read"/"sched_setscheduler" undefined` | 换导出等价物（`kernel_read/kernel_write`、`sched_setattr_nocheck`）或关掉该功能 |
| 8 | Kconfig `---help---` | `Kconfig:357 syntax error` | 改 `help` |
| 9 | 主线开 `-Wenum-int-mismatch` | 头文件 `UINT32` 与定义里的枚举不一致直接报错 | 按头文件改定义（厂商工具链不查这个） |
| 10 | `objcopy` 以最低段地址算基址，空 `.plt` 落在 0 | `Image: file truncated` | `OBJCOPYFLAGS_Image += -R .plt -R .iplt -R .igot -R .igot.plt` |

### 9.2 API 断裂清单（编译能碰到的）

`include/wcn_compat.h` 里用 `-include` 兜住了一批，其余逐处改：

| 4.4 写法 | 6.18 做法 | 起始版本 |
|---|---|---|
| `struct timeval` / `struct timespec` / `do_gettimeofday` | `timespec64` / `ktime_get_real_ts64` | 5.6 |
| `ktime_to_timespec()` | `ktime_to_timespec64()` + 本地转换 | 6.6 |
| `ioremap_nocache()` | `ioremap()` | 5.11 |
| `netif_rx_ni()` | `netif_rx()` | 5.18 |
| `dma_zalloc_coherent()` | `dma_alloc_coherent()`（已自带清零） | 5.0 |
| `set_fs/get_fs/get_ds/mm_segment_t` | 整套删除 | 5.10 |
| `__vfs_read` / `__vfs_write` | `kernel_read` / `kernel_write` | 4.20 |
| `fd->f_op->llseek` | `vfs_llseek` | 4.20 |
| `access_ok(VERIFY_x, a, l)` | `access_ok(a, l)` | 5.0 |
| `init_timer()` | `timer_setup(t, fn, 0)` | 4.15 |
| `struct timer_list.data` + `from_timer()` | `timer_container_of()` | 6.15 |
| `class_create(THIS_MODULE, name)` | `class_create(name)` | 6.4 |
| `proc_create` + `file_operations` | `proc_ops`（22 处，字段 `read`→`proc_read` 等） | 5.6 |
| `platform_driver.remove` 返回 `int` | 返回 `void`（用 thin wrapper 包住原 int 函数） | 6.11 |
| `register_syscore_ops(&ops)` | `register_syscore(&syscore)`（`struct syscore` 包一层） | 6.0 |
| `.suspend/.resume` 两参 | 加 `void *data` | 6.x |
| `thermal_zone_of_device_ops` / `devm_thermal_zone_of_sensor_register` | `thermal_zone_device_ops` / `devm_thermal_of_zone_register`，`get_temp(struct thermal_zone_device*, int*)` | 6.x |
| `vma->vm_flags` 可写 | `vm_flags_clear()` | 6.3 |
| `flush_scheduled_work()` | `flush_workqueue(system_wq)` | 5.x |
| `task_struct.state` | `__state`（`READ_ONCE`） | 5.14 |
| `wakeup_source_register(dev, name)` | 去掉 name | 5.x |
| `netif_napi_add(dev, napi, poll)` | 末尾加 `NAPI_POLL_WEIGHT` | 6.1 |
| `MODULE_SUPPORTED_DEVICE` | 删除 | 5.13 |
| `FB_EVENT_BLANK` | 兼容头补 `0x09`（主线不会触发） | 5.x |
| `copy_from_user` 动态长度 | `min_t(..., sizeof(dst))` 钳制 | 6.x |
| **cfg80211** `station_parameters.supported_rates / ht_capa / vht_capa` | 字段已删；不要机械替换成 `NULL`（会变成 `NULL->member`），整块移除 | 6.9 |
| `wireless_dev.current_bss` / `ssid_len` | 移到 `wdev->u.client` | 6.9 |
| `cfg80211_roam_info.bss` | `links[0].bss` | 6.9 |
| `cfg80211_ch_switch_notify` / `cfg80211_cac_event` | 加 `link_id` 等新参数 | 6.x |
| `cfg80211_ops.mgmt_frame_register` / `set_default_mgmt_key` 等 | 已删或加 `link_id`，用包装函数适配 | 6.13 |
| `tty_ldisc_ops` 全部回调 / `tty_register_ldisc` / `TTY_LDISC_MAGIC` / `n_tty_ioctl_helper` | UART-STP 整条路径不可达，`#if 0` 保留源码，入口做 no-op | 6.x |
| `sched_setscheduler`（未导出） | `sched_setattr_nocheck` 包装 | 5.x |
| `__dma_flush_area` / `__dma_unmap_area` | `dma_sync_single_for_device/cpu(dev, virt_to_phys(p), len, dir)` | arm64 内部接口，主线无 |

### 9.3 驱动语义坑（编译通过之后才会遇到）

按踩到的顺序，每条的"现象"都是真实日志形态：

**① BTIF 传输没有 DMA cache 维护 → 握手时好时坏**

- 现象：同一份代码，`nicpmSetDriverOwn` 这次 `count=15` 成功，下次 `count=514` 超时；
  加 settle 延时没用。补丁"下载成功"但固件还是崩在 `sys_patch_bin_t.c:2371`。
- 原因：厂商 BTIF 在 TX 填完 vFIFO 后 `__dma_flush_area()`、RX 交上去之前
  `__dma_unmap_area()`；本移植重写的那份两处都没有。设备读到旧行、CPU 也读到旧行。
- 做法：**整份用 android10 的 `btif/`（8a55af5）原样替换**，只改三个调用点成
  `dma_sync_single_for_device/for_cpu`。不要"再调一调时序"。
- 连带结论：之前为绕开这个问题加的一堆 workaround（见 ③④）在真实传输到位后都要撤。

**② STP 没置 ready → driver-own 永远等不到**

- 现象：`[STP] mtk_wcn_stp_psm_enable: STP Not Ready`，随后
  `nicpmSetDriverOwn` 轮询 512 次超时，`WCIR` 有 CHIP_ID 但 WLAN 不交所有权。
- 原因：`mtk_wcn_stp_psm_enable()` 要求 `is_ready() && is_enable() && full 模式`。
  enable 和 full 模式都是真的（补丁 545 个分片逐个 ACK 就证明），唯一为假的是 `is_ready()`；
  `mtk_wcn_stp_ready()` 只能经 `WMT_STP_CONF_RDY` 到达，而它唯一的上游
  `_wmt_soc_mode_ctrl()` 被 `pda_dl_patch_flag` 挡住，**MT6771 永不设置**。
- 做法：在 `sw_init` 补丁阶段之后直接发 `WMT_STP_CONF_RDY`（纯主机侧标志，不发给芯片），
  开关 `A3_STP_SET_READY = 1`。
- 不要用 `_wmt_soc_mode_ctrl()` 整条序列：它开头要发 `init_table_1_2` 问芯片 STP 选项，
  而用户态早已把两边设成 BTIF full，芯片不会应答，`sw_init` 直接 -2，整次上电被拆掉。

**③ ROM patch 的头长：30 字节，两片相同**

- 现象（用错时）：`EMI+0x78000 = 0x000081cc`（那是 `u4PatchAddr`，说明头部被当代码发了），
  之后 MCU 不应答、`cpupcr` 停在 ROM 空闲循环。
- 真相：文件头是 48 字节 `struct wmt_rom_patch` + 2 字节校验，但**内核只砍 28+2=30**。
  剩下那 20 字节（type/CRC/checksum）厂商确实会下发——stock 日志里的正文长度
  314092 / 229304 就是"文件大小 − 30"。所以不要去"修正"这个头长。
- 做法：`A3_ROMV4_HDR_LEN = 0`、`A3_PPATCH_HDR_LEN = 0`，
  两片都走 `sizeof(WMT_PATCH)` + `OPT_PATCH_CHECKSUM` 的 30 字节。
- 反面教材：曾按"50 = 48+2"改，理由是"偏移 50 处是 `0x60500096`，像正文首字"。
  那个值在正文起点之后第 20 字节，不是首字；照它改之后补丁确实"能下完但 MCU 不认"。
- 也不要给 P patch 保留 24 字节头（曾用来消 `sys_patch_bin_t.c:2371` 断言）：
  那个断言的真因是 ①（传输损坏）。传输修好后保留头部会直接炸在 `EVA=0x98006`，
  正好是 P patch 区起点后 6 字节——就是多出来的头。

**④ patch 之后不要 flush STP、不要每片 reset、不要静默窗口、不要 best-effort**

| 试过的做法 | 结果 | 正确做法 |
|---|---|---|
| 每片补丁后 reset | `init_table_3 fail`，早期也失败过 | 两片都下完后**只 reset 一次** |
| 补丁后 `mtk_wcn_stp_flush_context()` | 主机 seq 归零而 MCU 还在数，之后所有帧被丢 | 不 flush；两者是互斥策略，只有"不 reset"时才谈得上 flush |
| 补丁后静默 150 ms | 只是把 `cpupcr` 从 0x1170 挪到 0x16690，仍不应答 | `A3_PATCH_SETTLE_MS = 0` |
| `A3_PATCH_BEST_EFFORT` / `A3_RESET_BEST_EFFORT` / `A3_SW_INIT_BEST_EFFORT` | 链路已坏还继续跑，产生大量误导性超时 | 全关，失败就如实失败 |
| 末片 ACK 丢了也当成功 | 掩盖固件没接收 | 严格失败（stock 是 3×20 ms 重试后报错） |
| 跳过 `set_mcuclk_table_4` / `set_chipid` | 当时是"它们失败"，其实失败原因是 ① | 传输修好后两者都能过，**必须发**：不发 MCU 就没有时钟配置和平台 id，表现正是 driver-own 不通过 |
| 跳过 RF 校准 | 2.4 GHz 能连、5 GHz 收不到任何东西 | 默认执行；确需回退用 `/proc/a3_rf_cal`（运行时开关，`echo 1` 下次上电跳过），不要改编译开关 |

**⑤ 固件启动地址没传下去 → READY 永不置起**

- 现象：`FW download end` 之后 `Waiting for Ready bit timeout, Device to Host MailBox 0x2/0x38`，
  `WCIR` 的 bit21 始终为 0。
- 原因：`wlanAdapterStart()` 从 DT 的 `hardware-values` 读到载入/启动地址，但发送 Wi-Fi Start 时
  走的是 `#if CFG_OVERRIDE_FW_START_ADDRESS` 的 `#else` 分支，传 0。
- 做法：`CFG_OVERRIDE_FW_START_ADDRESS = 1`，并确认 DT 第三个数是 `0x000a5800`。
- 顺带：READY 轮询原本只有约 1 s（105×10 ms），480 KB 固件启动不够，`A3_READY_POLL_ITER = 500`
  给到 5 s，并且每 10 次打印一次 mailbox/WCIR，超时才能区分"在推进"和"完全没声"。

**⑥ 在 WMT worker 里重试/触发复位 → 自己把自己锁死**

- 现象：`whole chip reset start` 之后再也等不到 `Whole chip reset end`，
  之后每次探测都在 8~20 ms 内失败、寄存器全 0（`Resetting[1] NoAck[1]`）。
- 原因：probe 跑在 `mtk_wmtd_worker` 线程里，而整芯片复位也依赖这个线程推进。
  在 worker 里触发复位是死锁；在里面重试还会超出 worker 的操作预算，
  把正在进行的 func-on 拆掉（`opId(32) completion timeout`）。
- 做法：内核侧只等待（`mtk_wifi_is_resetting()` 轮询 5 s），复位与重试交给用户态的
  3×5 s 循环（见 6.5）。

**⑦ Y 字形：driver-own 通过但 connect 永远被拒**

- 现象：`mtk_cfg80211_connect: Reject this connecting request` 无限重复，
  NetworkManager 报 `ssid-not-found`；接口在重新加载模块前不可用。2.4 → 5 GHz 切换必现。
- 原因：驱动里有个"cfg80211 还认为连着、驱动已 DISCONNECTED"的过渡分支，本意是让 supplicant
  重试一次。但 `__cfg80211_disconnected()` 只清 `wdev->connected` 和 `ssid_len`，
  **不清 `connected_addr`**，所以用 `!is_zero_ether_addr(connected_addr)` 判断时该分支永远为真，
  每次重试都被拒。
- 做法：判断改用 `wdev->connected`（三处 helper 都改）；真处于过渡态时先
  `cfg80211_disconnected(dev, DEAUTH_LEAVING, NULL, 0, true, GFP_KERNEL)` 告诉 cfg80211，
  再回 `-EALREADY`。

**⑧ 5 GHz / 监管域**

- 只有在 NVRAM 记录里 `ucSupport5GBand`/`ucEnable5GBand` 都为真、且国家码非 00 时，
  驱动才会打开 band 2。记录没喂进去 → 只有 2.4 GHz。
- 监管域要两件一起：`regulatory.db` 能被 cfg80211 读到（→ `cfg80211=m`），
  以及启动参数 `cfg80211.ieee80211_regdom=CN`（模块参数只读）。否则 5 GHz 全是
  PASSIVE-SCAN，主动扫返回 `-EINVAL`。
- 不要用 `/proc` 强改 5G 能力位：那会让症状消失而记录仍然无效（校准、国家码也在同一条记录里）。

**⑨ 语义与预期不符的两处，别"修"**

- `WLAN_READY=0` 出现在 driver-own 阶段是**正常**的：READY 是 `wlanAdapterStart` 第 5 步
  （固件下载之后）才等的东西。
- `func_on` 里出现 SDIO 相关日志是正常的：BTIF 模式下 `func_on` 会临时切 SDIO 给 SDIO2 槽
  上电再切回来，那是给 MT6631 的 HIF 供电，不是真的走 SDIO。
- 日志里几十秒的 `write("1")` 也是正常的，不是挂死。

---

## 10. 边界：这套东西不覆盖什么

- **BT / GPS / FM**：驱动编进来了，但只验证到 WiFi；BT 的开机流程另有 NVRAM 与固件
  （`BT_FW.cfg`、`MNVL.bin`），未做端到端验证。
- **RF 校准的 5 GHz 部分**：校准现在默认执行；若某台机器校准失败（`calibration failed` /
  `-9`）会把整次上电中止，可临时 `echo 1 > /proc/a3_rf_cal` 换回 2.4 GHz 可用状态，
  但那不是最终状态。
- **项目号 `WMT_SOC_*.cfg`**：本机用通用版；只有在射频表现异常（天线接反、TSSI 偏差）时
  才按项目号换，`19531` 会打开天线交换，别盲换。
- **每台机器的 `APRDEB_WIFI`**：来自各自 nvdata 的前 1024 字节，镜像安装时不覆盖已有的。
  换机时要重新取，否则会带上别人的 MAC 与功率表。

---

## 11. 用 NetworkManager 连 WiFi（Alpine / Debian 镜像）

这一节只讲**两个发行版镜像**（`Tools/build-rootfs-alpine.sh`、`Tools/build-rootfs-debian.sh`）。
fnOS 镜像有自己的网络管理，不在范围内——`Tools/build-rootfs-uefi.sh` 和
`Tools/a3-gadget-ecm.sh` 这次一行都没动。

### 11.1 镜像里装了什么

| 发行版 | 包 | 说明 |
|---|---|---|
| Alpine | `networkmanager` | 守护进程（v3.20 在 **community** 仓库） |
| Alpine | `networkmanager-cli` | **`nmcli` 在这个子包里**，主包不带 |
| Alpine | `networkmanager-openrc` | `/etc/init.d/networkmanager`；是 `install_if` 包，仍显式列出 |
| Alpine | `dbus` + `dbus-openrc` | NM 启动就要连系统总线；`dbus` 不含 init 脚本，`dbus` 还要进 default runlevel |
| Debian | `network-manager` | 附带 `nmcli`、`NetworkManager.service`；`dbus`/`wpasupplicant` 本来就在核心包列表里 |

`dhcpcd` / `wpa_supplicant`（Debian 是 `dhcpcd-base` / `wpasupplicant`）**仍然安装，但不再启用**：

- 包留着，因为 NetworkManager 把 `wpa_supplicant` 当 backend 用（它自己拉起一个实例）；
- 服务不启用，因为两个 DHCP 客户端抢同一个 `wlan0` 是"时好时坏"类故障的经典来源；
- `/etc/dhcpcd.conf` 里的 `nohook wpa_supplicant` 已删——那条是"别让 dhcpcd 去拉 supplicant"，
  现在 supplicant 归 NM 拉，它已经不描述镜像里的事实；
- `/etc/wpa_supplicant/wpa_supplicant.conf` 模板保留，作为手动后备（NM 不读它，凭据存在
  `/etc/NetworkManager/system-connections/`）。

### 11.2 `a3-wifi-connect`

装在两个镜像的 `/usr/local/sbin/a3-wifi-connect`（源文件 `Tools/a3-wifi-connect.sh`，纯 `sh`，
busybox ash 和 dash 都能跑）：

```sh
a3-wifi-connect                              # 列出 wlan0 能看到的 SSID
a3-wifi-connect "MyHome" "passphrase"        # 连接，成功后打印 IP/网关/DNS
a3-wifi-connect "OpenCafe" ""                # 开放网络
a3-wifi-connect -h                           # 用法
```

失败时会自动打印一段诊断：`nmcli device status`、可见网络、NetworkManager 最近 20 行日志、
`a3-wifi` 服务状态、`dmesg` 里的 wlan 行。退出码非 0，可以直接用在脚本里。

它做的事就是下面几条 `nmcli`，不多也不少；把它当"记不住命令时的缩写"即可。

### 11.3 手动 `nmcli`

```sh
nmcli device status                        # wlan0 是否在列、STATE 是 connected/disconnected
nmcli device wifi list                     # 扫描结果
nmcli device wifi connect "MyHome" password "passphrase"
nmcli -g IP4.ADDRESS device show wlan0     # 拿到的地址
nmcli connection show                      # 已保存的 profile（重开机会自动重连）
nmcli connection delete "MyHome"           # 忘掉某个网络
nmcli device wifi connect "Hidden" password "passphrase" hidden yes   # 隐藏 SSID
```

非 root 用户：镜像里没有装 polkit，`nmcli` 的非 root 请求会被拒绝。用 `doas`/`sudo`，
或在 `/etc/NetworkManager/conf.d/` 里加 `[main] auth-polkit=false`（等于"本机任何用户都能改
网络"，单用户测试机可以接受，别当默认值抄）。

连接信息存在 `/etc/NetworkManager/system-connections/*.nmconnection`（root 600），
所以 `a3-wifi-connect` 连过一次的网络，以后开机会自己回来。

### 11.4 为什么 NetworkManager 必须排在 `a3-wifi` 之后

`wlan0` 不是内核启动期就有的接口：要先 `a3wcn bringup` 把 CONSYS 上电、打 ROM patch、
下载 `WIFI_RAM_CODE_6759`，再由 `wlan_drv_gen3` 注册 netdev（本文第 6、7 节）。
在这之前 NetworkManager 起来只能看到 `usb0`，`nmcli device wifi list` 会因为"没有 wifi 设备"
直接报错，而不是"等一会儿再来"。

所以两个镜像都显式排了序，代码在 `Tools/rootfs-lib.sh:rfs_nm_config`：

| init | 文件 | 内容 |
|---|---|---|
| systemd | `/etc/systemd/system/NetworkManager.service.d/10-a3-wifi.conf` | `Wants=a3-wifi.service` + `After=a3-wifi.service` |
| OpenRC | `/etc/conf.d/networkmanager` | `rc_after="a3-wifi"` + `rc_want="a3-wifi"` |

两个细节：

- 用 `Wants=` 而不是 `Requires=`：上电失败（NVRAM 缺失、固件没装）时，NetworkManager 仍然要
  起来把 `usb0` 之外的设备照看好——一个连 shell 都进不去的镜像比"没有 WiFi"糟得多。
  `After=` 只排顺序，`a3-wifi` 失败不会拦住 NM，只会让它晚一点起来。
- OpenRC 不去改包里的 `/etc/init.d/networkmanager`（下一次 `apk upgrade` 就会被覆盖）。
  `openrc-run(8)` 明确写了 `/etc/conf.d/${RC_SVCNAME}` "can also influence the dependencies of
  the service through variables. Simply prefix the name of the dependency with `rc_`"，
  `rc_after`/`rc_want` 就是 `depend()` 里 `after`/`want` 的等价物。

顺带一个容易看错的地方：`Tools/wifi-userspace/a3-wifi.service` 的 `[Install]` 是
`WantedBy=multi-user.target`，而 `Tools/build-kernel.sh` 把它链进 `sysinit.target.wants`。
因为 service 的默认依赖里有 `After=basic.target`，它实际上还是在 `basic.target` 之后跑，
真正决定"NM 在 wifi 之后"的是上面那个 drop-in，不是那个软链的位置。

### 11.5 `usb0` 交给 gadget，不交给 NetworkManager

USB gadget 的 RNDIS 网卡（`usb0`，但**名字不固定**，`Tools/a3-usb-gadget.sh:41-49` 是按
MAC 找的）由 `Tools/a3-usb-gadget.sh` 自己管：它给接口打上 `02:00:a3:00:00:02`
（`a3-usb-gadget.sh:25`）并执行 `ip addr replace 10.42.1.2/24`
（`a3-usb-gadget.sh:121`）。这是设备最常用的一条管理通道。

如果 NetworkManager 也去管它，它会给这个网卡自动建一个 "Wired connection"、跑 DHCP、
把 `10.42.1.2` flush 掉——USB 链路就没了。所以
`/etc/NetworkManager/conf.d/90-a3.conf` 里：

```
unmanaged-devices=interface-name:usb0;interface-name:usb1;interface-name:usb2;interface-name:usb3;mac:02:00:a3:00:00:02;interface-name:veth*;interface-name:docker*;interface-name:virbr*;interface-name:br-*;interface-name:tun*;interface-name:tap*
```

按 MAC 和名字都匹配，是因为接口名可能是 `usb1`；后面的 `veth*`/`docker*` 等是给将来装
容器/虚拟机留的，现在匹配不到任何东西，留着无害。分隔符是**分号**（`NetworkManager.conf(5)`
的 Device List Format）。

同一份文件里还有两条针对 MTK 厂商驱动的设置：

- `wifi.scan-rand-mac-address=no`：`wlan_drv_gen3` 的固件 MAC 表不支持扫描时的随机 MAC，
  开着它扫描会返回空——现象是 `wlan0` 好端端地 up，`nmcli device wifi list` 什么都没有。
- `wifi.backend=wpa_supplicant`：这是 full-mac 厂商驱动，只有 wpa_supplicant 这条路。

### 11.6 NM 看不到 `wlan0` 的排查顺序

```sh
# 1. NM 眼里有哪些设备、什么状态
nmcli device status
#    期望：wlan0  wifi  disconnected/connected
#    只有 usb0 -> 跳到 2；wlan0 在但 unmanaged -> 检查 90-a3.conf 是否把 wlan0 也 unmanaged 了

# 2. WiFi 上电那一步跑了吗、成功了吗
systemctl status a3-wifi --no-pager            # Debian
rc-service a3-wifi status                      # Alpine
#    期望 active (exited) / started；failed 就看日志

# 3. 内核有没有把 wlan0 注册出来
dmesg | grep -i wlan
#    期望看到 "wlan0 is up"（以及前面的 "FW download end"、"WIFI_RAM_CODE_6759"）
#    什么都没有 -> 上电链断在第 6 节哪一步，跟 NM 无关

# 4. 驱动/固件是否到位
lsmod | grep -E 'cfg80211|wlan_drv_gen3'
ls -l /lib/firmware/WMT_SOC.cfg /dev/wmtdetect /dev/wmtWifi

# 5. NM 自己的日志
journalctl -u NetworkManager -n 50 --no-pager   # Debian
```

Alpine 没有 journal：NetworkManager 的日志走 syslog，而镜像里**没有**启用 syslog 服务，
所以 `/var/log/messages` 可能根本不存在。Alpine 上更可靠的三件套是
`rc-service networkmanager status`（supervise-daemon 的退出码和状态）、`nmcli device status`、
`dmesg`。

`a3-wifi` 起来了但扫描为空，优先怀疑 `wifi.scan-rand-mac-address`（见 11.5）和监管域
（`cfg80211.ieee80211_regdom=CN`，见 9⑧），不是 NM 本身。

### 11.7 体积：NetworkManager 加了 18 MiB（Alpine）

数字来自 v3.20 的 `APKINDEX`（aarch64，main+community；`apk add --simulate` 需要活的镜像源和
能跑的 qemu，索引能离线回答同一个问题），S = 下载，I = 安装后占用：

| 包 | S | I |
|---|---|---|
| `networkmanager` | 1,221,207 | 2,904,064 |
| `networkmanager-common`（随主包） | 234,871 | 1,286,144 |
| `libnm`（随主包） | 468,153 | 1,392,640 |
| `networkmanager-cli` | 287,365 | 983,040 |
| `networkmanager-openrc` | 1,984 | 20,480 |
| `dbus` | 124,079 | 790,528 |
| `dbus-openrc` | 2,260 | 24,576 |

对整份包列表做依赖闭包（前 → 后）：**87 → 102 个包，下载 +6.1 MiB，安装 +18.2 MiB**
（55.9 → 74.1 MiB 的包占用），多出来的是 glib/nss/nspr/readline/libmount/libndp 这些。
另外 `rfs_pack` 会把 `content*1.2+64` 作为镜像大小，所以真正涨的还不止 18.2：

| 假设"当前≈230 MB"指的是 | 现在 | 加完之后 | 300 cap 的余量 |
|---|---|---|---|
| `.img` 文件大小 | content ≈ 138 MiB → img ≈ 230 MiB | content ≈ 156 MiB → img ≈ **251 MiB** | ~49 MiB |
| rootfs 内容（`du`） | content 230 MiB → img 已经 ≈ 340 MiB（早就在打 cap warning） | content ≈ 248 MiB → img ≈ **362 MiB** | 不存在 |

**建议把 `.github/workflows/build.yml` 里 Alpine 的 `max_mb: "300"` 提到 `400`**
（Debian 的 800 不用动：`network-manager` 在 trixie 上是 +14 个包、+5.1 MiB 下载、
+21.5 MiB 安装，对 800 是噪声）。理由：
cap 是软的（`rfs_pack` 超了只会警告并按实际大小出图），所以调高只影响"多大算异常"的告警，
不影响产物可用性；而内核 bundle 还在长、`/var/cache/apk` 这次已经顺手清掉了（省 12.6 MiB 下载
缓存），留 100 MiB 余量比守着 300 然后每次 CI 都刷一条 warning 有用。**本次没有改 workflow**，
只给建议。
