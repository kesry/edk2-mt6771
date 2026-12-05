// Command a3wcn is the userspace half of the MT6771 CONSYS bring-up: it does the
// job of stock wmt_loader + wmt_launcher + wlan_assistant, but as one static
// binary with real logging, so it runs on Debian/glibc instead of needing the
// Android bionic linker and vendor .so files.
//
// Subcommands:
//
//	a3wcn load     wmt_loader's job: chip id, then module init
//	a3wcn serve    wmt_launcher's job: STP mode, then answer "srh_patch"
//	a3wcn on       turn the WiFi function on (writes /dev/wmtWifi)
//	a3wcn off      turn it off
//	a3wcn status   dump what the kernel reports
//	a3wcn patches  parse the ROMv4 patch files and print what will be sent
//	a3wcn bringup  load + serve (background) + on, the whole sequence
package main

import (
	"flag"
	"fmt"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"time"

	"a3wcn/wmt"
)

const (
	devDetect = "/dev/wmtdetect"
	devSTPWMT = "/dev/stpwmt"
	devWiFi   = "/dev/wmtWifi"

	// chipIDMT6771 is PLATFORM_SOC_CHIP for this platform. See wmt.ChipIDMT6771.
	chipIDMT6771 = wmt.ChipIDMT6771
)

var (
	flagFirmware = flag.String("f", "/lib/firmware", "directory holding the ROMv4 patch files")
	flagChipID   = flag.Int("c", 0, "override the detected CONSYS chip id (0 = read from the driver)")
	flagServe    = flag.Bool("s", true, "bringup: keep answering driver commands after power-on")
	flagNvram    = flag.String("n", "/lib/firmware/APRDEB_WIFI", "NVRAM image (1026 bytes) written before power-on; empty to skip")
	flagTimeout  = flag.Duration("t", 90*time.Second, "how long to wait for each blocking step")
)

func main() {
	log.SetFlags(log.Ltime | log.Lmicroseconds)
	log.SetPrefix("a3wcn: ")

	if len(os.Args) < 2 {
		usage()
	}
	cmd := os.Args[1]
	flag.CommandLine.Parse(os.Args[2:])

	var err error
	switch cmd {
	case "load":
		err = doLoad()
	case "serve":
		err = doServe()
	case "on":
		err = doPower(true)
	case "off":
		err = doPower(false)
	case "status":
		err = doStatus()
	case "patches":
		err = doPatches()
	case "nvram":
		err = doNvram()
	case "bringup":
		err = doBringup()
	case "-h", "--help", "help":
		usage()
	default:
		usage()
	}
	if err != nil {
		log.Fatalf("%v", err)
	}
}

func usage() {
	fmt.Fprintf(os.Stderr, `a3wcn — MT6771 CONSYS userspace (wmt_loader + wmt_launcher + wlan_assistant)

  load      read the CONSYS chip id, then run the connectivity module init
  serve     set the STP transport mode, then answer "srh_patch" from the kernel
  nvram     hand the 1026-byte NVRAM image to the driver (before power-on)
  on|off    write /dev/wmtWifi to switch the WiFi function
  status    print chip id, EMI size and the state of the three device nodes
  patches   parse and print the ROMv4 patch descriptors that will be handed over
  bringup   load, then serve in the background, then power on

flags: -f <firmware dir> (default /lib/firmware)  -c <chip id>  -t <timeout>
`)
	os.Exit(2)
}

// ---------------------------------------------------------------------------
// load: what wmt_loader does
// ---------------------------------------------------------------------------

