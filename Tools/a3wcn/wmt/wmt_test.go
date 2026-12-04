package wmt

import (
	"os"
	"path/filepath"
	"testing"
	"unsafe"
)

// The numbers below are the C expansion of the vendor macros on arm64, computed
// from <asm-generic/ioctl.h>. If a constant in wmt.go drifts, this test is what
// catches it: a wrong number means the driver falls into `default` and silently
// returns 0, which looks like success.
func TestIoctlNumbers(t *testing.T) {
	cases := []struct {
		name string
		got  uintptr
		want uintptr
	}{
		// wmt_detect.h, magic 'w' (0x77)
		{"COMBO_IOCTL_GET_CHIP_ID", comboIOCTLGetChipID, 0x80047700},
		{"COMBO_IOCTL_SET_CHIP_ID", comboIOCTLSetChipID, 0x40047701},
		{"COMBO_IOCTL_GET_SOC_CHIP_ID", comboIOCTLGetSOCChpID, 0x80047703},
		{"COMBO_IOCTL_DO_MODULE_INIT", comboIOCTLDoModuleInit, 0x80047704},
		{"COMBO_IOCTL_MODULE_CLEANUP", comboIOCTLModuleClean, 0x80047705},
		{"COMBO_IOCTL_GET_ADIE_CHIP_ID", comboIOCTLGetAdieChip, 0x80047709},

		// wmt_dev.c, magic 0xa0
		{"WMT_IOCTL_SET_STP_MODE", wmtIOCTLSetSTPMode, 0x4004a005},
		{"WMT_IOCTL_SET_PATCH_NUM", wmtIOCTLSetPatchNum, 0x4004a00e},
		{"WMT_IOCTL_SET_PATCH_INFO", wmtIOCTLSetPatchInfo, 0x4008a00f},
		{"WMT_IOCTL_GET_CHIP_INFO", wmtIOCTLGetChipInfo, 0x8004a00c},
		{"WMT_IOCTL_WMT_QUERY_CHIPID", wmtIOCTLQueryChipID, 0x8004a016},
		{"WMT_IOCTL_SET_ROM_PATCH_INFO", wmtIOCTLSetROMPatchIn, 0x4008a01f},
		{"WMT_IOCTL_GET_EMI_PHY_SIZE", wmtIOCTLGetEMIPhySize, 0x8004a021},
		{"WMT_IOCTL_SET_PATCH_NAME", wmtIOCTLSetPatchName, 0x4008a004},
		{"WMT_IOCTL_SET_LAUNCHER_KILL", wmtIOCTLSetLauncherKill, 0x4004a00d},
		{"WMT_IOCTL_WMT_CFG_NAME", wmtIOCTLWMTCfgName, 0xc008a015},
	}
	for _, c := range cases {
		if c.got != c.want {
			t.Errorf("%s = 0x%08x, want 0x%08x", c.name, c.got, c.want)
		}
	}
}

// STP mode is (FM << 4) | transport. Getting this wrong makes the WMT core take
// the UART path, which has no transport on this board.
func TestSTPModeValue(t *testing.T) {
	if STPModeValue != 0x23 {
		t.Fatalf("STPModeValue = 0x%02x, want 0x23 (WMT_FM_COMM<<4 | STP_BTIF_FULL)", STPModeValue)
	}
}

// WMT_PATCH_INFO is copied wholesale out of userspace, so its size and field
// offsets are part of the ABI. 4 + 4 + 256 = 264 with no padding.
func TestPatchInfoLayout(t *testing.T) {
	if got := int(unsafe.Sizeof(PatchInfo{})); got != 264 {
		t.Fatalf("sizeof(WMT_PATCH_INFO) = %d, want 264", got)
	}
	if off := unsafe.Offsetof(PatchInfo{}.Address); off != 4 {
		t.Errorf("Address offset = %d, want 4", off)
	}
	if off := unsafe.Offsetof(PatchInfo{}.PatchName); off != 8 {
		t.Errorf("PatchName offset = %d, want 8", off)
	}
	if got := int(unsafe.Sizeof(RomPatchInfo{})); got != 264 {
		t.Errorf("sizeof(wmt_rom_patch_info) = %d, want 264", got)
	}
}

