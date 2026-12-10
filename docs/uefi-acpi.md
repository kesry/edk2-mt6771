# UEFI ACPI 表：现状与缺口

> **本文的定位**：ACPI 已经定为本项目的**后续必做项**，现在只是分析阶段。
> 所以本文不是"要不要做"的可行性讨论，而是一份**实现清单**：
> 现状盘点 → 每张表要填什么 → DSDT 要放哪些设备 → DT 已有成果怎么映射过来 → 分阶段路线图。
>
> 阅读约定：
> - 所有路径相对仓库根 `/workspace/test/edk2-mt6771`，行号是当前 HEAD（`a218449` 之后的工作树）。
> - `Common/edk2`、`Common/edk2-platforms` 是**未检出**的子模块（见 `.gitmodules:1-6`，
>   固定 `edk2@5801910013757bd626f67ed77eea6c16a176eebf`、
>   `edk2-platforms@d8232e8816fafb875a3656dda788b6681bc25149`）。
>   凡是引用 `MdeModulePkg/…` 源码行为的结论，都是按这个固定 commit 从 GitHub 取原文核对的，
>   文档里会注明"（上游源码，未检出）"。
> - "仓库里没有"= 真的用 `find` / `grep` 全树搜过，命令写在旁边；**没有找到就写没找到，不猜**。
> - 设备寄存器和中断号来自两份 DTB（`Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb`、
>   `Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb`）用 FDT 解析脚本读出的原始 cell 值，
>   以及 EDK2 侧的 PCD（`Silicon/MediaTek/MT8183Pkg/MT8183.dsc`）。
> - **中断号换算**：DT 里 `interrupts = <0 N 8>` 是 GIC **SPI N**；ACPI 的 **GSIV = 32 + N**。
>   DT 里 `interrupts = <1 N 8>` 是 **PPI N**；ACPI 的 **GSIV = 16 + N**。
>   这个换算在 SPCR/GTDT 里必须算对，本文所有 GSIV 都按此换算并标出原始 SPI/PPI。

---

## 一句话结论

**当前固件发布的 ACPI 表是"零张"——不是"有部分表"，而是连 RSDP 都没有发布。**

证据链闭合：`AcpiTableDxe` 确实编进了 FV（`Platform/OPPO/A3Pkg/a3.fdf:200`），
但它只在**第一次 `InstallAcpiTable()` 被调用时**才把 RSDP 挂到 EFI 配置表上
（上游 `AcpiTableProtocol.c:248`，`PublishTables()` 的三个调用点只有
`InstallAcpiTable` / `UninstallAcpiTable` / `InstallAcpiTableFromHob`，构造函数里没有）；
而这个固件里没有任何一处会去装表：

- `AcpiPlatformDxe` 只从 `PcdAcpiTableStorageFile` 指定的 FV 文件里读 RAW section
  （上游 `AcpiPlatform.c:88-95`、`:184-187`），**本仓库从未定义这个 PCD**，
  也没有任何 `.asl/.aslc/.aml/AcpiTables` 文件（全树 `find` 结果为空）→ 它启动即 `EFI_ABORTED`。
- `BootGraphicsResourceTableDxe` 只在 ReadyToBoot 时、且**有人调用过 `SetBootLogo()`** 才装 BGRT
  （上游 `BootGraphicsResourceTableDxe.c:465-470`）；本仓库没有任何 `SetBootLogo` 调用，
  `LogoDxe` 直接用 GOP 画图（`Silicon/MediaTek/MediaTekPkg/Drivers/LogoDxe/Logo.c:19`）→ 不装。

所以：**`gEfiAcpiTableGuid` 配置表不存在，OS 侧 `acpi_table_init()` 拿不到根指针。**

最关键的三处缺口（后面章节展开）：

1. **没有表源，也没有表源载体**：`AcpiTables/` 目录不存在、`PcdAcpiTableStorageFile` 未定义、
   `[Rule.Common.USER_DEFINED.ACPITABLE]` 规则空转（`Silicon/MediaTek/MediaTekPkg/MediaTekCommonFdf.inc:143-147`）。
2. **最小可启动的四张表一张都没有**：`FADT` / `DSDT` / `MADT` / `GTDT`
   （arm64 Linux 的硬性要求，`work/linux-6.18.58/Documentation/arch/arm64/arm-acpi.rst:176-190`）。
3. **DSDT 里没有任何设备，且 MTK 驱动普遍是 `of_node` 硬依赖**：
   例如 `drivers/mmc/host/mtk-sd.c:3510-3512`（"No DT found" 直接 `-EINVAL`）、
   `drivers/i2c/busses/i2c-mt65xx.c:1397`（`of_device_get_match_data()` 在 ACPI 下返回 NULL）。
   也就是说：**光有表不够，驱动侧必须同时改造**，这是 ACPI 工作量的真实主体。

另一个必须提前说清的事实：**当前内核根本没开 ACPI**——
`work/linux-6.18.58/.config:621-622` 是 `CONFIG_ARCH_SUPPORTS_ACPI=y` + `# CONFIG_ACPI is not set`。
所以现在即使固件发出表，Linux 也不会看。

---

## 1. 当前实际发布哪些 ACPI 表（逐张，含证据）

### 1.1 结论

**0 张。** 既没有 `RSDP`，也没有任何一张 `SIGNATURE` 表。
FV 里只有三个 ACPI **驱动**（不是表）：`AcpiTableDxe`、`AcpiPlatformDxe`、`BootGraphicsResourceTableDxe`。

### 1.2 证据：构建文件里有什么

| 位置 | 内容 | 说明 |
|---|---|---|
| `Platform/OPPO/A3Pkg/a3.fdf:197-202` | `# ACPI Support` + 三个 INF：`AcpiTableDxe` / `AcpiPlatformDxe` / `BootGraphicsResourceTableDxe` | 主构建（OTG 版） |
| `Platform/OPPO/A3Pkg/a3-acm.fdf:166-171` | 同上三行 | ACM 版构建 |
| `Silicon/MediaTek/MediaTekPkg/MediaTekCommonDsc.inc:457-461` | 同样的三个 INF，且**带一句注释**：`# We use pre-built ACPI tables, so only core components are loaded` | 脚手架假设"预编译表存在"，但树里没有 |
| `Silicon/MediaTek/MediaTekPkg/MediaTekCommonDsc.inc:51` | `gEfiMdeModulePkgTokenSpaceGuid.PcdInstallAcpiSdtProtocol\|TRUE` | 打开 `gEfiAcpiSdtProtocolGuid`（AML 解析协议） |
| `Silicon/MediaTek/MediaTekPkg/MediaTekCommonDsc.inc:59-62` | `PcdAcpiDefaultOemId\|"MTK  "`、`OemTableId\|0x324B44454D4F4351`、`CreatorId\|0x4D4F4351`、`CreatorRevision\|0x00000001` | OEM 头字段（`0x324B44454D4F4351` 小端解码是 `"QCOMEDK2"`，是上游高通遗留值） |
| `Silicon/MediaTek/MT8183Pkg/MT8183.dsc:34` | `PcdAcpiDefaultOemRevision\|0x00000850` | 同上 |
| `Platform/OPPO/A3Pkg/a3.dsc:62` | `!include Silicon/MediaTek/MT8183Pkg/MT8183.dsc` | 平台真正的 PCD/组件来源 |
| `Silicon/MediaTek/MediaTekPkg/MediaTekCommonFdf.inc:143-147` | `[Rule.Common.USER_DEFINED.ACPITABLE]` → `FILE FREEFORM = $(NAMED_GUID) { RAW ACPI \|.acpi  RAW ASL \|.aml }` | **规则存在但无人使用**：全树没有任何 `FILE FREEFORM` 走这个规则 |

**没有的东西**（搜索命令与结果）：

```text
$ find . -path ./.git -prune -o -path ./work -prune -o \
       \( -iname '*.asl' -o -iname '*.aslc' -o -iname '*.aml' -o -iname 'AcpiTables' \) -print
（无输出）

$ grep -rn "PcdAcpiTableStorageFile\|AcpiTableStorage" --include='*.dsc' --include='*.inc' \
       --include='*.fdf' --include='*.dec' .
（无输出；只有 DxeAslUpdateLib.inf 里两行协议声明）

$ ls Platform/OPPO/A3Pkg/
Apriori.fdf.inc  Blob  Firmware  Library  PlatformBuild.py
a3-acm.dsc  a3-acm.fdf  a3.dsc  a3.fdf  a3.fdf.inc  startup.nsh
（没有 AcpiTables/；a3.fdf.inc 是 0 字节文件）
```

### 1.3 证据：驱动行为（为什么驱动在、表却没有）

**(a) `AcpiTableDxe` 不会主动发 RSDP。**
上游源码（`edk2@5801910`，未检出）`MdeModulePkg/Universal/Acpi/AcpiTableDxe/AcpiTableProtocol.c`：

- `AcpiTableAcpiTableConstructor()`（`:1937` 起）只**准备** RSDP/RSDT/XSDT 的内存结构和校验和，
  末尾只调 `ChecksumCommonTables()` + `InstallAcpiTableFromHob()`（`:2158-2161` 附近），**不调 `PublishTables()`**。
- `PublishTables()` 的调用点只有三处：`:248`（`InstallAcpiTable` 成功后）、
  `:309`（`UninstallAcpiTable` 成功后）、`:1919`（`InstallAcpiTableFromHob` 有 HOB 表时）。
- `PublishTables()` 才做 `gBS->InstallConfigurationTable (&gEfiAcpiTableGuid, …)`（`:175`）。

结论：**没有 `InstallAcpiTable()` 调用 → 配置表里没有 `ACPI_20_TABLE_GUID` → OS 认为"没有 ACPI"。**

**(b) `AcpiPlatformDxe` 找不到表源，直接退出。**
上游 `MdeModulePkg/Universal/Acpi/AcpiPlatformDxe/AcpiPlatform.c`：

- `:88-95` `FvInstance->ReadFile (FvInstance, (EFI_GUID *)PcdGetPtr (PcdAcpiTableStorageFile), …)`
- `:184-187` 找不到就 `return EFI_ABORTED;`

`PcdAcpiTableStorageFile` 的默认值来自 `MdeModulePkg.dec:1172`：
`{ 0x25,0x4e,0x37,0x7e,0x01,0x8e,0xee,0x4f,0x87,0xf2,0x39,0xc,0x23,0xc6,0x6,0xcd }`。
本仓库 FDF 里没有任何 `FILE FREEFORM` 用这个 GUID → `ReadFile` 失败 → 驱动 abort。

**(c) `BootGraphicsResourceTableDxe` 不会装 BGRT。**
上游 `MdeModulePkg/Universal/Acpi/BootGraphicsResourceTableDxe/BootGraphicsResourceTableDxe.c`：

- `:557-600` 入口只做两件事：`InstallMultipleProtocolInterfaces(gEfiBootLogoProtocolGuid, gEdkiiBootLogo2ProtocolGuid)`
  和 `CreateEventEx(EVT_NOTIFY_SIGNAL, BgrtReadyToBootEventNotify, gEfiEventReadyToBootGuid)`。
- `:465-470` ReadyToBoot 回调里：`if (!mAcpiBgrtInstalled) { if (mLogoBltBuffer == NULL) return; }`
  ——`mLogoBltBuffer` 只有 `SetBootLogo()`/`SetBootLogo2()` 被调用过才非空。

本仓库全树 `grep -rn "SetBootLogo\|gEfiBootLogoProtocolGuid" --include='*.c' --include='*.inf'` **无输出**；
`LogoDxe` 走的是 GOP（`Silicon/MediaTek/MediaTekPkg/Drivers/LogoDxe/Logo.c:19` `#include <Protocol/GraphicsOutput.h>`）。
→ **BGRT 也不会出现。**

**(d) CI 日志旁证。**
`docs/ci/build-run45789831583.log`（最后一次记录的构建）里：

```text
$ grep -o "Universal/Acpi/[A-Za-z]*/[A-Za-z]*\.inf" docs/ci/build-run45789831583.log | sort | uniq -c
      1 Universal/Acpi/AcpiPlatformDxe/AcpiPlatformDxe.inf
      1 Universal/Acpi/AcpiTableDxe/AcpiTableDxe.inf
      1 Universal/Acpi/BootGraphicsResourceTableDxe/BootGraphicsResourceTableDxe.inf
$ grep -c "AcpiTables" docs/ci/build-run45789831583.log
0
```

编译进去的就是这三个驱动，没有第四个模块，也没有表。

### 1.4 逐张表盘点

| 表 | 规范作用（ACPI 6.5 章号见注） | 当前 | 依据 |
|---|---|---|---|
| `RSDP`（`RSD PTR `） | 根指针，OS 唯一的入口 | ❌ **无** | 1.3(a) |
| `RSDT` | 32 位根表（arm64 上被忽略） | ❌ 无（只在内存里建了壳） | `arm-acpi.rst:157-159` "The ACPI core will ignore any provided RSDT" |
| `XSDT` | 64 位根表 | ❌ 无（壳存在但从未发布） | 1.3(a) |
| `FADT` | 固定寄存器块、HW_REDUCED、PSCI 标志 | ❌ 无 | 1.3(a)(b) |
| `DSDT` | 设备命名空间（AML） | ❌ 无 | 无 `.asl` |
| `FACS` | 固件控制结构（HW-reduced 下可省） | ❌ 无 | 无 FADT → 无 FACS |
| `MADT` | GICv3 分发器/重分发器/CPU 接口 | ❌ 无 | 1.3(a) |
| `GTDT` | generic timer 的 GSIV 与非安全 EL2 定时器 | ❌ 无 | 同上 |
| `SPCR` | 串口控制台 | ❌ 无 | 同上 |
| `DBG2` | 调试端口 | ❌ 无 | 同上 |
| `PPTT` | CPU 拓扑（cluster/core） | ❌ 无 | 同上 |
| `IORT` | SMMU / ITS 映射 | ❌ 无 | 同上 |
| `MCFG` | PCIe ECAM | ❌ 无（**本平台也不需要**，见 2.10） | 见 2.10 |
| `SRAT`/`SLIT`/`HMAT` | NUMA 亲和 | ❌ 无（单节点，可后置） | 见 2.11 |
| `WDAT` | 硬件看门狗动作表 | ❌ 无（**建议新增**，见 2.12） | 见 2.12 |
| `BGRT` | 启动 logo 位置 | ❌ 无（驱动在，没人喂 logo） | 1.3(c) |
| `HEST`/`GHES`/`BERT`/`EINJ` | 错误上报/注入 | ❌ 无 | 见 2.14 |
| `PCCT` | PCC 邮箱通道 | ❌ 无（**本平台不适用**） | 见 2.15 |
| `NHLT` | 音频拓扑（Intel 专用） | ❌ 无（不适用） | 见 2.15 |
| `TPM2` | TPM 位置 | ❌ 无（无 TPM 节点） | 见 2.15 |
| `NFIT` | NVDIMM | ❌ 无（不适用） | 见 2.15 |
| `APMT`/`AGDI`/`PDTT` | 性能监控/诊断转储/调试 | ❌ 无（可后置） | 见 2.15 |

> 章号说明：本文只在**本地内核文档明确给出章号**的地方引用章号
> （`arm-acpi.rst` 给了 RSDP 5.2.5 / XSDT 5.2.8 / FADT 5.2.9 / DSDT 5.2.11.1 / MADT 5.2.12 /
> SRAT 5.2.16 / SLIT 5.2.17 / GTDT 5.2.24 / HMAT 5.2.28 / PPTT 5.2.30）。
> `uefi.org` 的 ACPI 6.5 HTML 规范本次**取不到**（Cloudflare 拦截，返回 403 / 挑战页），
> 因此 SPCR/DBG2/MCFG/IORT/WDAT 的准确章号未在此断言，一律以表名 + 字段名描述。

### 1.5 已有的 ACPI 相关基础设施（可直接复用，别重写）

| 设施 | 位置 | 现状 | 复用方式 |
|---|---|---|---|
| `AcpiTableDxe` | `a3.fdf:200` | ✅ 在 FV | 提供 `InstallAcpiTable()` + `gEfiAcpiSdtProtocolGuid`（AML 动态改表） |
| `AcpiPlatformDxe` | `a3.fdf:201` | ✅ 在 FV | 只要定义 `PcdAcpiTableStorageFile` + 加一个 ACPITABLE FFS 文件，它就会把 RAW section 逐张装进 XSDT（上游 `AcpiPlatform.c:197-233` 循环 `ReadSection(EFI_SECTION_RAW, Instance++)`） |
| `BootGraphicsResourceTableDxe` | `a3.fdf:202` | ✅ 在 FV | 想发 BGRT，只需让某个驱动调 `SetBootLogo2()`（`LogoDxe` 现在直连 GOP，改 5 行即可） |
| `acpiview` shell 命令 | `MediaTekCommonDsc.inc:405`（`UefiShellAcpiViewCommandLib`），构建日志 `docs/ci/build-run45789831583.log:3370` 有编译记录 | ✅ 已编入 Shell | **现成的验证工具**，见第 10 节 |
| `DxeAslUpdateLib` | `Silicon/MediaTek/MediaTekPkg/Library/DxeAslUpdateLib/`，`.inf:38-39` 声明消费 `gEfiAcpiTableProtocolGuid`/`gEfiAcpiSdtProtocolGuid` | ✅ 源码在，**当前无人使用**（`grep -c DxeAslUpdateLib docs/ci/build-run45789831583.log` = 0） | 动态改 DSDT（如按内存大小改 `_CRS`）时的现成库 |
| ACPI OEM PCD | `MediaTekCommonDsc.inc:59-62`、`MT8183.dsc:34` | ✅ 已定义 | `PcdAcpiDefaultOemId = "MTK  "`，建议后续改成能标识本项目的值（如 `"OPPOA3"`），**不影响功能** |
| `PcdAcpiExposedTableVersions` | 未覆盖 → 取 AARCH64 默认 `0x20`（`MdeModulePkg.dec:1613`） | ✅ 只暴露 ACPI 3.0（XSDT） | arm64 正好够（RSDT 被忽略），**不需要改** |
| GTDT/MADT 的取值来源 | `MT8183Pkg/MT8183.dsc:27-33` | ✅ 已有 PCD | `PcdArmArchTimerFreqInHz=13000000`、`SecIntrNum=29`、`IntrNum=30`、`VirtIntrNum=27`、`HypIntrNum=26`、`PcdGicDistributorBase=0x0c000000`、`PcdGicRedistributorsBase=0x0c100000` ——**这些数值直接就是 GTDT/MADT 的字段值**（EDK2 的 PCD 用的就是 GSIV 编号，见文首换算说明） |

