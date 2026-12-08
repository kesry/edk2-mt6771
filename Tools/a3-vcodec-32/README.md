# 32 位用户态工具

厂商解码栈只有 32 位（`libvcodecdrv.so` 等为 ELF32 ARM），所以这一层的一切都必须是 32 位。

| 文件 | 说明 |
|---|---|
| `a3vdec32.c` | **自写**，不依赖任何厂商库：`SET_THREAD_ID` → `LOCKHW` → `ALLOC_NON_CACHE_BUFFER` 1 MiB → `mmap` 写读 → `FREE`。用来单独验证内核的 **compat ioctl 路径**。CI 静态链接产出（`-static`，设备无需 armhf 运行时）|
| `ionshim.c` | **来自 t1100 项目**（`vendor/vcodec/tools/ionshim.c`），原样拷贝。把 ION 的 `ion_ioctl` 映射到 dma-heap / memfd，供厂商 `.so` 的 `LD_PRELOAD`（`libionshim_vc4.so`）使用 |

## ionshim 与我们的内核不匹配（重要）

t1100 的 shim 主路径依赖两样我们**没有**的东西：

1. `/dev/dma_heap/cma` —— 需要 `CONFIG_DMABUF_HEAPS`，我们内核 **未启用**
2. `DMA_HEAP_IOCTL_PHYS` (`0xc0184801`) —— 这是**他们自己给内核加的 ioctl**，用于拿物理地址；
   我们没有这个补丁

它的兜底是 memfd + `/proc/self/pagemap`，但那条路拿到的是**不保证连续的物理页** —— VDEC 无法使用。

### 我们更好的选择

我们已经有 `VCODEC_ALLOC_NON_CACHE_BUFFER`（`0x40044d22`），驱动里用
`dma_alloc_coherent()` 实现，**直接返回真实物理地址**（本会话刚实现并编译通过）。

因此改造方向是把 shim 的 `ion_alloc` 指向这个 ioctl，而不是引入 dma-heap/CMA 那套：

```
shim 收到 ion_alloc(size)
   → ioctl(/dev/Vcodec, VCODEC_ALLOC_NON_CACHE_BUFFER, &mem)
   → mem.pvMemVar = 内核 VA，mem.pvMemPa = 真实 PA
   → 把它包装成"假 dma-buf fd"（memfd 承载 fd 语义，PA 单独记录）
```

代价：`ion_share`/`ion_map` 的 fd 语义需要伪造（厂商库只把 fd 当句柄用、真正的映射靠 PA），
以及 `ion_free` 要回到同一个 ioctl 释放。

**这一步留到内核侧被实机证明之后再做** —— 现在改 shim 是在没有解码通路证据的情况下增加复杂度。

## 编译

`a3vdec32.c` 由 CI 用 `arm-linux-gnueabihf-gcc -static` 构建，产物在 `a3-tools-<run>`。

`ionshim.c` **不在 CI 构建**：它必须与厂商 `.so` 使用同一个 32 位 bionic 运行时，
只能在设备的 32 位环境里编译（t1100 亦如此，产物为 `/opt/bionic/vendor/lib/libionshim_vc4.so`）。
