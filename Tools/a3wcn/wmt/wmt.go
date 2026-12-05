// Package wmt is the userspace side of the MediaTek MT6771 CONSYS / WMT
// control channel, reconstructed from the stock Android userspace
// (wmt_loader, wmt_launcher, wlan_assistant) and the vendor kernel drivers in
// drivers/misc/mediatek/connectivity.
//
// Everything here is a plain ioctl/read/write contract against three character
// devices. There is no vendor library involved, so the same code runs under
// glibc on Debian and under bionic on Android.
package wmt

import (
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"syscall"
	"unsafe"
)

// ---------------------------------------------------------------------------
// ioctl numbers
//
// The vendor header writes them as _IOW/_IOR(magic, nr, type). Go cannot use
// the C macros, so they are spelled out here and cross-checked in
// ioctl_test.go against the numeric values of the C expansion.
// ---------------------------------------------------------------------------

// _IOC(dir, type, nr, size) from <asm-generic/ioctl.h>:
//
//	(dir << _IOC_DIRSHIFT) | (type << _IOC_TYPESHIFT) |
//	(nr << _IOC_NRSHIFT)   | (size << _IOC_SIZESHIFT)
//
// with dir 1 = _IOC_WRITE, 2 = _IOC_READ, and shifts 30 / 8 / 0 / 16. Spelled
// out as constant expressions because Go has no C preprocessor; the resulting
// numbers are asserted in wmt_test.go.
const (
	iocDirShift  = 30
	iocTypeShift = 8
	iocNrShift   = 0
	iocSizeShift = 16

	iocWrite = 1
	iocRead  = 2

	wmtIOCMagic    = 0xa0
	detectIOCMagic = 0x77 // 'w'
)

// /dev/wmtdetect — drivers/misc/mediatek/connectivity/wmt_drv/common_detect/wmt_detect.h
//
// The numbers follow the driver header exactly. COMBO_IOCTL_MODULE_CLEANUP is
// nr 5, not 8: 8 is COMBO_IOCTL_DO_SDIO_AUDOK, and calling that one by mistake
// runs the SDIO autok path instead of tearing down the detect module.
const (
	comboIOCTLGetChipID    = (iocRead << iocDirShift) | (detectIOCMagic << iocTypeShift) | (0 << iocNrShift) | (4 << iocSizeShift)  // _IOR('w', 0, int)
	comboIOCTLSetChipID    = (iocWrite << iocDirShift) | (detectIOCMagic << iocTypeShift) | (1 << iocNrShift) | (4 << iocSizeShift) // _IOW('w', 1, int)
	comboIOCTLExtChipDet   = (iocRead << iocDirShift) | (detectIOCMagic << iocTypeShift) | (2 << iocNrShift) | (4 << iocSizeShift)
	comboIOCTLGetSOCChpID  = (iocRead << iocDirShift) | (detectIOCMagic << iocTypeShift) | (3 << iocNrShift) | (4 << iocSizeShift) // _IOR('w', 3, int)
	comboIOCTLDoModuleInit = (iocRead << iocDirShift) | (detectIOCMagic << iocTypeShift) | (4 << iocNrShift) | (4 << iocSizeShift) // _IOR('w', 4, int)
	comboIOCTLModuleClean  = (iocRead << iocDirShift) | (detectIOCMagic << iocTypeShift) | (5 << iocNrShift) | (4 << iocSizeShift) // _IOR('w', 5, int)
	comboIOCTLExtChipPwrOn = (iocRead << iocDirShift) | (detectIOCMagic << iocTypeShift) | (6 << iocNrShift) | (4 << iocSizeShift)
	comboIOCTLExtChipPwrOf = (iocRead << iocDirShift) | (detectIOCMagic << iocTypeShift) | (7 << iocNrShift) | (4 << iocSizeShift)
	comboIOCTLDoSdioAudok  = (iocRead << iocDirShift) | (detectIOCMagic << iocTypeShift) | (8 << iocNrShift) | (4 << iocSizeShift)
	comboIOCTLGetAdieChip  = (iocRead << iocDirShift) | (detectIOCMagic << iocTypeShift) | (9 << iocNrShift) | (4 << iocSizeShift)
)

