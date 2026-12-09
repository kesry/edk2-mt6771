# 32 位用户态工具

厂商解码栈只有 32 位（`libvcodecdrv.so` 等为 ELF32 ARM），所以这一层的一切都必须是 32 位。

| 文件 | 说明 |
|---|---|
| `a3vdec32.c` | **自写**，不依赖任何厂商库：`SET_THREAD_ID` → `LOCKHW` → `ALLOC_NON_CACHE_BUFFER` 1 MiB → `mmap` 写读 → `FREE`。单独验证内核的 **compat ioctl 路径**。CI 用 `arm-linux-gnueabihf-gcc -static` 产出（设备无需 armhf 运行时）|
| `ionshim.c` | **改写自 t1100**（原版是 dma-heap/memfd 后端，现已改成 `/dev/Vcodec` 后端）。`LD_PRELOAD` 进 bionic 进程，把厂商 `libion` 的 `/dev/ion` ioctl 翻译成 `VCODEC_ALLOC/FREE_NON_CACHE_BUFFER`。CI 用 `arm-linux-gnueabihf-gcc -nostdlib` 产出 `libionshim.so`（ELF32 共享库）|
| `powerhalwrap-stub.c` | **自写**，no-op 替代厂商 `libpowerhalwrap_vendor.so`：只导出 `libvcodecdrv.so` / `libHEVCdec` 真正用到的 5 个 `PowerHal_Wrap_scn*` 符号，全部返回成功（`scnReg` 返回 0）。真实那个库 `DT_NEEDED` 了整条 MediaTek HIDL power 链，是 chroot 里库版本混杂的唯一源头。CI 同样用 `-nostdlib` 产出 `libpowerhalwrap_vendor.so` |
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

`.github/workflows/build.yml` 的 `build` job 里产出四个 32 位工具，都在 `out-tools/`：

```sh
# 1) 静态 compat ioctl 自测（armhf，无需运行时）
arm-linux-gnueabihf-gcc -O2 -Wall -static -o out-tools/a3vdec32 \
  Tools/a3-vcodec-32/a3vdec32.c

# 2) ion->Vcodec shim：裸共享库，-nostdlib/-nostartfiles，不链接 libc
arm-linux-gnueabihf-gcc -marm -O2 -shared -fPIC -nostdlib -nostartfiles \
  -Wl,-soname,libionshim.so -Wl,--allow-shlib-undefined \
  -o out-tools/libionshim.so Tools/a3-vcodec-32/ionshim.c

# 3) PowerHAL 包装层的 no-op 替代：导出 5 个 PowerHal_Wrap_scn*，无任何 DT_NEEDED
#    （-z noexecstack：-nostdlib 下没有 .note.GNU-stack，不加会得到可执行栈）
arm-linux-gnueabihf-gcc -marm -O2 -shared -fPIC -nostdlib -nostartfiles \
  -Wl,-soname,libpowerhalwrap_vendor.so -Wl,--allow-shlib-undefined \
  -Wl,-z,noexecstack -o out-tools/libpowerhalwrap_vendor.so \
  Tools/a3-vcodec-32/powerhalwrap-stub.c

# 4) bionic harness：唯一需要 Android NDK 的（armv7a bionic，不能是 armhf/glibc）
NDK_BIN="$HOME/android-ndk/r26d/toolchains/llvm/prebuilt/linux-x86_64/bin"
"$NDK_BIN/armv7a-linux-androideabi24-clang" -O2 -Wall \
  -I kernel/6.18/vpu/vendor/videocodec/include \
  -o out-tools/a3vdec_val Tools/a3-vcodec-32/a3vdec_val.c -ldl
```

NDK r26d 用 `actions/cache@v4` 按版本号缓存 `~/android-ndk`；只有改版本才重新下载
（zip ~1.1 GB）。CI 对 `libionshim.so` 和 `libpowerhalwrap_vendor.so` 都做 `file` 检查（必须是
`ELF 32-bit ... shared object`），并断言 stub **没有**长出自己的 `DT_NEEDED`。

产物随 `a3-tools-<run>` artifact 发布，与 `bionic32.tar.gz` 并列。

## 设备侧运行（`/opt/bionic` chroot）

