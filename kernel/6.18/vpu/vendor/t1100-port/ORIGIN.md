# 来源：leonidy-85/t1100-ubuntu @ master

同一颗 die（MT8788 = MT6771 = Helio P60/P70）的 Linux 6.12 移植项目，`vendor/vcodec/` 目录。

本目录是**原样拷贝**，仅作参考与后续采纳的基准，**不参与编译**。

| 本目录 | 上游路径 |
|---|---|
| `mt6771/videocodec_kernel_driver.c` | `vendor/vcodec/mt6771/videocodec_kernel_driver.c`（3928 行，android11 + 246 行移植改动）|
| `mt6771/videocodec_kernel_driver.h` | 同上目录 |
| `compat/*.h` | `vendor/vcodec/compat/` |
| `tools/*.c` | `vendor/vcodec/tools/`（ionshim 用 memfd、omx_decode2 等）|
| `videocodec_kernel.c` 等 | `vendor/vcodec/` |

## 为什么要这个版本

原厂驱动在 android10 与 android11 之间只差 **69 行装饰性改动**（`(void)` 强转、临时 ISR 计数变量），
**`vcodec_lockhw()` / 电源 / ISR 一处未改**。真正有价值的是他们在 mainline 上做的 **246 行**：

1. `vcodec_lockhw_kernel()` / `unlockhw_kernel()` —— 内核侧锁 API，绕开用户态等待事件（他们 compat `LOCKHW ret=0`）
2. `vcodec_vdec_genpd_get()` —— 用 **genpd** 给 VDEC 上电，替代 `clk_prepare_enable(MT_SCP_SYS_*)`
3. `VCODEC_IRQ_ENABLE` 加 `if (id > 0)`、`VCODEC_CLK_ENABLE` 判空
4. `vcodec_nc_alloc/free` 用 `alloc_pages` 拿真实 PA
5. `vcodec_compat_*` 四个 32 位 ioctl 转换器
6. 删除 `vcodec_remove()`（模块不可卸载）

## 他们没做、我们已做的（互补）

- `smi_bus_prepare_enable()` 在他们那儿**仍是 stub**；我们的 `a3-smi` 已实现（LARB 时钟 + `CMD_THRT_CON`/`SW_FLAG`）
- VDEC 复位序列他们没做；我们的 `a3-gcon vdec_reset` 已实测有效（`MISC+0x004` 读回 `0x10`）

详见 `docs/vpu-port.md` §11.25/§11.26 与 `docs/reference/t1100-vcodec-PORT-NOTES.md`。
