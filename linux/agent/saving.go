package main

// Saving and resuming. The monitor can save the guest to a file and resume it later, even in another
// monitor, which ends every vsock connection: the control connection ends then, and control
// connects again. The monitor says Save first, and the agent writes to the disk what Linux has not
// and drops Linux's caches. The shared folders stay mounted: the monitor keeps what Linux holds in
// them and opens their files again as the guest resumes. A guest is first saved as it boots, before
// the agent mounts either, and Prepare, which the monitor sends whenever the agent connects and
// once that guest goes on, mounts what is not mounted, and only then do commands start. See
// DesktopOS's services/machines.md#saved-guests.

import (
	"os"
	"sync"
	"syscall"
	"unsafe"
)

// Closed once the disk and the shared folders are mounted, when commands may start.
var (
	prepared     = make(chan struct{})
	preparedOnce sync.Once
)

// Whether the disk has been mounted, or has failed to, once: it stays mounted.
var diskPrepared bool

// waitPrepared returns once the disk and the shared folders are mounted.
func waitPrepared() {
	<-prepared
}

// prepareAll mounts the disk and the shared folders, those not already mounted, and lets commands
// start.
func prepareAll() {
	if !diskPrepared {
		prepareDisk()
		diskPrepared = true
	}
	if !foldersMounted {
		prepareFolders()
	}
	preparedOnce.Do(func() { close(prepared) })
}

// addRandomness gives Linux's random number generator `bytes` from the host's, which a resumed
// guest needs: otherwise it would go on from the state it was saved in, as each guest resumed from
// the same file would. They count as entropy, and the generator is reseeded from them at once.
func addRandomness(bytes []byte) {
	const (
		addEntropy = 0x40085203 // RNDADDENTROPY
		reseed     = 0x5207     // RNDRESEEDCRNG
	)
	if len(bytes) == 0 {
		return
	}
	file, err := os.OpenFile("/dev/urandom", os.O_WRONLY, 0)
	if err != nil {
		logf("opening /dev/urandom: %v", err)
		return
	}
	defer file.Close()
	// struct rand_pool_info: the entropy in bits, the length in bytes, then the bytes.
	info := make([]byte, 8+len(bytes))
	*(*int32)(unsafe.Pointer(&info[0])) = int32(len(bytes) * 8)
	*(*int32)(unsafe.Pointer(&info[4])) = int32(len(bytes))
	copy(info[8:], bytes)
	if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, file.Fd(), addEntropy, uintptr(unsafe.Pointer(&info[0]))); errno != 0 {
		logf("adding randomness: %v", errno)
		return
	}
	if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, file.Fd(), reseed, 0); errno != 0 {
		logf("reseeding: %v", errno)
	}
}
