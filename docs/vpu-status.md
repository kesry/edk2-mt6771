# VPU / 硬件编解码：当前状态（2026-12-09 更新）

> 这是**唯一需要先读**的文档。其余 `vpu-*.md` 是过程记录。

## 一句话

**内核侧已经完成并实机验证**（64 位 + 32 位 compat 两条路径全通，且不再影响显示）。
**用户态解码尚未开始**，是剩下的唯一大块。

## 已实机验证（2026-12-09，#1075）

| 能力 | 64 位工具 | 32 位工具 |
|---|---|---|
| `/dev/Vcodec`、probe | ✅ | ✅ |
| `LOCKHW` 返回 0 | ✅ | ✅ |
| VDEC 寄存器可读写（`BUS ALIVE`，`MISC+0x004=0x10`）| ✅ | — |
| NC 缓冲分配真实物理地址 | ✅ `pa=f0200000` | ✅ `pa=f0200000` |
| NC 缓冲 mmap + 写读 | — | ✅ `5a a5 (kept)` |
| `FREE` | ✅ | ✅ |
| **跑完工具显示保持** | ✅ | ✅（不黑屏）|

## 本次打通踩掉的坑（都有 commit）

| 坑 | 修法 | commit |
|---|---|---|
| ioctl 硬编码 `return 0xFF` | `return ret` | `1029c1c` |
| 32 位 `val_memory32` 多 `u4MemSign`+padding 导致错位 | 对齐 `COMPAT_VAL_MEMORY_T` 12 字段 | `db7738b` |
| `grNCMemoryList` BSS 零值，`Add_NonCacheMemoryList` 只认 -1 | 惰性初始化置 -1 | `337b2d7` |
| VPU 路径碰 DIS（显示域）：显式 enable/disable + **CCF 父链** | 剥掉显式 + 去掉 `pg_vde`/`pg_ven` 的 `pg_dis` 父 | `781d3cc` + `6cf913c` |

## 显示

- 黑屏 = `mediatek-drm`（板子显示节点是 `mediatek,mt8183-*`，主线 mt8183 显示驱动自己绑定）抢走 fb0，没人 modeset。
- 修法：`fdt_merge.js` 把 `dsi0`/`dsi1` 设 `status="disabled"`（`132b9f4`），simpledrm 保持 fb0。
- 显示现在正常：`cat /proc/fb` → `0 simpledrmdrmfb`。

## 未完成

1. **IRQ 250**：`dt interrupts: MISSING`（故意未开）。开中断前必须确保中断来时块是活的，否则 stall。等解码路径真正需要中断时单独开。
2. **用户态解码**（目标第 2 部分）：见 `docs/vpu-userspace.md`。

## 工具

| 程序 | 产物 |
|---|---|
| `a3-vdec-lockhw`（64 位）| `a3-tools-<run>` |
| `a3vdec32`（32 位静态）| 同上 |
| `bionic32.tar.gz`（32 位运行时 19 个文件）| 同上 |

## 下一步（用户态解码）

1. 改写 `ionshim.c`：`ion_alloc` → `VCODEC_ALLOC_NON_CACHE_BUFFER`（真实 PA）
2. 写 VAL harness：`dlopen("libvcodecdrv.so")` → `Vdec_Drv_H264_open` / `DecodeOneUnit`
3. 设备上解包 `bionic32.tar.gz` → `/opt/bionic`，chroot 跑，解第一帧
