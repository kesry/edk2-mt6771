# prebuilt/

## `bionic32.tar.gz`

32-bit ARM runtime for running the vendor codec stack, extracted from the stock
images with `Tools/a3-extract-vcodec32.sh` (the same files, packaged so the device
does not need the images).

Layout, ready to unpack at `/opt/bionic`:

```
system/bin/linker        bionic dynamic linker (32-bit)
system/bin/toybox        used as /system/bin/sh (64-bit, for reference only)
system/bin/canary32      a 32-bit bionic executable (vendor vtservice_hidl), used to
                         prove the 32-bit bionic linker starts: /system/bin/sh and
                         toybox are both 64-bit on this device, so neither can
                         exercise the 32-bit linker
system/lib/*.so          libc, libm, libdl, libc++, liblog, libcutils, libutils,
                         libui, libhardware, libion, libbinder, libsync,
                         libstagefright_omx, libmedia_omx
vendor/lib/*.so          libvcodecdrv, libvcodec_utility, libvcodec_oal,
                         libMtkOmxCore, libMtkOmxVdecEx, libh264dec_sa,
                         libh264dec_customize, libHEVCdec_sa, libion_mtk,
                         libmtk_drvb, libbwc, libged, libdpframework,
                         libgralloc_extra, libpowerhalwrap_vendor, libthha,
                         libmhalImageCodec
vendor/etc/mtk_omx_core.cfg   component list the OMX core reads
```

Everything is ELF32 ARM (machine 0x28). Sources: `vendor.img` and `system.img`
from the same factory build as the kernel driver; the bionic pieces come from
`/system/apex/com.android.runtime.release` because `/system/lib/libc.so` is only a
symlink into the flattened APEX directory.

Not included, because they were missing from the images or not needed yet:
`libnativeloader.so`, `mksh` (toybox provides `sh`).

This is a runtime, not a build product: nothing here is compiled, and the CI only
copies the archive into the tools artifact.