### 1.6 容易误判的几处

1. **`a3.fdf:207` 有 `DtPlatformDxe`，但固件并不提供 DTB。**
   它启动时找不到内嵌 DT，会打印 `"%a: no DTB blob could be loaded, defaulting to ACPI"` 并继续
   （上游 `EmbeddedPkg/Drivers/DtPlatformDxe/DtPlatformDxe.c:120-127`、`:209` 才是装 `gFdtTableGuid`）。
   FDF 里没有任何 DT FFS 文件（`grep -n -i "dtb\|dtplatform" Silicon/MediaTek/MediaTekPkg/MediaTekCommonFdf.inc` 无输出）。
   → **现在的 DT 完全由 GRUB 从 ESP 读文件传下去**，不是固件发的。
   这一点对第 4 节"DT/ACPI 共存"很关键。
2. **`docs/fnnas-mtk-config.md:164` 写着"不使用 ACPI"** —— 那是给上游提交配置时的现状陈述，
   与本文结论一致，但它不是"永远不做"的决定。
3. **`Patches/` 目录不涉及 ACPI**（`grep -rn -i acpi Patches/` 无输出），所以 ACPI 不会和现有 EDK2 补丁冲突。
4. **`Silicon/MediaTek/MT6771Pkg/` 是个空壳**（只有空的 `Drivers/` 目录，`git ls-files` 为空），
   不要把"有这个目录"误当成"MT6771 有 ACPI/驱动实现"。

---

## 2. arm64 Linux ACPI 引导所需的表：完整实现清单

### 2.0 总表

"必需"列的口径：`arm-acpi.rst:176-190` 明确列出 Linux 期望找到的表（RSDP/XSDT/FADT/DSDT/MADT/GTDT/PPTT/DBG2/APMT/AGDI，
PCI 则 MCFG，无 `console=` 参数则 SPCR，需要描述 SMMU/ITS 则 IORT，NUMA 则 SRAT/SLIT）。

| 表 | arm64 Linux | 当前 | 生成方式（建议） | 本平台关键取值来源 | 难度 |
|---|---|---|---|---|---|
| `RSDP`+`XSDT` | **必需** | ❌ | EDK2 自带（`AcpiTableDxe`），只要有第一张表就自动发 | 自动 | 小（不需要自己写） |
| `FADT` | **必需** | ❌ | 静态 `.aslc`（照 `SgiPkg/AcpiTables/Fadt.aslc`） | HW_REDUCED=1；PSCI via SMC；X_DSDT 指向 DSDT | 小 |
| `DSDT` | **必需** | ❌ | `.asl` 静态 + 可选 `DxeAslUpdateLib` 动态补丁 | 见第 3 节逐设备清单 | **大** |
| `MADT` | **必需** | ❌ | 静态 `.aslc`（8 个 GICC + GICD + GICR）或 `AcpiPlatformDxe` 动态生成 | GICD `0x0c000000`、GICR `0x0c100000`、8 CPU（`MT8183.dsc:32-33,40-41`；DT `interrupt-controller@0c000000`） | 中 |
| `GTDT` | **必需** | ❌ | 静态 `.aslc` | GSIV 29/30/27/26、CNTFRQ 13 MHz（`MT8183.dsc:27-31`；DT `/timer`） | 小 |
| `SPCR` | 必需（若不用 `console=`） | ❌ | 静态 `.aslc` | UART0 `0x11002000`、GSIV 123（SPI 91+32）、921600 8N1（见 2.6） | 小 |
| `DBG2` | 期望（Windows/调试用） | ❌ | 静态 `.aslc` | 同 SPCR 的 UART | 小 |
| `PPTT` | 期望 | ❌ | 静态 `.aslc` 或动态 | 2 cluster × 4 core（DT `/cpus`；`MT8183.dsc:38-39`） | 中 |
| `IORT` | 有条件 | ❌ | 静态 `.aslc` | 本平台**无 ITS、无 PCIe** → 可能完全不需要（见 2.9） | 小（若真需要则中） |
| `MCFG` | 有条件（PCI） | ❌ | 不需要 | 无 PCIe 控制器（见 2.10） | — |
| `SRAT`/`SLIT` | 有条件（NUMA） | ❌ | 不需要（单节点） | 内存布局见 `PlatformMemoryMapLib.c:33-58` | 小（后置） |
| `WDAT` | 可选，**强烈建议** | ❌ | 静态 `.aslc` | TOPRGU `0x10007000`（见 2.12） | 小 |
| `BGRT` | 可选 | ❌ | 驱动已在 FV，补 `SetBootLogo` 调用即可 | 现有 `LogoDxe` | 小 |
| `HEST`/`GHES` | 可选 | ❌ | 静态 `.aslc` | 需要先确定错误源 | 大（后置） |
| `BERT`/`EINJ` | 可选 | ❌ | 静态 `.aslc` | 现用 ramoops（`docs/boot-flow.md` 有记录） | 中 |
| `PCCT` | 不适用 | — | — | 无 PCC 邮箱 | — |
| `NHLT` | 不适用（Intel 专用） | — | — | — | — |
| `TPM2` | 条件（有 TPM 才要） | — | — | DT 里没有 TPM 节点 | — |
| `NFIT` | 不适用 | — | — | 无 NVDIMM | — |
| `APMT`/`AGDI`/`PDTT` | 可选 | ❌ | 静态 `.aslc` | `cpu_dbgapb@0d410000` 存在但无 APMT 需求 | 后置 |

### 2.1 `RSDP` / `XSDT`

- **作用**：OS 唯一入口。`arm-acpi.rst:141-143`：*"the UEFI implementation MUST set the ACPI_20_TABLE_GUID
  to point to the RSDP table"*；`arm-acpi.rst:157-159`：RSDT 被忽略，只用 XSDT。
- **Linux 消费者**：`arch/arm64/kernel/acpi.c:198` `acpi_boot_table_init()` → `acpi_table_init()`；
  ACPICA 解析 XSDT（`drivers/acpi/acpica/tbxfroot.c` / `tbutils.c`）。
- **本平台**：**不用自己写**。`AcpiTableDxe` 已经建好结构，只要有任何一张表被 `InstallAcpiTable()`，
  它就会 `InstallConfigurationTable(&gEfiAcpiTableGuid, Rsdp3)`（上游 `AcpiTableProtocol.c:175`）。
- **生成方式**：EDK2 自带。
- **难度**：小（但**这是"从 0 到 1"的那一步**——决定 OS 是否进入 ACPI 路径）。

### 2.2 `FADT`

- **作用/最小字段**：`X_DSDT`（64 位，指向 DSDT）、`Revision`（≥5.1，`acpi.c:150-152` 只处理 5.1+）、
  `Flags.HW_REDUCED_ACPI = 1`（`acpi.c:166-169` 强制检查："FADT not ACPI hardware reduced compliant"）、
  `ARM_BOOT_ARCH.PSCI_COMPLIANT = 1`（`acpi.c:112`）、`PSCI_USE_HVC`（`acpi.c:118`）。
  HW-reduced 下 PM1/PM_TMR 等寄存器必须为 0（`arm-acpi.rst:169-171`："Any fields that are not to be used
  for hardware reduced mode must be set to zero"）。
- **Linux 消费者**：`arch/arm64/kernel/acpi.c:136-170`（`acpi_fadt_sanity_check`）、`:112`/`:118`（PSCI 判定）。
- **本平台取值**：
  - `HW_REDUCED_ACPI = 1`（arm64 唯一合法选择）。
  - `PSCI_COMPLIANT = 1`，`PSCI_USE_HVC = 0`：DT `/psci` 是 `compatible = "arm,psci-1.0"`，
    `method = "smc"`（`a3-v186-tgpio.dtb` 解析值 `0x736d6300` → `"smc"`；`docs/porting.md §2.2` 也记 "PSCI SMC"）。
  - `X_DSDT` = DSDT 的 64 位地址（由构建期或 `AcpiPlatformDxe` 装载时填）。
  - `X_FIRMWARE_CTRL` = 0（HW-reduced 无 FACS 需求）。
- **生成方式**：静态 `.aslc`（模板：`edk2-platforms/Platform/ARM/SgiPkg/AcpiTables/Fadt.aslc`）。
- **难度**：小。

### 2.3 `DSDT`

- **作用/最小字段**：设备命名空间。arm64 HW-reduced 下必须至少存在根桥/`\_SB` 结构；
  没有 DSDT 时 ACPICA 会报 `AE_NOT_FOUND`（`ACPI: ... Could not find DSDT`），大量驱动不 probe。
- **Linux 消费者**：`drivers/acpi/*`（命名空间、`acpi_platform`、`i2c`/`spi`/`gpio` 的 ACPI 枚举路径）。
- **本平台**：见第 3 节（这是整个 ACPI 工作的主体）。
- **生成方式**：`.asl` 静态（`iasl` 编译；CI 已装 `iasl`，见 commit `c0c0dc1` "ci: install iasl for ACPI ASL compilation"）
  + 需要按运行时信息改值时用 `DxeAslUpdateLib`（库已在树里，见 1.5）。
- **难度**：**大**（设备多、AML 调试成本高）。

### 2.4 `MADT`

- **作用/最小字段**：GIC 版本 3；`GICD` 结构（base `0x0c000000`，长度 `0x40000`）；
  `GICR` 结构（base `0x0c100000`，长度 `0x200000`，覆盖 8 个 128 KiB 重分发器）；
  8 个 `GICC`（GICv3 下用 `GICC` + `MPIDR`，或 GICv3 的 `GICC` "GIC CPU Interface" 结构 + `GICR`）；
  GICv3 的 `GIC MSI Frame`（无，本平台无 ITS/GICv4）。
- **Linux 消费者**：`drivers/irqchip/irq-gic-v3.c:2652` `gic_acpi_init()`（`:2718-2724` 注册 MADT 的
  GICC/GICD/GICR 子表解析）。
- **本平台取值**（全部有证据）：

  | 项 | 值 | 证据 |
  |---|---|---|
  | GICD base / size | `0x0c000000` / `0x40000` | DT `interrupt-controller@0c000000` `reg = <0x0 0xc000000 0x0 0x40000 …>`；`MT8183.dsc:32` |
  | GICR base / size | `0x0c100000` / `0x200000` | DT 同上第二个 reg；`MT8183.dsc:33` |
  | CPU 数 | 8 | `MT8183.dsc:40` `PcdCoreCount\|8`；DT `/cpus/cpu@000..003,100..103` |
  | 拓扑 | cluster0 = 4×Cortex-A53（MPIDR `0x000..0x003`），cluster1 = 4×Cortex-A73（`0x100..0x103`） | DT `cpu@000` `compatible="arm,cortex-a53"` `reg=0x0`；`cpu@100` `compatible="arm,cortex-a73"` `reg=0x100` |
  | PSCI | SMC conduit | DT `/psci` `method="smc"` |
  | ITS | **无** | `node /tmp/fdt-nodes.js … \| grep -i its` 无输出 |

- **生成方式**：静态 `.aslc`（8 个 GICC 手写或宏展开）或 `AcpiPlatformDxe` 里按 PCD 动态生成
  （模板：`edk2-platforms/Silicon/Qemu/SbsaQemu/Drivers/SbsaQemuAcpiDxe/`，它就是这么干的）。
- **难度**：中（值都现成，主要是 8 个 GICC 的 MPIDR 别写错）。

### 2.5 `GTDT`

- **作用/最小字段**：`CntControlBase`（本平台置 0，用系统寄存器 `CNTFRQ_EL0`/`CNTVCT_EL0`）、
  Secure EL1 Timer GSIV + flags、Non-Secure EL1 Timer GSIV + flags、
  Virtual EL1 Timer GSIV + flags、Non-Secure EL2 Timer GSIV + flags、`Platform Timer Count = 0`（无 MMIO 定时器）。
- **Linux 消费者**：`drivers/acpi/arm64/gtdt.c`（`CONFIG_ACPI_GTDT`，arm64 自动 select：
  `arch/arm64/Kconfig:7`）；arch timer 本体在 `drivers/clocksource/arm_arch_timer.c`。
- **本平台取值**（EDK2 与 DT 双证据，且两者完全一致）：

  | 字段 | 值 | 证据 |
  |---|---|---|
  | CNTFRQ | 13 000 000 Hz | `MT8183.dsc:27` `PcdArmArchTimerFreqInHz\|13000000`；DT `/timer` `clock-frequency = 0xc65d40`（= 13 000 000） |
  | Secure EL1 timer GSIV | **29**（PPI 13） | `MT8183.dsc:28` `PcdArmArchTimerSecIntrNum\|29`；DT `interrupts = <0x1 0xd 0x8>` |
  | Non-Secure EL1 timer GSIV | **30**（PPI 14） | `MT8183.dsc:29` `PcdArmArchTimerIntrNum\|30`；DT `<0x1 0xe 0x8>` |
  | Virtual EL1 timer GSIV | **27**（PPI 11） | `MT8183.dsc:30` `PcdArmArchTimerVirtIntrNum\|27`；DT `<0x1 0xb 0x8>` |
  | Non-Secure EL2 timer GSIV | **26**（PPI 10） | `MT8183.dsc:31` `PcdArmArchTimerHypIntrNum\|26`；DT `<0x1 0xa 0x8>` |
  | 触发方式 | 电平、ActiveHigh | DT 第三个 cell `8` = `IRQ_TYPE_LEVEL_HIGH` |

- **生成方式**：静态 `.aslc`（模板：`SgiPkg/AcpiTables/Gtdt.aslc`）。
- **难度**：**小**（四个值都在 PCD 里躺着）。

### 2.6 `SPCR`

- **作用/最小字段**：`Interface Type`（**待确认**：本平台是 8250 兼容的 MTK UART，
  按"16550 with 8-bit registers"（值 `0x00`）填写最接近，但 MTK UART 并非严格 16550，
  填错会导致 earlycon 行为异常，必须先实测）、`Base Address`（GAS 格式，`AddressSpaceId=0` = 系统内存）、
  `Interrupt Type`（GIC）、`GSIV`、`Baud Rate`、`Parity` / `Stop Bits` / `Flow Control`。
- **Linux 消费者**：`drivers/acpi/spcr.c:85` `acpi_parse_spcr()`；它在 `:230-231` 调 `setup_earlycon(opts)`，
  在 `:234` 调 `add_preferred_console(uart, 0, …)`。调用点在 `arch/arm64/kernel/acpi.c:232、:250、:253`
  （`earlycon_acpi_spcr_enable` / `acpi=nospcr` 相关）。
- **本平台取值**：

  | 字段 | 值 | 证据 |
  |---|---|---|
  | UART 基址 | `0x11002000`（4 KiB 窗口） | DT `serial@11002000` `reg = <0x0 0x11002000 0x0 0x1000>`；EDK2 `UartSerialPortLib.c:44` 硬编码 `0x11002000` |
  | GSIV | **123**（GIC SPI 91 + 32） | DT `serial@11002000` `interrupts = <0x0 0x5b 0x8>`（`0x5b`=91） |
  | 波特率 | **921600 8N1**（**待实测确认**） | LK 的 bootargs：`console=ttyS0,921600n1`（`lk-vendor.dtb` `/chosen/bootargs`）；`docs/porting.md §2.2` 记 "UART0 0x11002000, IRQ 91, 26 MHz" |
  | 物理可达性 | ⚠️ **设备无 UART 测试点** | `docs/porting.md §2.2`；`docs/boot-flow.md` §7 也写 "这台机器 EDK2 阶段没有串口" |

  > ⚠️ 两个必须写进实现说明的坑：
  > 1. **UEFI 侧从未配置过这个 UART 的波特率**。`UartSerialPortLib.c:44-48` 只做
  >    "等 TX FIFO 空 → 写一个字节"，波特率是 LK 留下的。若 SPCR 声称 921600 而实际是别的值，
  >    earlycon 会出乱码。**要么固件里补一次 UART 初始化，要么先实测确认 LK 设的值。**
  > 2. **SPCR 只解决 earlycon 和"首选 console"**，真正的串口驱动还要有人 bind：
  >    MTK 的 UART 驱动 `drivers/tty/serial/8250/8250_mtk.c` 是 **OF-only**
  >    （`:646` `mtk8250_of_match`、`:480-495` `devm_clk_get_enabled("baud"/"bus")`、
  >    `:501` `of_property_count_strings`），**没有 `acpi_match_table`**。
  >    所以 SPCR 在 Phase 1 的价值是"earlycon 能看见内核早期日志"，不是"完整串口控制台"。
  >    另一个现实约束：这块板子**没有引出 UART 测试点**，所以 SPCR/DBG2 的实际收益取决于是否飞线。

- **生成方式**：静态 `.aslc`（模板：`SgiPkg/AcpiTables/Spcr.aslc`）。
- **难度**：小（表本身）+ 中（UART 初始化与驱动 bind）。

### 2.7 `DBG2`

- **作用/最小字段**：调试端口描述（`_HID`/命名空间设备路径 + 基址 + 寄存器宽度）。
- **Linux 消费者**：**基本没有**。`grep -rln "DBG2\|dbg2" drivers/acpi/ arch/arm64/` 只命中
  `drivers/acpi/spcr.c`（一个 console 兼容 quirk）和一条 qcom 的 DTS 注释。
  真正消费 DBG2 的是 **Windows** 和固件调试器。
- **本平台取值**：与 SPCR 同一个 UART（`0x11002000`，GSIV 123）。
- **结论**：**做，但把它当"给非 Linux OS 和固件调试用的表"，不要指望 Linux 用它。**
- **生成方式**：静态 `.aslc`（模板：`SgiPkg/AcpiTables/Dbg2.aslc`）。
- **难度**：小。

### 2.8 `PPTT`

- **作用/最小字段**：物理拓扑包（Physical Package → ACPI Processor Container → CPU nodes），
  每个节点带 `Flags`（物理包/处理器/线程）与 `Parent`（父节点偏移）。
- **Linux 消费者**：`drivers/acpi/pptt.c`（`CONFIG_ACPI_PPTT`，`arch/arm64/Kconfig:13` 自动 select）；
  结果体现在 `/sys/devices/system/cpu/cpu*/topology/*`。
- **本平台取值**：2 个 cluster × 4 core（cluster0 全 A53、cluster1 全 A73）。
  证据：DT `/cpus`（`cpu@000..003` cortex-a53、`cpu@100..103` cortex-a73）；
  `MT8183.dsc:38-39` `PcdCoreCount|8`、`PcdClusterCount|2`。