func doLoad() error {
	d, err := openWithTimeout(devDetect)
	if err != nil {
		return fmt.Errorf("%s: %w (is the wmt_drv module loaded?)", devDetect, err)
	}
	defer d.Close()

	// Stock order: ask for the SoC chip id, verify it, tell it back, then run
	// module init. The id must be set before init because both the WMT core's
	// platform file and the WLAN driver generation are chosen from it.
	//
	// Two different numbers are involved and mixing them up is easy:
	//   COMBO_IOCTL_GET_SOC_CHIP_ID returns PLATFORM_SOC_CHIP, a compile-time
	//   constant from platform/include/mt6771.h -> 0x6771.
	//   0x0788 is the runtime value read back from CONSYS register 0x18070008 by
	//   polling_consys_chipid(); it never comes out of this ioctl.
	// The value that matters downstream is 0x6771: do_wlan_drv_init() matches it
	// in its gen3 case list, and anything else falls through to gen4.
	id := *flagChipID
	if id == 0 {
		got, err := d.DetectGetSOC()
		if err != nil {
			return fmt.Errorf("COMBO_IOCTL_GET_SOC_CHIP_ID: %w", err)
		}
		if got <= 0 {
			return fmt.Errorf("COMBO_IOCTL_GET_SOC_CHIP_ID returned 0x%x: CONSYS is not powered or not probed", got)
		}
		id = got
	}
	log.Printf("CONSYS platform chip id 0x%04x", id)
	if id != chipIDMT6771 {
		log.Printf("warning: expected 0x%04x (PLATFORM_SOC_CHIP for MT6771); 0x0788 is the runtime register value and is not what this ioctl returns", chipIDMT6771)
	}

	if err := d.DetectSetChipID(id); err != nil {
		return fmt.Errorf("COMBO_IOCTL_SET_CHIP_ID: %w", err)
	}
	log.Printf("chip id recorded in the driver")

	// Stock wmt_loader tears the detect module down before re-initialising it.
	// It is not required on a cold boot, but it is what makes a second run of
	// this tool after a failed bring-up behave like a fresh one.
	if err := d.DetectModuleCleanup(id); err != nil {
		log.Printf("module cleanup: %v (continuing)", err)
	}

	// The chip id argument selects the WLAN driver generation inside
	// do_wlan_drv_init(); 0 would fall through to gen4, which this board does
	// not build. Pass the id we just read.
	start := time.Now()
	if err := d.DetectModuleInit(id); err != nil {
		return fmt.Errorf("COMBO_IOCTL_DO_MODULE_INIT: %w", err)
	}
	log.Printf("module init done in %s", time.Since(start).Round(time.Millisecond))

	for _, p := range []string{devSTPWMT, devWiFi} {
		if _, err := os.Stat(p); err != nil {
			return fmt.Errorf("%s did not appear after module init: %w", p, err)
		}
		log.Printf("%s present", p)
	}

	// The loader reads the A-die id last as a liveness check.
	if adie, err := d.DetectGetADIE(); err == nil {
		log.Printf("A-die chip id 0x%04x", adie)
	} else {
		log.Printf("A-die chip id: %v", err)
	}
	return nil
}

// ---------------------------------------------------------------------------
// serve: what wmt_launcher does
// ---------------------------------------------------------------------------

func doServe() error {
	d, err := openWithTimeout(devSTPWMT)
	if err != nil {
		return fmt.Errorf("%s: %w (run 'a3wcn load' first)", devSTPWMT, err)
	}
	defer d.Close()

	// Stock wmt_launcher always sets the transport before it serves anything.
	// Leaving hifType at 0 means UART, and this board has no UART transport.
	if err := d.SetSTPMode(wmt.STPModeValue); err != nil {
		return fmt.Errorf("WMT_IOCTL_SET_STP_MODE(0x%02x): %w", wmt.STPModeValue, err)
	}
	log.Printf("STP mode 0x%02x (BTIF full, FM over common interface)", wmt.STPModeValue)

	// Tell the driver that this process can die without being able to close the
	// STP cleanly. wmt_dev.c:1094 sets stp_wmt_last_close=1, which stops the WMT
	// core from treating a dead launcher's leftover STP state as a fault.
	if err := d.SetLauncherKill(); err != nil {
		log.Printf("WMT_IOCTL_SET_LAUNCHER_KILL: %v (continuing)", err)
	}

	// wmt_launcher also names the WMT config file it wants the driver to use.
	// On a SoC the driver picks WMT_SOC.cfg by itself (wmt_conf.c:608), so this
	// is only a confirmation - but doing it keeps the log honest about which
	// file the bring-up expects.
	if err := d.SetWMTCfgName("WMT_SOC.cfg"); err != nil {
		log.Printf("WMT_IOCTL_WMT_CFG_NAME: %v (continuing)", err)
	}

	patches, err := wmt.LoadPatchSet(*flagFirmware)
	if err != nil {
		// Not fatal: the driver only asks for patches at power-on, and a missing
		// set is a fact the log should show rather than a reason to exit.
		log.Printf("patch set not usable: %v", err)
	} else {
		for _, p := range patches {
			log.Printf("patch %d/%d %s: %s, HVer 0x%04x SVer 0x%04x, %d bytes body, addr %x %x %x %x",
				p.Seq(), p.Count(), filepath.Base(p.Name), p.BuildTime(),
				p.HwVer(), p.SwVer(), len(p.Body()),
				p.TargetAddress()[0], p.TargetAddress()[1],
				p.TargetAddress()[2], p.TargetAddress()[3])
		}
		// The WMT core reports the firmware version it is running; the patch
		// files carry the version they were built for. A mismatch is not fatal
		// here (the kernel does not check it on this path), but it is the one
		// signal that says "these patches are for a different firmware".
		checkPatchFwVer(d, patches)
	}

	log.Printf("waiting for driver commands on %s", devSTPWMT)
	for {
		cmd, err := d.ReadCommand()
		if err != nil {
			if err == syscall.EINTR {
				continue
			}
			return fmt.Errorf("read command: %w", err)
		}
		if cmd == "" {
			continue
		}
		log.Printf("driver asks: %q", cmd)

		var ok bool
		switch cmd {
		case "srh_patch":
			// The MT6771 core issues only this one. srh_rom_patch, open_stp,
			// close_stp and baud_* belong to ROM-patch parts and to UART.
			ok = servePatch(d, patches)
		case "update_patch_version":
			// The driver only wants a yes/no here; it reads the version itself.
			log.Printf("  (patch version reporting, nothing to supply)")
			ok = true
		default:
			log.Printf("  unknown request, answering failure so the driver does not hang")
			ok = false
		}
		if err := d.AnswerCommand(ok); err != nil {
			return fmt.Errorf("answer %q: %w", cmd, err)
		}
	}
}