```sh
# 一次性：解包 32 位运行时（artifact 里已有 bionic32.tar.gz）
sudo mkdir -p /opt/bionic
sudo tar xzf bionic32.tar.gz -C /opt/bionic

# 把 CI 产出的三个 32 位文件放进去
sudo install -m0755 a3vdec_val /opt/bionic/vendor/bin/a3vdec_val
sudo install -m0644 libionshim.so /opt/bionic/vendor/lib/libionshim.so
# 关键：用 no-op stub 顶掉真实的 libpowerhalwrap_vendor.so。tarball 里本来就没有
# 那个库；如果从 vendor.img 手工拷了真的进来，会重新拉进整条 HIDL 链（也可能就是
# linker 崩溃的原因）。确认装的是 stub：
sudo install -m0644 libpowerhalwrap_vendor.so /opt/bionic/vendor/lib/libpowerhalwrap_vendor.so
node Tools/a3-verify-bionic32.js --dir /opt/bionic   # 期望 CLOSED: 35 libs, 0 problem(s)

# 跑 harness（LD_PRELOAD 让厂商库的 /dev/ion 走 shim）
sudo chroot /opt/bionic /system/bin/linker \
  --library-path /system/lib:/vendor/lib \
  /vendor/bin/a3vdec_val

# 期望输出（里程碑 1）：
#   == a3vdec_val: 32-bit process, sizeof(void*) = 4
#   == dlopen(libvcodecdrv.so) ok (...)
#   == exported DRV symbols ...
#   == DRV layer ABI (measured with Tools/a3-arm32-dis.js)
#   == not calling Vdec_Drv_H264_open/init: both need the ...
#   == RESULT: OK (library loads, DRV exports resolve)
#   == note: no vendor decoder code was executed by this run
```

**注意默认跑法不执行任何厂商指令**——原因见下面「`eVDecDrvInit` 的真实签名」一节。
想试调用就加环境变量（每个都可能在设备上 SIGSEGV，这正是它们存在的意义）：

```sh
A3_TRY_DRVINIT=1   # eVDecDrvInit(伪造 ctx, NULL, &in)，ctx[0]=0x100（可用 A3_DRVINIT_CODE 改）
A3_TRY_GETAPI=1    # GetDecoderAPI(codec_id, "a3vdec_val", &out, NULL)，codec_id 默认 1
A3_TRY_H264_OPEN=1 # Vdec_Drv_H264_open(0,0,0,0)，应当确定性返回 0xff000000
```

`A3_TRY_GETAPI` 最值得先试：它是 `libvcodecdrv.so` 里**唯一** `dlopen` 具体解码库
（`libh264dec_sa.ca7.so` 等）的入口。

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

（`libpowerhalwrap_vendor.so` 那一行由 stub 满足。）`libvcodec_utility.so` 又需要
`libbwc.so libion.so libion_mtk.so libmtk_drvb.so`。

整张图不再手写，而是机器判定。tarball 里 35 个库，其中 28 个属于 `libvcodecdrv.so` 的
闭包；`libvcodecdrv` 用 `dlopen` 按绝对路径打开的解码库（`/vendor/lib/libh264dec_sa.ca7.so`
等，字符串就在它的 `.rodata` 里）不在闭包内，但文件必须存在，所以也一并带上。

```sh
node Tools/a3-elf32-dyn.js closure \
  --dir /opt/bionic/system/lib:/opt/bionic/vendor/lib libvcodecdrv.so
node Tools/a3-verify-bionic32.js --dir /opt/bionic \
  --stub out-tools/libpowerhalwrap_vendor.so     # 期望 CLOSED, 0 problem(s)
```

两个脚本都只依赖 node。`a3-elf32-dyn.js` 的 `.dynsym` 条目数取自 `DT_GNU_HASH`：这批库
**没有** `DT_HASH`（tag 4），按 `nchain` 解析会得到 0 个符号、然后"什么都没缺"地骗过自己。

## `eVDecDrvInit` 的真实签名（反汇编实测）

本机没有 binutils（没有 objdump/readelf，也没有 gcc/NDK），所以这一节的数据是用
**自写的** `Tools/a3-arm32-dis.js` 从 `libvcodecdrv.so` 里直接解出来的：

```sh
node Tools/a3-arm32-dis.js func    <lib> eVDecDrvInit     # 反汇编单个导出函数
node Tools/a3-arm32-dis.js callers <lib> dlopen           # 谁调用了某个导入符号
node Tools/a3-arm32-dis.js strings <lib> "lib.*\\.so"     # 运行期 dlopen 目标
node Tools/a3-arm32-dis.js plt     <lib> dlopen           # .plt 桩 -> 符号
node Tools/a3-arm32-dis.js ldrdist <lib> <addr> <len>     # 结构体偏移直方图
```