- **生成方式**：静态 `.aslc`（8 核 → 手写太长，建议用宏/生成脚本，或 `AcpiPlatformDxe` 里按 PCD 循环生成）。
- **难度**：中（结构不难，容易写错父节点偏移）。

### 2.9 `IORT`

- **作用**：描述 SMMU（IOMMU）与 GIC ITS 的映射。
- **Linux 消费者**：`drivers/acpi/arm64/iort.c`（`CONFIG_ACPI_IORT`，`arch/arm64/Kconfig:10` 自动 select）。
- **本平台的关键判断**：
  - **没有 GIC ITS**：DT 里没有 ITS 节点（`grep -i its` 无输出），MT6771 的 GICv3 不带 ITS。
  - **没有 PCIe 控制器**：DT 里没有 `pcie` 节点（`grep -i pcie\|pci` 无输出）。
  - SMMU 位置上存在的是 MTK 私有 **M4U**：DT `/m4u@10205000` `compatible = "mediatek,m4u"`，
    `reg = <0x0 0x10205000 0x0 0x1000>`，`interrupts = <0x0 0xa6 0x8>`（SPI 166）。
    但 Linux 的 M4U 驱动（`drivers/iommu/mtk_iommu.c`）**不是 SMMUv3 驱动**，不吃 IORT 描述。
- **结论**：**IORT 现在不需要**。只有将来引入 PCIe（或改造成 ITS/MSI）时才需要。
  若要做"规范完整"的 SBSA 对齐，可以放一张**空 IORT**（只有 IORT 头，0 个节点），但收益为零，建议后置。
- **难度**：小（不做）/ 中（真做）。

### 2.10 `MCFG` —— 本平台不适用（附证据与解释）

- **作用**：PCIe ECAM 基址。
- **Linux 消费者**：`drivers/acpi/pci_mcfg.c`（`arch/arm64/Kconfig:11` `select ACPI_MCFG if (ACPI && PCI)`）。
- **为什么不需要**：DT 里**没有 PCIe 控制器节点**（`grep -i pcie` 无输出），MT6771 没有 PCIe host。
  固件里 xHCI 是通过 **非发现式 PCI** 呈现给 UEFI 的：
  `a3.fdf:166` `NonDiscoverablePciDeviceDxe.inf` + `a3.dsc:52`/`a3-acm.dsc:39` 同样的 INF。
  这是 UEFI 内部的软件桥，不是真 PCI 总线，**ACPI 里没有对应物**（Windows/Linux 都不需要 MCFG 才能用 xHCI）。
- **结论**：**不做**。若将来发现某 OS 必须看到 PCI 根，才考虑用 `_SB.PCI0` 空壳 + 无 MCFG 的方式，
  但那属于 Phase 4 的探索项。

### 2.11 `SRAT` / `SLIT` / `HMAT`

- **作用**：NUMA 亲和。单节点机器上 SRAT 可以只写"所有内存属于 proximity domain 0"。
- **Linux 消费者**：`drivers/acpi/numa/srat.c`、`hmat.c`；arm64 侧 `arch/arm64/kernel/acpi_numa.c`。
- **本平台**：4 GiB 单节点，**没有 NUMA 需求**。内存布局的权威来源是
  `Platform/OPPO/A3Pkg/Library/PlatformMemoryMapLib/PlatformMemoryMapLib.c:33-58`
  （DRAM `0x40000000` 起 4 GiB，其中 `0x54600000` ATF、`0x70000000` TEE、`0x77440000` framebuffer、
  `0x7FF00000` SSPM、`0x9CF00000` SCP、`0x9D5F0000` VPU 是保留区）。
- **结论**：**后置（Phase 4）**。真要做时，SRAT 的 memory affinity 结构用上面的保留区/DRAM 段即可。
- **难度**：小。

### 2.12 `WDAT` —— 建议新增，能直接解决"固件必须关狗"的历史包袱

- **作用**：用 ACPI 描述硬件看门狗的动作（喂狗/停狗/启狗各自的寄存器偏移与值）。
- **Linux 消费者**：`drivers/watchdog/wdat_wdt.c:3`（"ACPI Hardware Watchdog (WDAT) driver"），
  配置项 `drivers/watchdog/Kconfig:315 config WDAT_WDT`（`depends on ACPI`，`select ACPI_WATCHDOG`）。
- **本平台现状（问题背景）**：`docs/boot-flow.md` §7.1 记录：板级 DTB 里 `toprgu@10007000` 只有
  `compatible = "mediatek,toprgu"`，**没有 `mtk-wdt` 子节点**，Linux 的 `mtk_wdt` 绑不上，
  于是内核永远不喂狗 → 固件必须自己停狗：

  ```c
  MmioWrite32 (0x10007000, (Mode & ~1) | 0x22000000);  // 清 EN，带上解锁 KEY
  ```

- **WDAT 能带来的改变**：把 TOPRGU 的"停/喂/启"动作写进 WDAT，
  Linux 的 `wdat_wdt` 就能在 ACPI 路径下接管看门狗 —— **不再依赖 DT 节点，也不再需要固件这段 hack**。
  （DT 路径保持不变，仍由固件停狗，两边互不影响。）
- **本平台取值**：TOPRGU 基址 `0x10007000`（DT `toprgu@10007000` `reg = <0x0 0x10007000 0x0 0x1000>`；
  `docs/boot-flow.md` §7.1 的代码里也是这个地址）。解锁 KEY `0x22000000`、`WDT_MODE` bit0 = EN
  已在固件代码里被验证过（同上）。
- **生成方式**：静态 `.aslc`（WDAT 结构简单：一张动作表）。
- **难度**：小-中（表好写，难在**动作序列要和固件/厂商语义对齐**，需要实测）。

### 2.13 `BGRT`

- **作用**：告诉 OS "启动 logo 在内存哪里"，供开机动画衔接。
- **Linux 消费者**：`drivers/acpi/bgrt.c`。
- **本平台现状**：驱动在 FV（`a3.fdf:202`），但没人调 `SetBootLogo`（1.3(c)）。
- **做法**：让 `LogoDxe` 在用 GOP 画完 logo 后，顺便 `BootLogo->SetBootLogo()`（或直接用 `gEdkiiBootLogo2Protocol`）。
  上游 `BootGraphicsResourceTableDxe.c:465-470` 之后会在 ReadyToBoot 自动装表。
- **难度**：小。

### 2.14 `HEST` / `GHES` / `BERT` / `EINJ`

- **作用**：硬件错误上报（HEST 描述错误源，GHES 是通用错误源接口）、启动错误记录、错误注入。
- **Linux 消费者**：`drivers/acpi/apei/hest.c`、`ghes.c`、`bert.c`、`einj-core.c`（目录已核实存在）。
- **本平台**：当前没有错误上报机制，崩溃靠 ramoops（`docs/boot-flow.md` 的 `CONFIG_PSTORE_RAM`）。
  要做需要先确定"哪些错误源值得报"（如 DDR ECC？MT6771 移动平台通常没有）。
- **结论**：**后置**。BERT 相对有意义（把固件阶段的崩溃记录交给内核），但要先有固件崩溃记录机制。
- **难度**：大。

### 2.15 `PCCT` / `NHLT` / `TPM2` / `NFIT` / `APMT` / `AGDI`

| 表 | 结论 | 依据 |
|---|---|---|
| `PCCT` | **不适用** | PCC 是"固件与 OS 通过共享内存信箱通信"的机制（Linux 消费者 `drivers/mailbox/pcc.c`）。MTK 的跨核通信走 SCP/CCIF（DT `ap_ccif0..3`、`scp@10500000`），不是 PCC。 |
| `NHLT` | **不适用** | NHLT 是 Intel 音频拓扑表，消费者只在 `sound/soc/intel/*`。MTK 音频是 `audio@11220000`（`mediatek,audio`）+ vendor 声卡。 |
| `TPM2` | **不适用（当前）** | DT 里没有 TPM/SPI-TPM 节点（`grep -i tpm` 无输出）。若将来加 TPM，消费者是 `drivers/char/tpm/tpm_crb.c`。 |
| `NFIT` | **不适用** | 无 NVDIMM。 |
| `APMT` | 可后置 | arm64 会自动 select（`arch/arm64/Kconfig:4`），消费者 `drivers/acpi/arm64/apmt.c`；DT 有 `cpu_dbgapb@0d410000`（`mediatek,hw_dbg`）可作为将来的 PMU 来源，但当前无需求。 |
| `AGDI` | 可后置 | `drivers/acpi/arm64/agdi.c`，用于诊断转储/复位设备；本平台无对应硬件描述。 |

### 2.16 内核侧必须一起改的配置

**这是 ACPI 的"第 0 步"，不改这里后面全白做。**

| 项 | 现状 | 需要 |
|---|---|---|
| `CONFIG_ACPI` | **未开**：`work/linux-6.18.58/.config:621-622` = `CONFIG_ARCH_SUPPORTS_ACPI=y` / `# CONFIG_ACPI is not set` | 置 `CONFIG_ACPI=y`（建议写进 `kernel/6.18/config.fragment`，与现有增量配置风格一致） |
| arm64 自动 select 的一堆 | — | 开 `ACPI` 后**自动**获得 `ACPI_GTDT`/`ACPI_IORT`/`ACPI_PPTT`/`ACPI_SPCR_TABLE`/`ACPI_MCFG`/`ACPI_REDUCED_HARDWARE_ONLY`/`ACPI_GENERIC_GSI`/`ACPI_APMT`（`arch/arm64/Kconfig:4-13`） |
| `CONFIG_ACPI_APEI` | 未开 | 只有做 HEST/GHES 时才需要（`arch/arm64/Kconfig:174` `select HAVE_ACPI_APEI if (ACPI && EFI)`） |
| `CONFIG_WDAT_WDT` | 未开 | 做 WDAT 时需要（`drivers/watchdog/Kconfig:315`） |
| 引导参数 | GRUB 只传 `devicetree`+`linux` | ACPI 路径要**不传 devicetree** 且加 `acpi=on`（或 `acpi=force`），原因见 4.3 |

---

## 3. DSDT 里需要的设备节点清单

### 3.1 `_HID` 策略：三种方案，按"驱动改不改"来选

| 方案 | 写法 | 优点 | 代价 | 适用 |
|---|---|---|---|---|
| **A. 标准 ACPI HID** | `_HID = "PNP0D10"`（xHCI）等 | 驱动**零改动** | 只对"驱动已经有 `acpi_match_table`"的设备有效 | xHCI（`drivers/usb/host/xhci-plat.c:622-624` 已有 `PNP0D10`） |
| **B. `PRP0001` + `_DSD` "compatible"** | `_HID = "PRP0001"`，`_DSD` 里 `"compatible" = "mediatek,mt6771-mmc"` | 复用现有 OF 匹配表（`of_match_table`），不用新增 HID 表 | 驱动仍需**能不吃 `of_node`**；Linux 对 `PRP0001` 有明确规范（`Documentation/firmware-guide/acpi/enumeration.rst:493-580`） | MTK 设备（MMC/I2C/SPI/PMIC…） |
| **C. 自定义 HID + 驱动补丁** | `_HID = "MTK0001"`（举例） | 最"规范"（Windows 也能配驱动） | 每个设备都要给驱动加 `acpi_match_table`，且 HID 要向 UEFI Forum 注册 | 长期方案，Phase 3+ |

**建议**：Phase 1-2 用 **B**（最快验证，且能和现有 OF 匹配表共用），Phase 3 起逐步迁到 **C**。

> `_DSD` 的 UUID 必须用 Device Properties UUID `daffd814-6eba-4d8c-8a91-bc9bbf4aa301`
> （`arm-acpi.rst:329-331`："Linux should only use the _DSD Device Properties UUID"）。

### 3.2 总表（设备 / `_HID` / `_CRS` 摘要 / Linux 驱动 / 驱动侧缺口）

| # | 设备（建议名） | `_HID`/`_CID` | `_CRS` 摘要（实际值） | Linux 驱动 | 驱动侧缺口 |
|---|---|---|---|---|---|
| 1 | GICv3（`MADT`，不建 DSDT 设备） | — | GICD `0x0c000000`+0x40000；GICR `0x0c100000`+0x200000 | `drivers/irqchip/irq-gic-v3.c` | 无（`gic_acpi_init` 已支持） |
| 2 | Generic timer（`GTDT`） | — | GSIV 29/30/27/26 | `drivers/clocksource/arm_arch_timer.c` | 无 |
| 3 | `\_SB.UART0` | `PNP0501`（方案 A，**需实测**）或 `PRP0001`+`mediatek,mt6577-uart` | Mem `0x11002000`+0x1000；`Interrupt(Level,ActiveHigh) {123}` | `8250_mtk.c`（OF-only） | **要加 `acpi_match_table`**；`devm_clk_get_enabled("baud"/"bus")` 在 ACPI 下拿不到时钟 |
| 4 | `\_SB.UART1/2` | 同上 | `0x11003000`（SPI 92→GSIV 124）、`0x11004000`（SPI 93→GSIV 125） | 同上 | 同上（本板未引出，可延后） |
| 5 | `\_SB.I2C0..11`（12 个） | `PRP0001`+`mediatek,mt8183-i2c` | 见 3.3 表（每口两段内存 + 一个 GSIV） | `i2c-mt65xx.c` | **`:1397` `of_device_get_match_data()`**、`:1398` `adap.dev.of_node`、`:1414` `mtk_i2c_parse_dt(of_node,…)` |
| 6 | `\_SB.SPI0..5`（6 个） | `PRP0001`+`mediatek,mt6765-spi` | 见 3.3（`0x1100a000` 起，SPI 120/124/129/130/134/135） | `spi-mt65xx.c` | 需查/补 ACPI 路径（同类问题） |
| 7 | `\_SB.MMC0`（eMMC） | `PRP0001`+`mediatek,mt6771-mmc` | Mem1 `0x11230000`+0x10000；**Mem2 `0x11f50000`+0x1000（top）**；`Interrupt {109}`（SPI 77） | `mtk-sd.c` | **`:3510-3512` "No DT found"**；`:3456-3487` 按名字取 `source`/`hclk` 时钟；需 `acpi_match_table` 选到 `mt6771_compat`（`needs_top_base=true`） |
| 8 | `\_SB.MMC1`（microSD） | `PRP0001`+`mediatek,msdc` | Mem1 `0x11240000`+0x10000；Mem2 `0x11e10000`+0x1000（top）；`Interrupt {110}`（SPI 78）；卡检测见 3.3 | `mtk-sd.c` | 同上 + `cd-gpios` 要走 `GpioInt` |
| 9 | `\_SB.XHCI0` | **`PNP0D10`（方案 A）** | Mem `0x11200000`+0x1000；`Interrupt {105}`（SPI 73） | `xhci-plat.c`（ACPI 已支持）+ `xhci-mtk.c`（glue，OF-only：`:145` `of_device_is_compatible`、`:427-438` 按名取 6 个时钟） | glue 层要补 ACPI 路径；或让固件把 xHCI 留在可用状态 |
| 10 | `\_SB.USB3`（mtu3/DRD） | `PRP0001`+`mediatek,mtu3` | Mem1 `0x11201000`+0x2e00（mac）；Mem2 `0x11203e00`+0x100（ippc）；`Interrupt {104}`（SPI 72）；PHY `0x11f40000`+0x10000 | `mtu3`/`xhci-mtk` | 强依赖 `phys`/`dr_mode`/extcon → ACPI 无对应，需驱动改造 |
| 11 | `\_SB.GPIO0` + `\_SB.PINCTRL` | `PRP0001`+`mediatek,mt6771-pinctrl` | GPIO `0x10005000`+0x1000；pinctrl `0x1000b000`+0x1000（EINT，SPI 177→GSIV 209） | `pinctrl-mtk-common.c`/`pinctrl-moore.c` | 全树 12 处 `of_*` 调用（`grep -c "of_\|devm_of"`）；**这是 ACPI 化最难的一块** |
| 12 | `\_SB.PMIC`（pwrap + MT6358） | `PRP0001`+`mediatek,mt6779-pwrap` / `mediatek,mt6358` | pwrap `0x1000d000`+0x1000，`Interrupt {217}`（SPI 185）；PMIC IRQ 走 EINT gpio 182 | `mtk-pmic-wrap.c` + `mt6397`/`mt6358` MFD | MFD 子设备枚举在 ACPI 下要走 `_ADR`/`mfd_cell_acpi_match`（`enumeration.rst:460-492`）；regulator 无 ACPI 提供者 |
| 13 | `\_SB.SCPSYS` | `PRP0001`+`mediatek,scpsys` | `0x10001000`+0x1000 等 6 段（见 3.3） | `mtk-pm-domains.c` | power-domain 在 ACPI 无表达 → 需 `_PS0/_PS3` 或固件常开 |
| 14 | `\_SB.MMSYS` + `\_SB.DSI0` | `PRP0001`+`mediatek,mt6765-mmsys` / `mediatek,mt8183-dsi` | MMSYS `0x14000000`+0x1000（SPI 239→GSIV 271）；DSI `0x14014000`+0x1000 | `mtk_drm_drv.c`（全 `of_`） | DRM 的组件绑定是 DT 专属（`component_master` + `of_graph`）→ **ACPI 下要重写绑定**，最大的一块 |
| 15 | `\_SB.VPUC0/1` | `PRP0001`+`mediatek,vpu_core0/1` | `0x19100000`+0x94000 / `0x19200000`+0x94000；`Interrupt {324}`（SPI 292→GSIV 324） | vendor VPU（树外）+ `mtk-vcodec` | vendor 驱动读大量 DT 属性（含 44 个 clock 名、`mtcmos_*`）→ ACPI 下几乎不可用，Phase 4 |
| 16 | `\_SB.CONSYS` + `\_SB.WIFI` | `PRP0001`+`mediatek,mt6771-consys` / `mediatek,wifi` | CONSYS `0x18070000`+0x1000（SPI 289/291）；WiFi HIF `0x180f0000`+0x1100（SPI 290/118）+ `0x10212180`+0x6c + `0x180e0000`+0x70 | `kernel/6.18/connectivity/*`（vendor gen3） | 读 `hardware-values`/`clock-names`/`interrupts[0,1]` → 需 `_DSD` + `device_property_*` 改造 |
| 17 | `\_SB.M4U`（IOMMU） | `PRP0001`+`mediatek,m4u` | `0x10205000`+0x1000；`Interrupt {198}`（SPI 166→GSIV 198） | `drivers/iommu/mtk_iommu.c` | 需 ACPI 匹配 + 无 `iommus` phandle 机制 |
| 18 | `\_SB.TOPRGU`（看门狗） | 用 **WDAT** 表，DSDT 里可不建 | `0x10007000`+0x1000 | `wdat_wdt.c`（WDAT）/ `mtk_wdt.c`（DT） | WDAT 是纯表，无需驱动改动 |

