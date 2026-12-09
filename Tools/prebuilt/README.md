# prebuilt/

## `bionic32.tar.gz`

32-bit ARM runtime for running the vendor codec stack, extracted from the stock
images with `Tools/a3-extract-vcodec32.sh` (the same files, packaged so the device
does not need the images).

Layout, ready to unpack at `/opt/bionic`:

```
system/bin/linker        bionic dynamic linker (32-bit)
system/bin/toybox        used as /system/bin/sh (64-bit; the aarch64 kernel runs it,
                         everything else in the tree is 32-bit)
system/lib/*.so          bionic core: libc, libm, libdl, libc++, liblog, libcutils,
                         libutils, libbase, libion, ld-android, libvndksupport,
                         libprocessgroup, libcgrouprc, libunwindstack, liblzma,
                         libdexfile_support, libdl_android
vendor/lib/*.so          codec stack: libvcodecdrv, libvcodec_utility, libvcodec_oal,
                         libmtk_drvb, libbwc, libion_mtk, libion_ulit, libladder,
                         libmp4enc_sa.ca7, libvp8dec_sa.ca7, libvc1dec_sa.ca7,
                         libh264dec_sa.ca7, libh264dec_sd.ca7, libh264dec_se.ca7,
                         libh264dec_customize, libHEVCdec_sa.ca7.android,
                         libvp9dec_sa.ca7, libthha
vendor/etc/mtk_omx_core.cfg   component list the OMX core reads
```

Everything except `toybox` is ELF32 ARM (machine 0x28). Sources: `vendor.img` and
`system.img` from the same factory build as the kernel driver; the bionic pieces
come from `/system/apex/com.android.runtime.release` because `/system/lib/libc.so`,
`libm.so` and `libdl.so` are only symlinks into the flattened runtime APEX.

### What this archive deliberately does NOT contain

The first version of this tarball was "resolve every DT_NEEDED and ship it",
which pulled in the entire MediaTek HIDL power chain (via
`libpowerhalwrap_vendor.so`), the OMX/gralloc stack and 56 libraries from five
different partitions ( `/system/lib`, `/system/lib/vndk-29`,
`/system/lib/vndk-sp-29`, the runtime APEX, `/vendor/lib`). Mixing library
generations from different partitions inside a chroot is a plausible cause of
the SIGSEGV the bionic linker produced before it ever finished loading the
harness.

The chain is now cut at its root: `libvcodecdrv.so` and
`libHEVCdec_sa.ca7.android.so` use exactly five `PowerHal_Wrap_scn*` symbols from
`libpowerhalwrap_vendor.so`, and `Tools/a3-vcodec-32/powerhalwrap-stub.c`
provides them as no-ops. The real library - and with it every HIDL and binder
library - is not in the archive:

```
not shipped: libpowerhalwrap_vendor.so, libhidlbase, libhidltransport,
             libhwbinder, libbinderthreadstate, libbinder, libfmq,
             android.hardware.power@1.0/1.1/1.2,
             vendor.mediatek.hardware.power@2.0/2.1, ...mtkpower@1.0,
             libprotobuf-cpp-lite, libstagefright_omx, libmedia_omx, libui,
             libhardware, libnativewindow, libMtkOmxCore, libMtkOmxVdecEx,
             libdpframework, libged, libgralloc_extra, libmhalImageCodec
```

Note that `libutils.so` still DT_NEEDEDs `libprocessgroup.so`, `libvndksupport.so`
and `libbase.so`/`libcgrouprc.so`, and `libion_ulit.so` needs `libladder.so` ->
`libunwindstack.so` -> `liblzma.so`/`libdexfile_support.so`. Those are *not* part
of the HIDL chain and cannot be dropped; the closure check below is what decides
the membership rather than a hand-written list.

The 32-bit canary binary (`vtservice_hidl`) is also gone: it DT_NEEDEDs
`libhidlbase`/`libhwbinder`, so it can only run together with the chain that was
just removed. The CI-built `a3vdec_val` harness is the canary now.

### Regenerating

```sh
sh Tools/a3-extract-vcodec32.sh \
  /workspace/test/android/vendor.img \
  /workspace/test/android/system.img \
  /tmp/bionic32 /tmp/bionic32.tar.gz
```

The script ends by running `Tools/a3-verify-bionic32.js`, which re-derives the
graph from the extracted files and fails unless **every** `DT_NEEDED` and every
undefined non-weak dynamic symbol of **every** shipped library has a provider in
the tree (the five `PowerHal_Wrap_*` symbols come from the stub). It also fails
if any of the forbidden HIDL/OMX libraries is present, or if a 32-bit executable
in `system/bin` has an unresolvable dependency.

Verify a tarball without regenerating it:

```sh
mkdir /tmp/v && tar xzf Tools/prebuilt/bionic32.tar.gz -C /tmp/v
node Tools/a3-verify-bionic32.js --dir /tmp/v/bionic32
```

`Tools/a3-elf32-dyn.js` is the underlying ELF32 reader (`needed`, `symbols`,
`provided-by`, `closure`). It derives `.dynsym` entry counts from `DT_GNU_HASH`,
because these libraries have no `DT_HASH` at all - a parser that expects
`nchain` from tag 4 sees zero symbols and silently "resolves" nothing.

This is a runtime, not a build product: nothing here is compiled, and the CI only
copies the archive into the tools artifact.
