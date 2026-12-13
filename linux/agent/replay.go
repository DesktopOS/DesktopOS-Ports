package main

// Changes made on the host to the shared folders, made again in Linux. The monitor watches the
// directories Linux holds and sends Changes for what Linux was told otherwise; one thread, locked
// for the agent's life, makes each at its path under hostMount, and the monitor, which knows the
// thread by its ID, answers that thread's requests as done without changing anything on the host.
// Linux then drops what it cached of the name and reports the change to inotify as it would one
// made in Linux. See DesktopOS's services/machines.md#changes-on-the-host.

import (
	"runtime"
	"syscall"
)

// Changes' kinds.
const (
	changeAdded   = 1
	changeRemoved = 2
	changeChanged = 3
)

// replayer makes the changes it is given on its own thread.
type replayer struct {
	thread  uint32
	batches chan []byte
}

// startReplaying starts the thread that makes the host's changes and returns once its ID is known.
func startReplaying(send func(kind uint32, payload []byte) error) *replayer {
	r := &replayer{batches: make(chan []byte, 16)}
	started := make(chan uint32)
	go func() {
		// Never unlocked, so the thread ends with the agent and the ID the monitor has stays this
		// thread's.
		runtime.LockOSThread()
		started <- uint32(syscall.Gettid())
		for payload := range r.batches {
			body := fields{bytes: payload}
			batch := body.u32()
			count := body.u32()
			for index := uint32(0); index < count && !body.failed; index++ {
				kind := body.u32()
				fileType := body.u32()
				size := body.u64()
				body.i64()
				path := body.text()
				if !body.failed {
					replayChange(kind, fileType, int64(size), hostMount+path)
				}
			}
			if body.failed {
				logf("the monitor sent malformed changes")
			}
			if err := send(messageReplayed, u32Bytes(batch)); err != nil {
				logf("telling the monitor: %v", err)
			}
		}
	}()
	r.thread = <-started
	return r
}

// replayChange makes one change: what became of the name at path, of the type given as S_IFMT bits,
// and the length it has. It fails where Linux has already learned of the change, which is as good.
func replayChange(kind, fileType uint32, size int64, path string) {
	switch kind {
	case changeAdded:
		switch fileType {
		case syscall.S_IFDIR:
			syscall.Mkdir(path, 0o755)
		case syscall.S_IFLNK:
			syscall.Symlink(".", path)
		case syscall.S_IFREG:
			file, err := syscall.Open(path, syscall.O_CREAT|syscall.O_EXCL|syscall.O_WRONLY|syscall.O_CLOEXEC|syscall.O_NOFOLLOW, 0o644)
			if err == nil {
				syscall.Ftruncate(file, size)
				syscall.Close(file)
			}
		default:
			syscall.Mknod(path, fileType|0o644, 0)
		}
	case changeRemoved:
		if fileType == syscall.S_IFDIR {
			syscall.Rmdir(path)
		} else {
			syscall.Unlink(path)
		}
	case changeChanged:
		file, err := syscall.Open(path, syscall.O_WRONLY|syscall.O_CLOEXEC|syscall.O_NOFOLLOW|syscall.O_NONBLOCK, 0)
		if err == nil {
			syscall.Ftruncate(file, size)
			syscall.Close(file)
		}
	}
}
