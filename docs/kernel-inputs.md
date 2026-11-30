# 内核输入固化（脱离上游实时 clone）

## 背景

构建内核时，板级补丁原本来自每次 `git clone kesry/mainline-linux-mt6771`。
这带来三个问题：

1. 上游随时可能改动或删除补丁，我们的构建产物会在没人注意的情况下变化
2. 上游 `vendor/` 目录是 gitignore 的，clone 可能拿不到板级 DTB
3. 出问题时无法快速回答"这次构建用了哪一版补丁"

现在已经固化，构建**优先使用本仓库副本**，clone 只在文件缺失时兜底。

## 目录结构

```
kernel/6.12.115/
├── README.md          来源记录、升级步骤
├── patches/           板级补丁 0001–0007（与上游逐字节一致）
└── config.fragment    追加到 defconfig 的内核选项
```

内核源码本身**不进仓库**（约 1.5 GB）：构建时从 `cdn.kernel.org` 取
`linux-6.12.115.tar.xz`，只应用上面的补丁。仓库因此只增加约 380 KB。

配套素材放在语义上更合适的位置：

| 素材 | 位置 |
|---|---|
| 板级 DTB | `Platform/OPPO/A3Pkg/Blob/a3-v186-tgpio.dtb` |
| 厂商 DTB（保留内存合并用） | `Platform/OPPO/A3Pkg/Blob/lk-vendor.dtb` |
| fnOS 私有模块源码 | `fnnas/kmod/` |

## config.fragment 内容

| 选项 | 原因 |
|---|---|
| `PSTORE`、`PSTORE_RAM` | 控制台是 USB gadget，内核一死就没输出，崩溃日志只能靠 pstore |
| `TASKSTATS`、`TASK_XACCT`、`TASK_IO_ACCOUNTING` | fnOS 的按进程 I/O 统计；Kconfig 是三级依赖，缺中间一项最后一项会被**静默丢弃**（曾因此排查很久） |
| `LZ4_COMPRESS`、`LZ4_DECOMPRESS`、`CRYPTO_LZ4`、`CRYPTO_LZ4HC`、`ZRAM_BACKEND_LZ4`、`ZRAM_DEF_COMP_LZ4`、`SQUASHFS_LZ4` | fnOS 默认用 lz4；板级 defconfig 只有 XZ/ZSTD，导致 `zramswap` 报 `setting compression algo to lz4` 后不初始化 |

## 构建时怎么选

```
patches:  kernel/<ver>/patches  存在就用；否则 clone 上游
config:   kernel/<ver>/config.fragment  追加到 defconfig
DTB:      先 Platform/OPPO/A3Pkg/Blob/，再退回上游 vendor/
kmod:     先 fnnas/kmod/，再退回上游 fnnas/kmod/
```

## 升级内核

1. 新建 `kernel/<新版本>/`，拷入 `patches/` 与 `config.fragment`
2. 看构建日志：补丁不能出现 `skipped ... (already applied or not applicable)`
3. 更新 `kernel/<新版本>/README.md` 的来源记录
4. 触发一次 `build_kernel`，确认 `/boot/config-<版本>` 里
   `TASK_IO_ACCOUNTING=y`、`CRYPTO_LZ4=y` 都在

## 验证命令（刷机后）

```sh
grep -E 'TASKSTATS|TASK_XACCT|TASK_IO_ACCOUNTING|CRYPTO_LZ4|ZRAM_DEF_COMP_LZ4|SQUASHFS_LZ4' \
     /boot/config-$(uname -r)
cat /proc/self/io                      # 有 read_bytes/write_bytes 说明统计生效
zramctl                                # 压缩算法应显示 lz4
```