// servePatch fills the driver's patch table. The order of the three steps is the
// contract: declare the count, then push every descriptor, then let the driver
// release the blocked power-on.
func servePatch(d *wmt.Device, patches []wmt.Patch) bool {
	if len(patches) == 0 {
		log.Printf("  no patches available, refusing")
		return false
	}
	if err := d.SetPatchNum(len(patches)); err != nil {
		log.Printf("  WMT_IOCTL_SET_PATCH_NUM(%d): %v", len(patches), err)
		return false
	}
	// Hands the two patches each other address; this is now the default.
	//
	// Diagnostic for the placement question. Measured on the device: a prefetch abort (ITYPE=3) at
	// EVA=0xAE1AA, called from LP=0xF00B497C. 0xAE1AA is inside patch 1_0 declared range
	// (0x98000..0xD1F48) and 0xF00B497C is inside patch 1_1 (0xf0078000+). With only 1_1 the core
	// does not fault at all and stays in ROM (cpupcr 0x19DE); with only 1_0 it ends at 0xF5C813F0,
	// which is neither ROM nor either image. So the fault needs both images, and it happens when 1_1
	// calls into the range that 1_0 was declared to occupy but that the core evidently cannot fetch
	// from - the two declared addresses may be paired with the wrong image.
	// Exchange is opt-in, not the default. Swapped looked better at first (no prefetch abort, no
	// set_chipid failure) but the core is then dead: every RX times out with cpupcr reading 0,
	// whereas the declared pairing at least leaves it executing inside the patch image
	// (0xF00B1C3E). 314 KB of patch 1_1 also does not fit sensibly in the low region, so the
	// declared pairing is kept.
	swapAddr := os.Getenv("A3WCN_PATCH_SWAP_ADDR") == "1"
	for i := range patches {
		if swapAddr && len(patches) == 2 {
			a := patches[(i+1)%2].TargetAddress()
			patches[i].AddrOverride = &a
		}
	}

	for _, p := range patches {
		// With a single patch the download sequence must be 1: the driver indexes
		// pWmtPatchInfo[seq-1] and loops 0..count-1, so declaring 1_0 (which calls itself seq 2 of 2)
		// as the only patch would have the driver read an entry that was never filled.
		seq := p.Seq()
		if len(patches) == 1 {
			seq = 1
		}
		p.RawAddress = os.Getenv("A3WCN_PATCH_RAW_ADDR") == "1"
		addr := p.TargetAddress()
		if p.AddrOverride != nil {
			addr = *p.AddrOverride
		}
		info := wmt.PatchInfo{
			DownloadSeq: uint32(seq),
			Address:     addr,
		}
		copy(info.PatchName[:], filepath.Base(p.Name))
		if err := d.SetPatchInfo(&info); err != nil {
			log.Printf("  WMT_IOCTL_SET_PATCH_INFO(seq %d): %v", p.Seq(), err)
			return false
		}
		log.Printf("  patch seq %d -> %s @ %x %x %x %x",
			seq, filepath.Base(p.Name),
			info.Address[0], info.Address[1], info.Address[2], info.Address[3])
	}
	return true
}