### 3.3 逐设备详细规格

#### 3.3.1 GICv3（只进 MADT，不进 DSDT）

```text
GICD: base 0x0C000000, length 0x00040000, GIC Version = 3
GICR: base 0x0C100000, length 0x00200000   (8 × 128 KiB redistributor)
GICC × 8:
  MPIDR 0x000..0x003  (cluster0, Cortex-A53)
  MPIDR 0x100..0x103  (cluster1, Cortex-A73)
ITS: 无（MT6771 的 GICv3 不带 ITS；DT 里无 ITS 节点）
```

证据：DT `interrupt-controller@0c000000`（`compatible="arm,gic-v3"`、`#redistributor-regions=1`、
`reg = <0x0 0xc000000 0x0 0x40000  0x0 0xc100000 0x0 0x200000  0x0 0xc530a80 0x0 0x50>`）、
`MT8183.dsc:32-33`、`MT8183.dsc:38-39`。

> 注：DT 的第三段 reg（`0xc530a80`，0x50 字节）是 MTK 私有 **sysirq**（`intpol-controller@0c530620`
> `compatible="mediatek,mt6771-sysirq"`），它把 EINT 聚合成一个 SPI。ACPI **没有标准载体**表达它
> —— 这一块只能靠驱动自己找（或固件预先配置好，让 Linux 只看到普通 SPI）。

#### 3.3.2 UART（`\_SB.UART0/1/2`）

| 项 | UART0 | UART1 | UART2 |
|---|---|---|---|
| 基址 | `0x11002000` | `0x11003000` | `0x11004000` |
| 长度 | 0x1000 | 0x1000 | 0x1000 |
| SPI / GSIV | 91 / **123** | 92 / **124** | 93 / **125** |
| DT 节点 | `serial@11002000` | `serial@11003000` | `serial@11004000` |
| 时钟（DT） | `clocks=<…>` `clock-names="baud","bus"` | 同 | 同 |
| DMA | `dmas`/`dma-names="tx","rx"`（DT 有，ACPI 走 `FixedDMA` 或忽略） | — | — |

建议 `_CRS`：

```asl
Name (_CRS, ResourceTemplate () {
    Memory32Fixed (ReadWrite, 0x11002000, 0x00001000)          // UART0
    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 123 }
})
Name (_DSD, Package () {                                       // 方案 B
    ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
    Package () { Package () { "compatible", "mediatek,mt6577-uart" } }
})
```

驱动缺口：`8250_mtk.c:646` 只有 `of_match_table`；`:480-495` 用 `devm_clk_get_enabled("baud"/"bus")`。
→ **Phase 1 只靠 SPCR 的 earlycon；完整 console 要等驱动补 ACPI 支持或改用 `PNP0501` 走通用 8250 路径**
（注意：`8250_pnp.c:205` 的 `PNP0501` 是 ISA-PNP 路径，arm64 上不适用 → **`PNP0501` 是否可行必须实测**，标待确认）。

#### 3.3.3 I2C（`\_SB.I2C0..11`，12 个）

| 节点 | 主窗口 | DMA 窗口（第二段 reg） | SPI / GSIV | DT 状态 |
|---|---|---|---|---|
| `i2c@11007000`（id0） | `0x11007000`+0x1000 | `0x11000080`+0x80 | 81 / 113 | 未标 okay |
| `i2c@11008000`（id1） | `0x11008000`+0x1000 | `0x11000100`+0x80 | 82 / 114 | 未标 okay |
| `i2c@11009000`（id2） | `0x11009000`+0x1000 | `0x11000280`+0x80 | 83 / 115 | 未标 okay |
| `i2c@1100f000` | `0x1100f000`+0x1000 | `0x11000400`+0x80 | 84 / 116 | 未标 okay |
| `i2c@11011000` | `0x11011000`+0x1000 | `0x11000480`+0x80 | 85 / 117 | 未标 okay |
| `i2c@11016000` | `0x11016000`+0x1000 | `0x11000500`+0x80 | 86 / 118 | 未标 okay |
| `i2c@11005000`（i2c6） | `0x11005000`+0x1000 | `0x11000600`+0x80 | 87 / 119 | 未标 okay |
| `i2c@1101a000` | `0x1101a000`+0x1000 | `0x11000680`+0x80 | 88 / 120 | 未标 okay |
| `i2c@1101b000` | `0x1101b000`+0x1000 | `0x11000700`+0x80 | 89 / 121 | 未标 okay |
| `i2c@11014000` | `0x11014000`+0x1000 | `0x11000180`+0x80 | 131 / 163 | 未标 okay |
| `i2c@11015000` | `0x11015000`+0x1000 | `0x11000300`+0x80 | 132 / 164 | 未标 okay |
| **`i2c@11017000`（id5）** | `0x11017000`+0x1000 | `0x11000580`+0x80 | **133 / 165** | **`status="okay"`** |

> 只有 `i2c@11017000` 在 DT 里是 `okay`；但板上的触摸和充电 IC 实际挂在 **i2c-gpio** 上（见 3.3.10），
> 所以"哪个 I2C 控制器真正被用"需要按 `i2c-gpio` 的 `scl-gpios/sda-gpios` 反查 —— **待确认**。

驱动缺口（必须改，否则连 probe 都过不去）：
`i2c-mt65xx.c:1397` `i2c->dev_comp = of_device_get_match_data(&pdev->dev);`（ACPI 下返回 NULL）、
`:1398` `i2c->adap.dev.of_node = pdev->dev.of_node;`、`:1414` `mtk_i2c_parse_dt(pdev->dev.of_node, i2c);`。

#### 3.3.4 SPI（`\_SB.SPI0..5`，6 个）

| 节点 | 基址 | SPI / GSIV |
|---|---|---|
| `spi0@1100a000` | `0x1100a000`+0x1000 | 120 / 152 |
| `spi1@11010000` | `0x11010000`+0x1000 | 124 / 156 |
| `spi2@11012000` | `0x11012000`+0x1000 | 129 / 161 |
| `spi3@11013000` | `0x11013000`+0x1000 | 130 / 162 |
| `spi4@11018000` | `0x11018000`+0x1000 | 134 / 166 |
| `spi5@11019000` | `0x11019000`+0x1000 | 135 / 167 |

驱动：`drivers/spi/spi-mt65xx.c`（同类 `of_` 依赖，Phase 3 处理；当前板级没有 SPI 外设在用）。

#### 3.3.5 MMC0（eMMC，`\_SB.MMC0`）——**Phase 2 的核心**

```asl
Device (MMC0) {
    Name (_HID, "PRP0001")
    Name (_UID, 0)
    Name (_CRS, ResourceTemplate () {
        Memory32Fixed (ReadWrite, 0x11230000, 0x00010000)   // MSDC 主窗口
        Memory32Fixed (ReadWrite, 0x11F50000, 0x00001000)   // MSDC0 top（HS400 pad tune）
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 109 }   // SPI 77 + 32
    })
    Name (_DSD, Package () {
        ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
        Package () {
            Package () { "compatible", "mediatek,mt6771-mmc" },
            Package () { "mmc-hs400-1_8v", 1 },     // 布尔属性：_DSD 里写 1/0
            Package () { "non-removable", 1 },
            Package () { "bus-width", 8 },
            Package () { "max-frequency", 200000000 }
        }
    })
}
```

证据与要点：

- 主窗口 `0x11230000`+0x10000、SPI 77：DT `msdc@11230000`（`reg`、`interrupts = <0x0 0x4d 0x8>`、
  `bus-width=8`、`max-frequency=0xbebc200`=200 MHz、`non-removable`）。
- **top 窗口 `0x11f50000` 是 HS400 的命门**：`docs/emmc-timing.md:507-528` 记录
  `host->top_base = devm_platform_ioremap_resource(pdev, 1)`（"msdc 节点的第 2 个 reg"），
  没有它 → `Failed to get DLY1 delay!` → `mmc_select_hs400 failed, error -5`。
  ACPI 的 `_CRS` **天然支持多段内存**，所以这条路在 ACPI 下比 DT 更自然（不需要 `fdt_merge` 改 `reg`）。
- 能力位（`mmc-hs400-1_8v` 等）走 `_DSD` 是**可行**的：`mmc_of_parse()` 内部用的是
  `device_property_read_bool()`（`drivers/mmc/core/host.c:350-470` 共 28 处 `device_property_read_bool`、
  0 处 `of_property_read_bool`），fwnode 层对 ACPI `_DSD` 同样生效。
- **硬阻塞**：`mtk-sd.c:3510-3512`
  ```c
  if (!pdev->dev.of_node) {
          dev_err(&pdev->dev, "No DT found\n");
          return -EINVAL;
  }
  ```
  以及 `:3456-3487` 按名字取时钟（`source`/`hclk`/`bus_clk`/`source_cg`/`sys_cg`）。
  → **Phase 2 必须给 `mtk-sd.c` 加 ACPI 分支**（去掉 of_node 检查 + 时钟改为可选 + `acpi_match_table`
  指向 `mt6771_compat`（`needs_top_base = true`，见 `docs/emmc-timing.md:522-523` 的
  `0003-a3-emmc-hs400-top.patch`））。

#### 3.3.6 MMC1（microSD，`\_SB.MMC1`）

```text
Mem1: 0x11240000 + 0x10000      (msdc@11240000)
Mem2: 0x11E10000 + 0x1000       (msdc1_top@11e10000)
IRQ : SPI 78 → GSIV 110
卡检测: DT cd-gpios = <&pio 3 0>  → ACPI 用 GpioInt（需要 GPIO 控制器在命名空间里，见 3.3.8）
供电: vmmc-supply / vqmmc-supply（DT 里是 PMIC regulator phandle）→ ACPI 无对应
能力: cap-sd-highspeed、sd-uhs-sdr12/25/50/104、sd-uhs-ddr50
```

证据：DT `msdc@11240000`（`interrupts = <0x0 0x4e 0x8>`、`cd-gpios = 0x1b 0x3 0x0`、
`vmmc-supply`/`vqmmc-supply`、`clocks`/`clock-names="msdc1-clock","msdc1-hclock"`）、
`msdc1_top@11e10000`（`reg = <0x0 0x11e10000 0x0 0x1000>`）。
microSD 当前仍在调试（README「内核」表未列 SD 为已验证）。

#### 3.3.7 USB（`\_SB.XHCI0` / `\_SB.USB3`）

| 块 | 基址/长度 | 中断 | 说明 |
|---|---|---|---|
| xHCI MAC | `0x11200000`+0x1000 | SPI 73 → GSIV 105 | `usb3_xhci@11200000`（`compatible="mediatek,mt67xx-xhci"`） |
| mtu3 MAC | `0x11201000`+0x2e00 | SPI 72 → GSIV 104 | `usb3@11200000`（`compatible="mediatek,mtu3"`） |
| mtu3 IPPC | `0x11203e00`+0x100 | — | 同节点第二段 reg |
| USB PHY | `0x11f40000`+0x10000（`usb-phy@0` 在 +0x700） | — | `usb0phy@11f40000`（`mediatek,generic-tphy-v2`） |

- **好消息**：xHCI 有标准 HID `PNP0D10`，Linux `xhci-plat.c:622-624` 已支持 ACPI。
- **坏消息**：MTK glue（`xhci-mtk.c`）仍 OF-only：`:145` `of_device_is_compatible(dev->of_node, "mediatek,mt8195-xhci")`、
  `:427-438` 按名字 `devm_clk_bulk_get_optional` 取 6 个时钟。
- `mtu3` 的 `dr_mode`/`phys`/`extcon` 在 ACPI 无对应（`docs/usb-role.md` 记录了 OTG 切换的现状）。

#### 3.3.8 GPIO / pinctrl / EINT（`\_SB.GPIO0`、`\_SB.PINCTRL`）

```text
GPIO 控制器: 0x10005000 + 0x1000   (gpio@10005000, compatible="mediatek,gpio")
pinctrl:     0x1000b000 + 0x1000   (1000b000.pinctrl, compatible="mediatek,mt6771-pinctrl")
             reg_bases 指向 9 个 iocfg 块（0x11f20000/0x11e80000/0x11e70000/0x11e90000/
             0x11d30000/0x11d20000/0x11c50000/0x11f30000 …），reg_base_eint 单独一个
EINT 中断:   SPI 177 → GSIV 209  (interrupts = <0x0 0xb1 0x4>)
```

**这是 ACPI 化最难的一块**，原因：

- Linux 的 ACPI GPIO 模型要求"GPIO 控制器设备在命名空间里"，子设备用 `GpioIo()`/`GpioInt()`
  资源引用它（`enumeration.rst:363-434`）。而 MTK 的 `pinctrl-mtk-common.c` 完全是 DT 模型
  （`grep -c "of_\|devm_of"` = 12 处），要支持 ACPI 得写一个"ACPI GPIO provider"层。
- MTK 的 pinmux 是"每脚一个 4 位 func + iocfg 块"的私有布局，ACPI 规范里的 `PinFunction`/`PinConfig`
  资源描述符理论上能表达，但 **Linux 没有对应消费者** → 只能固件预设。
- 实际影响面：`msdc1` 的 4 档 pinmux（`msdc1@sdr104/sdr50/ddr50/default`）、UART0 的 TX/RX、
  I2C 的 SCL/SDA、按键的 GPIO 20/94（`docs/keys.md`）、`cd-gpios`。

**建议**：Phase 2 不要试图把 pinctrl 搬进 ACPI。做法是**固件把 pad 配到可用状态并保持不变**，
DSDT 里只描述"已经配好的控制器"，子设备用 `GpioInt`（卡检测、按键、PMIC EINT）引用 GPIO 控制器。
真正的 pinmux 支持留到 Phase 3+，作为"驱动改造"任务。

#### 3.3.9 PMIC（`\_SB.PMIC`：pwrap + MT6358）

```text
pwrap:   0x1000d000 + 0x1000,  SPI 185 → GSIV 217   (compatible="mediatek,mt6779-pwrap")
PMIC:    IRQ 走 EINT gpio 182 (0xb6)，num-pmic-irqs = 0x91 (145)
型号:    硅片是 MT6358，但厂商 DTB 写的是 compatible="mediatek,mt6357"（见下）
```

- **型号问题（ACPI 反而能修好）**：`docs/pmic-mt6358.md:8-9` 记录"厂商 DTB 把 `compatible` 写成
  `mediatek,mt6357`，内核因此绑 `mt6357-regulator`，用 MT6357 的寄存器地址操作 MT6358"，
  修法是 `fixPmicModel()` 把字符串改成 `mediatek,mt6358`（`docs/pmic-mt6358.md:73-76`）。
  **在 ACPI 里这件事根本不存在**：命名空间的 `_HID`/`_CID` 是我们自己写的，
  直接写 MT6358 即可，不需要运行时改别人的字符串。**这是 ACPI 的一个真实优势，值得写进路线图。**
- **MFD 子设备**：MT6358 下挂 regulator/rtc/gauge/auxadc/accdet/keys，ACPI 下要靠
  `_ADR` 或 `mfd_cell_acpi_match` 的 `.pnpid` 把子设备绑到 ACPI handle（`enumeration.rst:460-492`）。
- **regulator 无 ACPI 提供者**：`vmmc`/`vqmmc`/`vusb33`/`vcn18/28/33` 这些在 ACPI 下没有对应物
  （见 5.2 的说明）→ 要么固件上电后保持，要么驱动改成"可选"。

#### 3.3.10 板上的 I2C 从设备（触摸、充电）

DT 里这两类设备**挂在 i2c-gpio 上**，不在 MTK I2C 控制器下：

| 设备 | DT 节点 | 地址 | 驱动 |
|---|---|---|---|
| 触摸 | `/i2c-touch/touch@62`（`compatible="nova-nt36672"`） | 0x62 | vendor/mainline NT36672A 驱动 |
| 充电 IC | `/i2c-gpio/charger@6b`（`compatible="ti,bq24190"`） | 0x6b | `bq24190_charger` |

ACPI 化建议：在 DSDT 里用 `I2cSerialBus` 资源把它们挂到某个 I2C 控制器下（`enumeration.rst:301-330`），
`_HID` 用 `PRP0001` + `_DSD` "compatible"（触摸）或标准 HID（bq24190 没有标准 HID）。
**前提是 3.3.3 的 I2C 控制器先在 ACPI 下能 probe**，否则这两块也无处安放。

#### 3.3.11 SCPSYS（电源域）

```text
reg 6 段：0x10001000+0x1000, 0x10006000+0x1000, 0x1020e000+0x1000,
          0x10000000+0x1000, 0x1a001000+0x1000, 0x14019000+0x1000
compatible = "mediatek,scpsys"
```

- ACPI **没有 power-domain 概念**（`_DSD` 的 "power-domains" 需要 phandle，ACPI 无 phandle）。
- 两条出路：① 固件把所有需要的域打开且不关（最省事，功耗差）；② 在 DSDT 里写 `_PS0`/`_PS3`
  方法（AML 直接写 SCPSYS 寄存器），驱动改成调用 `acpi_dev_...`/`_DSM`。② 是"正确"做法但要驱动配合。

#### 3.3.12 Display / MMSYS / DSI

```text
mmsys_config: 0x14000000 + 0x1000, SPI 239 → GSIV 271
dsi0:         0x14014000 + 0x1000
disp_ovl0:    0x14008000 + 0x1000（其余 disp_* 见 DT）
framebuffer:  0x77440000 + 0x01000000（LK 注入的 simple-framebuffer，16 MiB）
```

- Linux 的 MTK DRM 用 `component_master` + `of_graph` 做组件绑定，**这是 DT 专属机制**。
  ACPI 下没有 of_graph，`mtk_drm_drv.c` 里全树 0 处 ACPI 引用 → **要么重写绑定，要么保留 DT 给 DRM**。
- **simple-framebuffer 在 ACPI 下没有对应物**（`simple-framebuffer` 是 `of_platform` 驱动）。
  ACPI 系统的做法是：要么真 DRM 驱动，要么用 `efifb`/GOP（Linux 的 `sysfb` 可以从 EFI framebuffer 建 `efifb`）。
  → **Phase 1-2 期间，显示在 ACPI 路径下大概率只能靠 `efifb`/无显示**，这是必须接受的阶段性代价。

#### 3.3.13 VPU（`\_SB.VPUC0/1`）