// stockPatch describes one file exactly as the bytes in the vendor partition
// have it. Nothing here is taken from a document or from a previous note: every
// value is what the file contains.
type stockPatch struct {
	name     string
	size     int
	seq      int
	count    int
	byte24   byte
	address  [4]byte // low byte cleared by the launcher
	hwVer    uint16  // raw, as stored
	swVer    uint16  // raw, as stored
	firstW32 uint32  // first word of the body at the vendor's 28-byte header
}

var stockPatches = []stockPatch{
	{
		// Downloaded first: its own header says seq 1 of 2, even though the
		// filename ends in 1_1. The driver orders by the sequence nibble, not by
		// the name, so file order in the directory does not matter.
		name: "ROMv4_be_patch_1_1_hdr.bin", size: 314122,
		seq: 1, count: 2, byte24: 0x21,
		address: [4]byte{0x00, 0x80, 0x07, 0xf0}, // -> 0xf0078000
		hwVer:   0x008a, swVer: 0x008a,
		firstW32: 0x000081cc,
	},
	{
		name: "ROMv4_be_patch_1_0_hdr.bin", size: 229334,
		seq: 2, count: 2, byte24: 0x22,
		address: [4]byte{0x00, 0x80, 0x09, 0x00}, // -> 0x00098000
		hwVer:   0x008a, swVer: 0x008a,
		firstW32: 0xffffed94,
	},
}

func loadStock(t *testing.T) []Patch {
	t.Helper()
	dir := os.Getenv("A3_FIRMWARE")
	if dir == "" {
		t.Skip("set A3_FIRMWARE to the directory holding ROMv4_be_patch_*.bin")
	}
	patches, err := LoadPatchSet(dir)
	if err != nil {
		t.Fatalf("LoadPatchSet: %v", err)
	}
	return patches
}

func TestStockPatches(t *testing.T) {
	patches := loadStock(t)
	if len(patches) != len(stockPatches) {
		t.Fatalf("got %d patches, want %d", len(patches), len(stockPatches))
	}
	for i, w := range stockPatches {
		p := patches[i]
		if got := filepath.Base(p.Name); got != w.name {
			t.Errorf("patch %d: %q, want %q (order must follow the sequence nibble)", i, got, w.name)
		}
		if len(p.Data) != w.size {
			t.Errorf("%s: %d bytes, want %d", w.name, len(p.Data), w.size)
		}
		if p.Seq() != w.seq || p.Count() != w.count {
			t.Errorf("%s: seq %d of %d, want %d of %d", w.name, p.Seq(), p.Count(), w.seq, w.count)
		}
		if p.HeaderByte24() != w.byte24 {
			t.Errorf("%s: header byte 24 = 0x%02x, want 0x%02x", w.name, p.HeaderByte24(), w.byte24)
		}
		if got := p.TargetAddress(); got != w.address {
			t.Errorf("%s: target %02x %02x %02x %02x, want %02x %02x %02x %02x",
				w.name, got[0], got[1], got[2], got[3],
				w.address[0], w.address[1], w.address[2], w.address[3])
		}
		if got := p.HwVer(); got != w.hwVer {
			t.Errorf("%s: HVer 0x%04x, want 0x%04x", w.name, got, w.hwVer)
		}
		if got := p.SwVer(); got != w.swVer {
			t.Errorf("%s: SVer 0x%04x, want 0x%04x", w.name, got, w.swVer)
		}
		body := p.Body()
		if len(body) != w.size-PatchHeaderLen {
			t.Fatalf("%s: body %d bytes, want %d", w.name, len(body), w.size-PatchHeaderLen)
		}
		if got := uint32(body[0]) | uint32(body[1])<<8 | uint32(body[2])<<16 | uint32(body[3])<<24; got != w.firstW32 {
			t.Errorf("%s: first body word 0x%08x, want 0x%08x", w.name, got, w.firstW32)
		}
	}
}