// loadPatches finds the ROMv4 files, checks that they describe a consistent set,
// and returns them ordered by their own sequence nibble.
// ---------------------------------------------------------------------------
// power
// ---------------------------------------------------------------------------

// doPower switches the WiFi function through /dev/wmtWifi.
//
// Powering on is retried here rather than in the driver, and deliberately so. The kernel log shows that
// when the attempt fails, WMT and the WLAN driver perform their own whole-chip reset and re-initialise the
// chip afterwards ("whole chip reset end!" ~3 s later, patches re-downloaded, sw_init re-run). That reset
// only starts once the request has already failed, so retrying inside the kernel simply re-probes the
// state that just failed - and worse, it holds the WMT worker for the length of the poll window, which is
// what produces "opId(32) completion timeout" and tears the power-on down mid-flight.
//
// Waiting here instead means every retry starts after the chip has genuinely been reset and re-initialised,
// which is exactly the condition under which a probe succeeds (it was the observation that an attempt made
// a while after a failure works).
func doPower(on bool) error {
	const attempts = 3
	const settle = 5 * time.Second

	var lastErr error
	for i := 1; i <= attempts; i++ {
		start := time.Now()
		lastErr = wmt.WiFiPower(on)
		if lastErr == nil {
			log.Printf("WiFi function %s, call took %s", onOff(on), time.Since(start).Round(time.Millisecond))
			return nil
		}
		if !on || i == attempts {
			break
		}
		log.Printf("WiFi on failed (%v); waiting %s for the chip reset to complete, then retrying (%d/%d)",
			lastErr, settle, i+1, attempts)
		time.Sleep(settle)
	}
	return fmt.Errorf("%s: %w", devWiFi, lastErr)
}

func onOff(b bool) string {
	if b {
		return "on"
	}
	return "off"
}

// ---------------------------------------------------------------------------
// status / patches
// ---------------------------------------------------------------------------

func doStatus() error {
	for _, p := range []string{devDetect, devSTPWMT, devWiFi} {
		st, err := os.Stat(p)
		if err != nil {
			fmt.Printf("%-16s missing (%v)\n", p, err)
			continue
		}
		mode := st.Mode()
		if mode&os.ModeDevice == 0 {
			fmt.Printf("%-16s present but NOT a character device\n", p)
			continue
		}
		fmt.Printf("%-16s char device\n", p)
	}

	if d, err := wmt.Open(devDetect); err == nil {
		if id, err := d.DetectGetSOC(); err == nil {
			fmt.Printf("CONSYS chip id    0x%04x\n", id)
		} else {
			fmt.Printf("CONSYS chip id    error: %v\n", err)
		}
		d.Close()
	}
	if d, err := wmt.Open(devSTPWMT); err == nil {
		if s, err := d.EMIPhySize(); err == nil {
			fmt.Printf("CONSYS EMI size   0x%x (%d KiB)\n", s, s/1024)
		} else {
			fmt.Printf("CONSYS EMI size   error: %v\n", err)
		}
		d.Close()
	}
	if _, err := os.Stat("/sys/class/net/wlan0"); err == nil {
		fmt.Printf("wlan0             present\n")
	} else {
		fmt.Printf("wlan0             absent\n")
	}
	return nil
}

func doPatches() error {
	patches, err := wmt.LoadPatchSet(*flagFirmware)
	if err != nil {
		return err
	}
	for _, p := range patches {
		a := p.TargetAddress()
		fmt.Printf("%s\n", p.Name)
		fmt.Printf("  built      %s\n", p.BuildTime())
		fmt.Printf("  header     %d bytes, file %d bytes, body %d bytes\n",
			wmt.PatchHeaderLen, len(p.Data), len(p.Body()))
		fmt.Printf("  declares   seq %d of %d (header byte 24 = 0x%02x)\n",
			p.Seq(), p.Count(), p.HeaderByte24())
		fmt.Printf("  HVer/SVer  0x%04x / 0x%04x\n", p.HwVer(), p.SwVer())
		fmt.Printf("  target     %02x %02x %02x %02x (low byte forced to 0)\n", a[0], a[1], a[2], a[3])
		fmt.Printf("  first word %02x%02x%02x%02x\n", p.Body()[3], p.Body()[2], p.Body()[1], p.Body()[0])
	}
	return nil
}

// ---------------------------------------------------------------------------
// bringup: the whole stock sequence in one command
// ---------------------------------------------------------------------------