```text
vpu_core0: 0x19100000 + 0x94000, SPI 292 → GSIV 324
vpu_core1: 0x19200000 + 0x94000
时钟名 44 个（含 mtcmos_vpu_top / mtcmos_vpu_core0_dormant / mtcmos_vpu_core0_shutdown …）
```

- vendor VPU 驱动读 `clocks`/`clock-names`（44 项）、`mtcmos_*`，ACPI 无 clock provider。
- 而且 README「已知未解决 #3」记录 VPU 现在**在 DT 路径下都还不工作**（寄存器读回全 0）。
- → **ACPI 下 VPU 排最后（Phase 4）**，且在 DT 路径修好之前没有意义。

#### 3.3.14 CONSYS / WiFi

```text
consys:  0x18070000+0x1000（+ 0x10007000+0x100、0x10001000+0x1000、0x10006000+0x1000）
         SPI 289 → GSIV 321, SPI 291 → GSIV 323
wifi:    0x180f0000+0x1100, 0x10212180+0x6c, 0x10001000+0x1000, 0x180e0000+0x70
         SPI 290 → GSIV 322, SPI 118 → GSIV 150
         clock-names = "wifi-dma"
         hardware-values = <0x788 0xa5800 0xa5800>
```

- `docs/wifi.md:114-128` 记录了这些 reg 与两个中断的作用（"缺了则固件发来的 D2H 中断无人服务，
  `nicpmSetDriverOwn()` 一直等到超时（512 次轮询）"）。
- `docs/wifi.md:229` 记录 XO_WCN 时钟要三步打开（PMIC `DCXO_CW00_*` + pwrap 写 `0x1000d000+0x184`）。
- ACPI 化：`hardware-values` 是 3 个 u32 → `_DSD` 整型数组可直接表达（驱动把
  `of_property_read_u32_array` 换成 `device_property_read_u32_array` 即可，改动很小）。
  时钟/regulator 仍要固件代劳。

### 3.4 设备间依赖与顺序（`_DEP`）

ACPI 有 `_DEP`（依赖）机制，Linux 会按它排序 probe。本平台需要表达的依赖：

```text
MMC0/MMC1  → 依赖 PMIC（供电）与 PINCTRL（pad）
I2C 从设备  → 依赖 I2C 控制器
XHCI0/USB3 → 依赖 PHY
MMSYS/DSI  → 依赖 SCPSYS（电源域）
CONSYS/WIFI→ 依赖 PMIC（XO_WCN）与 SCPSYS
```

实现上：`Name (_DEP, Package() { \_SB.PMIC, \_SB.PINCTRL })`。注意 Linux 只把它当**排序提示**，
不会因此自动上电 —— 上电仍要靠 `_PS0` 或固件预先完成。

---

## 4. 定位：ACPI 是必做项，与 DT 并存（不是二选一）

### 4.1 结论

**ACPI 定为后续必做项。** 它的定位是四条价值叠加，而不是"替代 DT"：

1. **UEFI 自身的调试能力**（`SPCR`/`DBG2`）：现在固件阶段"没有串口可看"
   （`docs/boot-flow.md` §"固件内按键"一节明确写 "这台机器 EDK2 阶段没有串口"），
   有了 SPCR 才能把内核早期日志引到 UART，配合飞线做 bring-up。
2. **跑 Windows 或其它非 Linux OS**：Windows on ARM 只吃 ACPI，不吃 DT。这是 ACPI 唯一不可替代的价值。
3. **摆脱对 LK vendor DTB 的依赖**：现在 `boot/a3.dtb` 是"厂商 DTB + LK carve-out 合并"
   （`docs/kernel-6.18.md:238`：`a3.dtb` = vendor blob + LK reserved-memory merge + CONSYS supplies），
   而 LK 的 DTB 是**逆向来的**。ACPI 把平台描述变成我们自己写的、可审阅的 `.asl`。
4. **更规范的平台描述**：PMIC 型号写错（`docs/pmic-mt6358.md`）、`reg` 里追加第二段窗口
   （`docs/emmc-timing.md:522` 的 `fdt_merge` hack）这类"绕过厂商 DT 的补丁"，在 ACPI 里
   都是**一次性写对**，不需要运行时改字符串。

### 4.2 DT 与 ACPI 可以共存 —— 这是关键，现有 DT 成果不会白费

**同一份固件可以既发 ACPI 表、又由 GRUB 传 DTB；用哪个由启动菜单/内核参数决定。**

理由（全部有代码证据）：

1. **固件侧互不冲突**：ACPI 表是 `InstallAcpiTable()` 装到 EFI 配置表；
   DT 是 GRUB 从 ESP 读文件后用 `devicetree` 命令传给内核。两条链**没有共享状态**。
   现在固件甚至**不提供** DTB（1.6 第 1 条），所以加了 ACPI 表也不会影响 GRUB 的 DT 路径。
2. **内核侧是"DT 优先，ACPI 兜底"，除非显式要求**。`arch/arm64/kernel/acpi.c:198-216`：

   ```c
   void __init acpi_boot_table_init(void)
   {
           /*
            * Enable ACPI instead of device tree unless
            * - ACPI has been disabled explicitly (acpi=off), or
            * - the device tree is not empty (it has more than just a /chosen node,
            *   and a /hypervisor node when running on Xen)
            *   and ACPI has not been [force] enabled (acpi=on|force)
            */
           if (param_acpi_off ||
               (!param_acpi_on && !param_acpi_force && !dt_is_stub()))
                   goto done;
           …
   ```

   也就是说：**只要 GRUB 传了非空 DTB（我们现在就是），ACPI 就不会被启用**，
   哪怕固件发了完整的表。要进 ACPI 路径必须**同时**满足：
   - 内核 `CONFIG_ACPI=y`（现在没开，见 2.16）；
   - 引导时**不传** `devicetree`（或传一个只有 `/chosen` 的 stub DT）；
   - 加 `acpi=on` 或 `acpi=force`（`arm-acpi.rst:133-138`：`acpi=force` 是"先试 ACPI，
     没表再退回 DT"）。
3. **GRUB 侧只是多一个菜单项**：现有 `A)`（DT + `/boot/Image`）、`A1)`（纯主线 DTB）都在
   `docs/boot-flow.md:360-361` 里；再加一条 `AC)`：不带 `devicetree`、命令行加 `acpi=on` 即可。
   回退永远只要选回 `A)`。

**结论：ACPI 与 DT 是两条并行跑道，同一块板子、同一份固件、同一个内核镜像都能跑，切换成本是一次重启 + 一次菜单选择。**
这也意味着：**ACPI 工作可以在 DT 完全可用的前提下增量推进，任何阶段失败都不影响日常使用。**

### 4.3 两个表集：UEFI 自用最小集 vs 完整 OS 引导集

这是两份**完全不同**的清单，不要混：

| 目标 | 需要的表 | 现在 | 工作量 |
|---|---|---|---|
| **① UEFI 自用 / 调试最小集** | `RSDP`+`XSDT`+`FADT`+`DSDT`(空壳) + `SPCR` + `DBG2`（+ 可选 `BGRT`） | 全无 | **小**（表结构简单，不需要驱动配合，不影响 DT 路径） |
| **② arm64 Linux 完整引导集** | 上面的 + `MADT` + `GTDT` + `PPTT` + 第 3 节的 DSDT 设备 + 驱动侧 ACPI 改造 + 内核 `CONFIG_ACPI` | 全无 | **大**（主体是驱动改造，不是写表） |
| **③ Windows / 其它 OS** | ② 的全部 + `WDAT`/`HEST`/`BERT`/`IORT`(若需要) + 更严格的 AML 兼容性 | 全无 | **很大** |

**建议的推进顺序就是 ① → ② → ③**：① 能在几天到两周内产出可验证的东西（earlycon 出日志），
而且**完全不影响现有 DT 路径**；② 才是真正的大工程；③ 取决于是否真要做 Windows。

---

## 5. DT → ACPI 的映射对照表（现有成果能复用多少）

这一节回答最实际的问题：**我们已经在 DT 上做通的东西，搬到 ACPI 要重做多少？**

### 5.1 逐条映射

| # | 现在 DT 路径怎么做的（证据） | ACPI 下怎么表达 | 驱动要改吗 | 复用度 |
|---|---|---|---|---|
| 1 | **eMMC HS400 的 top 窗口**：`fdt_merge.js` 给 `msdc@11230000` 的 `reg` 追加第二段 `<0x0 0x11f50000 0x0 0x1000>`（`docs/emmc-timing.md:522-523`），驱动用 `devm_platform_ioremap_resource(pdev, 1)` 取（`mtk-sd.c:583` 注释） | `_CRS` 里写**两段 `Memory32Fixed`** | **不用改**（`platform_get_resource(pdev,1)` 在 ACPI 下同样工作） | ✅ **100%**（而且更干净：不需要运行时改 reg） |
| 2 | **`mt6771_compat` = `mt6779_compat` + `needs_top_base=true`**（`docs/emmc-timing.md:522-523`，补丁 `0003-a3-emmc-hs400-top.patch`） | `_HID`/`_CID` 选到同一个 compat 结构 | **要改**：加 `acpi_match_table` 指向 `mt6771_compat`（约 5 行） | ⚠️ 逻辑复用，代码要加 |
| 3 | **HS400/HS200 能力位**：DT 里 `mmc-hs400-1_8v` 等 | `_DSD` 布尔属性（同名） | **不用改**：`mmc_of_parse()` 用 `device_property_read_bool()`（`drivers/mmc/core/host.c:350-470`，28 处，0 处 `of_`） | ✅ **100%**（前提是先过 `mtk-sd.c:3510` 的 of_node 检查） |
| 4 | **MSDC1 top 窗口** `0x11e10000`（DT `msdc1_top@11e10000`） | 同 #1：`_CRS` 第二段内存 | 不用改 | ✅ 100% |
| 5 | **MSDC1 卡检测**：`cd-gpios = <&pio 3 0>` | `_CRS` 里 `GpioInt(...){ 3 }` 引用 GPIO 控制器设备 | 要改（GPIO 控制器得先在 ACPI 下可用，见 3.3.8） | ⚠️ 中 |
| 6 | **PMIC 型号修正**：`fixPmicModel()` 把 `mediatek,mt6357` 改成 `mt6358`（`docs/pmic-mt6358.md:73-76`） | 命名空间里直接写 MT6358 的 `_HID`/`_CID` | **不需要"修正"这一步了** | ✅ **100% 且更简单**（这类 bug 在 ACPI 下不会发生） |
| 7 | **regulator**：`vmmc`/`vqmmc`/`vusb33`/`vcn18/28/33`（DT phandle 到 PMIC regulator） | **ACPI 无 regulator provider**。`arm-acpi.rst:290-299` 的原则：*"In ACPI, the assumption is that UEFI will leave the device in a reasonable default state"* | **要改**：驱动把 regulator 当可选，或固件上电后保持 | ❌ 需重做（固件代劳） |
| 8 | **clock**：`source`/`hclk`/`baud`/`bus`/`wifi-dma`/44 个 VPU 时钟 | **ACPI 无 clock provider**，同上原则 | **要改**（`devm_clk_get` 改 `_optional`，或固件常开） | ❌ 需重做（固件代劳） |
| 9 | **pinctrl**：`msdc1` 4 档 pinmux、UART0 TX/RX、I2C SCL/SDA、按键 GPIO 20/94 | 规范有 `PinFunction`/`PinConfig` 资源，但 **Linux 无消费者** | 固件预设 pad + 驱动不碰 pinctrl | ❌ 需重做（固件代劳） |
| 10 | **WiFi HIF DMA 门控**：`clock-names="wifi-dma"`（`docs/wifi.md:114-128`、`:229` 的 XO_WCN 三步） | 同 #8（时钟/PMIC 寄存器操作） | 固件代劳 or 驱动改造 | ❌ 需重做 |
| 11 | **WiFi `hardware-values = <0x788 0xa5800 0xa5800>`** | `_DSD` 整型数组（同名） | 小改：`of_property_read_u32_array` → `device_property_read_u32_array` | ✅ 高（值可直接搬） |
| 12 | **WiFi 两个中断**（HIF 290 / DMA 118） | `_CRS` 两个 `Interrupt()` + `_DSD` `"interrupt-names"`（`enumeration.rst:188-224` 明确支持） | 小改（`irq_of_parse_and_map` → `platform_get_irq`） | ✅ 高 |
| 13 | **consys reserved-memory**（`memory-region` phandle 到 `/reserved-memory`） | **UEFI 内存映射的 `EfiReservedMemoryType`**（`PlatformMemoryMapLib.c:42-57` 已经这么标了 ATF/TEE/SSP M/SCP/VPU） | 不用改 | ✅ **100%**（ACPI 下内存保留本来就该由固件内存映射表达） |
| 14 | **VPU power-domain**（`mtcmos_vpu_core0_shutdown` 等） | 无 ACPI 对应 → `_PS0`/`_PS3` 或固件常开 | 要改 | ❌ 需重做 |
| 15 | **simple-framebuffer**（LK 注入 `0x77440000`，16 MiB） | 无 ACPI 对应；ACPI 系统走 `efifb`/GOP 或真 DRM | 要改（或接受无显示） | ❌ 需重做 |
| 16 | **看门狗**：固件直接写 `0x10007000` 停狗（`docs/boot-flow.md` §7.1） | **`WDAT` 表** → Linux `wdat_wdt` 接管 | **不用改**（表驱动） | ✅ **100% 且更好** |
| 17 | **`atag,devinfo` 给 vendor codec**（`fdt_merge.js:671-691`：`/proc/device-tree/chosen/atag,devinfo`，`Vdec_Drv_H264_open()` 缺它就返回 -1） | **无载体**（ACPI 没有 `/proc/device-tree`） | 要另设通道（见 8.3） | ❌ 需重做 |
| 18 | **`atag,mem`**（LK 报告的内存布局） | UEFI 内存映射（已等价）+ 可选 `SRAT` | 不用改 | ✅ 100% |
| 19 | **`console=ttyS0,921600n1`**（LK bootargs） | `SPCR` | 不用改 | ✅ 100% |

### 5.2 三条"ACPI 反而更简单"的例子（值得在实现时优先利用）

1. **PMIC 型号**：不再有"厂商 DT 写错型号、内核绑错 regulator 驱动"这类问题
   （`docs/pmic-mt6358.md:8-9`）。
2. **eMMC top 窗口**：`_CRS` 天然多段内存，不需要 `fdt_merge.js` 去改别人 DTB 的 `reg`
   （`docs/emmc-timing.md:515-528`）。
3. **中断号**：ACPI 的 `Interrupt()` 直接给 GSIV，不需要 DT 的 `interrupt-parent` 继承链、
   也不需要猜 `IRQ_TYPE_*` 编码（DT 里第三个 cell 的 `8`/`4`）。少一类调试坑。

### 5.3 三条"ACPI 下无法表达"的例子（必须固件代劳或改驱动）

1. **clock / regulator / pinctrl / power-domain**：ACPI 没有这四类 provider。
   `arm-acpi.rst:290-299` 的原则是"UEFI 负责把设备留在合理默认状态"，
   所以**固件必须把时钟、供电、pad 都打开并保持**，否则 ACPI 路径下设备起不来。
   这是 ACPI 路径下**最大的隐性工作量**（而且它在"写表"之外）。
2. **DRM 的 of_graph 组件绑定**（`mtk_drm_drv.c`）：要么重写绑定，要么显示继续走 DT。
3. **vendor codec 的 `atag,devinfo`**（`fdt_merge.js:671-691`）：ACPI 没有 `/proc/device-tree`。

---

## 6. 优先级与工作量

排序口径：**先做"解锁后续一切"的，再做"解锁存储"的，最后做"锦上添花"的**。

| 优先级 | 项 | 作用 | 当前 | 实现方式 | 工作量 | 风险（对现有 DT 引导） |
|---|---|---|---|---|---|---|
| **P0** | 内核 `CONFIG_ACPI=y` | 让内核能看 ACPI（不改则后面全白做） | 未开（`.config:622`） | 改 `kernel/6.18/config.fragment` | 小 | **无**（有 DTB 时 ACPI 不启用，`acpi.c:207-208`） |
| **P0** | `RSDP`+`XSDT`+`FADT`+`DSDT`(空壳) | 让 OS 认为"有 ACPI"并进入 ACPI 路径 | 无 | 新增 `Platform/OPPO/A3Pkg/AcpiTables/` + `.aslc` + 定义 `PcdAcpiTableStorageFile` | 小 | **无**（只影响 `acpi=on` 的菜单项） |
| **P0** | `SPCR`（+`DBG2`） | 固件/内核早期日志上 UART | 无 | 静态 `.aslc` | 小 | **无** |
| **P1** | `MADT` + `GTDT` | 没有它们内核起不来（无中断、无定时器） | 无 | 静态 `.aslc`（值全在 PCD 里） | 中 | 无 |
| **P1** | `PPTT` | CPU 拓扑正确（性能/调度） | 无 | `.aslc` 或动态 | 中 | 无 |
| **P2** | DSDT：`MMC0`+`MMC1` | 挂 eMMC rootfs（ACPI 路径能"用"的最低门槛） | 无 | `.asl` + `mtk-sd.c` 驱动改造 | **大** | 无 |
| **P2** | DSDT：`pwrap`+`MT6358` | 供电/按键/RTC | 无 | `.asl` + MFD ACPI 适配 | 大 | 无 |
| **P2** | DSDT：`I2C`+从设备 | 触摸、充电 | 无 | `.asl` + `i2c-mt65xx.c` 改造 | 大 | 无 |
| **P2** | `WDAT` | 内核自己喂狗，去掉固件 hack | 无 | `.aslc` | 小-中 | **无**（DT 路径不受影响） |
| **P3** | DSDT：`XHCI`/`USB3`+PHY | USB host/device | 无 | `.asl` + `xhci-mtk.c` 改造 | 中 | 无 |
| **P3** | DSDT：`GPIO`/`PINCTRL` | 按键、卡检测、子设备 GPIO | 无 | `.asl` + pinctrl ACPI provider | **很大** | 无 |
| **P3** | DSDT：`CONSYS`/`WIFI` | WiFi | 无 | `.asl` + vendor 驱动 `_DSD` 改造 | 大 | 无 |
| **P4** | `BGRT` | 开机 logo 衔接 | 驱动在，没人喂 | 让 `LogoDxe` 调 `SetBootLogo2()` | 小 | 无 |
| **P4** | DSDT：`MMSYS`/`DSI`/DRM | 显示 | 无 | 需重写 DRM 绑定 | **很大** | 无 |
| **P4** | DSDT：`VPU` | 编解码 | 无（DT 下也不工作） | 需驱动重写 | **很大** | 无 |
| **P4** | `IORT`/`SRAT`/`HEST`/`BERT` | 规范完整性 | 无 | `.aslc` | 中 | 无 |
| — | `MCFG`/`PCCT`/`NHLT`/`NFIT`/`TPM2` | — | — | **不做**（见 2.10/2.15） | — | — |

