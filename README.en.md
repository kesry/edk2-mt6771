# edk2-mt6771

EDK2 (UEFI) firmware port for the **OPPO A3 / PADT00 (MediaTek MT6771)**, plus a Linux 6.18 mainline kernel port for the same device.

[中文](README.md) | **English**

> This firmware gets **flashed to real hardware**. Do not flash without a verified recovery path and a backup of the boot partition.

---

## Status

Last verified: **2026-12-08** (HEAD `a218449`). Each row is one of three states — verified on device / builds only / not started. They are not blurred together.

### Firmware (EDK2 / UEFI)

| Item | Status | Evidence |
|---|---|---|
| Build + packaging | ✅ CI green | First all-green run was **#11** (`45781982228`, 2026-11-26): `A3_UEFI.fd` 7,340,032 B and a 32 MiB boot.img (MTK DTB header + AVB grafted) |
| Boots to the UEFI Shell on device | ✅ Verified | Since **run #26** the Shell is visible on the panel |
| Display | ✅ Verified | Shell and the GRUB menu render correctly |
| Input (USB keyboard) | ✅ Verified | 2026-11-28, run #122 (commit `2ab1b44`) — see [docs/otg.md](docs/otg.md) |
| Input (physical keys) | ✅ Verified | 2026-12-06, run 891: volume up/down + power drive the GRUB menu — see [docs/keys.md](docs/keys.md) |
| eMMC read | ✅ Verified | 2026-11-28, build #152: `map -r` lists all 47 GPT partitions |
| eMMC write | ❌ **Stub** | `A3BlkWriteBlocks` in `Mt6771MmcHostDxe` returns `EFI_WRITE_PROTECTED` |
| USB host (xHCI + VBUS) | ✅ Verified | xHCI host stack works; 5 V VBUS via BQ24196 |
| UEFI CDC-ACM serial console | ⬜ Not started | Only a skeleton (`Mt6771UsbAcmDxe`), not in the FDF |

> The run #18 `boot-uefi.img` hung at the stock boot logo on device. Root cause: the BootShim arm64 Image header did not meet the LK requirements. Fixed in `BootShim/BootShim.S` (`code0=b _Start`, `text_offset=0x80000`, `image_size=0x257f000`).
> Per-run history: [docs/ci/README.md](docs/ci/README.md) — it stops at 2026-11-26 and has not been updated since.

### Kernel (Linux 6.18.58)

