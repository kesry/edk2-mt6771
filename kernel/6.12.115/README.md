# kernel/6.12.115 — 本仓库固化的内核输入

这个目录里的东西原本在每次构建时从 `kesry/mainline-linux-mt6771` clone 下来。
上游随时可能改动、重排甚至删除它们，构建结果就会在没人注意的情况下变化。
现在它们属于本仓库，构建**优先使用这里的副本**，clone 只在文件缺失时作为兜底。

## 内容

```
kernel/6.12.115/
├── patches/           板级补丁集（按文件名顺序应用）
└── config.fragment    在 defconfig 之后追加的内核选项
```

内核源码本身**不进仓库**：构建时从 `cdn.kernel.org` 取 `linux-6.12.115.tar.xz`，
只应用上面的补丁。这样仓库保持轻量（当前约 380 KB），又能固定住"我们的改动"。

与内核配套、但语义上不属于内核的素材放在别处：

| 素材 | 位置 | 说明 |
|---|---|---|
| 板级 DTB | `Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb` | 构建时拷成 `/boot/a3.dtb` |
| 厂商 DTB（保留内存合并用） | `Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb` | 由 `Tools/fdt_merge.js` 读取 |
| fnOS 私有模块源码 | `fnnas/kmod/` | `trim_acl_shim.ko`，随内核同编译 |

## 来源记录

| 项目 | 值 |
|---|---|
| 内核版本 | 6.12.115（`cdn.kernel.org` tarball） |
| 补丁来源 | `kesry/mainline-linux-mt6771` @ `60386617f527c3d0d68a55bde0d21619c4d7443f`（2026-11-23） |
| 补丁文件 | 0001–0007，与上游 `patch/` 逐字节一致 |

## config.fragment 里有什么

| 选项 | 原因 |
|---|---|
| `PSTORE` / `PSTORE_RAM` | 控制台是 USB gadget，内核一死就没输出，只能靠 pstore 留崩溃日志 |
| `TASKSTATS` / `TASK_XACCT` / `TASK_IO_ACCOUNTING` | fnOS 需要按进程 I/O 统计；注意 Kconfig 是三级依赖，缺中间一项最后一项会被静默丢弃 |
| `LZ4_*` / `CRYPTO_LZ4*` / `ZRAM_DEF_COMP_LZ4` / `SQUASHFS_LZ4` | fnOS 默认用 lz4；板级 defconfig 只有 XZ/ZSTD，导致 `zramswap` 报 `setting compression algo to lz4` 失败 |

## 怎么升级到新内核

1. 新建目录 `kernel/<新版本>/`，拷入对应的 `patches/` 与 `config.fragment`
2. 确认补丁能在新版本上干净应用（构建日志里不能出现 `skipped ... not applicable`）
3. 更新本 README 的"来源记录"表
4. 触发一次 `build_kernel`，验证 `/boot/config-<新版本>` 里 `TASK_IO_ACCOUNTING=y`、`CRYPTO_LZ4=y` 都在

## 为什么不再依赖上游 clone

- 上游 `vendor/` 是 gitignore 的，clone 可能根本拿不到 DTB
- 上游脚本改动会直接影响我们的构建产物（之前就因为 pin 表生成错误导致按键失效）
- 出问题时，"我们的构建用了哪一版补丁"必须能一眼查到 —— 现在就是 `git log kernel/`