> 风险列的结论统一为"无"，理由是 4.2 的机制：ACPI 表只有在 `acpi=on/force` 且没有非空 DTB 时
> 才生效（`arch/arm64/kernel/acpi.c:207-208`）。**唯一的真实风险是"误把 `acpi=on` 写进默认菜单"**，
> 所以验收流程里必须保留 DT 菜单项并作为默认（见第 7 节验收与第 10 节回归检查）。

---

## 7. 实施路线图

### Phase 0 — 打通"能进 ACPI 路径"的最小闭环（预计 1-2 周）

**内容**

1. 内核：`CONFIG_ACPI=y` 写进 `kernel/6.18/config.fragment`。
2. 固件：新增 `Platform/OPPO/A3Pkg/AcpiTables/`，包含
   `Fadt.aslc`、`Dsdt.asl`（空壳，只有 `DefinitionBlock` + `\_SB`）、`Spcr.aslc`、`Dbg2.aslc`，
   以及 `A3AcpiTables.inf`（照 `edk2-platforms/Platform/ARM/SgiPkg/AcpiTables/RdN2AcpiTables.inf` 的结构）。
3. `a3.dsc`：加 `A3Pkg/AcpiTables/A3AcpiTables.inf` 到 `[Components.common]`，
   并定义 `PcdAcpiTableStorageFile` 指向该 INF 的 FILE_GUID。
4. `a3.fdf`：加 `FILE FREEFORM = <同上 GUID> { SECTION RAW = ... }`
   （或直接 `INF A3Pkg/AcpiTables/A3AcpiTables.inf`，走已有的
   `[Rule.Common.USER_DEFINED.ACPITABLE]`，`MediaTekCommonFdf.inc:143-147`）。
5. GRUB：加菜单项 `AC)` = 与 `A)` 相同，但**不带 `devicetree`**、命令行加 `acpi=on`。

**验收标准（全部可观测）**

- UEFI Shell 里 `acpiview` 能列出 `RSDP` / `XSDT` / `FADT` / `DSDT` / `SPCR` / `DBG2`（见第 10 节）。
- 选 `AC)` 启动，串口（或 `earlycon`）能看到：
  - `ACPI: RSDP 0x...` / `ACPI: XSDT ...`
  - `ACPI: Core revision 20xxxx`
  - **不再**出现 `ACPI: ... Could not find DSDT` / `Failed to init ACPI tables`
  - `arch_timer: cp15 timer(s) running at 13.00MHz`（**Phase 1 才会有，Phase 0 允许没有**）
- 选 `A)` 启动，DT 路径**行为完全不变**（回归项，必须验证）。

### Phase 1 — 最小可启动（预计 2-4 周）

**内容**：加 `Madt.aslc`（GICD+GICR+8×GICC）、`Gtdt.aslc`（GSIV 29/30/27/26）、`Pptt.aslc`。
DSDT 仍然可以是空壳（没有设备也能进 initramfs，只要 rootfs 不需要块设备——用 initramfs 验证）。

**验收标准**

- 内核日志：`GICv3: GIC: Using split EOI/Deactivate mode`（或等价）、
  `arch_timer: cp15 timer(s) running at 13.00MHz (phys)`、
  `ACPI: SRAT not present`（正常，因为没做）、`smp: Brought up 8 CPUs`。
- `/proc/interrupts` 里 GIC 中断计数在增长（timer 在跑）。
- 能进 initramfs shell（`root=/dev/ram0` 或 `rdinit=/bin/sh`），
  **不要求**挂真 rootfs（没有 MMC 设备）。
- DT 菜单项回归不变。

### Phase 2 — 存储与外设（预计 4-8 周，主体是驱动改造）

**内容**

1. DSDT：`\_SB.MMC0` / `\_SB.MMC1`（含第二段 top 窗口）、`\_SB.PMIC`（pwrap+MT6358）、
   `\_SB.I2C*` + 触摸/充电从设备、`\_SB.GPIO0`/`\_SB.PINCTRL`（最小可用）。
2. 驱动补丁（这是主体）：
   - `drivers/mmc/host/mtk-sd.c`：去掉 `:3510` 的 `of_node` 硬检查；时钟改 `_optional`；
     加 `acpi_match_table` → `mt6771_compat`。
   - `drivers/i2c/busses/i2c-mt65xx.c`：`:1397` `of_device_get_match_data` 改 fwnode 兼容；
     `:1414` `mtk_i2c_parse_dt` 增加 ACPI 分支。
   - `drivers/pinctrl/mediatek/*`：最小 ACPI provider（只做 GPIO 方向/电平，不做 pinmux）。
3. 固件侧：确保 MMC/PMIC 的时钟、供电、pad 在 ACPI 路径下由固件打开并保持
   （见 5.3 第 1 条）。

**验收标准**

- `mmc0: new HS400 MMC card at address ...` + `timing spec: 10 (mmc HS400)`（对照 DT 路径的
  `docs/emmc-timing.md` 记录；HS400 需要 top 窗口 + `needs_top_base`）。
- `EXT4-fs (mmcblk0p44): mounted filesystem` → 进 systemd。
- 触摸能出 `/dev/input/event*`（可选）。
- **DT 菜单项回归不变**（包括 HS400 性能不回退）。

### Phase 3 — 外设完善（预计 4-8 周）

**内容**：`XHCI0`/`USB3`（`PNP0D10` + `xhci-mtk.c` glue 改造）、`GPIO` 按键（对应 `docs/keys.md` 的
GPIO 20/94）、`CONSYS`/`WIFI`（`_DSD` 化 `hardware-values`/`interrupt-names`）、`WDAT`（看门狗）。

**验收标准**

- `xhci_hcd` 起来，U 盘可挂载（对照 `docs/otg.md` 已验证的 USB host 栈）。
- 音量键/电源键能产生 input 事件（对照 `docs/keys.md`）。
- `wlan0` 上线、能扫描（对照 `docs/wifi.md` 的验收表）。
- 看门狗：`wdat_wdt: Watchdog enabled` + 人为 hang 后能自动复位（**这一项可以去掉固件停狗的 hack**）。

### Phase 4 — 完整与规范（长期）

**内容**：`BGRT`、`IORT`（若引入 PCIe/ITS）、`SRAT`/`SLIT`（若做 NUMA）、`HEST`/`BERT`、
`MMSYS`/`DSI`/DRM（最大一块）、`VPU`、`APMT`/`AGDI`。

**验收标准**：按表逐项在 `/sys/firmware/acpi/tables/` 里能看到 + 对应子系统 dmesg 正常。

---

## 8. 与 LK atag / DT 路径的关系

### 8.1 LK 留在 DT 里的 atag 清单（`lk-vendor.dtb` `/chosen` 实测）

| 属性 | 大小 | 实测值（节选） | 谁在用 |
|---|---|---|---|
| `atag,mem` | 48 B | `06 000000 02004254 …`（两条 24 B 记录） | LK→内核内存布局 |
| `atag,devinfo` | 804 B | `c8000000 …`（含项目号/硬件版本/序列号等） | **vendor codec 用户态**：`/proc/device-tree/chosen/atag,devinfo`，`libvcodecdrv.so` 读它（`fdt_merge.js:671-691`） |
| `atag,masp` | 88 B | `16000000 66080041 …` | 安全启动/AVB 状态 |
| `atag,boot` | 16 B | `03000000 02080041 00000000 01000000` | 启动模式/原因 |
| `atag,ptp` | 24 B | `06000000 08004154 …` | 触摸面板参数 |
| `atag,mdinfo` | 12 B | `03000000 06080041 00000000` | modem 信息 |
| `atag,videolfb` | 64 B | `00004477 00000000 01000000 7c170000 …`（含 `oppo17331_dpt_jdi_nt36672_1080p_dsi_vdo`） | 面板/帧缓冲（`fb_base=0x77440000`） |
| `atag,videolfb-*` | 多个 | `fps=0x1770(6000)`、`vramSize=0x017bb000`、`lcmname="nt35595_fhd_dsi_cmd_truly_nt50358_drv"`、`islcmfound=1` | 同上 |
| `atag,fg_swocv_i/v`、`atag,boot_voltage`、`atag,shutdown_time` | 小 | `-11` / `41552` / `4080` / `1545` | 电量计/关机时间 |
| `atag,imix_r`、`atag,two_sec_reboot` | 4/1 B | `aa000000`、`0x30` | 平台杂项 |
| `/chosen/bootargs` | — | `console=tty0 console=ttyS0,921600n1 vmalloc=400M … androidboot.hardware=mt6771 …` | 内核命令行（含串口配置） |

### 8.2 atag / DT 信息 → ACPI 载体

| DT/atag 信息 | ACPI 载体 | 说明 |
|---|---|---|
| 内存布局（`atag,mem`、`/memory`） | **UEFI 内存映射**（已有 `PlatformMemoryMapLib.c:33-58`）+ 可选 `SRAT` | ACPI OS 从 UEFI 内存映射拿 RAM，不需要 DSDT `_CRS` 描述内存 |
| 保留区（`/reserved-memory`：sspm_share/scp_share/consys） | **UEFI 内存映射的 `EfiReservedMemoryType`**（`PlatformMemoryMapLib.c:53-57` 已标） | 已经在做，ACPI 下天然复用 |
| 串口（`bootargs console=ttyS0,921600n1`） | **`SPCR`**（+`DBG2`） | 见 2.6 |
| CPU 拓扑（`/cpus`、`cpu-map`） | **`MADT`**（GICC/MPIDR）+ **`PPTT`** | 见 2.4/2.8 |
| GIC（`/interrupt-controller@0c000000`） | **`MADT`**（GICD/GICR/GICC） | 见 2.4 |
| 定时器（`/timer`） | **`GTDT`** | 见 2.5 |
| 各设备 `reg`/`interrupts` | **DSDT 的 `_CRS`** | 见第 3 节 |
| 设备能力位（`mmc-hs400-1_8v`、`cap-sd-highspeed`…） | **`_DSD`**（同名属性） | 见 5.1 #3 |
| 中断名字（`interrupt-names`） | **`_DSD` `"interrupt-names"`**（`enumeration.rst:188-224`） | 见 5.1 #12 |
| 厂商私有数值（`hardware-values`） | **`_DSD` 整型数组** | 见 5.1 #11 |
| 看门狗（`/toprgu@10007000`） | **`WDAT`** | 见 2.12 |
| 帧缓冲（`atag,videolfb*` / `framebuffer@77440000`） | **`BGRT`**（仅 logo 位置）+ UEFI GOP | ACPI 下没有 simple-framebuffer 绑定（见 5.1 #15） |

### 8.3 **没有 ACPI 载体的信息**（必须另想办法）

| 信息 | 为什么没有载体 | 建议 |
|---|---|---|
| `atag,devinfo`（vendor codec 依赖） | ACPI 没有 `/proc/device-tree`，也没有"随便塞一段厂商 blob 给用户态"的标准机制 | ① 在 DSDT 里建一个 `\_SB.OPPO` 设备，用 `_DSD` 把 devinfo 的**关键字段**（项目号/硬件版本）暴露出来，让用户态改读 `/sys/bus/acpi/...`；② 或固件把原始 blob 放到一个 EFI 变量/已知物理地址，由内核侧 shim 读；③ 或 ACPI 路径下明确不支持 vendor codec（当前 VPU 本来也不工作） |
| `atag,masp` / `atag,boot`（安全启动/启动原因） | ACPI 无标准载体 | 用 EFI 变量（`gRT->SetVariable`）传给 OS，或 DSDT `_DSD` 暴露 |
| `atag,ptp`（触摸参数） | ACPI 无标准载体 | 触摸设备的 `_DSD` 里按需暴露具体字段（前提是知道驱动读什么） |
| `atag,mdinfo` | modem 是 vendor 私有 | ACPI 路径下暂不支持 |
| `atag,fg_swocv_*` / `shutdown_time` | vendor 电量计私有 | 同上 |
| `simple-framebuffer`（LK 注入） | `simple-framebuffer` 是 `of_platform` 驱动，ACPI 下不匹配 | ACPI 路径下用 `efifb`/GOP，或等真 DRM 驱动 |

**结论**：**走 ACPI 时，DT 路径里的"厂商私有杂项"会丢失**。这不影响内核启动与主要外设，
但会影响 vendor 用户态（VPU codec）和部分厂商功能 —— 这也是为什么 **DT 路径必须保留**（4.2）。

---

## 9. 参考实现（edk2-mtk 等）能借鉴什么

### 9.1 `linux-mediatek/edk2-mtk`（我们的上游）——**没有 ACPI 表可抄，但有脚手架**

用 GitHub API 逐个目录核实（2026-12 查询）：

```text
/Silicon/MediaTek                     → MT6765Pkg, MT6789Pkg, MT8183Pkg, MediaTekPkg
/Silicon/MediaTek/MT8183Pkg           → Include, Library, MT8183.dec, MT8183.dsc
/Silicon/MediaTek/MT6765Pkg           → Include, Library, MT6765.dec, MT6765.dsc
/Silicon/MediaTek/MT6789Pkg           → Include, Library, MT6789.dec, MT6789.dsc
/Silicon/MediaTek/MediaTekPkg         → Drivers, Include, Library, PrePi, *.inc, *.dec
/Platform                             → FPlus, Mashtab, Nokia, Xiaomi
```

**没有任何 `AcpiTables/` 目录，也没有 `.asl/.aslc` 文件**；`MediaTekPkg/Library` 下只有
`DxeAslUpdateLib`（改表工具）和 `FrameBufferSerialPortLib`/`UartSerialPortLib`（串口），
`MediaTekPkg/Drivers` 下 10 个驱动全是 MMC/USB/PMIC/GPIO/Keypad/Logo/SimpleFb/WatchDog，**没有 ACPI 平台驱动**。

**能借鉴的**：

- `MediaTekCommonDsc.inc:457-461` 的三个 INF 组合 + `PcdAcpiDefaultOemId` 等 PCD（已在我们树里）。
- `MT8183.dsc:27-33` 的 timer/GIC PCD —— **直接就是 GTDT/MADT 的字段值**（1.5 表）。
- `DxeAslUpdateLib`（动态改 AML 的现成库）。

**结论：MT6771/MT8183 的 ACPI 表要从零写，上游没有可抄的实现。** 这不是坏消息：
表的内容来自 ACPI 规范和我们的硬件事实，本来就不该抄别人的 SoC 值。

### 9.2 `tianocore/edk2-platforms` —— 真正该抄的地方

| 参考 | 路径（已核实存在） | 抄什么 |
|---|---|---|
| **静态表模板（arm64 服务器）** | `Platform/ARM/SgiPkg/AcpiTables/`：`Fadt.aslc`、`Gtdt.aslc`、`Iort.aslc`、`Mcfg.aslc`、`Spcr.aslc`、`Dbg2.aslc`、`Ssdt.asl`、`RdN2AcpiTables.inf` | **每个 `.aslc` 就是我们要写的表的骨架**；`RdN2AcpiTables.inf` 是"多张表打进一个 FFS 文件"的写法，正好配 `PcdAcpiTableStorageFile` + `AcpiPlatformDxe` |
| **动态生成模板** | `Silicon/Qemu/SbsaQemu/Drivers/SbsaQemuAcpiDxe/`（`SbsaQemuAcpiDxe.c/.h/.inf`） | 按 PCD/运行时信息**动态生成** MADT/GTDT 等（我们的 MADT 有 8 个 GICC，手写容易错，动态生成更稳） |
| **DT 与 ACPI 共存** | `Platform/ARM/VExpressPkg/`（含 `ConfigurationManager/`、`DeviceTree/`） | 同一平台如何同时提供 DT 和 ACPI 的组织方式（参考其目录结构与 DSC/FDF 组织，不必抄代码） |

### 9.3 `tianocore/edk2`（子模块）—— 已有的三个驱动就是基础设施

见 1.5。重点：**`AcpiPlatformDxe` 的"从 FV 文件装表"机制已经够用**，
不需要自己写一个新的平台驱动；只要 `PcdAcpiTableStorageFile` + 一个 ACPITABLE FFS 文件。

---

## 10. 附：验证方法（怎么在设备/固件里确认某张表存在）

### 10.1 固件内（UEFI Shell）—— 首选

`acpiview` **已经编进 Shell**（`MediaTekCommonDsc.inc:405`，构建日志
`docs/ci/build-run45789831583.log:3370` 有编译记录）：

```text
Shell> acpiview                  # 列出所有已发布的 ACPI 表（RSDP/XSDT/…）
Shell> acpiview -s SPCR          # 只看 SPCR
Shell> acpiview -s MADT -d       # 带字段解码
```

- **有表**：会打印 `RSDP` 及其后的每张表的签名、长度、OEM 字段。
- **没表（现状）**：`acpiview` 找不到 RSDP，直接报错/无表可列 —— 这就是当前固件的表现。
- 辅助：`dh -p AcpiTable`（看 `gEfiAcpiTableProtocolGuid` 的 handle 是否存在）、
  `dmem`（看 ACPI Reclaim 内存里有没有 `RSD PTR `）。

### 10.2 GRUB 命令行

GRUB 自带 `acpi` 命令（列出 RSDP/XSDT 与各表）。在 GRUB 菜单按 `c` 进命令行：

```text
grub> acpi
```

- 现在会报找不到 RSDP（与 1.3 的结论一致）。
- Phase 0 之后应能列出 `FADT`/`DSDT`/`SPCR` 等。

### 10.3 Linux 侧

| 检查 | 命令 | 期望 |
|---|---|---|
| ACPI 是否启用 | `dmesg \| grep -i "ACPI:"` | 有 `ACPI: RSDP`/`ACPI: XSDT`/`ACPI: Core revision` |
| 表清单 | `ls /sys/firmware/acpi/tables/` | 出现 `APIC`/`FACP`/`DSDT`/`SPCR`/`GTDT`/`PPTT`…（文件名是签名） |
| 单表内容 | `acpidump -b` 或 `cat /sys/firmware/acpi/tables/SPCR \| xxd` | 能看到基址/GSIV |
| 是否还在 DT 路径 | `ls /proc/device-tree` | 存在 = DT 路径；不存在 = ACPI 路径 |
| 拓扑 | `lscpu -e`、`ls /sys/devices/system/cpu/cpu0/topology/` | PPTT 生效后 cluster/core 正确 |
| 中断 | `cat /proc/interrupts` | GIC 中断在增长 |
| 看门狗（WDAT 后） | `dmesg \| grep -i wdat`、`wdctl` | `wdat_wdt` 接管 |

