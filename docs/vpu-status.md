# VPU / 硬件编解码：当前状态（2026-12-09）

> 这是**唯一需要先读**的文档。其余 `vpu-*.md` 是过程记录。

## 一句话

内核侧代码与验证工具**全部就绪、全部编译通过**；**唯一缺的是实机输出**。用户态（厂商 HAL）
一步都还没开始，因为它依赖内核侧先被实机证明。

## 已验证（有实机证据）

| 项 | 证据 |
|---|---|
| VDEC 主块可编程 | 执行厂商 `H264_HAL_ResetHW` 15 步后，`MISC+0x004` 读回 `0x10`、`MISC+0x0ec` 读回 `1`、`SYS+0x018` 读回 `1`，三次复现 |
| 复位序列有效 | 序列前同批寄存器全 `0x00000000` |
| `/dev/Vcodec` 存在 | major 160 |
| SMI LARB 使能 | larb1/4 时钟解析成功、`CMD_THRT_CON`/`SW_FLAG` 写入 |
| 电源域 MTCMOS | `PWR_STATUS=0xC0FFFFDE` |

## 已完成但**未实机验证**（代码 + 构建通过）

| 项 | commit | 构建 |
|---|---|---|
| `a3-scpsys` 注册 DIS/VDE/VEN **genpd** | `b38178a` | #1021 |
| 驱动改走 `dev_pm_domain_attach` + `pm_runtime_get_sync` | `ea714bf` | #1023 |
| **电源域与时钟同时使能**（此前互斥 bug）| `3d469c1` | #1039 |
| **genpd 释放移入 refcount**（不平衡 bug）| `ec29e79` | #1040 |
| **NC 缓冲分配器**（64 位空 case → 实现）| `5ac0c47` | #1029 |
| **锁旁路 `lock_kernel`** | `1c441de` | #1033 |
| **时钟改为可选 + 逐个打印**（`pr_info`）| `f7aeed3` | #1041 |
| DTB：`vdec_gcon` 的 `power-domains` + `interrupts` SPI 250 | `897b245` | #1026（日志实证）|

## 工具（零依赖，CI 产出）

| 程序 | 用途 | artifact |
|---|---|---|
| `a3-vdec-lockhw`（64 位）| 寄存器 dump / genpd / LOCKHW / NC 分配 / 中断行 | `a3-tools-<run>` |
| `a3vdec32`（32 位**静态**）| compat ioctl 路径验证 | 同上 |

## 下一步（唯一）

刷最新内核包 + 工具，打开两个 bring-up 参数：

```sh
printf 'options a3-videocodec lock_kernel=1\noptions a3-gcon vdec_reset=1\n' \
  | sudo tee /etc/modprobe.d/a3-vcodec.conf
sudo reboot
sudo ./a3-vdec-lockhw
sudo ./a3vdec32
```

## 判据 → 决策树

**第一步看时钟**（新日志）：

```sh
dmesg | grep "\[VCODEC\] clock"
```

| 结果 | 含义 | 动作 |
|---|---|---|
| 5 个全 `ok` | 驱动资源齐全 | 进第二步 |
| 有 `unavailable` | 那一个时钟没解析（DT 索引或 provider 缺失）| 按名字修 DT/provider |
| 完全没有这 5 行 | 驱动未 probe | 查 `/sys/bus/platform/drivers/` 与 DT compatible |

**第二步看寄存器与锁**：

| 现象 | 含义 | 动作 |
|---|---|---|
| `before LOCKHW` 的 `misc` 非 0 | ✅ genpd + 时钟真的生效 | 直接进用户态 |
| `misc` 仍全 0，但 `LOCKHW ret=0` | 锁好了但块未上电 | 查 `vdec_power_on()` 是否被调用（日志）|
| `LOCKHW` 仍 255 | 未命中 case 或锁超时 | 看 `ioctl cmd=` 行 |
| NC alloc 拿到 `pa=0x...` | 分配器可用 | — |

## 关键背景（避免重复踩坑）

1. **VDEC 主块必须执行厂商 15 步复位序列**才会响应（已实现，`a3-gcon vdec_reset=1`）
2. **访问规则**：只回读序列写过的寄存器；`VLD+0xf4` 单字轮询安全；**不要遍历 VLD 窗口**（会 stall → 重启）
3. **genpd 与时钟必须同时**使能（互斥写法导致门控永不开）
4. 本机**无编译器**，全部经 CI 编译；改 DTB 生成脚本后**必须**在构建日志里看到输出才算生效
5. 厂商用户态栈**只有 32 位**（`libvcodecdrv.so` 等 ELF32 ARM），必须 32 位用户态
6. 主线 V4L2 路线**不可行**（缺含 vdec 服务的 SCP 固件）