// The low byte of the target address is not an address bit: it is the same
// count<<4|seq byte, which is why the launcher clears it. Both files have
// different values there (0x21, 0x22) while pointing at different RAM addresses,
// so treating it as an address bit would corrupt both.
func TestAddressLowByteIsSequenceTag(t *testing.T) {
	patches := loadStock(t)
	seen := map[byte]bool{}
	for _, p := range patches {
		raw := p.Data[24]
		seen[raw] = true
		if p.TargetAddress()[0] != 0 {
			t.Errorf("%s: target low byte 0x%02x, must be 0", p.Name, p.TargetAddress()[0])
		}
		if raw != byte(p.Count()<<4|p.Seq()) {
			t.Errorf("%s: byte24 0x%02x != count<<4|seq 0x%02x", p.Name, raw, p.Count()<<4|p.Seq())
		}
		if p.Data[25] != p.TargetAddress()[1] || p.Data[27] != p.TargetAddress()[3] {
			t.Errorf("%s: address bytes 25..27 not copied verbatim", p.Name)
		}
	}
	if len(seen) < 2 {
		t.Errorf("both files share byte 24; the low-byte argument rests on them differing")
	}
}

// This pins the finding that the lab notes got wrong, so it cannot regress into
// another round of strip experiments.
//
// The vendor driver for CONSYS_6771 takes the "normal patch" path: the MT6771
// platform file sets OPT_NORMAL_PATCH_DWN_2 and does not set OPT_PATCH_CHECKSUM,
// and mtk_wcn_soc_patch_dwn() subtracts exactly sizeof(WMT_PATCH) = 28 and no
// more. The recorded reference value 0x60500096 does not sit at offset 28 of
// either file; it sits at offset 50 of 1_1. So a 50-byte strip cannot be
// "matching the reference first body word" - it is 22 bytes past the body start.
func TestStripIs28Not50(t *testing.T) {
	patches := loadStock(t)
	for _, p := range patches {
		if p.Data[28] == 0x96 && p.Data[29] == 0x00 && p.Data[50] == 0x96 && p.Data[51] == 0x00 {
			t.Logf("%s: 0x60500096 appears at offset 50, and offset 28 is 0x%08x",
				filepath.Base(p.Name), p.Body()[0])
		}
	}
	// The value the notes call "the reference first body word".
	const referenceFirstWord = 0x60500096
	var p1 Patch
	for _, p := range patches {
		if filepath.Base(p.Name) == "ROMv4_be_patch_1_1_hdr.bin" {
			p1 = p
		}
	}
	if p1.Data == nil {
		t.Skip("1_1 not present")
	}
	at28 := le32(p1.Data, 28)
	at50 := le32(p1.Data, 50)
	if at28 == referenceFirstWord {
		t.Fatalf("0x%08x really is at offset 28; the 28-byte header conclusion is wrong", referenceFirstWord)
	}
	if at50 != referenceFirstWord {
		t.Fatalf("0x%08x is not at offset 50 either (found 0x%08x); the note's numbers do not reproduce",
			referenceFirstWord, at50)
	}
	t.Logf("0x%08x is at file offset 50, i.e. 22 bytes past the 28-byte body start (0x%08x)", at50, at28)
}

func le32(b []byte, off int) uint32 {
	if len(b) < off+4 {
		return 0
	}
	return uint32(b[off]) | uint32(b[off+1])<<8 | uint32(b[off+2])<<16 | uint32(b[off+3])<<24
}