### 10.4 离线（构建产物）

- **静态表**会以 RAW section 形式进 FV，可以被 `grep -abo "RSD PTR "` / `"FACP"` / `"SPCR"` 搜到
  —— **但 FV 是压缩的**（`a3.fdf:248-272` `FVMAIN_COMPACT` + `SECTION GUIDED … PROCESSING_REQUIRED`），
  所以直接 grep `A3_UEFI.fd` 大概率搜不到。正确做法：解压后用 `UEFITool`/`uefi-firmware-parser` 看，
  或者干脆上机用 `acpiview`。
- `Tools/verify_firmware.py` 目前**不检查 ACPI**（它查 boot.img 布局、arm64 Image 头、MTK DTB 头、
  PCD 值、驱动是否在 FV 里）。Phase 0 可以加一条：`A3_UEFI.fd` 解压后应包含
  `A3AcpiTables` 的 FILE GUID。

### 10.5 回归检查（每次动固件都要做，防止弄坏 DT 路径）

1. 默认菜单 `A)` 启动：GRUB 出现 → 内核日志滚动 → `mmc0: new HS400 MMC card` → 挂 rootfs → 进系统。
2. `A1)` 启动（纯主线 DTB，`docs/boot-flow.md:361`）：能到 GRUB 之后的早期日志。
3. 只有显式选 `AC)` 且命令行带 `acpi=on` 时才走 ACPI。
4. **确认 `acpi=on` 没有被写进默认菜单项**（这是唯一能把 DT 路径弄坏的方式，见第 6 节的风险说明）。

---

## 11. 附：必须改动的位置清单（只列不改，供后续实施）

> 本节是"要做 ACPI 就得动这些地方"的清单。**本次没有动任何代码。**

### 11.1 EDK2 侧（新增为主）

| # | 文件/位置 | 改动 |
|---|---|---|
| 1 | `Platform/OPPO/A3Pkg/AcpiTables/`（**新建目录**） | 放 `Fadt.aslc`、`Dsdt.asl`、`Madt.aslc`、`Gtdt.aslc`、`Spcr.aslc`、`Dbg2.aslc`、`Pptt.aslc`、`Wdat.aslc` + `A3AcpiTables.inf` |
| 2 | `Platform/OPPO/A3Pkg/a3.dsc` | `[Components.common]` 加 `A3Pkg/AcpiTables/A3AcpiTables.inf`；`[PcdsFixedAtBuild.common]` 定义 `gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiTableStorageFile\|{…GUID…}` |
| 3 | `Platform/OPPO/A3Pkg/a3-acm.dsc` | 同上（ACM 版也要） |
| 4 | `Platform/OPPO/A3Pkg/a3.fdf` + `a3-acm.fdf` | 加 `FILE FREEFORM = <GUID> { SECTION RAW = … }` 或 `INF A3Pkg/AcpiTables/A3AcpiTables.inf`（走 `MediaTekCommonFdf.inc:143-147` 已有规则） |
| 5 | `Platform/OPPO/A3Pkg/Apriori.fdf.inc` | **不需要**改（ACPI 驱动没有必须先跑的依赖；若要保证表在 BDS 前装好，可把 `AcpiTableDxe`/`AcpiPlatformDxe` 加进 APRIORI） |
| 6 | `Silicon/MediaTek/MediaTekPkg/Drivers/LogoDxe/Logo.c` | 若要 `BGRT`：画完 logo 后调 `BootLogo->SetBootLogo()`（`Logo.c:19` 现在只 include GOP） |
| 7 | `Platform/OPPO/A3Pkg/Library/PlatformMemoryMapLib/PlatformMemoryMapLib.c` | **不需要**改（ACPI 复用现有内存映射；若做 SRAT 再扩展） |
| 8 | `Tools/verify_firmware.py` | 建议加一条 ACPI 表存在性检查（见 10.4） |

### 11.2 内核侧

| # | 文件/位置 | 改动 |
|---|---|---|
| 9 | `kernel/6.18/config.fragment` | `CONFIG_ACPI=y`（+ 做 WDAT 时 `CONFIG_WDAT_WDT=y`；做错误上报时 `CONFIG_ACPI_APEI=y`） |
| 10 | `drivers/mmc/host/mtk-sd.c` | `:3510-3512` 去掉 `of_node` 硬检查；`:3456-3487` 时钟改 `_optional`；加 `acpi_match_table` → `mt6771_compat` |
| 11 | `drivers/i2c/busses/i2c-mt65xx.c` | `:1397` `of_device_get_match_data` 改 fwnode 兼容；`:1398` `adap.dev.of_node` 可空；`:1414` `mtk_i2c_parse_dt` 加 ACPI 分支 |
| 12 | `drivers/tty/serial/8250/8250_mtk.c` | `:646` 加 `acpi_match_table`；`:480-495` 时钟改 `_optional`（否则 SPCR 之后没有运行时 console） |
| 13 | `drivers/usb/host/xhci-mtk.c` | `:145` `of_device_is_compatible` 加 ACPI 分支；`:427-438` 时钟可选 |
| 14 | `drivers/pinctrl/mediatek/*` | 最小 ACPI GPIO provider（只做方向/电平，pinmux 由固件代劳） |
| 15 | `kernel/6.18/connectivity/*`（vendor WLAN） | `of_property_read_*` → `device_property_read_*`（`hardware-values`、`interrupts`、时钟名） |
| 16 | GRUB 菜单（ESP 上的 `grub.cfg`，见 `docs/boot-flow.md:360-361`） | 新增 `AC)` 条目：不带 `devicetree`、命令行加 `acpi=on`；**默认仍是 `A)`** |

### 11.3 明确**不需要**改的

- `PcdAcpiExposedTableVersions`（AARCH64 默认 `0x20` 已够，`MdeModulePkg.dec:1613`）。
- `AcpiTableDxe` / `AcpiPlatformDxe` / `BootGraphicsResourceTableDxe` 三个 INF（已在 FV）。
- `Patches/`（不涉及 ACPI，`grep -rn -i acpi Patches/` 无输出）。
- 现有 DT 路径的任何文件（`Tools/fdt_merge.js`、`boot/a3.dtb`、DTS 补丁）—— **ACPI 与 DT 并行，不动 DT**。

---

## 12. 附：未能确认 / 待实测清单

诚实记录：下面这些**本文没有查实**，实现前必须补。

| # | 待确认项 | 为什么没确认 | 怎么确认 |
|---|---|---|---|
| 1 | UART 实际波特率（SPCR 该填 921600 还是 115200？） | UEFI 侧从不配置波特率（`UartSerialPortLib.c:44-48` 只写数据），值是 LK 留的；LK bootargs 说 921600 但没实测 | 飞线 UART 后用示波器/串口工具试；或先按 921600 试 earlycon |
| 2 | 物理 UART 是否有测试点 | `docs/porting.md §2.2` 明确写"设备无 UART 测试点" | 拆机找 TX/RX 焊盘；若无，SPCR/DBG2 的收益仅限"将来飞线" |
| 3 | SPCR 的 `Interface Type` 该填什么 | MTK UART 是 8250 兼容但非标准 16550；ACPI 枚举里没有 MTK 专用值 | 试 `0x00`（16550 with 8-bit regs）配合 `8250_mtk` ACPI 补丁；或先只靠 earlycon |
| 4 | PMIC 真实型号（MT6357 还是 MT6358） | `docs/pmic-mt6358.md` 的结论是 MT6358，但需要 chip ID 实测（`:94` 提到 `unsupported chip ID: 87`） | 读 PMIC chip ID 寄存器（`docs/pmic-mt6358.md:106` 的 dmesg 过滤法） |
| 5 | 板上触摸/充电 IC 实际挂哪个 I2C 控制器 | DT 里它们是 `i2c-gpio`（软件模拟），真实硬件走哪个控制器需按 `scl-gpios/sda-gpios` 反查 | 查原理图，或在 DT 路径下 dump `i2c-gpio` 的 gpio 号 |
| 6 | GIC 的 MTK sysirq（`0xc530a80`）在 ACPI 下怎么处理 | ACPI 无标准载体；Linux 的 `mt6577-sysirq` 是 DT-only | Phase 1 先忽略（多数中断走 GIC SPI 直连即可）；若 EINT 不通再处理 |
| 7 | IORT 是否真的完全不需要 | 本平台无 ITS、无 PCIe（已核实 DT 无对应节点），但 Windows 对 SMMU 的要求未核实 | 若要跑 Windows，再查其 SMMU 要求 |
| 8 | `PcdAcpiDefaultOemTableId = 0x324B44454D4F4351`（解码 `"QCOMEDK2"`）是否该改 | 这是上游高通遗留值，改了不影响功能，但影响表头可读性 | 决定命名后统一改（建议 `"OPPOA3"` 之类） |
| 9 | ACPI 6.5 规范里 SPCR/DBG2/MCFG/IORT/WDAT 的准确章号 | `uefi.org` 的 ACPI 6.5 HTML 规范本次取不到（Cloudflare 403） | 换网络/离线 PDF 后补 |
| 10 | 各厂商驱动（`mtk_drm`、VPU、WLAN）在 ACPI 下的可行性边界 | 这些驱动当前 0 处 ACPI 引用，改造量未评估 | Phase 3/4 逐驱动评估 |

---

## 附：本文引用的关键外部源码（未检出子模块，按固定 commit 取原文核对）

| 文件 | 用途 | commit |
|---|---|---|
| `MdeModulePkg/Universal/Acpi/AcpiTableDxe/AcpiTableProtocol.c` | RSDP 何时发布（`:175`、`:248`、`:309`、`:1919`、构造函数 `:1937`） | `edk2@5801910` |
| `MdeModulePkg/Universal/Acpi/AcpiPlatformDxe/AcpiPlatform.c` | 表源 PCD（`:88-95`）、失败退出（`:184-187`） | 同上 |
| `MdeModulePkg/Universal/Acpi/BootGraphicsResourceTableDxe/BootGraphicsResourceTableDxe.c` | BGRT 触发条件（`:465-470`、`:557-600`） | 同上 |
| `MdeModulePkg/MdeModulePkg.dec` | `PcdAcpiTableStorageFile` 默认值（`:1172`）、`PcdAcpiExposedTableVersions` AARCH64 默认（`:1613`） | 同上 |
| `EmbeddedPkg/Drivers/DtPlatformDxe/DtPlatformDxe.c` | 无 DT 时的行为（`:120-127`）、`gFdtTableGuid`（`:209`） | 同上 |
| `Platform/ARM/SgiPkg/AcpiTables/*.aslc`（edk2-platforms） | 静态表模板 | `edk2-platforms@d8232e88` |
| `Silicon/Qemu/SbsaQemu/Drivers/SbsaQemuAcpiDxe/`（edk2-platforms） | 动态生成模板 | 同上 |

---

## 13. 实现进度

> 本节记录"表源已经写出来了"这件事的状态。**默认不启用**：不加开关时，
> 固件产物与本节写之前逐字节一致（见 13.4 的证据）。
> 上一节（第 11 节）是"要做就得动这些地方"的清单，本节是"已经动了哪些、怎么开、怎么验"。

### 13.1 已写的表（Phase 0 + Phase 1 全部，Phase 2/3 的 DSDT 设备也一并写了）

目录：`Platform/OPPO/A3Pkg/AcpiTables/`

| 文件 | 表 | 内容要点 | 取值来源（文件内注释逐条列出） |
|---|---|---|---|
| `A3AcpiTables.h` | —（公共头） | OEM ID `A3PADT` / OEM Table ID `A3PADT00` / Creator `OPPO`、`A3_ACPI_HEADER()`、SPI/PPI→GSIV 换算宏 | 本包自定；RSDP/XSDT 的 OEM 字段由 `AcpiTableDxe` 从 FADT 复制过去 |
| `Facp.aslc` | `FACP`（FADT） | Revision 6 / Minor 2、`HW_REDUCED_ACPI`、`ARM_PSCI_COMPLIANT`（SMC，非 HVC）、PM Profile = Mobile、所有 PM 寄存器 0、`X_DSDT` 留 0 由 `AcpiTableDxe` 回填 | PSCI：DTS `mt6771-oppo-a3.dts:255-258` |
| `Madt.aslc` | `APIC`（MADT） | GICD `0x0C000000`+`0x40000`（v3）、GICR `0x0C100000`+`0x200000`、8×GICC（MPIDR `0x0..0x3` / `0x100..0x103`）、无 ITS、PMU GSIV 23、VGIC maintenance GSIV 25 | DTS `:539-549`（GIC）、`:66-144`（cpu reg=MPIDR）、`:260-264`（PMU）；交叉核对 `MT8183.dsc:32-33,38-39` |
| `Gtdt.aslc` | `GTDT` | GSIV 29/30/27/26、四个 timer flags = 0（电平/高有效）、`PlatformTimerCount = 0`、两个 counter 物理地址 0（纯系统寄存器定时器） | DTS `:571-576`；交叉核对 `MT8183.dsc:27-31` |
| `Spcr.aslc` | `SPCR` | UART0 `0x11002000`、GSIV 123（SPI 91）、**Revision 4 + `PreciseBaudrate = 921600`**、26 MHz、8N1 无流控、接口类型 `0x12`（16550 with GAS）、字节访问 | DTS `:2171-2177`、`:596-601`；波特率 `Tools/mkesp.sh:103,107,112,150,186` |
| `Dbg2.aslc` | `DBG2` | 同一 UART，子类型 `0x0012`，namespace 字符串 `\_SB.UART0`（与 DSDT 的 `Device (UART0)` 对应） | 同 SPCR + 本包 DSDT |
| `Pptt.aslc` | `PPTT` | 1 package → 2 cluster → 8 core，全为 20 字节节点、`Parent` 用 `OFFSET_OF` 计算、core 节点带 `AcpiProcessorIdValid` + UID 0..7、**无 cache 结构**（TODO 待实测容量） | DTS `:66-144`、`:146-185`（cpu-map）；`MT8183.dsc:38-39` |
| `Dsdt.asl` | `DSDT` | 30 个设备（见 13.2），`DefinitionBlock` revision 6 | 每个设备头部注释写清 DTS 行号 |
| `AcpiTables.inf` | — | `USER_DEFINED` 聚合模块，`FILE_GUID = 7E374E25-8E01-4FEE-87F2-390C23C606CD`（= `PcdAcpiTableStorageFile` 默认值） | `MdeModulePkg.dec:1172` |

**两处刻意偏离"模板写法"的地方（都有理由）：**

1. **DSDT 用 `.asl` 而不是 `.aslc`。** `.aslc` 是"用 C 编译器编出一段二进制数据"（BaseTools 规则
   `Acpi-Table-Code-File`），只能表达"静态数据表"；DSDT 是 AML，必须由 `iasl` 编译
   （规则 `Acpi-Source-Language-File`，输出 `.aml`）。SgiPkg 也是这么分的
   （`RdN2/Dsdt.asl` + 其余 `*.aslc`）。CI 已经装了 `iasl`（`.github/workflows/build.yml:102`，
   commit `c0c0dc1`），所以这条路明天能直接走通。
2. **所有取值硬编码，不用 `FixedPcdGet32()`。** 这样做的好处是每个数字旁边就是它的
   `文件:行号` 出处，审阅时不用同时开 DSC；代价是 `MT8183.dsc` 里那几个 PCD 与表内容
   是"两处记录同一个事实"，改一处要改另一处（注释里已标注）。若以后要单一来源，
   把这些宏换成 `FixedPcdGet32(...)` 即可，模板见 SgiPkg 的 `Gtdt.aslc`。

**FSD/FFS 形态**（明天构建时 FV 里会长出来的东西）：
`AcpiTables.inf` 的 7 个源文件 → 7 个输出（6 个 `.acpi` + 1 个 `.aml`）→ FDF 规则
`[Rule.Common.USER_DEFINED.ACPITABLE]`（`MediaTekCommonFdf.inc:143-147`，树里早就有、一直空转）
把它们打进**一个** FREEFORM FFS 文件（GUID 见上），每个表一个 RAW section
（`Section.GetFileList()` 按文件名排序，所以 section 顺序是 Dbg2/Dsdt/Facp/Gtdt/Madt/Pptt/Spcr）。
`AcpiPlatformDxe` 逐 section `InstallAcpiTable()`，`AcpiTableDxe` 负责发 RSDP/XSDT
并把 FADT 的 `Dsdt`/`X_DSDT` 回填成实际安装地址（`AcpiTableProtocol.c` 里
"the caller installs the tables in "DSDT, FADT" order" 那段），所以 `Facp.aslc` 里的
`X_DSDT` 写 0 是对的。

### 13.2 DSDT 设备清单（30 个，含阶段标注）

`// PHASE 1/2/3` 注释就在每个设备上方，与第 7 节路线图对应。

| 阶段 | 设备（NameSeg） | `_HID` | `_DSD` compatible | `_CRS`（内存 / 中断） | 额外 |
|---|---|---|---|---|---|
| 2 | `PMIC` | `PRP0001` | `mediatek,mt6779-pwrap` | `0x1000D000`+0x1000 / GSIV 217 | — |
| 2 | `PMIC.MTKP` | `PRP0001` | `mediatek,mt6358` | 无内存 / **GpioInt 182** | `_DEP \_SB.GPIO`；型号直接写 MT6358，不再需要 `fixPmicModel()` |
| 2 | `GPIO` | `PRP0001` | `mediatek,mt6771-pinctrl` | `0x10005000`+0x1000、`0x1000B000`+0x1000 / GSIV 209 | GPIO 提供者（GpioInt 的 `ResourceSource`） |
| 1 | `UART0/1/2` | `PRP0001` | `mediatek,mt6577-uart` | `0x11002000`/`0x11003000`/`0x11004000` / GSIV 123/124/125 | 不用 `PNP0501`（ISA-PNP 路径，arm64 无效） |
| 2 | `MMC0` | `PRP0001` | `mediatek,mt6771-mmc` | `0x11230000`+0x10000、**`0x11F50000`+0x1000（top）** / GSIV 109 | `_DEP`；能力位只给 `cap-mmc-highspeed`（HS200/HS400 卡在 VCCQ 1.8V，见 `docs/emmc-timing.md:143-152`） |
| 2 | `MMC1` | `PRP0001` | `mediatek,msdc` | `0x11240000`+0x10000、`0x11E10000`+0x1000 / GSIV 110 | `_DEP`；卡检测 **GpioInt 3**（DT `cd-gpios`） |
| 2 | `I2C0..I2C9`、`I2CA`、`I2CB`（12 个） | `PRP0001` | `mediatek,mt8183-i2c` | 每口两段内存（控制器+DMA）/ GSIV 113..121、163..165 | 名称 4 字符上限，`I2CA`=id10、`I2CB`=id11 |
| 3 | `SPI0..SPI5`（6 个） | `PRP0001` | `mediatek,mt6765-spi` | `0x1100a000`…`0x11019000` / GSIV 152..167 | — |
| 3 | `XHCI` | **`PNP0D10`** | `mediatek,mt67xx-xhci` | `0x11200000`+0x1000 / GSIV 105 | 唯一"驱动零改动"的设备（`xhci-plat.c:622-627`） |
| 3 | `USBP` | `PRP0001` | `mediatek,generic-tphy-v2` | `0x11F40000`+0x10000 | PHY，ACPI 无 phandle，暂时是惰性的 |
| 3 | `USB3` | `PRP0001` | `mediatek,mtu3` | `0x11201000`+0x2E00、`0x11203E00`+0x100 / GSIV 104 | `_DEP \_SB.XHCI, \_SB.USBP` |
| 3 | `SCPS` | `PRP0001` | `mediatek,scpsys` | 6 段（`0x10001000`/`0x10006000`/`0x1020E000`/`0x10000000`/`0x1A001000`/`0x14019000`） | 只发布寄存器窗口，`_PS0/_PS3` 留待需要时 |

