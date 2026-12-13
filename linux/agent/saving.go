package main

// Saving and resuming. The monitor can save the guest to a file and resume it later, even in another
// monitor, which ends every vsock connection: the control connection ends then, and control
// connects again. Linux is saved with its disk mounted but not the shared folders, whose files
// the host may change meanwhile, so the monitor says Save first, and Prepare once the guest goes
// on: the agent mounts what is not mounted, and only then do commands start. The guest's image
// is saved before it mounts either. See DesktopOS's services/machines.md#saved-guests.

import (
	"os"
	"sync"
	"syscall"
	"unsafe"
)

// Closed while the disk and the shared folders are mounted, and commands may start.
var prepared = struct {
	sync.Mutex
	open chan struct{}
}{open: make(chan struct{})}

// Whether the disk has been mounted, or has failed to, once: it stays mounted.
var diskPrepared bool

// waitPrepared returns once the disk and the shared folders are mounted.
func waitPrepared() {
	prepared.Lock()
	open := prepared.open
	prepared.Unlock()
	<-open
}

func setPrepared(open bool) {
	prepared.Lock()
	defer prepared.Unlock()
	select {
	case <-prepared.open:
		if !open {
			prepared.open = make(chan struct{})
		}
	default:
		if open {
			close(prepared.open)
		}
	}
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
	setPrepared(true)
}

// prepareSave readies Linux to be saved: commands wait, the shared folders are unmounted, what is
// not yet on the disk is written, and Linux's caches are dropped. False if a folder is in use,
// and then the folders stay mounted.
func prepareSave() bool {
	setPrepared(false)
	if !unmountFolders() {
		setPrepared(diskPrepared)
		return false
	}
	dropCaches()
	return true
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