这个库只有 `DT_GNU_HASH`（没有 `DT_HASH`）、保留着节头（`.plt`/`.rodata`/`.text`），
所以工具做三件事：ELF32 解析 → 解 `.plt` 的 16 字节桩（`add ip,pc,#0` /
`add ip,ip,#0x78000` / `ldr pc,[ip,#off]`）拿到 GOT 槽，再用 `.rel.plt` 换回符号名 →
**手写 Thumb-2 反汇编器**（16 位编码全覆盖 + gcc/clang `-O2` 实际会生成的 32 位编码；
不认识的按 `.word32` 原样打印，不会"猜得像模像样"）。

### 函数结构

```
2bb60  e92d4ff0  push.w {r4-r11, lr}
2bb64  b089      sub sp, #36
2bb66  4604      mov r4, r0              ; arg0 -> r4
2bb6a  4692      mov r10, r2             ; arg2 -> r10（存下来，说明真的用）
2bb6c  4689      mov r9,  r1             ; arg1 -> r9 （同上）
2bb68  48d1      ldr r0, [pc, #836]      ; = 0xc88fe
2bb6e  4478      add r0, pc              ; -> .got，0xc88fe + 0x2bb72 = 0xf4470
2bb70  f8d0b000  ldr.w r11, [r0, #0]     ; GOT[0]
2bb74  f8db0000  ldr.w r0, [r11, #0]
2bb78  9008      str r0, [sp, #32]       ; __stack_chk_guard（栈保护）
2bb7a  2000      movs r0, #0
2bb7c  f8928018  ldrb.w r8, [r2, #24]    <<== 崩在这里
2bb80  2900      cmp r1, #0
2bb82  f8840370  strb.w r0, [r4, #880]
2bb86  d016      beq ...
```

三个结论：

* **Thumb**：dynsym 的 `st_value` 是 `0x2bb61`，最低位 = 1。函数体 `0x2bb60`，长度
  `0x3f0`（`st_size` = 1008，正好到下一个函数的字面量池）。
* **三个指针参数**：`r0`/`r1`/`r2` 在入口就被搬进 callee-saved 寄存器，然后
  `r2` 第 8 条指令就被解引用（`+0x18` 取一个字节）。`r1` 在 `cmp r1,#0` 里判空，
  后面又作为第 4 个参数传给 ctx 里的函数指针。所以**不是** `int f(void **)`。
* **`r0` 不是出参，是调用者自己持有的上下文**：进入函数后立刻
  `ldr r0,[r4,#0]` + 一长串 `cmp.w r0,#0x2000 / #0x200000 / #0x10000000 ...` 的
  分派，把 `[r4+0]` 这个"码"翻译成一个 `VAL_DRIVER_TYPE_T` 写回 `[r4+60]`
  （`str r6,[r4,#60]` 紧跟 `add.w r7,r4,#60` + `blx eValInit`）。
  `0x100` 这一支翻译出 `6`，正好是 `val_types_public.h` 里的
  `VAL_DRIVER_TYPE_H264_DEC = 6`；`0x2000` 那支翻译出 `26` = `HEVC_ENC`，
  `0x3f`(31) 出 `10` = `MP1_MP2_DEC`。所以 `[r4+0]` 是"drv/编解码码"。
* 函数尾部 `add.w r7,r4,#60; blx eValInit` / `add.w r8,r4,#52; blx eHalInit`，
  再 `ldr.w r5,[r11,#4]!` + `blx r5`（调用 `[ctx+4]` 里的驱动 ops），
  参数是 `(ctx+44, [ctx+52], [ctx+60], arg1, arg2, [ctx])`。
  返回 `r5`：0 = 成功，1 = 失败，2 = 另一种失败。

上下文结构（四个导出函数共用，最大偏移 880，故 ≥ 888 字节）：

