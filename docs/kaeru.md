# kaeru / LK 修改进度（2026-12-07）

目标：给这台 OPPO A3 的 LK 打补丁，以便在启动流程里注入自定义代码（最终目的是解除 p19–p42 的
eMMC 写保护，或确认它与 LK 无关）。

参考项目：[R0rt1z2/kaeru](https://github.com/R0rt1z2/kaeru) —— 面向 ARMv7 MediaTek LK 的
payload 注入工具（AGPL-3.0）。

## 1. 本地已搭好的免 root 工具链

这台开发环境是 **aarch64 / Debian 12**，没有编译器也没有 apt 权限，全部用预编译包或
Debian 官方 `.deb` + Python 手工解包（`.deb` 是 `ar` 归档，内含 `data.tar.xz`）：

| 组件 | 版本 | 位置 |
|---|---|---|
| ARM 交叉工具链（gcc/objdump/readelf）| xpack arm-none-eabi-gcc 15.2.1-1.1 linux-arm64 | `/workspace/test/tools/xpack-arm-none-eabi-gcc-15.2.1-1.1` |
| 便携 Python | 3.12.16 (aarch64) | `/workspace/test/tools/python` |
| `capstone`（Python 模块）| 5.0.7 | pip 安装到上面的 Python |
| 宿主 gcc | Debian 12.2.0-14+deb12u1（aarch64）| `/workspace/test/tools/root/usr/bin/gcc-12` |
| `make` | GNU Make 4.3（aarch64）| `/workspace/test/tools/root/usr/bin/make` |
| kaeru 源码 | `--depth 1` | `/workspace/test/tools/kaeru` |

环境脚本（每次用前 source 一次）：

```sh
. /workspace/test/tools/env.sh
```

注意：
- `/tmp` 是 **noexec**，编译产物必须放在 `/workspace` 下执行
- 宿主 gcc 需要自制的 `libc.so` 链接脚本（把 `/usr/lib/aarch64-linux-gnu/libc_nonshared.a`
  指到解包目录），已写好在 `/workspace/test/tools/root/usr/lib/aarch64-linux-gnu/libc.so`
- `.deb` 解包脚本：`/workspace/test/tools/debx.py`、批量抓取脚本 `fetchdeb.py`

## 2. kaeru 自动探测结果（针对本机 lk.bin）

命令：
```sh
python3 utils/setup.py -c a3p -m "OPPO A3" -v oppo -l ./lk.bin -s MT6771 -d
```

输出（已写入 `configs/oppo/a3p_defconfig`）：

```
CONFIG_BOOTLOADER_BASE=0x57000000      ← LK 加载基址（关键）
CONFIG_BOOTLOADER_SIZE=0x2D26F0
CONFIG_FASTBOOT_REGISTER=0x5702D71C
CONFIG_FASTBOOT_PUBLISH=0x5702D758
CONFIG_FASTBOOT_OKAY=0x5702DC74
CONFIG_FASTBOOT_INFO=0x5702DA4C
CONFIG_FASTBOOT_FAIL=0x5702DAA8
CONFIG_FASTBOOT_CONTINUE=0x5702E900
CONFIG_PLATFORM_INIT=0x57003830
CONFIG_VIDEO_PRINTF=0x57046634
CONFIG_DPRINTF=0x57046924
CONFIG_MALLOC=0x5701F574
CONFIG_FREE=0x57046CE4
CONFIG_THREAD_CREATE=0x57029060
CONFIG_THREAD_RESUME=0x57029274
CONFIG_PARTITION_READ=0x5705DA24
CONFIG_LK_LOG_STORE=0x57054544
```

## 3. 当前卡点

kaeru 构建还需要若干**必须人工反推**的地址，第一个是：

```
CONFIG_BOOTMODE_ADDRESS     ← kaeru 文档明确标注"需要手工找"
```

原因：LK 代码是**完全 PC 相对 + 运行时重定位**的。实测证据：

- 7856 个字符串探针 × 全部页对齐基址扫描：绝对指针命中率 ≈0.9%（噪声）
- 全量反汇编提取 715 个 `movw/movt` 常量：无法反推一致基址
- 用已知基址 `0x57000000` 反查 9 个 WP 相关字符串地址：**零命中**（不存在于字面量池）

⇒ 必须按 kaeru 文档的做法：用 **Ghidra + JDK** 手工做数据流分析，或改为运行时 hook。

## 4. 已确认的 LK 内部结构

| 项 | 值 |
|---|---|
| 镜像头 | 0x200 字节（含 `lk` magic @0x08）|
| ARM 跳转表 | 0x200 起（`b 0x224` / `b 0x271ec` …）|
| Thumb-2 代码 | 0x400 起 |
| 内嵌分区表 | 0xb8140（46 条 × 0x50：index + name[32] + name2[32] + 尾部）|
| 加载基址 | 0x57000000 |

内嵌分区名（部分）：`nvcfg / nvdata / metadata / protect1 / protect2 / seccfg / persist / sec1 /
proinfo / efuse / md1img / md1dsp / spmfw / mcupmfw / scp / scp1 / scp2 / sspm / sspm_1 / sspm_2 /
cam_vpu1-3 / gz / gz1 / gz2 / nvram / lk / lk2 / boot / logo / odmdtbo / tee / tee1 / tee2 / odm /
vendor / system / cache / userdata / intsd / otp / flashinfo / reserve4`。

## 5. 下一步（若继续）

1. 装 **JDK + Ghidra**（同样可以用 `.tar.gz` + 解包方式，无需 root）
2. 用 Ghidra 载入 `lk.bin`，语言选 `ARM:LE:32:v7`，基址 `0x57000000`
3. 定位 `fastboot_continue`(0x5702E900) 里读取的 `g_boot_mode`，得出 `CONFIG_BOOTMODE_ADDRESS`
4. 补齐其余缺失项后 `make -j`，得到 patch 过的 `lk.bin`
5. **刷写前必须备份**：`dd if=/dev/mmcblk0p33 of=/root/lk_backup.bin bs=1M`（p33 = `lk`）
6. 备好 SP Flash Tool + preloader 作为救砖方案

## 6. 风险

- LK 是唯一引导层，刷坏即变砖（需 SP Flash Tool 救）
- 即使补丁成功，也只能改 LK 行为；**卡片固件级的一次性写保护无法通过改 LK 解除**
- 因此这个项目只在"确认写保护由 LK 每次开机设置"时才有意义