**不在 DSDT 里（按第 2/3 节的结论）：** GIC、generic timer（在 MADT/GTDT 里）；PCIe/MCFG（无 PCIe）；
ITS/IORT（无 ITS）；MMSYS/DSI、VPU、CONSYS/WiFi、M4U（Phase 4，驱动侧还没准备）。

**`_HID` 策略**：除 xHCI 用标准 HID 外全部 `PRP0001` + `_DSD` "compatible"（第 3.1 节方案 B），
`_DSD` UUID 用 Device Properties UUID `daffd814-…`。`_UID` 每个 `PRP0001` 设备都不同（1..29）。

**布尔属性**（`non-removable`、`cap-mmc-highspeed` 等）写成 `Package () { "名字", 1 }`：
Linux 的 `device_property_read_bool()` 只看属性**存在**（`fwnode_property_present()`），值不参与判断。

### 13.3 构建接入：一个开关，五处

`A3_ENABLE_ACPI`，默认 `FALSE`，定义在 `a3.dsc` / `a3-acm.dsc` 的 `[Defines]` 段：

| # | 文件 | 位置 | 开关打开后才生效的内容 |
|---|---|---|---|
| 1 | `a3.dsc` | `[Defines]` | `A3_ENABLE_ACPI = FALSE`（默认值本体） |
| 2 | `a3.dsc` | `[PcdsFixedAtBuild.common]` | `PcdAcpiTableStorageFile` → `{7E374E25-…}` |
| 3 | `a3.dsc` | `[Components.common]` | `A3Pkg/AcpiTables/AcpiTables.inf` |
| 4 | `a3.fdf` | `[FV.FvMain]` | `INF RuleOverride = ACPITABLE A3Pkg/AcpiTables/AcpiTables.inf` |
| 5 | `a3-acm.dsc` / `a3-acm.fdf` | 同上三处 | 同上 |

**为什么默认一定不生效（三层保证）：**

1. **编译层**：`AcpiTables.inf` 只在 `!if $(A3_ENABLE_ACPI) == TRUE` 里，默认不编译 →
   连 `.acpi`/`.aml` 产物都不存在。
2. **FV 层**：FDF 里那行 `INF RuleOverride = ACPITABLE …` 外面套了
   `!ifdef $(A3_ENABLE_ACPI)` + `!if $(A3_ENABLE_ACPI) == TRUE` 两层。外层 `!ifdef` 是保险：
   FDF 解析器对"`!if` 里出现未定义宏"是**硬报错**（`FdfParser._EvaluateConditional()` 走
   `ValueExpression` 抛异常），而 `!ifdef` 只查宏是否存在、不报错。所以哪怕宏因为什么原因
   消失了，结果也是"跳过这段"（= 维持现状），而不是"构建失败"或"误把表塞进 FV"。
3. **运行时层**：`PcdAcpiTableStorageFile` 也只在 `!if` 内定义。即使前两层都被绕过（不可能），
   只要这个 PCD 没定义，`AcpiPlatformDxe` 仍会 `EFI_ABORTED`
   （`AcpiPlatform.c:88-95`、`:184-187`），不会发 RSDP。

**没有动的东西**：`AcpiTableDxe` / `AcpiPlatformDxe` / `BootGraphicsResourceTableDxe` 三个 INF
本来就在 FV 里（`a3.fdf:198-201`、`MediaTekCommonDsc.inc:457-461`），**保持无条件**——把它们挪进
`!if` 反而会改变今天的固件。`BootShim`、`OTG/ACM`、`USB gadget`、`GOP/Logo`、`Tools/`、
`.github/workflows/`、`Patches/` 全部未动。

**宏的可见性依据**（不是猜的）：`[Defines]` 里的条目会进 `GlobalData.gPlatformDefines`，
DSC 解析器（`DscBuildData._MacroDict`）和 FDF 解析器（`FdfParser._GetMacroValue()` 最低优先级、
`_CollectMacroPcd()`）都会读它。本仓库现成的两个例子：
`MT8183.dsc:20-21` 定义 `USE_PHYSICAL_TIMER` / `HAS_BROKEN_TIMER`，被
`MediaTekCommonDsc.inc:106,147` 用 `!if $(...) == TRUE` 判断；
`a3.dsc:11` 的 `DEVICE_DXE_FV_COMPONENTS` 被 `a3.fdf:250` 的 `!include $(...)` 使用（本节改动前是 `:233`）。
命令行 `-D` 优先级最高（`gCommandLineDefines` 覆盖 `gPlatformDefines`），所以
`-D A3_ENABLE_ACPI=TRUE` 能同时压过 DSC 和 FDF 里的默认值。

### 13.4 开启方式（明天照这个做）

**方式 A（推荐，零改动）** —— 通过 stuart 把宏传成 edk2 的 `-D`：

```bash
# 1) 打 EDK2 补丁 + 编 BaseTools（build.sh 平时替你做的两步）
python3 Patches/apply_edk2_mtk_patches.py
make -C Common/edk2/BaseTools

# 2) 构建（OTG 版）。BLD_*_<NAME> 会被 edk2toolext 转成 build 命令行的 -D <NAME>=<值>，
#    现有命令行里的 -D FD_BASE=0x50000000 就是这么来的。
USB_MODE=OTG python3 Platform/OPPO/A3Pkg/PlatformBuild.py TARGET=RELEASE "BLD_*_A3_ENABLE_ACPI=TRUE"

# ACM 版：USB_MODE=ACM 时 PlatformBuild.py 会切到 a3-acm.dsc / a3-acm.fdf
USB_MODE=ACM python3 Platform/OPPO/A3Pkg/PlatformBuild.py TARGET=RELEASE "BLD_*_A3_ENABLE_ACPI=TRUE"
```

构建日志里应该能看到 `-D A3_ENABLE_ACPI=TRUE`，并且出现
`Building ... AcpiTables` / `GenFds` 生成 `AcpiTables.ffs` 的记录。

**方式 B（最保险的退路）** —— 直接改默认值，构建完再改回来：

```bash
sed -i 's/^  A3_ENABLE_ACPI                 = FALSE/  A3_ENABLE_ACPI                 = TRUE/' \
    Platform/OPPO/A3Pkg/a3.dsc
./build.sh -t RELEASE Platform/OPPO/A3Pkg      # 或 -t DEBUG
git checkout Platform/OPPO/A3Pkg/a3.dsc        # 出完固件立刻还原
```

**方式 C** —— 已经有 EDK2 环境（`build` 在 PATH 里、`Conf/` 配好）时直接加 `-D`：

```bash
build -p A3Pkg/a3.dsc -b RELEASE -t CLANG38 -a AARCH64 -D A3_ENABLE_ACPI=TRUE
```

> ⚠️ **第一次真正编译这些表就是明天这次构建**：CI 永远走默认（关闭），所以 CI 不会替你验证
> 语法。本机没有 EDK2 工具链也没有 `iasl`，本次只做了静态检查（见 13.6），
> 所以第一次构建请预留时间处理编译错误。

### 13.5 开启后怎么验证

**固件内（UEFI Shell，`acpiview` 已编进 Shell）**

```text
Shell> acpiview                       # 应该列出 RSDP / XSDT / FACP / APIC / GTDT / SPCR / DBG2 / PPTT / DSDT
Shell> acpiview -s SPCR -d            # 看 BaseAddress=0x11002000、GSIV=123、PreciseBaud=921600
Shell> acpiview -s APIC -d            # 看 GICD/GICR 与 8 个 GICC 的 MPIDR
Shell> acpiview -s DSDT               # 能打出 AML 解析结果 = DSDT 语法没问题
Shell> dh -p AcpiTable                # gEfiAcpiTableProtocolGuid 的 handle
```

**Linux 侧**（内核要先有 `CONFIG_ACPI=y`，见 2.16；GRUB 菜单要**不传** devicetree 并加 `acpi=on`）

```text
ls /sys/firmware/acpi/tables/         # 期望：APIC DBG2 DSDT FACP GTDT PPTT SPCR
dmesg | grep -i "ACPI:"               # 期望：RSDP / XSDT / Core revision，且没有 "Could not find DSDT"
dmesg | grep -i "arch_timer"          # 期望：cp15 timer(s) running at 13.00MHz
dmesg | grep -i "GICv3"               # 期望：GICv3 初始化成功、8 CPU 起来
lscpu -e                              # PPTT 生效后 cluster/core 分组正确
dmesg | grep -i "console:"            # SPCR 的 earlycon 参数（uart,mmio,0x11002000,921600）
```

**回归（必须做）**：选回 `A)`（DT + `/boot/Image`）启动，确认 eMMC HS400、USB、显示、
按键与本次改动前完全一致。ACPI 表只有在 `acpi=on/force` 且没有非空 DTB 时才生效
（`arch/arm64/kernel/acpi.c:207-208`），所以 DT 路径不受影响。

### 13.6 本次做的静态验证（本机无工具链，未编译）

| # | 检查 | 方法 | 结果 |
|---|---|---|---|
| 1 | 默认路径下没有任何 ACPI 条目 | 解析 `a3.dsc`/`a3-acm.dsc`/`a3.fdf`/`a3-acm.fdf` 的 `!if/!ifdef/!endif` 嵌套，把 `A3_ENABLE_ACPI` 守卫区整块删掉后统计剩余活动行 | 4 个文件里活动 ACPI 行 = 0、表引用 = 0 |
| 2 | 开关打开时五处都亮 | 同上，反向检查守卫区内的行 | 5 处全部出现 |
| 3 | `PcdAcpiTableStorageFile` 只在 `!if` 内 | 同上（行号 + 守卫栈） | 两个 DSC 各 1 处，均在守卫内 |
| 4 | `!if/!endif` 配平 | 栈式解析 | 4 个文件均配平，无残留 |
| 5 | 默认路径不含 ACPI FFS GUID | 删除守卫区后 grep `7E374E25` | 0 处 |
| 6 | 表源括号配平 | 去掉注释/字符串后统计 `{} () []` | 8 个文件全部相等（如 DSDT `{}=198/198`、`()=432/432`） |
| 7 | `#include` 路径可解析 | 逐个检查 | 本地头 `A3AcpiTables.h` 存在；其余全部是 `MdePkg/Include/IndustryStandard/*` |
| 8 | **取值与 DTS 逐条对账** | 用脚本从 DTS 解析每个节点的 `reg`/`interrupts`，与 DSDT 每个设备的 `Memory32Fixed`/`Interrupt` 和 MADT/GTDT/SPCR/PPTT 的常量比对 | 30 个设备、8 个 MPIDR、4 个 timer GSIV、SPCR 的 base/GSIV/时钟/波特率全部一致（详见 13.7 的对照） |
| 9 | 初始化项数量 = 结构体字段数 | 从 MdePkg 头文件里数字段，再从 `.aslc` 里按括号深度数顶层初始化项 | FADT 56/56、GTDT 14/14、SPCR 24/24、DBG2 2/2 + 内层 12/12、MADT 4/4（GICC 17、GICD 8、GICR 5）、PPTT 4/4（节点 7）、内联 GAS 5/5 |
| 10 | 用到的每个宏/类型都真的存在 | 把 `EFI_ACPI_*`/`SIGNATURE_*`/`UINT*` 标识符逐个到 MdePkg 头文件（按固定 commit 取的原文）里查 | 53 个标识符，0 个未定义 |
| 11 | DSDT 结构 | 逐个 `Name(...)` 参数个数、每个 `Package()` 的逗号分隔与元素形式、`_DSD` 的 UUID | 154 个 `Name` 全部 2 参数；34 个 `Package` 全部合规；30 个 `_DSD` 全部用 Device Properties UUID |

**没做也做不了的**：`iasl` 编译 DSDT、`clang` 编译 `.aslc`（本机既无 `iasl` 也无 C 编译器，
`which iasl gcc clang` 全部为空；按规则也不在本机编译 EDK2）。这两步只能靠明天第一次
真实构建来确认。

### 13.7 取值对照表（表里的数字 ← 仓库里的哪一行）

| 值 | 表 | 出处 |
|---|---|---|
| GICD `0x0C000000`+`0x40000`、GICR `0x0C100000`+`0x200000` | MADT | DTS `:547`（`reg` 三段）、`:544`（`#redistributor-regions=1`） |
| 8×MPIDR `0x0..0x3` / `0x100..0x103` | MADT | DTS `:66,76,86,96,106,116,126,136`（`cpu@N` 的 `reg`） |
| PMU GSIV 23（PPI 7）、maintenance GSIV 25（PPI 9） | MADT | DTS `:263`（`pmu`）、`:548`（GIC 节点自身 `interrupts`） |
| timer GSIV 29/30/27/26（PPI 13/14/11/10） | GTDT | DTS `:574`；`MT8183.dsc:28-31` 同值 |
| UART0 `0x11002000`、GSIV 123（SPI 91） | SPCR/DBG2/DSDT | DTS `:2173`、`:2174` |
| UART 波特率 921600、8N1 | SPCR | `Tools/mkesp.sh:103` 等 5 处；DTS `:57` 的 `console=ttyS0,921600n1` |
| UART 时钟 26 MHz | SPCR | DTS `:2175-2176`（`clocks`/`clock-names="baud","bus"`）、`:599`（`clk26m` = `0x18cba80`） |
| eMMC `0x11230000`+`0x10000`、top `0x11F50000`、GSIV 109 | DSDT | DTS `:299-300`、`:448` |
| microSD `0x11240000`、top `0x11E10000`、GSIV 110、cd-gpios pin 3 | DSDT | DTS `:345-346`、`:453`、`:365` |
| 12 个 I2C 的主窗口/DMA 窗口/GSIV | DSDT | DTS `:736-884`（每个节点 4 行内） |
| 6 个 SPI 的窗口/GSIV | DSDT | DTS `:2218-2277` |
| xHCI `0x11200000`/GSIV 105、mtu3 `0x11201000`+`0x11203E00`/GSIV 104、PHY `0x11F40000` | DSDT | DTS `:2433-2437`、`:2419-2423`、`:2444-2446` |
| GPIO `0x10005000`、EINT `0x1000B000`/GSIV 209 | DSDT | DTS `:655-658`、`:935-938` |
| pwrap `0x1000D000`/GSIV 217、PMIC EINT gpio 182、`num-pmic-irqs=145` | DSDT | DTS `:954-970` |
| SCPSYS 6 段窗口 | DSDT | DTS `:638-641` |
| OEM ID `A3PADT` / Table ID `A3PADT00` | 全部 | 本包自定（第 12 节待确认项 #8 的结论） |

### 13.8 还没做的表 / 已知未验证项

**表**：`WDAT`（看门狗，P2 项，需要动作序列实测）、`BGRT`（要 `LogoDxe` 调 `SetBootLogo2()`）、
`IORT`（无 ITS 无 PCIe，暂不需要）、`SRAT`/`SLIT`（单节点）、`HEST`/`BERT`/`APIT`/`AGDI`（后置）。

**未验证（明天要盯的）**：

1. **`iasl` 能否零错误编译 `Dsdt.asl`** —— 本机无 iasl。风险点：`GpioInt(...)` 的参数个数/顺序、
   `DefinitionBlock` revision 6、`_DSD` 里的 `ToUUID` 组合、以及 `Name (_DEP, Package () { \_SB.XHCI, \_SB.USBP })`
   这类前向引用（已把 `USBP` 调到 `USB3` 之前以减少风险）。
2. **`.aslc` 在 `-Wall -Werror` 下是否干净** —— 本机无 C 编译器。已按"每个初始化项都有注释、
   字段数与结构体一一对应"写，并用脚本核对了数量（13.6 #9）。
3. **SPCR 的 `PreciseBaudrate=921600` 是否与 LK 实际设的一致** —— 没实测（第 12 节 #1）。
   若 earlycon 出乱码：把 `A3_SPCR_PRECISE_BAUD` 改 0、`BaudRate` 也保持 0（= 不重设计数器）。
4. **SPCR 接口类型 `0x12`（16550 with GAS）对 MTK UART 是否成立** —— 第 12 节 #3，需上机。
5. **`GpioInt` 的 `ActiveBoth`/`Level` 极性** —— 卡检测用 `ActiveBoth`（DT `cd-gpios` 只给了
   `GPIO_ACTIVE_HIGH`），PMIC 中断用 `Level/ActiveHigh`（DT 里是 `0x04`）。若中断不来，
   先怀疑这两个极性。
6. **PPTT 没有 cache 节点** → `/sys/.../cpu*/cache` 在 ACPI 路径下会是空的（Phase 1 可接受）。
7. **ACPI 下设备能不能真的 probe** —— 与第 11.2 节的驱动改造清单完全一致，本次一行驱动代码都没改：
   `mtk-sd` 的 `of_node` 硬检查、`i2c-mt65xx` 的 `of_device_get_match_data`、`8250_mtk` 的
   OF-only、`xhci-mtk` 的 `of_device_is_compatible`、pinctrl 的 ACPI provider 都还在原地。
   所以**明天即使表全部发出来，ACPI 路径下能工作的也只有 earlycon + GIC + timer +（可能）xHCI**。