| 偏移 | 类型 | 含义 |
|---|---|---|
| +0 | u32 | drv/编解码码，`eVDecDrvInit+0x56` 的分派依据 |
| +4 | ptr | 驱动 ops 入口，`eVDecDrvInit+0x30` BLX |
| +28 | ptr | `eVDecDrvDeInit` 用的清理回调 |
| +44 | ptr | 传给 ops 的第一参数 |
| +48/+56/+64 | u8 | "cleanup / HAL 已 init / VAL 已 init" 标志 |
| +52 | obj | HAL 对象（`eHalInit`/`eHalDeInit`） |
| +60 | obj | VAL 对象（`eValInit`/`eValDeInit`），首字段是 `VAL_DRIVER_TYPE_T` |
| +774/+776 | u16 | 源宽/高 |
| +800 | FILE* | 可选日志文件，`eVDecDrvRelease` 会 `fclose` |
| +864/+868/+872/+880 | — | `eVideoSetParam` key / 标志 / 重试计数 / 日志+perf 标志 |

### 崩溃点根因

`fault addr 0x18` = 某个 `[rX, #0x18]` 里 `rX == 0`。整个 1008 字节里**只有两条**
指令碰偏移 `0x18`：

```
2bb7c  f8928018  ldrb.w r8, [r2, #24]     ; 读
2bdc6  f88a0018  strb.w r0, [r10, #24]    ; 写（r10 == r2，在函数很后面）
```

崩的是**读**那一条，而它在第 8 条指令。harness 只传了 `&drv`，`r2` 是上一个
`printf`/`dlsym` 留下来的垃圾；实测 `r2 == 0`，于是 `0 + 0x18 = 0x18`。
**这跟 `dlopen` 毫无关系**：`eVDecDrvInit` 里 20 个调用点全是
`eValInit/eHalInit/eValDeInit/eHalDeInit/eVideoSetParam/property_set/fwrite/fflush/
fileno/fsync/syscall/__android_log_print/DrvEnablePerfService*/__stack_chk_fail`，
**一个 `dlopen`/`dlsym` 都没有**，所以不需要 `libperfservice` stub。
库里那句 `[ERROR] eVEncDrvInit dlopen perfservice failed, %s` 属于**编码器**路径
（`eVEncDrvInit` 在同一个 .so 的 `.text+0x2d740`）；全库 `dlopen` 只被
`DrvEnableVencPerfService`/`DrvDisableVencPerfService`/`GetEncoderAPI`/
`GetDecoderAPI` 调用，和 `eVDecDrvInit` 无关：

```sh
node Tools/a3-arm32-dis.js callers <lib> dlopen
#   0x2c96e in DrvEnableVencPerfService+0x5a    0x2e1b6 in GetEncoderAPI+0x8a
#   0x2e5f6 in GetDecoderAPI+0x1ae ...          0x2e63e / 0x2e69c ...
```

——也就是说，"init 之后没看到 `[VCODEC]` dmesg"这个现象是对的（确实一条厂商指令
都没进到打开 `/dev/Vcodec` 的地方），但原因不是设备/DTB/atag，而是调用约定从第一
条指令就是错的。

### 运行期 `dlopen` 清单（不在 `DT_NEEDED` 里的 `lib*.so`）

`DT_NEEDED` 只有 14 个。从 `.rodata` 抽出来的其余 `lib*.so` 都是运行期 `dlopen`
目标，**只有用到对应编解码器时才会被打开**，打不开只打一行日志并降级：

| 目标 | tarball 里有没有 | 什么时候要 |
|---|---|---|
| `/vendor/lib/libh264dec_sa.ca7.so` | ✅ | H.264 解码（单线程 / 非交织） |
| `/vendor/lib/libh264dec_se.ca7.so` | ✅ | H.264 解码（交织多线程） |
| `/vendor/lib/libh264dec_sd.ca7.so` | ✅ | H.264 纯软解 |
| `/vendor/lib/libvp9dec_sa.ca7.so` | ✅ | VP9 解码 |
| `/vendor/lib/libHEVCdec_sa.ca7.android.so` | ✅ | HEVC 解码 |
| `/vendor/lib/libpowerhalwrap_vendor.so` | ✅（stub） | 性能提示；同时也在 `DT_NEEDED` |
| `/vendor/lib/libvp9dec_sa.ca7_2core.so` | ❌ | VP9 双核变体 |
| `/vendor/lib/libvc1dec_sa.ca9.so` | ❌ | VC-1（`DT_NEEDED` 里那个是 `ca7`，两个不是一回事）|
| `/vendor/lib/libh264enc_sa.ca7.so` / `_sb` / `_xa` | ❌ | **H.264 编码**（DRV 解码路径不会碰） |
| `/vendor/lib/libvp8enc_sa.ca7.so` / `libhevce_sb.ca7.android.so` | ❌ | 编码 |
| `/vendor/lib/libMtkH264SecVdecTLCLib.so` / `libMtkH264SecVencTLCLib.so` / `AVCSecureVencCA.so` / `lib_uree_mtk_video_secure_al.so` | ❌ | 安全（TEE/secure）解码/编码 |
| `liblic_s263.so` / `liblic_divx.so` | ❌ | 专利许可库（S263/DivX 解码） |

