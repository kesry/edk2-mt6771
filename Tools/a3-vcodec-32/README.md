# 32 位用户态工具

厂商解码栈只有 32 位（`libvcodecdrv.so` 等为 ELF32 ARM），所以这一层的一切都必须是 32 位。

| 文件 | 说明 |
|---|---|
| `a3vdec32.c` | **自写**，不依赖任何厂商库：`SET_THREAD_ID` → `LOCKHW` → `ALLOC_NON_CACHE_BUFFER` 1 MiB → `mmap` 写读 → `FREE`。单独验证内核的 **compat ioctl 路径**。CI 用 `arm-linux-gnueabihf-gcc -static` 产出（设备无需 armhf 运行时）|
| `ionshim.c` | **改写自 t1100**（原版是 dma-heap/memfd 后端，现已改成 `/dev/Vcodec` 后端）。`LD_PRELOAD` 进 bionic 进程，把厂商 `libion` 的 `/dev/ion` ioctl 翻译成 `VCODEC_ALLOC/FREE_NON_CACHE_BUFFER`。CI 用 `arm-linux-gnueabihf-gcc -nostdlib` 产出 `libionshim.so`（ELF32 共享库）|
| `a3vdec_val.c` | **自写**，最小 VAL/DRV harness：`dlopen("/vendor/lib/libvcodecdrv.so")` → `dlsym` `Vdec_Drv_H264_open` / `Vdec_Drv_H264_init` / `DecodeOneUnit` / `GetDecoderAPI` → open + init + 上报。CI 用 **Android NDK** 编成 armv7a bionic 二进制 |

## 为什么 ionshim 要指到 /dev/Vcodec

t1100 原版 shim 主路径依赖两样我们**没有**的东西：

1. `/dev/dma_heap/cma` —— 需要 `CONFIG_DMABUF_HEAPS`，我们的内核**未启用**；
2. `DMA_HEAP_IOCTL_PHYS` (`0xc0184801`) —— 这是他们自己给内核加的 ioctl，我们没有。

它的 memfd + `/proc/self/pagemap` 兜底拿到的是**不保证连续的物理页**，VDEC 无法使用。

我们已经有 `VCODEC_ALLOC_NON_CACHE_BUFFER`（`0x40044d22`，驱动里 `dma_alloc_coherent()` 实现），
**直接返回真实物理地址**（实机 `pa=0xf0200000`）。所以 shim 的 `ion_alloc` 直接走它：

```
open("/dev/ion")                  -> open("/dev/Vcodec")
ION_IOC_ALLOC   (0xc0144900)      -> VCODEC_ALLOC_NON_CACHE_BUFFER (0x40044d22)
ION_IOC_MAP     (0xc0084902)      -> dup(Vcodec fd) 作为 map fd，mmap 时改写 offset=PA
ION_IOC_SHARE   (0xc0084904)      -> 同上
ION_IOC_CUSTOM  (0xc0084906)      -> GET_PHYS 返回记录的 PA
ION_IOC_FREE    (0xc0044901)      -> VCODEC_FREE_NON_CACHE_BUFFER (0x40044d23)
```

关键点：Vcodec 驱动的 `mmap` 把 `vm_pgoff<<12` 当**物理地址**，所以厂商 `ion_mmap()` 里的
`mmap(返回fd, offset=0)` 会去 map PA 0。因此 shim 还 interpose 了 `mmap`/`mmap64`：对 shim
自己发出去的 map fd，把调用改写为 `mmap(Vcodec fd, PA)`；其它 fd（包括 `libvcodec_utility.so`
自己打开的真 `/dev/Vcodec` fd）原样转发。

## 编译（全部在 CI，本机不编）

`.github/workflows/build.yml` 的 `build` job 里产出三个 32 位工具，都在 `out-tools/`：

```sh
# 1) 静态 compat ioctl 自测（armhf，无需运行时）
arm-linux-gnueabihf-gcc -O2 -Wall -static -o out-tools/a3vdec32 \
  Tools/a3-vcodec-32/a3vdec32.c

# 2) ion->Vcodec shim：裸共享库，-nostdlib/-nostartfiles，不链接 libc
arm-linux-gnueabihf-gcc -marm -O2 -shared -fPIC -nostdlib -nostartfiles \
  -Wl,-soname,libionshim.so -Wl,--allow-shlib-undefined \
  -o out-tools/libionshim.so Tools/a3-vcodec-32/ionshim.c

# 3) bionic harness：唯一需要 Android NDK 的（armv7a bionic，不能是 armhf/glibc）
NDK_BIN="$HOME/android-ndk/r26d/toolchains/llvm/prebuilt/linux-x86_64/bin"
"$NDK_BIN/armv7a-linux-androideabi24-clang" -O2 -Wall \
  -I kernel/6.18/vpu/vendor/videocodec/include \
  -o out-tools/a3vdec_val Tools/a3-vcodec-32/a3vdec_val.c -ldl
```

