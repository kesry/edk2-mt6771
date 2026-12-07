# vendor/headers 来源对照（ORIGIN）

本目录**逐路径镜像**厂商 android10 内核树中对应的头文件，因此
`vendor/headers/<P>` 与 `<P>`（厂商树根相对路径）一一对应。

- 采集源：`https://github.com/Winkmoon/android_kernel_xinran_oppo_mt6771`，分支 `android10`
- 目标提交：`ba49de4a2bcb3234586bdcbd6442907b408f2d21`
  （*power: supply: restore R15 stock VOOC firmware filename*）
- 本机 partial clone（`blob:none` + sparse）：`/workspace/test/ref-a10`
  - 注意：该 clone 的 `android10` 工作树 HEAD 实际停在 `8a55af5`
    （*camera: rebase the R15 adaptation onto the android11 implementation*），
    比目标提交**落后 3 个 commit**。
  - 已核对 `8a55af5..ba49de4` 的改动范围：只涉及
    `cam_cal/ cameraisp/ ccu/ m4u/2.4/ mdp/ oplus_vooc/ staging/android/ion/`，
    其中落在本次采集范围内的只有两个头文件，已按目标提交覆盖：
    - `drivers/staging/android/ion/mtk/mtk_ion.h`
    - `drivers/misc/mediatek/m4u/2.4/m4u_v2_ext.h`
  - `drivers/misc/mediatek/{vpu,videocodec,apusys}/`、`drivers/media/platform/`、
    `include/` 在两个 commit 之间**完全相同**。
- 采集时间：2026-12-07

## 顶层对照表

| 本目录路径 | 厂商 android10 树中的路径 |
|---|---|
| `headers/drivers/misc/mediatek/include/...` | `drivers/misc/mediatek/include/...` |
| `headers/drivers/misc/mediatek/base/power/include/...` | `drivers/misc/mediatek/base/power/include/...` |
| `headers/drivers/misc/mediatek/smi/...` | `drivers/misc/mediatek/smi/...` |
| `headers/drivers/misc/mediatek/m4u/mt6771/...`、`.../m4u/2.4/...` | 同名路径 |
| `headers/drivers/misc/mediatek/mmdvfs/...` | `drivers/misc/mediatek/mmdvfs/...` |
| `headers/drivers/misc/mediatek/cmdq/...` | `drivers/misc/mediatek/cmdq/...` |
| `headers/drivers/iommu/mtk_iommu*.h` | `drivers/iommu/mtk_iommu*.h` |
| `headers/drivers/staging/android/ion/**`、`.../uapi/**` | 同名路径 |
| `headers/include/dt-bindings/**` | `include/dt-bindings/**` |
| `headers/include/uapi/...` | `include/uapi/...` |

## 采集范围与裁剪

完整保留（MT6771 相关）：

- `drivers/misc/mediatek/include/mt-plat/*.h`（`mt-plat` 根下的公共头：`mtk_devinfo.h`、
  `mtk_smi.h`、`sync_write.h`、`dma.h`、`mtk_secure_api.h`、`met_drv.h`、
  `trustzone/**` 等）
- `drivers/misc/mediatek/include/mt-plat/mt6771/**`（本平台 `include/mach`、`include/trustzone`）
- `drivers/misc/mediatek/base/power/include/**`（`mtk_vcorefs_manager.h`、
  `vcorefs_v3/**`、`mtk_spm*.h`、`helio-dvfsrc.h` 等，177 个文件）
- `drivers/misc/mediatek/smi/**/*.h`（`smi_public.h`、`mmdvfs_mgr.h`、`mmdvfs_config_util.h`）
- `drivers/misc/mediatek/m4u/{mt6771,2.4}/*.h`（`m4u.h`、`m4u_port.h`、`m4u_v2.h` 等）
- `drivers/misc/mediatek/mmdvfs/*.h`（`mmdvfs_pmqos.h`）
- `drivers/misc/mediatek/cmdq/{v2,v3,mailbox,kernel-headers}/*.h`
- `drivers/iommu/mtk_iommu.h`、`mtk_iommu_ext.h`
- `drivers/staging/android/ion/**`（`ion.h` + `mtk/{ion_drv.h,mtk_ion.h,ion_priv.h}` …）
  与 `drivers/staging/android/uapi/**`
- `include/dt-bindings/{clk,clock,memory,power,gce,mmc,pinctrl,iio,mfd,interrupt-controller}/**`
  中 **MTK/mt67xx 相关**的绑定头（如 `clock/mt6771-clk.h`、`gce/mt6771-gce.h`、
  `mmc/mt6771-msdc.h`、`pinctrl/mt6771-pinfunc.h`、`mfd/mt6358-irq.h`）
- `include/uapi/mediatek/vpu_ioctl.h`（`/dev/vpu` 的 ioctl ABI）
- `include/uapi/linux/mtk_vcu_controls.h`

已裁剪（与本机无关，仅为省空间）：

- `drivers/misc/mediatek/include/mt-plat/{mt6768,mt6785,mt6853,mt6873,mt6885}/`
  （其它 SoC 平台头，1.3~2.2 MB/个）
- `include/dt-bindings/**` 中非 MTK 厂商的绑定头（rockchip/tegra/imx/renesas 等）

## 缺失/注意事项

1. **`include/linux/ion.h` 在厂商树中不存在**。该树的 ION 头在
   `drivers/staging/android/ion/`（`ion.h`、`mtk/ion_drv.h`、`mtk/mtk_ion.h`）
   以及 `drivers/staging/android/uapi/`。主线 6.18 已无 ION 子系统。
2. `helio-dvfsrc-opp.h`、`mach/diso.h`、`mach/mt_clkmgr.h`、`devapc.h`
   在厂商树中**也找不到**（`vpu/mt6771/vpu_hw.c:58` 无守卫地 include 了
   `helio-dvfsrc-opp.h`）→ 移植时必须自己提供空壳，详见
   `docs/vpu-port-inventory.md` §6。
3. `appendix`：`drivers/misc/mediatek/videocodec/`、`drivers/misc/mediatek/vpu/`
   的**源文件**不放在本目录，而在同级 `../videocodec/`、`../vpu/`；
   本目录只放“被 include 的支撑头文件”。