| Item | Status | Evidence |
|---|---|---|
| 6.18.58 build | ✅ Passes | `Tools/build-kernel.sh`, CI job `kernel` |
| 6.18.58 boots on device | ✅ Verified | First boot 2026-12-02 |
| eMMC **HS400** | ✅ 200 MHz reached | 2026-12-07 (rev 36 / run #955): `timing spec: 10 (mmc HS400)`, **184 MB/s** (HS200: 108 MB/s) — see [docs/emmc-timing.md](docs/emmc-timing.md) |
| WiFi (MT6631) | ✅ Works | 2026-12-06: `wlan0` up, 2.4 and 5 GHz scan and associate, MAC from NVRAM, regdomain CN |
| USB gadget (RNDIS + ACM) | ✅ Verified | Default gadget, `ttyGS0` with autologin, SSH over USB |
| VPU / VDEC / VENC codec | ❌ **Does not work** | Modules load and `/dev/Vcodec` exists, but every register window reads back `0x00000000`. The SMI LARB fix (`a218449`, 2026-12-08) is **not yet verified on device** |
| Display / touch (Linux side) | ⬜ Unverified | The panel driver (`panel-a3-nt36672.c`), `simple-framebuffer` and the NT36672A touch driver are all written, but no document records a working screen or working touch under Linux |
| BT / GPS / FM | ⬜ Unverified | Compiles, never tested on hardware |

> **WiFi documentation is split**: the fact that WiFi works is backed on `main` only by code and commit `bab8bae`. The full write-up, `docs/wifi.md`, exists **only on the `wink-port` branch**.
> On `main`, `docs/wifi-6.18-blocker.md`, `docs/a3-wifi-state.md` and friends still conclude "stuck at the TOP2 ack / no wlan0". Those conclusions are **obsolete**.

### Known open issues

1. **eMMC write-protect region**: blocks 671744–11583487 (`sec1`…`system`) plus `seccfg` are power-on write-protected; writes always fail with `I/O error`. The earlier "intermittent HS200 I/O errors" were this, not a driver bug. **Back up `pgpt` before touching the GPT** — editing it already caused one unbootable device on 2026-12-07.
2. **Intermittent hard hangs / RCU stalls**: no serial console to watch; hang/lockup detectors were only added 2026-12-07 and have not caught one yet.
3. **VPU / codec unusable**: registers still read 0, there is no V4L2 front end, and not a single frame has ever been decoded.
4. **USB role switching is incomplete**: the Linux extcon path is dead, runtime host/device switching in UEFI is unfinished, and the ACM serial console is an empty skeleton.
5. **Linux display and touch unverified**: never treat the screen as a liveness indicator.
6. **LK / kaeru is blocked**: stuck on reverse-engineering `CONFIG_BOOTMODE_ADDRESS`; no patched `lk.bin` has been built or flashed.
7. **MT6771 does not exist upstream in EDK2**: this port reuses `Silicon/MediaTek/MT8183Pkg`; register-level differences must be checked item by item and must not be assumed away.
8. **The board device tree is not ported yet** (`mt6771-oppo-a3.dts` in `kernel/6.18/patches/0001-...`): it is an **incomplete** DTS, and it is not what actually boots.

   - what boots is `a3.dtb` (the vendor DTB with LK carve-outs merged in), which has the properties panfrost needs
   - the board DTS's `mali@13040000` has **no `clocks` and no `mali-supply`**, and spells `interrupt-names` as upper-case `"GPU"/"MMU"/"JOB"`
   - panfrost requires lower-case `"gpu"/"mmu"/"job"`, and its `clk_get(NULL)` is **mandatory**, not optional
   - so the GPU works today only because of the vendor DT; **booting `a3-mainline.dtb` or any DTB built from the board DTS makes the GPU disappear**, and the symptom is a missing `/dev/dri` with no obvious cause

   Until that GPU node is completed (use mainline `mt8183.dtsi` as the reference), do not treat the board DTS as a usable artifact.
9. **fnOS does not recognise the GPU, so "hardware acceleration" stays unavailable**: `panfrost` works fine on `card2` / `renderD128` (`/sys/class/drm/card2/device/uevent` reports `DRIVER=panfrost`), but fnOS discovers acceleration devices through exactly four paths and we satisfy none of them:

   | Path | Evidence (inside `/usr/trim/bin/ai_manager`) | Ours |
   |---|---|---|
   | SoC whitelist | `a311y3 rk3588 rk3582 rk3566 rk3568 rk3562 rk3572 rk3576` | no MediaTek |
   | PCI IDs | `%04x:%02x:%02x.%d`, `json:"pciId"` | no PCI devices |
   | `clinfo` (OpenCL) | `Number of platforms` | **0 platforms** (panfrost has no OpenCL, and there is no rusticl) |
   | Vendor-private nodes | `/dev/mali0`, `/sys/class/kgsl`, `/dev/rknpu3`, `/dev/adla0`, `/dev/kfd` | none present |

   Result: Settings → Hardware acceleration reports "no available hardware acceleration device", so hardware video transcoding and AI inference cannot be enabled. The `/dev/dri/renderD*` string in `ai_manager` is for passing the device node into runtime containers - **not** a discovery path.

   **This is a fnOS-side limitation; no kernel change will fix it.** For comparison: Snapdragon is recognised because Qualcomm is whitelisted (via `/usr/share/qcom` + QNN); RK3399 is not in the whitelist either, but lima has OpenCL, so it gets through the `clinfo` branch.

   The GPU itself is usable: pass `/dev/dri/renderD128` into a container for OpenGL ES / Vulkan 3D acceleration.

---

## Layout

```
BootShim/                      assembly shim prepended to the UEFI FD (carries the LK arm64 header fix)
Common/edk2/                   tianocore/edk2 submodule (pinned gitlink)
Common/edk2-platforms/         tianocore/edk2-platforms submodule (pinned gitlink)
Patches/                       script that patches Common/edk2 at build time
Platform/OPPO/A3Pkg/           platform package: DSC/FDF, PlatformBuild.py, startup.nsh,
                               Blob/ (DTB, ramdisk, stock vbmeta)
Silicon/MediaTek/MT8183Pkg/    the SoC package actually used (pulled in by a3.dsc)
Silicon/MediaTek/MediaTekPkg/  ★ all MT6771 drivers live here: Mt6771MmcHostDxe,
                               Mt6771UsbHostDxe, Mt6771VbusDxe, SimpleFbDxe,
                               MT6358PmicDxe, KeypadDxe, ...
kernel/6.18/                   current kernel port: patches/, connectivity/, vpu/, config.fragment
kernel/6.12.115/               previous board patch set, kept for reference
Tools/                         build and packaging scripts (build-kernel.sh, mkbootimg-a3.py, fdt_merge.js, ...)
fnnas/kmod/                    kernel modules used by the fnOS rootfs
docs/                          all porting documentation (index below)
.github/workflows/build.yml    CI: build / esp / wifi-userspace / kernel / rootfs
work/, out/, out-kernel/       build outputs, disposable and rebuildable (gitignored)
```

Note: **the drivers are not in `A3Pkg`.** `Platform/OPPO/A3Pkg` holds only the platform description and binary blobs; every MT6771 driver lives under `Silicon/MediaTek/MediaTekPkg/`. `Patches/` rewrites `Common/edk2` during the build, so "changes are confined to A3Pkg" is simply false.

---

## Reference projects

Grouped by role — **code** gets vendored into this repo, **facts** are only used as evidence, **tools** produce no code.

### Sources of code

| Repository | Role |
|---|---|
| [linux-mediatek/edk2-mtk](https://github.com/linux-mediatek/edk2-mtk) `next` @ `fdb0ef92` | The entire EDK2 base tree (branch-selection rationale in [docs/porting.md](docs/porting.md) §1) |
| [tianocore/edk2](https://github.com/tianocore/edk2), [edk2-platforms](https://github.com/tianocore/edk2-platforms) | Upstream submodules, pinned by gitlink |
| [kesry/mainline-linux-mt6771](https://github.com/kesry/mainline-linux-mt6771) | Origin of the board patch set; source of DT / framebuffer / LK boot facts; still cloned when building the fnOS rootfs |
| [Winkmoon/android_kernel_xinran_oppo_mt6771](https://github.com/Winkmoon/android_kernel_xinran_oppo_mt6771) | `android10` @ `ba49de4a`: VPU 2.0 and VDEC/VENC drivers mirrored path-by-path into `kernel/6.18/vpu/vendor/` (each directory has an `ORIGIN.md`). `android11` is the known-good WiFi reference |
| cosmo-linux618 (local `/workspace/test/cosmo-linux618`, no public URL) | The **6.18.58 kernel baseline** and the whole `kernel/6.18/connectivity/` stack (CONSYS/WMT/STP/ROM patch/BTIF) |

### Sources of facts (no code taken)

| Repository | What it provided |
|---|---|
| [oppo-source/A3-8.1-kernel-source](https://github.com/oppo-source/A3-8.1-kernel-source) | Factory kernel: MT6370 VBUS/OTG sequencing, vendor MSDC HS400 autok order and register values |
| [oppo-source/A91](https://github.com/oppo-source/A91) | MT6771 VPU registers and firmware layout |
| [huawei-mediatek-devs/android_kernel_huawei_kobe2](https://github.com/huawei-mediatek-devs/android_kernel_huawei_kobe2) `lineage-18.1` | Full vendor connectivity stack (gen3/connac) layout and wiring |
| [MotorolaMobilityLLC/kernel-mtk](https://github.com/MotorolaMobilityLLC/kernel-mtk) | The fact that `mtk-vcodec` hands decoding to VPU firmware |

### Tools / other

| Project | Role |
|---|---|
| [R0rt1z2/kaeru](https://github.com/R0rt1z2/kaeru) (AGPL-3.0) | LK payload injection and probing; yielded the LK load base `0x57000000` and 15 other addresses |
| fnOS (`trimfs.tgz` release) | Userspace base for the rootfs; `fnnas/kmod/` are its companion modules |
| Debian arm64 DVD-1 ISO | ESP/GRUB payload source |

> The previous README's claim that this port "follows reference projects which run MT8183 UEFI code with MT6771 device trees" has **no supporting evidence** and was removed. The only MT8183 lineage in this repo is `edk2-mtk`'s own `Silicon/MediaTek/MT8183Pkg`.

---

## Build

Dependencies and full instructions: [docs/build.md](docs/build.md).

```sh
# Firmware (OTG: xHCI host stack; USB_MODE=ACM produces the CDC-ACM variant)
./build.sh -s -t RELEASE OPPO/A3Pkg

# Kernel 6.18.58 + board patches + connectivity
./Tools/build-kernel.sh
```

Outputs:

| Path | Contents |
|---|---|
| `Build/a3/RELEASE_CLANG38/FV/A3_UEFI.fd` | EDK2 firmware (7,340,032 B, `FD_BASE 0x50000000`) |
| `Build/a3/RELEASE_CLANG38/FV/A3_UEFI.fd.shimmed.gz` | BootShim prepended and gzipped |
| `Build/boot-uefi-otg.img` | Flashable boot image, 32 MiB, MTK DTB header + AVB |
| `Build/boot-uefi-acm.img` | Same, produced when `USB_MODE=ACM` |
| `out-kernel/a3-kernel-boot.tar.gz` | Image, `a3.dtb`, config, System.map, modules, `install.sh` |
| `out-rootfs/a3-rootfs-uefi.simg` | fnOS rootfs (8 GiB sparse) |

Each CI job uploads its own artifact: `mt6771-uefi-<n>`, `boot-uefi-<n>`, `esp-dvd-<n>`,
`a3-wifi-userspace-<n>`, `kernel-boot-<n>`, `rootfs-uefi-<n>`, `*-log-<n>`.

Boot chain: `LK → boot.img (BootShim) → EDK2 → GRUB → /boot/Image + a3.dtb → rootfs`.
See [docs/boot-flow.md](docs/boot-flow.md).

---

## Restoring an existing storage pool after a reflash

**Symptom**: you reflashed only the userdata (system) partition. The data on `/vol1` is
still there, but fnOS shows no storage, or the WebUI refuses to create a pool with
"mount point already exists".

**Cause**: fnOS puts the data volume on `RAID → LVM(trim_*) → ext4`. Reflashing replaces
only the system partition, so the data partition and its LVM metadata survive - but:

1. `/etc` is brand new, so the fnOS database has no record of any storage pool;
2. the logical volume is left **deactivated**, so `/vol1` does not exist at all;
3. if udev also missed the md array, `vgs` cannot even see the volume group.

**Fix**: run [`Tools/a3-fix-vol1.sh`](Tools/a3-fix-vol1.sh) as root on the device.

```sh
# copy it over (USB serial ttyGS0 / SSH / a USB stick), then:
sh a3-fix-vol1.sh
```

The script does five things and **never formats anything**:

| Step | What it does |
|---|---|
| 1 | installs `/usr/local/sbin/a3-vol1-mount`, the single implementation of volume management |
| 2 | assembles the md array → rescans LVM → `vgchange -ay` → **probes the filesystem type** → mounts on `/vol1` |
| 3 | installs and enables `a3-vol1-mount.service` so the same steps run on every boot |
| 4 | triggers the ACL shim so `system.trim_acl` works immediately |
| 5 | recreates missing home directories (a reflash rewrites `/etc/passwd`) |

On success `ls /vol1` shows the old data. If the WebUI still complains:

```sh
systemctl stop trim_main && systemctl start trim_main
```

### Manual triage

On failure the script prints the full `mdstat` / `pvs` / `vgs` / `lvs` / `lsblk` state.
Check, in this order:

```sh
cat /proc/mdstat          # is the array assembled?
vgs; lvs                  # are the volume group and logical volume there?
blkid /dev/trim_*/0       # which filesystem?
dmesg | tail -30          # why the mount actually failed
```

| Symptom | Meaning | Action |
|---|---|---|
| no `md*` in `/proc/mdstat` | RAID not assembled | `mdadm --assemble --scan` |
| `vgs` empty | PV invisible (array down, or disk detached) | fix the row above first |
| VG but no LV | LVM metadata trouble | inspect `lvs`, `vgcfgrestore` as a last resort |
| `Unknown parameter 'trimacl'` | compatibility layer not active | see below |
| `bad superblock` | filesystem damage | `e2fsck -n` for a read-only check first |

`trimacl` is a fnOS-private mount option (`CONFIG_FS_TRIM_ACL`). A mainline kernel does
not recognise it and **refuses the mount outright**. The compatibility layer is a boot
script, `a3-fnnas-fixes`, that replaces `/usr/bin/mount` with a wrapper filtering the
option. Verify it is in place:

```sh
ls -l /usr/bin/mount /usr/bin/mount.orig     # both should exist
head -3 /usr/bin/mount                        # a script, not an ELF binary
```

### Why the image ships no volume unit

The image deliberately contains **no volume-management unit**. Whether `/vol1` exists
depends on the user's own data partition, and a rootfs that activates LVM groups and
mounts volumes on its own races the fnOS storage manager - which then reports the mount
point as occupied and refuses to adopt the pool.

The image ships only `a3-trimacl-shim.path`, which applies the ACL compatibility layer
the moment `/vol1` appears - whether it was mounted at boot, created later from the
WebUI, or restored by `a3-fix-vol1.sh`.

---

## Documentation index

| Topic | Document |
|---|---|
| Porting log, branch decision, hardware facts | [docs/porting.md](docs/porting.md) |
| Build | [docs/build.md](docs/build.md) |
| Boot chain, GRUB, partition layout | [docs/boot-flow.md](docs/boot-flow.md) |
| eMMC / HS400 / write-protect region | [docs/emmc-timing.md](docs/emmc-timing.md) |
| Kernel 6.18 assembly and DTB strategy | [docs/kernel-6.18.md](docs/kernel-6.18.md) |
| WiFi status | `docs/wifi.md` on the `wink-port` branch (the `WIFI_*` files on `main` are obsolete) |
| VPU / codec | [docs/vpu-port.md](docs/vpu-port.md), [docs/vpu-p0-report.md](docs/vpu-p0-report.md) |
| USB (host / role / ACM) | [docs/otg.md](docs/otg.md), [docs/usb-role.md](docs/usb-role.md), [docs/usb-acm.md](docs/usb-acm.md) |
| Physical keys | [docs/keys.md](docs/keys.md) |
| LK / kaeru | [docs/kaeru.md](docs/kaeru.md) |
| Credentials and security | [docs/security.md](docs/security.md) |
| CI history | [docs/ci/README.md](docs/ci/README.md) |

---

## License

BSD-2-Clause, inherited from the base repository — see `LICENSE`.
`Silicon/MediaTek/MediaTekPkg/Drivers/Mt6771MmcHostDxe/` is GPL-2.0-only;
vendor code under `kernel/6.18/vpu/vendor/` keeps its original licenses.
