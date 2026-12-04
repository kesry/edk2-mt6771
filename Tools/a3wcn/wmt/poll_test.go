package wmt

import (
	"os"
	"syscall"
	"testing"
	"time"
)

// The driver's read() is non-blocking: it returns 0 when no command is pending
// and only poll() hooks the waitqueue. This test uses a FIFO to prove the
// ppoll path works and that a plain Read would have returned 0 immediately.
func TestPollWaitsAndReadDoesNot(t *testing.T) {
	dir := t.TempDir()
	path := dir + "/fifo"
	if err := syscall.Mkfifo(path, 0o600); err != nil {
		t.Skipf("mkfifo: %v", err)
	}

	// Open read-write so the open itself does not block waiting for a writer.
	f, err := os.OpenFile(path, os.O_RDWR, 0)
	if err != nil {
		t.Fatalf("open fifo: %v", err)
	}
	defer f.Close()

	// Baseline: a plain Read on an empty fd returns immediately.
	f.SetReadDeadline(time.Now().Add(50 * time.Millisecond))
	if n, err := f.Read(make([]byte, 16)); err == nil && n != 0 {
		t.Fatalf("plain Read returned %d bytes from an empty fifo", n)
	}
	f.SetReadDeadline(time.Time{})

	d := &Device{f: f, path: path}

	// Nothing pending: ppoll must time out rather than return readable.
	ready, err := d.waitReadable(100)
	if err != nil {
		t.Fatalf("waitReadable: %v", err)
	}
	if ready {
		t.Fatalf("waitReadable reported readable on an empty fifo")
	}

	// A writer makes it readable, and ReadCommand must pick the payload up.
	go func() {
		time.Sleep(80 * time.Millisecond)
		syscall.Write(int(f.Fd()), []byte("srh_patch"))
	}()

	cmd, err := d.ReadCommand()
	if err != nil {
		t.Fatalf("ReadCommand: %v", err)
	}
	if cmd != "srh_patch" {
		t.Fatalf("ReadCommand = %q, want %q", cmd, "srh_patch")
	}
}