缺的那些**不影响 H.264 解码 bring-up**：都是编码器或非 H.264/安全路径，而且 `dlopen`
失败是良性的。整张闭包图仍然 CLOSED（35 库 / 0 问题）。

## 已知限制

1. **解码库已补齐**：曾经缺的 `libmp4enc_sa.ca7.so` / `libvp8dec_sa.ca7.so` /
   `libvc1dec_sa.ca7.so`（`libvcodecdrv.so` 的 `DT_NEEDED`）现在由提取脚本拉全，另外
   多带 `libh264dec_sd/se.ca7`、`libvp9dec_sa.ca7`、`libHEVCdec`、`libthha`。
   **没带**的：编码器（`libh264enc*`、`libvp8enc*`、`libmp4enc_xa*`、`libhevce_sb*`）、
   OMX 栈、stagefright 软件编解码——DRV 路径用不到它们，而它们需要 `libui`/
   `libhardware`/HIDL 才能工作，那些库已被有意移除。
2. **`libpowerhalwrap_vendor.so` 是 no-op**：PowerHAL 的省电 hint（DVFS/PMQoS）不会真的
   发给 SoC，所以在 chroot 里解码不受场景调频加持。`scnReg` 返回 0 = "没有 power 服务"，
   而 `libvcodecdrv` 每个 `scn*` 调用点前都有 `cmp r0,#1; blt` 护栏，于是整条 power 路径
   被跳过——这正是想要的（19 个调用点全部核对过，句柄只回传给这 5 个 stub，从不被解引用、
   不会被 `free()`）。
3. **DRV 层签名已实测**（不再是猜测）：仓库只有 VAL API 头（`val_types_public.h` 等）和
   HAL API 头，**没有** codec 级 `vcodec_drv.h`。旧版本按 MediaTek 惯例重建出来的
   `eVDecDrvInit(void **)` 是**错的**，实机 `fault addr 0x18` 就是它导致的。
   真实 ABI 见下一节；`Vdec_Drv_H264_open` 需要 4 个参数（旧的 1 参调用同样不成立）。
4. **shim 的 ION 语义是近似**：`ION_IOC_MAP/SHARE` 返回的是 `dup(Vcodec fd)`，依赖 shim
   的 `mmap` interpose 把 `offset=0` 改成 PA；`ION_IOC_IMPORT` 未实现（走默认透传 →
   `-ENOTTY`）。这对"厂商库把 fd 当句柄、真正映射靠 PA"的用法够用，但不是完整 ION。
5. **错误码语义**：shim 用裸 syscall，`mmap` 失败统一返回 `(void *)-1`（MAP_FAILED），
   不设 `errno`；ioctl 失败返回 `-1`。对 bring-up 够用，别指望 `strerror()` 能解释。
6. **这是里程碑 1**：`a3vdec_val` 只做"加载 + open + init"，**不解码**。`DecodeOneUnit`
   只 `dlsym` 不调用（签名无法从仓库头文件确认，乱调会崩）。

## linker 自己崩了怎么查（SIGSEGV during load）

现象：

```
sudo chroot /opt/bionic /system/bin/linker /vendor/bin/a3vdec_val
→ libc: Fatal signal 11 (SIGSEGV), code 1 (SEGV_MAPERR), fault addr 0x4af01fe8 in tid 8107 (linker)
```

注意两点：`tid ... (linker)` 只是进程名（bionic 的 linker 是**同一个进程**里加载程序的，
主线程名字还是 "linker"，不能据此说崩在 linker 的代码里）；`libc:` 前缀说明是 bionic
libc 的信号处理器打的，说明 libc 已经起来了。真正的信息只有 code 1 = 访问了未映射页。

按下面的顺序查，每一步都能把范围砍一半：