// /dev/stpwmt — drivers/misc/mediatek/connectivity/wmt_drv/common_main/linux/wmt_dev.c
//
// The "char*" typed ones take a userspace pointer; the size field in the number
// is sizeof(char *) on the ABI the binary was compiled for. On arm64 that is 8,
// and the driver declares them with compat_uptr_t variants for 32-bit callers.
const (
	wmtIOCTLSetSTPMode    = (iocWrite << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (5 << iocNrShift) | (4 << iocSizeShift)  // _IOW(0xa0, 5, int)
	wmtIOCTLSetPatchNum   = (iocWrite << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (14 << iocNrShift) | (4 << iocSizeShift) // _IOW(0xa0, 14, int)
	wmtIOCTLSetPatchInfo  = (iocWrite << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (15 << iocNrShift) | (8 << iocSizeShift) // _IOW(0xa0, 15, char*)
	wmtIOCTLGetChipInfo   = (iocRead << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (12 << iocNrShift) | (4 << iocSizeShift)  // _IOR(0xa0, 12, int)
	wmtIOCTLQueryChipID   = (iocRead << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (22 << iocNrShift) | (4 << iocSizeShift)
	wmtIOCTLSetROMPatchIn = (iocWrite << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (31 << iocNrShift) | (8 << iocSizeShift) // _IOW(0xa0, 31, char*)
	wmtIOCTLGetEMIPhySize = (iocRead << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (33 << iocNrShift) | (4 << iocSizeShift)

	wmtIOCTLSetPatchName    = (iocWrite << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (4 << iocNrShift) | (8 << iocSizeShift)              // _IOW(0xa0, 4, char*)
	wmtIOCTLSetLauncherKill = (iocWrite << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (13 << iocNrShift) | (4 << iocSizeShift)             // _IOW(0xa0, 13, int)
	wmtIOCTLWMTCfgName      = ((iocRead | iocWrite) << iocDirShift) | (wmtIOCMagic << iocTypeShift) | (21 << iocNrShift) | (8 << iocSizeShift) // _IOWR(0xa0, 21, char*)
)

// STP transport selector passed to WMT_IOCTL_SET_STP_MODE.
// wmt_dev.h: STP_BTIF_FULL = 0x03; wmt_core.h: WMT_FM_COMM = 2, shifted into
// the high nibble of the same word (wmt_lib_set_hif reads val = (hifconf&0xF)
// then (hifconf&0xF0)>>4).
const (
	STPBTIFFull = 0x03
	WMTFMComm   = 2
)

// STPModeValue is the exact argument stock wmt_launcher passes: BTIF full mode,
// FM over the common interface.
const STPModeValue = (WMTFMComm << 4) | STPBTIFFull // 0x23

// ---------------------------------------------------------------------------
// Patch descriptors
// ---------------------------------------------------------------------------

// PatchInfo mirrors the vendor's WMT_PATCH_INFO (wmt_lib.h:170):
//
//	typedef struct {
//	        UINT32 dowloadSeq;
//	        UINT8  addRess[4];
//	        UINT8  patchName[256];
//	} WMT_PATCH_INFO;
//
// The name field is 256 bytes, not a pointer: the ioctl copies the whole struct
// from userspace, so a short struct would leave the driver reading past the end.
// Layout is 264 bytes with no implicit padding (UINT32 then bytes).
type PatchInfo struct {
	DownloadSeq uint32
	Address     [4]byte
	PatchName   [256]byte
}

// RomPatchInfo mirrors struct wmt_rom_patch_info (wmt_lib.h:175), used by the
// ROMv4 path (WMT_IOCTL_SET_ROM_PATCH_INFO) that 0x0788 does not take: the
// MT6771 platform file sets OPT_NORMAL_PATCH_DWN_2, so the WMT core asks for
// RAM patches, not ROM patches.
type RomPatchInfo struct {
	Type      uint32
	Address   [4]byte
	PatchName [256]byte
}

// ---------------------------------------------------------------------------
// Patch header
// ---------------------------------------------------------------------------

// PatchHeaderLen is sizeof(WMT_PATCH) in wmt_core.h:438:
//
//	UINT8  ucDateTime[16];
//	UINT8  ucPLat[4];
//	UINT16 u2HwVer;
//	UINT16 u2SwVer;
//	UINT32 u4PatchVer;
//
// 28 bytes. The driver subtracts exactly this and streams the rest, so the
// number of bytes on the wire is filesize-28 per patch. (The "strip 30" and
// "strip 50" experiments in the lab notes were both wrong for this reason: the
// kernel already removes 28, and the checksum's 2 extra bytes are only removed
// when OPT_PATCH_CHECKSUM is set, which MT6771 does not set.)
const PatchHeaderLen = 28

// Patch is one ROMv4 patch file as the kernel will consume it.
type Patch struct {
	Name string
	Data []byte

	// AddrOverride, when set, replaces the address declared in the patch header. Diagnostic only:
	// A3WCN_PATCH_SWAP_ADDR uses it to hand the two images each other address. A pointer so the zero
	// value means "use the header".
	AddrOverride *[4]byte

	// RawAddress keeps header byte 24 in the low byte of the target address instead of zeroing it.
	// Diagnostic: A3WCN_PATCH_RAW_ADDR=1.
	RawAddress bool
}


// HeaderByte24 returns the byte that encodes patch count and sequence:
// high nibble = total patch count, low nibble = this file's 1-based sequence.
func (p Patch) HeaderByte24() byte {
	if len(p.Data) < 25 {
		return 0
	}
	return p.Data[24]
}

// Count returns the patch count the file declares about itself.
func (p Patch) Count() int { return int(p.HeaderByte24() >> 4) }

// Seq returns the 1-based download sequence the file declares about itself.
func (p Patch) Seq() int { return int(p.HeaderByte24() & 0x0f) }

// Body returns the bytes the kernel streams to the MCU, i.e. the file minus the
// 28-byte header. The driver also prepends its own 5-byte WMT patch command in
// front of every fragment, so the caller must not add anything.
func (p Patch) Body() []byte {
	if len(p.Data) <= PatchHeaderLen {
		return nil
	}
	return p.Data[PatchHeaderLen:]
}

// TargetAddress returns the 4 address bytes the launcher hands to the driver.
//
// Stock wmt_launcher reads them from the header at offset 0x18 (24) and clears
// the low byte, because that byte carries count<<4|seq rather than an address
// bit: both of our files have 0x21 and 0x22 there while pointing at two
// different RAM addresses. Offsets 25..27 are the real address bits.
//
// The address is not a CPU address the host writes to. The driver puts it into
// WMT_PATCH_P_ADDRESS_CMD[12..15] and the MCU interprets it in its own space.
func (p Patch) TargetAddress() [4]byte {
	var a [4]byte
	if len(p.Data) < PatchHeaderLen {
		return a
	}
	a[0] = 0
	if p.RawAddress {
		// Keep the low byte the header carries. It has always been masked to zero here, and the
		// masking is now suspect: patch 1_1 executes and calls 0xAE1AA, which is 0x22 bytes away
		// from where an unmasked 1_0 body would put the same code.
		a[0] = p.Data[24]
	}
	a[1] = p.Data[25]
	a[2] = p.Data[26]
	a[3] = p.Data[27]
	return a
}

// HwVer and SwVer are byte-swapped in the log the driver prints; keep the raw
// values here so callers can compare them with what the MCU reports.
func (p Patch) HwVer() uint16 { return le16(p.Data, 20) }
func (p Patch) SwVer() uint16 { return le16(p.Data, 22) }

// BuildTime is the ASCII date string at offset 0.
func (p Patch) BuildTime() string {
	n := 16
	if len(p.Data) < n {
		n = len(p.Data)
	}
	return strings.TrimRight(string(p.Data[:n]), "\x00\n")
}

func le16(b []byte, off int) uint16 {
	if len(b) < off+2 {
		return 0
	}
	return uint16(b[off]) | uint16(b[off+1])<<8
}

// LoadPatch reads one patch file.
func LoadPatch(path string) (Patch, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return Patch{}, err
	}
	if len(data) <= PatchHeaderLen {
		return Patch{}, fmt.Errorf("%s: %d bytes, shorter than the %d-byte header",
			path, len(data), PatchHeaderLen)
	}
	return Patch{Name: path, Data: data}, nil
}

// ---------------------------------------------------------------------------
// Device handles
// ---------------------------------------------------------------------------

type Device struct {
	f    *os.File
	path string
}

func Open(path string) (*Device, error) {
	f, err := os.OpenFile(path, os.O_RDWR, 0)
	if err != nil {
		return nil, err
	}
	return &Device{f: f, path: path}, nil
}

func (d *Device) Close() error { return d.f.Close() }

func (d *Device) ioctl(cmd uintptr, arg uintptr) (int, error) {
	r, _, errno := syscall.Syscall(syscall.SYS_IOCTL, d.f.Fd(), cmd, arg)
	if errno != 0 {
		return int(r), &os.PathError{Op: "ioctl", Path: d.path, Err: errno}
	}
	return int(r), nil
}

func (d *Device) ioctlPtr(cmd uintptr, p unsafe.Pointer) (int, error) {
	return d.ioctl(cmd, uintptr(p))
}

func (d *Device) ioctlInt(cmd uintptr, v int) (int, error) {
	return d.ioctl(cmd, uintptr(v))
}

// ---------------------------------------------------------------------------
// /dev/wmtdetect — the loader side
// ---------------------------------------------------------------------------

// DetectGetSOC returns the CONSYS chip id the driver read from 0x18070008.
// Stock wmt_loader issues this and expects 0x0788 for MT6771 + MT6631.
func (d *Device) DetectGetSOC() (int, error) {
	return d.ioctlInt(comboIOCTLGetSOCChpID, 0)
}

// DetectGetChipID is the "is there an external combo chip" query. On a SoC
// design there is none, so this is not the one the loader uses to pick the id.
func (d *Device) DetectGetChipID() (int, error) {
	return d.ioctlInt(comboIOCTLGetChipID, 0)
}

// DetectSetChipID records the id in the driver and picks the chip class
// (wmt_detect_set_chip_type: 0x6620/28/30/32 are "combo", anything else "soc").
// It must be called before module init, because the platform file chosen by the
// WMT core depends on it.
func (d *Device) DetectSetChipID(id int) error {
	_, err := d.ioctlInt(comboIOCTLSetChipID, id)
	return err
}

// DetectModuleInit runs the whole connectivity bring-up in built-in mode:
// do_connectivity_driver_init(chipID) -> common (WMT core), then BT, GPS, FM, WLAN.
// This is the step that creates /dev/stpwmt and registers the wlan driver.
// It is one-shot; a second call returns 0 immediately.
//
// chipID is not a formality. The argument reaches do_wlan_drv_init(), whose
// switch picks the driver generation: 0x6630/0x6797/0x6758/0x6759/0x6775/0x6771
// select gen3, and every other value falls into `default`, which calls
// mtk_wcn_wlan_gen4_init(). Passing 0 therefore starts the gen4 driver, which is
// not built for this board - the symptom is a silent no-op with no wlan0, and
// the only clue is "no impl. mtk_wcn_wlan_gen4_init" in the log.
func (d *Device) DetectModuleInit(chipID int) error {
	_, err := d.ioctlInt(comboIOCTLDoModuleInit, chipID)
	return err
}

// DetectModuleCleanup tears the detect module down (sdio_detect_exit). Stock
// wmt_loader calls it before DO_MODULE_INIT.
func (d *Device) DetectModuleCleanup(arg int) error {
	_, err := d.ioctlInt(comboIOCTLModuleClean, arg)
	return err
}

// DetectGetADIE returns the A-die chip id (MT6631 here). The loader reads it
// last, after module init, as a sanity check that the A-die answered.
func (d *Device) DetectGetADIE() (int, error) {
	return d.ioctlInt(comboIOCTLGetAdieChip, 0)
}

// ---------------------------------------------------------------------------
// /dev/stpwmt — the launcher side
// ---------------------------------------------------------------------------

// SetSTPMode configures the transport the WMT core will use. Without it
// gMtkWmtCtx.wmtHifConf.hifType stays at its zero value (WMT_HIF_UART) and
// func_on takes the UART path, which on this board has no transport at all.
func (d *Device) SetSTPMode(mode int) error {
	_, err := d.ioctlInt(wmtIOCTLSetSTPMode, mode)
	return err
}

// SetPatchNum declares how many patch files the launcher will supply.
// The driver rejects 0, more than MAX_PATCH_NUM (10), or a second call after it
// already has a count.
func (d *Device) SetPatchNum(n int) error {
	_, err := d.ioctlInt(wmtIOCTLSetPatchNum, n)
	return err
}

// SetPatchInfo hands one patch descriptor over. The driver counts calls and only
// publishes the whole array to the WMT core once it has seen pAtchNum of them,
// so every sequence 1..n must arrive exactly once.
func (d *Device) SetPatchInfo(info *PatchInfo) error {
	_, err := d.ioctlPtr(wmtIOCTLSetPatchInfo, unsafe.Pointer(info))
	return err
}

// QueryChipID asks the WMT core for the chip id it recorded.
func (d *Device) QueryChipID() (int, error) {
	return d.ioctlInt(wmtIOCTLQueryChipID, 0)
}

// ChipInfo reads one of the WMT core's identification words:
// 0 = chip id, 1 = hardware version, 2 = firmware version, 3 = IP version,
// 4 = chip type.
func (d *Device) ChipInfo(what int) (int, error) {
	return d.ioctlInt(wmtIOCTLGetChipInfo, what)
}

// EMIPhySize is the size of the CONSYS EMI window the driver reserved.
func (d *Device) EMIPhySize() (int, error) {
	return d.ioctlInt(wmtIOCTLGetEMIPhySize, 0)
}

// ---------------------------------------------------------------------------
// The command channel
//
// wmt_ctrl_ul_cmd() in the WMT core does not go through any ioctl: it sets a
// bit, stores a NUL-terminated ASCII command in gDevWmt.cCmd, wakes the
// /dev/stpwmt poll waiters, and blocks for 6 s on a completion. Userspace
// answers by reading the command and writing "ok" (or anything else for
// failure). This is exactly what stock wmt_launcher's poll/read/write loop does.
// ---------------------------------------------------------------------------

// pollTimeoutMs bounds one wait. The kernel only waits 6 s for an answer, so a
// waiter that sleeps far longer than that would miss the request entirely.
const pollTimeoutMs = 1000

// ReadCommand blocks until the driver posts a command, then returns it.
//
// read() here is NOT a blocking call: WMT_read() calls wmt_lib_get_cmd() and
// returns 0 bytes when nothing is pending. Waiting has to be done with poll(),
// which is the only entry point that hooks the command waitqueue
// (WMT_poll -> poll_wait on wmt_lib_get_cmd_event()->waitQueue). A plain
// blocking Read() on this device therefore returns immediately with n == 0, and
// a caller that only checked for EOF would spin at 100% CPU and never see a
// command.
//
// The wait is done in bounded slices so a signal or a dying driver surfaces as
// an error instead of an uninterruptible hang.
func (d *Device) ReadCommand() (string, error) {
	buf := make([]byte, 256)
	for {
		ready, err := d.waitReadable(pollTimeoutMs)
		if err != nil {
			return "", err
		}
		if !ready {
			continue // nothing yet; keep waiting
		}
		n, err := syscall.Read(int(d.f.Fd()), buf)
		if err != nil {
			if err == syscall.EINTR || err == syscall.EAGAIN {
				continue
			}
			return "", err
		}
		if n == 0 {
			// Spurious wakeup: the driver woke the queue but another reader
			// took the command, or the command was consumed by the timeout
			// path. Go back to waiting rather than reporting an empty command.
			continue
		}
		return strings.TrimRight(string(buf[:n]), "\x00"), nil
	}
}

// waitReadable polls the device for POLLIN. It returns ready=false on timeout.
func (d *Device) waitReadable(timeoutMs int) (bool, error) {
	fds := []pollFd{{Fd: int32(d.f.Fd()), Events: pollIn}}
	ts := syscall.Timespec{Sec: int64(timeoutMs / 1000), Nsec: int64(timeoutMs%1000) * 1e6}

	for {
		n, _, errno := syscall.Syscall6(syscall.SYS_PPOLL,
			uintptr(unsafe.Pointer(&fds[0])), 1,
			uintptr(unsafe.Pointer(&ts)), 0, 0, 0)
		if errno != 0 {
			if errno == syscall.EINTR {
				// ppoll does not update ts on EINTR; recompute it so a
				// signal cannot turn the timeout into an infinite wait.
				ts = syscall.Timespec{Sec: int64(timeoutMs / 1000), Nsec: int64(timeoutMs%1000) * 1e6}
				continue
			}
			return false, &os.PathError{Op: "ppoll", Path: d.path, Err: errno}
		}
		if n == 0 {
			return false, nil // timeout
		}
		if fds[0].Revents&(pollErr|pollHup|pollNval) != 0 {
			return false, &os.PathError{Op: "ppoll", Path: d.path,
				Err: fmt.Errorf("device reported revents 0x%x", fds[0].Revents)}
		}
		return fds[0].Revents&pollIn != 0, nil
	}
}

// pollFd mirrors struct pollfd. Layout is int32/int16/int16 on all Linux ABIs
// this tool targets.
type pollFd struct {
	Fd      int32
	Events  int16
	Revents int16
}

// poll event bits from <poll.h>.
const (
	pollIn   = 0x001
	pollErr  = 0x008
	pollHup  = 0x010
	pollNval = 0x020
)

// AnswerCommand replies to the command returned by ReadCommand.
// WMT_write treats a string that starts with "ok" (case-insensitive) as success
// and everything else as failure.
func (d *Device) AnswerCommand(ok bool) error {
	s := "ok"
	if !ok {
		s = "fail"
	}
	_, err := d.f.Write([]byte(s))
	return err
}

// ---------------------------------------------------------------------------
// /dev/wmtWifi — the function switch
// ---------------------------------------------------------------------------

// WiFiPower writes the single byte that turns the WiFi function on or off.
//
// wmt_cdev_wifi.c WIFI_write: local[0] == '1' calls mtk_wcn_wmt_func_on(
// WMTDRV_TYPE_WIFI); '0' calls func_off. Anything longer is still fine (the
// driver copies at most 19 bytes), but stock's own libwifi-hal and the earlier
// a3-wifi.service both write the single character.
//
// This call blocks for as long as the WMT bring-up takes: the driver holds a
// semaphore across the whole func_on, and func_on is where CONSYS powers on, the
// ROM patch is downloaded and the WLAN driver probes. Budget 60 s, not 1 s.
func WiFiPower(on bool) error {
	f, err := os.OpenFile("/dev/wmtWifi", os.O_WRONLY, 0)
	if err != nil {
		return err
	}
	defer f.Close()
	b := []byte{'0'}
	if on {
		b[0] = '1'
	}
	_, err = f.Write(b)
	return err
}

// NvramLen is the exact size the driver accepts:
//
//
//   [wlan]wlanNvramBufHandler: nvram image size mismatch: got 1026, driver needs 1024
//
// The driver's buffer is CFG_FILE_WIFI_REC_SIZE bytes = sizeof(WIFI_CFG_PARAM_STRUCT), which is
// EXTEND_NVRAM_SIZE = 1024 when CFG_SUPPORT_PCC is on. The file in the nvdata partition is two bytes
// longer than that - MTK's APCFG stores the record plus a trailing 2-byte marker - so it is trimmed
// to the record before the hand-off. Sending it whole is what produced -ENOTSUPP (524) on every
// bring-up, which left fgNvramAvailable at 0 and the driver on a random MAC with 2.4 GHz only.
const NvramLen = 1024

// nvramFileLen is the size the record has on disk (record + 2 trailing bytes).
const nvramFileLen = 1026

// WiFiNvram hands the per-device calibration blob to the WLAN driver.
//
// Contract section 6: this is the only way the data gets in. glLoadNvram() calls
// kalCfgDataRead16(), which reads g_aucNvram - the on-disk nvram_read() path is
// #if 0 in the vendor tree - and g_aucNvram is only filled by this write. Without
// it the driver logs "Nvram not available" and falls back to defaults: random
// MAC, no country code, default power table.
//
// Format: the 12-byte prefix "WR-BUF:NVRAM" followed by exactly 1026 bytes. It
// must happen after initWlan() registered the handler and before func_on, which
// is what doBringup() does.
func WiFiNvram(buf []byte) error {
	if len(buf) == nvramFileLen {
		buf = buf[:NvramLen]
	} else if len(buf) != NvramLen {
		return fmt.Errorf("nvram image must be %d bytes (or %d on disk), got %d",
			NvramLen, nvramFileLen, len(buf))
	}
	f, err := os.OpenFile("/dev/wmtWifi", os.O_WRONLY, 0)
	if err != nil {
		return err
	}
	defer f.Close()
	msg := make([]byte, 0, 12+NvramLen)
	msg = append(msg, "WR-BUF:NVRAM"...)
	msg = append(msg, buf...)
	_, err = f.Write(msg)
	return err
}

// ---------------------------------------------------------------------------
// Patch set discovery
// ---------------------------------------------------------------------------

// LoadPatchSet finds the ROMv4 patch files in dir, checks that they describe a
// consistent set (every file agrees on the count, and the sequence nibbles cover
// 1..count exactly once), and returns them ordered by sequence.
//
// The driver itself never validates this: wmt_ctrl_get_patch_info() indexes
// pWmtPatchInfo[seq-1] with whatever the launcher declared, so a wrong count or a
// duplicated sequence corrupts the download rather than failing it.
func LoadPatchSet(dir string) ([]Patch, error) {
	matches, err := filepath.Glob(filepath.Join(dir, "ROMv4*patch*.bin"))
	if err != nil {
		return nil, err
	}
	if len(matches) == 0 {
		if matches, err = filepath.Glob(filepath.Join(dir, "*_hdr.bin")); err != nil {
			return nil, err
		}
	}
	if len(matches) == 0 {
		return nil, fmt.Errorf("no ROMv4*_hdr.bin in %s", dir)
	}
	sort.Strings(matches)

	out := make([]Patch, 0, len(matches))
	for _, m := range matches {
		p, err := LoadPatch(m)
		if err != nil {
			return nil, err
		}
		if p.Count() == 0 || p.Seq() == 0 {
			return nil, fmt.Errorf("%s: header byte 24 = 0x%02x (count %d, seq %d)",
				m, p.HeaderByte24(), p.Count(), p.Seq())
		}
		out = append(out, p)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Seq() < out[j].Seq() })
	n := out[0].Count()
	if n != len(out) {
		return nil, fmt.Errorf("files declare %d patches but %d were found", n, len(out))
	}
	for i, p := range out {
		if p.Seq() != i+1 || p.Count() != n {
			return nil, fmt.Errorf("%s declares seq %d of %d, expected %d of %d",
				filepath.Base(p.Name), p.Seq(), p.Count(), i+1, n)
		}
	}

	// A3WCN_PATCH_ONLY=<substring> declares only the matching patch to the driver.
	//
	// Diagnostic: the firmware fault points at patch 1_0 (prefetch abort EVA=0xAE1AA, LR=0x9D954, both
	// inside 1_0 load range 0x98000..0xD1F48) while 1_1 is demonstrably placed correctly (its body is
	// byte-identical to the file at AP EMI+0x78000). Downloading one at a time shows which of the two
	// the firmware actually needs and whether the crash follows the image or stays with the missing one.
	if pat := os.Getenv("A3WCN_PATCH_ONLY"); pat != "" {
		var keep []Patch
		for _, p := range out {
			if strings.Contains(filepath.Base(p.Name), pat) {
				keep = append(keep, p)
			}
		}
		if len(keep) == 1 {
			out = keep
		}
	}

	if os.Getenv("A3WCN_PATCH_ORDER") == "reverse" {
		// Deliberately applied after the sequence validation above, which requires element i to
		// declare seq i+1. The files declare 1_1 as seq 1 and 1_0 as seq 2; this switch hands the
		// driver the opposite order so a firmware that applies each patch on arrival sees the
		// code it calls into. Set by the A3 firmware fault: prefetch abort at EVA=0xAE1AA (inside
		// the 1_0 range) with LP=0xF00B497C (inside 1_1).
		for i, j := 0, len(out)-1; i < j; i, j = i+1, j-1 {
			out[i], out[j] = out[j], out[i]
		}
	}
	return out, nil
}

// SetLauncherKill tells the WMT core that this userspace process may be killed
// without closing STP cleanly (wmt_dev.c:1094). arg 1 sets stp_wmt_last_close=1.
// Stock wmt_launcher issues it unconditionally at start-up; without it a launcher
// that dies mid-bring-up leaves the core waiting on an STP close that never comes.
func (d *Device) SetLauncherKill() error {
	_, err := d.ioctlInt(wmtIOCTLSetLauncherKill, 1)
	return err
}

// SetWMTCfgName names the WMT configuration file. On a SoC the driver already
// defaults to WMT_SOC.cfg (wmt_conf.c:608), so this is a confirmation.
func (d *Device) SetWMTCfgName(name string) error {
	buf := make([]byte, 256)
	copy(buf, name)
	_, err := d.ioctlPtr(wmtIOCTLWMTCfgName, unsafe.Pointer(&buf[0]))
	return err
}

// SetPatchName names the patch file the driver should fall back to. On the
// RAM-patch path the per-patch names come from SetPatchInfo instead, so this is
// only a default; wmt_launcher passes its config name here, not a patch name.
func (d *Device) SetPatchName(name string) error {
	buf := make([]byte, 256)
	copy(buf, name)
	_, err := d.ioctlPtr(wmtIOCTLSetPatchName, unsafe.Pointer(&buf[0]))
	return err
}

// ChipInfo argument selectors.
//
// These are POSITIONAL INDICES, not the WMTCHIN_* enum values. The driver
// (wmt_dev.c:1070) maps them by hand:
//
//	0 -> WMTCHIN_CHIPID
//	1 -> WMTCHIN_HWVER
//	2 -> WMTCHIN_FWVER        <-- note: MAPPINGHWVER is skipped
//	3 -> WMTCHIN_IPVER
//	4 -> wmt_detect_get_chip_type()  (a class, not an id)
//
// Because the enum has MAPPINGHWVER at 2, FWVER is enum value 3 but argument 2.
// Passing the enum value reads the IP version instead and silently returns a
// plausible-looking number.
const (
	ChipInfoChipID = 0
	ChipInfoHwVer  = 1
	ChipInfoFwVer  = 2
	ChipInfoIpVer  = 3
	ChipInfoClass  = 4
)

// ChipIDMT6771 is PLATFORM_SOC_CHIP for this platform
// (platform/include/mt6771.h). It is what COMBO_IOCTL_GET_SOC_CHIP_ID returns
// and what do_wlan_drv_init() matches to pick the gen3 driver.
//
// It is NOT 0x0788: that is the runtime value polling_consys_chipid() reads from
// CONSYS register 0x18070008, and it never appears on this interface.
const ChipIDMT6771 = 0x6771