// Two values that are easy to conflate, and getting them wrong costs a whole
// bring-up round:
//
//	PLATFORM_SOC_CHIP (compile-time, platform/include/mt6771.h) = 0x6771
//	  -> what COMBO_IOCTL_GET_SOC_CHIP_ID returns, and what do_wlan_drv_init()
//	     matches to select the gen3 driver.
//	0x0788 -> what polling_consys_chipid() reads from CONSYS 0x18070008.
//	     It never comes out of any ioctl on /dev/wmtdetect.
func TestChipIDValuesAreDistinct(t *testing.T) {
	const platformSOC = 0x6771
	const runtimeReg = 0x0788
	if platformSOC == runtimeReg {
		t.Fatal("the two chip id values are the same; the distinction does not exist")
	}
	if platformSOC != ChipIDMT6771 {
		t.Errorf("ChipIDMT6771 = 0x%04x, want 0x%04x (PLATFORM_SOC_CHIP)", ChipIDMT6771, platformSOC)
	}
}

// do_wlan_drv_init() switches on the chip id passed to DO_MODULE_INIT. Only the
// listed ids reach the gen3 driver; anything else falls into default, which
// calls mtk_wcn_wlan_gen4_init(). Passing 0 - the natural "no argument" value -
// therefore selects a driver this board does not build.
func TestModuleInitArgMustSelectGen3(t *testing.T) {
	gen3 := []int{0x6630, 0x6797, 0x6758, 0x6759, 0x6775, 0x6771}
	found := false
	for _, id := range gen3 {
		if id == ChipIDMT6771 {
			found = true
		}
	}
	if !found {
		t.Fatalf("0x%04x is not in the gen3 list %x; DO_MODULE_INIT would pick gen4", ChipIDMT6771, gen3)
	}
	for _, id := range gen3 {
		if id == 0 {
			t.Fatal("0 is in the gen3 list; the bug this guards against cannot happen")
		}
	}
}

// MODULE_CLEANUP is nr 5. nr 8 is DO_SDIO_AUDOK, which does something else
// entirely - calling it by mistake runs an SDIO autok instead of tearing the
// detect module down.
func TestModuleCleanupIsNotSdioAudok(t *testing.T) {
	if comboIOCTLModuleClean == comboIOCTLDoSdioAudok {
		t.Fatal("MODULE_CLEANUP and DO_SDIO_AUDOK share a number")
	}
	if comboIOCTLModuleClean != 0x80047705 {
		t.Errorf("MODULE_CLEANUP = 0x%08x, want 0x80047705 (nr 5)", comboIOCTLModuleClean)
	}
	if comboIOCTLDoSdioAudok != 0x80047708 {
		t.Errorf("DO_SDIO_AUDOK = 0x%08x, want 0x80047708 (nr 8)", comboIOCTLDoSdioAudok)
	}
}

// GET_CHIP_INFO takes a positional index, and the driver's mapping skips
// WMTCHIN_MAPPINGHWVER. The enum therefore disagrees with the argument:
// WMTCHIN_FWVER is 3, but you must pass 2 to read the firmware version.
// Passing the enum value reads IPVER and returns a plausible wrong number,
// which is worse than an error.
func TestChipInfoArgsAreIndices(t *testing.T) {
	const (
		enumChipID       = 0
		enumHwVer        = 1
		enumMappingHwVer = 2
		enumFwVer        = 3
		enumIpVer        = 4
	)
	if ChipInfoFwVer == enumFwVer {
		t.Fatal("ChipInfoFwVer equals the enum value; the driver's index mapping is not being modelled")
	}
	if ChipInfoFwVer != 2 {
		t.Errorf("ChipInfoFwVer = %d, want 2 (driver index)", ChipInfoFwVer)
	}
	if ChipInfoIpVer != 3 {
		t.Errorf("ChipInfoIpVer = %d, want 3 (driver index)", ChipInfoIpVer)
	}
	if ChipInfoHwVer != enumHwVer || ChipInfoChipID != enumChipID {
		t.Error("indices below MAPPINGHWVER coincide with the enum and must match")
	}
	_ = enumMappingHwVer
	_ = enumIpVer
}