1. **先确认 32 位 linker 本身能起来**（不带任何厂商库）：
   ```sh
   chroot /opt/bionic /system/bin/linker --list /vendor/bin/a3vdec_val
   ```
   bionic 的 linker 支持 `--list`（打印可执行文件的 `DT_NEEDED`，不递归）。能打印出
   `libc.so libm.so libdl.so` 说明 linker + ld-android + libc 三者版本是配套的；
   这一步就崩，问题在 bionic 三件套，与厂商库无关。
2. **逐个库加载定位**（本 harness 自带，设备上不需要任何额外工具）：
   ```sh
   chroot /opt/bionic /system/bin/linker --library-path /system/lib:/vendor/lib \
     /vendor/bin/a3vdec_val /system/lib        # 先 bionic 半边
   chroot /opt/bionic /system/bin/linker --library-path /system/lib:/vendor/lib \
     /vendor/bin/a3vdec_val /vendor/lib        # 再厂商半边
   ```
   每加载一个库前都会 `printf` + `fflush`，最后一行 `-> /vendor/lib/xxx.so` 就是崩在
   哪个文件上。注意 `RTLD_NOW` 会把立即重定位全做掉，所以"崩"而不是"报缺符号"往往是
   该库自己的重定位表/`DT_INIT_ARRAY` 有问题。
3. **`LD_DEBUG` 在 bionic 上不存在**，别浪费时间。bionic 的 loader 调试走系统属性
   （`debug.ld.all=...`），chroot 里没有 property service，`property_get` 返回空，
   所以属性也走不通。可用的替代只有：①上面第 2 步的"打印后再加载"；②`strace`——
   设备上通常没有，且 aarch64 的 strace 要在支持 compat personality 的构建下才能
   跟 32 位进程（`qemu`/静态 armhf strace 都不现实），把它当"有就用、没有就算"；
   ③`dmesg` 看 fault 地址；④bionic 没有 debuggerd/tombstone，别期待 backtrace。
4. **静态查版本错配**（比在设备上试错快得多）：
   - `node Tools/a3-elf32-dyn.js closure --dir /opt/bionic/system/lib:/opt/bionic/vendor/lib libvcodecdrv.so`
     必须 CLOSED；缺库/缺符号会在这里先暴露。
   - 同一个 soname 在镜像里有多个构建时**只能取一个**。本机 `system.img` 里
     `libc++.so` 就有两份大小不同的：`/system/lib/libc++.so` = 580740、
     `/system/lib/vndk-sp-29/libc++.so` = 580768（VNDK 是单独构建的）。
     老版提取脚本按 basename 在整棵树里找 `libX.so`，会盲目命中 `lib64/` 或
     `vndk-29/` 的副本——现在脚本只接受"路径最后一段目录名就是 `lib`"的 32 位文件。
   - `libc.so`/`libm.so`/`libdl.so` 在 `/system/lib` 下是**指向 APEX 的符号链接**，
     真身在 `/system/apex/com.android.runtime.release/lib/bionic/`；必须按 APEX 路径拷，
     按名字搜会拿到 44 字节的链接目标字符串（旧脚本的 `$3 > 0` 对这些 `link` 行也成立，
     于是把链接内容当 `.so` 拷了出来 —— 这就是一个必然的 linker 崩溃源）。
   - `linker` 与 `ld-android.so` 必须同源：`linker` 取
     `$APEX/bin/linker`（`/system/bin/linker` 就是指向它的符号链接），
     `ld-android.so` 取 `/system/lib/ld-android.so`（本机镜像里它就是真文件，不是链接）。
     两者来自不同构建时，linker 走 `ld-android` 的 glue 会跳到无效地址。
5. **APEX/分区混装的其它可能原因**（按可疑度排）：`libbase` 来自 APEX 而 `libutils` 来自
   `/system/lib`（同一版本则无害；可通过比较文件大小/`.note.gnu.build-id` 判断）、
   `libc++` 来自 vndk-sp-29 而消费者来自平台（VNDK 的 ABI 兼容但实现不同）、
   同一个库同时存在于 `/system/lib` 与 `/vendor/lib`（谁的先被搜到取决于
   `--library-path` 顺序）、`ld.config.txt` 缺失导致 namespace 与库的 `DT_NEEDED`
   期望不一致（本仓库的 tarball 不需要 `ld.config.txt`，因为所有库都在同一 namespace）。

首选方案（本仓库现在采用的）是把可疑的一半**整个删掉**：`libpowerhalwrap_vendor.so` 换成
no-op stub 之后，chroot 里只剩 bionic 核心 + 编解码库，5 个分区的库混装问题从结构上消失。