// doNvram reads the calibration image and hands it to the driver. A missing file is
// not an error: the driver falls back to defaults and still connects, just with a
// random MAC and a non-compliant power table.
func doNvram() error {
	if *flagNvram == "" {
		log.Printf("nvram: skipped (-n empty)")
		return nil
	}
	buf, err := os.ReadFile(*flagNvram)
	if err != nil {
		log.Printf("nvram: %v - the driver will use defaults (random MAC)", err)
		return nil
	}
	if err := wmt.WiFiNvram(buf); err != nil {
		return fmt.Errorf("nvram %s: %w", *flagNvram, err)
	}
	log.Printf("nvram: %d bytes handed to %s", len(buf), devWiFi)
	return nil
}

func doBringup() error {
	if err := doLoad(); err != nil {
		return err
	}
	if !*flagServe {
		return nil
	}

	self, err := os.Executable()
	if err != nil {
		return err
	}
	srv := exec.Command(self, "serve", "-f", *flagFirmware)
	srv.Stdout = os.Stdout
	srv.Stderr = os.Stderr
	if err := srv.Start(); err != nil {
		return fmt.Errorf("start serve: %w", err)
	}
	log.Printf("serve running as pid %d", srv.Process.Pid)
	defer func() {
		srv.Process.Signal(syscall.SIGTERM)
		srv.Wait()
	}()

	// Give the server a moment to take the STP mode before anything asks for a
	// power-on; func_on is what triggers the srh_patch request.
	time.Sleep(500 * time.Millisecond)

	// Contract section 6: NVRAM has to be in place after initWlan() and before
	// func_on, otherwise the driver runs with a default MAC and power table.
	//
	// A rejected image is a warning, not a failure: the driver powers up fine without it and
	// only runs on defaults (random MAC, and here 2.4 GHz only, because the 5 GHz capability
	// flag lives inside that record). Aborting the whole bringup on it is how the systemd unit
	// ended up failed with no wlan0 at all.
	if err := doNvram(); err != nil {
		log.Printf("nvram: %v - continuing, the driver falls back to defaults", err)
	}

	// Power-on blocks until the ROM patch is applied and the WLAN driver has
	// probed, so run it with a deadline rather than trusting the call.
	done := make(chan error, 1)
	go func() { done <- wmt.WiFiPower(true) }()
	select {
	case err := <-done:
		if err != nil {
			return fmt.Errorf("%s: %w", devWiFi, err)
		}
		log.Printf("WiFi function on")
	case <-time.After(*flagTimeout):
		return fmt.Errorf("%s: no answer within %s (the driver is blocked inside func_on)",
			devWiFi, *flagTimeout)
	}

	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		if _, err := os.Stat("/sys/class/net/wlan0"); err == nil {
			log.Printf("wlan0 is up")
			return nil
		}
		time.Sleep(200 * time.Millisecond)
	}
	return fmt.Errorf("power-on returned but wlan0 never appeared")
}

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

// openWithTimeout guards against opening a node whose driver blocks in open().
// None of the three do today, but a stuck bring-up should fail with a message
// instead of hanging the boot.
func openWithTimeout(path string) (*wmt.Device, error) {
	type res struct {
		d   *wmt.Device
		err error
	}
	ch := make(chan res, 1)
	go func() {
		d, err := wmt.Open(path)
		ch <- res{d, err}
	}()
	select {
	case r := <-ch:
		return r.d, r.err
	case <-time.After(10 * time.Second):
		return nil, fmt.Errorf("open blocked for 10s")
	}
}

// checkPatchFwVer compares the firmware version the WMT core reports with the
// one the patch files were built for. It only logs: on the RAM-patch path the
// kernel does not validate this, so a mismatch means the bring-up will proceed
// with patches that may not match the running ROM - worth seeing, not worth
// refusing to run.
//
// Reference: wmt-pyloader does enforce this (it raises "Patch version mismatch"),
// which is the right behaviour for a tool that has a known-good patch set. Here
// the set comes from whatever the device was dumped from, so it is a warning.
func checkPatchFwVer(d *wmt.Device, patches []wmt.Patch) {
	fwver, err := d.ChipInfo(wmt.ChipInfoFwVer)
	if err != nil {
		log.Printf("firmware version: %v (skipping patch/firmware check)", err)
		return
	}
	log.Printf("WMT reports firmware version 0x%04x", fwver)
	for _, p := range patches {
		if got := int(p.SwVer()); got != fwver {
			log.Printf("warning: %s was built for firmware 0x%04x, the chip reports 0x%04x",
				filepath.Base(p.Name), got, fwver)
		}
	}
}