NDK r26d 用 `actions/cache@v4` 按版本号缓存 `~/android-ndk`；只有改版本才重新下载
（zip ~1.1 GB）。CI 对 `libionshim.so` 做 `file` 检查（必须是 `ELF 32-bit ... shared object`）。

产物随 `a3-tools-<run>` artifact 发布，与 `bionic32.tar.gz` 并列。

## 设备侧运行（`/opt/bionic` chroot）

```sh
# 一次性：解包 32 位运行时（artifact 里已有 bionic32.tar.gz）
sudo mkdir -p /opt/bionic
sudo tar xzf bionic32.tar.gz -C /opt/bionic

# 把 CI 产出的两个 32 位文件放进去
sudo install -m0755 a3vdec_val /opt/bionic/vendor/bin/a3vdec_val
sudo install -m0644 libionshim.so /opt/bionic/vendor/lib/libionshim.so

# 跑 harness（LD_PRELOAD 让厂商库的 /dev/ion 走 shim）
sudo chroot /opt/bionic /system/bin/linker \
  --library-path /system/lib:/vendor/lib \
  /vendor/bin/a3vdec_val

# 期望输出（里程碑 1）：
#   == a3vdec_val: 32-bit process, sizeof(void*) = 4
#   == dlopen(libvcodecdrv.so) ok (...)
#   == exported DRV symbols ...
#   == Vdec_Drv_H264_open(handle*) = 0, handle = 0x...
#   == Vdec_Drv_H264_init(handle) = 0
#   == RESULT: OK
```

也可以 `chroot /opt/bionic /system/bin/sh` 进壳后手动跑，方便设 `LD_PRELOAD`。

## 依赖哪些库

`a3vdec_val` 动态链接 bionic（`libc.so`/`libm.so`/`libdl.so`），运行时要能解析到
`/system/lib` 与 `/vendor/lib`。`libvcodecdrv.so` 的 `DT_NEEDED` 是：

```
libcutils.so liblog.so libvcodec_utility.so libvcodec_oal.so
libmp4enc_sa.ca7.so libvp8dec_sa.ca7.so libvc1dec_sa.ca7.so
libion.so libpowerhalwrap_vendor.so libmtk_drvb.so
libc++.so libc.so libm.so libdl.so
```

其中 `libvcodec_utility.so` 又需要 `libbwc.so libion.so libion_mtk.so libmtk_drvb.so`。

## 已知限制

1. **`bionic32.tar.gz` 缺三个解码库**：`libmp4enc_sa.ca7.so`、`libvp8dec_sa.ca7.so`、
   `libvc1dec_sa.ca7.so` 是 `libvcodecdrv.so` 的 `DT_NEEDED`，但当前 tarball 的
   `vendor/lib/` 里没有它们（`vendor.img` 里存在，`Tools/a3-extract-vcodec32.sh`
   没拉）。所以**首次 `dlopen(libvcodecdrv.so)` 大概率报 "library not found"**——
   harness 会把 `dlerror()` 打出来，缺哪个一眼可见。补齐方法：把这三个 `.so` 加进
   提取脚本并重打 tarball，或设备上从 `vendor.img` 手工拷进 `/opt/bionic/vendor/lib/`。
2. **DRV 层签名是重建的**：仓库只有 VAL API 头（`val_api_public.h` 等）和 HAL API 头，
   **没有** codec 级 `vcodec_drv.h`。`Vdec_Drv_H264_open(VCODEC_DRV_HANDLE_T *)` /
   `Vdec_Drv_H264_init(VCODEC_DRV_HANDLE_T)` 是按 MediaTek `vcodec_drv.h` 惯例重建的
   （与 `eVDecDrvInit(void **)`/`eVDecDrvDeInit(void *)` 同一套句柄约定）。设备跑出来若
   崩溃或返回荒谬值，先查这里。
3. **shim 的 ION 语义是近似**：`ION_IOC_MAP/SHARE` 返回的是 `dup(Vcodec fd)`，依赖 shim
   的 `mmap` interpose 把 `offset=0` 改成 PA；`ION_IOC_IMPORT` 未实现（走默认透传 →
   `-ENOTTY`）。这对"厂商库把 fd 当句柄、真正映射靠 PA"的用法够用，但不是完整 ION。
4. **错误码语义**：shim 用裸 syscall，`mmap` 失败统一返回 `(void *)-1`（MAP_FAILED），
   不设 `errno`；ioctl 失败返回 `-1`。对 bring-up 够用，别指望 `strerror()` 能解释。
5. **这是里程碑 1**：`a3vdec_val` 只做"加载 + open + init"，**不解码**。`DecodeOneUnit`
   只 `dlsym` 不调用（签名无法从仓库头文件确认，乱调会崩）。
