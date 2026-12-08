# VDEC 用户态移植计划（MT6771 / OPPO A3）

> 依据：同 die 的 t1100 项目（`leonidy-85/t1100-ubuntu`，Linux 6.12）已把这条链路走到
> "compat LOCKHW ret=0、NC 缓冲拿到真实 PA、mmap 加 writecombine 解决 SIGBUS、32 位 harness 跑起来"，
> 但卡在 SMI/GED/BWC。我们的 `a3-smi` 与 `a3-gcon` 正好补上 SMI 与复位序列。
> 素材已 vendor 到 `kernel/6.18/vpu/vendor/t1100-port/`。

## 事实基线

| 项 | 结论 | 证据 |
|---|---|---|
| `libvcodecdrv.so`（VAL/DRV 主体） | **ELF32 ARM**，只有 32 位版 | 读 `vendor.img` ELF 头 |
| `libh264dec_sa.ca7.so` | ELF32 ARM | 同上 |
| `/lib64` 里的编解码库 | 只有 `libvcodec_oal/utility` + **软件** HEVC 编码器 `libhevce_sb` | 同上 + 未定义符号分析 |
| VDEC 依赖 | **无 binder / HIDL** | `readelf -d` |
| 内核 ioctl ABI | 与我们 vendored 的驱动同源，`CONFIG_COMPAT` 路径存在 | 驱动源码 |
| 6.18 无 ION | `/dev/ion` 不存在，`DMABUF_HEAPS` 未开 | 设备实测 + config |

⇒ 结论不变：**硬件解码只能走 32 位用户态**；64 位进程内混跑 32 位库不可能。

## 路线（按 t1100 验证过的顺序）

1. **提取 32 位库**（vendor.img + system.img）
   - `vendor.img`: `/lib/libvcodecdrv.so`(1 004 964 @0x01dc76000)、`/lib/libh264dec_sa.ca7.so`(417 504 @0x019c05000)、
     `/lib/libh264dec_customize.so`、`/lib/libvcodec_utility.so`、`/lib/libvcodec_oal.so`、`/lib/libion_mtk.so`
   - `system.img`: 32 位 bionic `linker`(1 158 240 @0x00252a000)、`libc.so`(918 512 @0x004ab7000)、
     `libm/libdl/libc++/liblog/libcutils/libion/libhardware`
2. **ION shim**：`vendor/t1100-port/tools/ionshim.c`（用 **memfd** 实现）→ 或改为走驱动
   `VCODEC_ALLOC_NON_CACHE_BUFFER`(0x22)（t1100 已在驱动里用 `alloc_pages` 返回真实 PA）
3. **32 位 harness**：`vendor/t1100-port/tools/omx_decode2.c` 与 `omx_probe.c`，
   跑在 `chroot /opt/bionic`（t1100 用的目录）或 armhf multiarch
4. **验证阶梯**（每级都要实机证据）
   - `LOCKHW ret=0`
   - `IRQ 250 计数 > 0`（他们卡在这里：IRQ 400 计数恒为 0）
   - `Fail to parse Slice header` 消失
   - 输出一帧 YUV

## 我们相对 t1100 的优势

| 缺口 | 他们 | 我们 |
|---|---|---|
| SMI `smi_bus_prepare_enable` | stub | ✅ 真实实现（LARB1 时钟 + `CMD_THRT_CON`/`SW_FLAG`）|
| VDEC 复位序列 | 无 | ✅ `a3-gcon vdec_reset`，`MISC+0x004` 读回 `0x10` |
| VDEC 电源域 | ✅ genpd | ✅ 本轮补上（`a3-scpsys` genpd + 驱动 `dev_pm_domain_attach`）|

## 已知风险

1. `ION` 语义不完全等价（他们的 shim 基于 memfd，而 VDEC 需要**连续物理内存**）
2. 32 位 bionic 与 glibc 混跑：pthread 结构体尺寸不同，不能 1:1 转发
3. `libvcodecdrv.so` 依赖的 `libmtk_drvb`（驱动桥）可能藏有别的 ioctl
4. 我们的内核是 6.18，t1100 是 6.12 —— compat ioctl 层可能有 API 变动

## 32 位验证程序：`Tools/a3-vcodec-32/a3vdec32.c`

来源动机：厂商解码栈只有 32 位，而**内核的 compat ioctl 路径从未被执行过**（它逐字段转换结构体，
且依赖 `compat_alloc_user_space()` 的兼容实现 —— 该函数在 5.17 被内核移除）。所以 32 位用户态
第一个要验证的不是厂商库，而是这条 compat 路径本身。

程序不依赖任何厂商库，依次做：

1. `VCODEC_SET_THREAD_ID`
2. `VCODEC_LOCKHW`（`eDriverType = 6` H264_DEC）
3. `VCODEC_ALLOC_NON_CACHE_BUFFER` 1 MiB → 打印 VA/PA
4. `mmap(pa)` → 写两个字节 → 读回校验
5. `VCODEC_FREE_NON_CACHE_BUFFER`

CI 已构建（#1038，`0757693`，**静态链接**）：

```
out-tools/a3vdec32: ELF 32-bit LSB executable, ARM, EABI5 version 1 (GNU/Linux),
                    statically linked
```

产物在 `a3-tools-<run>` artifact 里，与 64 位的 `a3-vdec-lockhw` 并列。

### 运行前提

**无**。改为静态链接后不再需要 armhf 运行时（设备是 aarch64 rootfs，本来没有 armhf 库）：

```sh
chmod +x a3vdec32 && sudo ./a3vdec32
```

程序只用到 open/ioctl/mmap/close，与 libc 无关，所以静态链接不影响结论。

### 提取脚本已可用（2026-12-09）

```sh
Tools/a3-extract-vcodec32.sh <vendor.img> <system.img> <outdir>
```

实跑结果（15 个文件，大小与镜像清单一致）：

```
    1004964  out/vendor/lib/libvcodecdrv.so      ← VAL/DRV 主体
     417504  out/vendor/lib/libh264dec_sa.ca7.so
     431032  out/vendor/lib/libHEVCdec_sa.ca7.android.so
      80572  out/vendor/lib/libvcodec_utility.so  ← 唯一 open("/dev/Vcodec")
      26212  out/vendor/lib/libvcodec_oal.so
      …
      58164  out/system/lib/libcutils.so
      72308  out/system/lib/liblog.so
      89280  out/system/lib/libutils.so
     147044  out/system/lib/libui.so
```

实现方式：两个纯 node 辅助工具（`Tools/a3-ext4ls.js` 扫描镜像给 size+offset，
`Tools/a3-ext4-copy.js` 按偏移拷贝），**不需要 root / mount / debugfs**。

⚠️ **已知缺口**：`libc.so` / `libm.so` / `libdl.so` 在 `system.img` 里是**软链接**
（真身在 APEX 扁平化目录 `com.android.runtime.release` 下），当前脚本按名字取不到。
子代理报告的路径为：

```
…/com.android.runtime.release/lib/bionic/libc.so    918 512 @0x004ab7000
…/com.android.runtime.release/bin/linker          1 158 240 @0x00252a000
libm.so 141 028 @0x004b9c000   libdl.so 14 024 @0x004b98000
```

需要时把那三个路径加进 `SYSTEM_LIBS` 列表即可（脚本按路径取，不改逻辑）。
