package main

// Reclaim: making free the memory Linux can do without, which the balloon then reports to the
// host. The worker asks for it when the guest goes idle and when the host runs short of memory.
//
// Growth: Linux starts with part of the memory it may have and plugs in more through virtio-mem
// when the worker asks. A pressure trigger wakes the agent when Linux's processes wait for memory,
// and the agent tells the worker with Pressure. See DesktopOS's services/vms.md#memory.

import (
	"bufio"
	"fmt"
	"os"
	"strconv"
	"strings"
	"sync/atomic"
	"syscall"
	"unsafe"
)

const (
	// Pressure is sent when processes have waited this long for memory, in microseconds, within
	// the window, at most once a window.
	pressureStall  = 10_000
	pressureWindow = 500_000

	// Reclaim asks Linux for this much at a time, and stops at the first step it cannot complete.
	reclaimStep = 32 << 20

	// Stalls for memory longer than this, in microseconds, during one step mean the step took
	// memory something uses, and reclaim stops.
	reclaimStall = 10_000

	// So does a step that frees less than this: Linux also counts as reclaimed what it keeps, such as its record of the
	// pages of files it maps directly, as it does the image's, and would be asked for more of that without end.
	reclaimLeast = 4 << 20
)

// reclaim writes what Linux has not yet written to its disk, then frees up to `most` bytes of what
// it keeps, or as much as it can with zero: the page cache and other memory the kernel can drop,
// through the root control group's memory.reclaim.
// Then it compacts free memory into the blocks the balloon reports. It returns how much free
// memory grew.
func reclaim(most uint64) uint64 {
	// What reclaim makes processes wait is not a shortage.
	reclaiming.Store(true)
	defer reclaiming.Store(false)
	// What is not yet on the disk first, which also makes its pages ones Linux can drop. A guest
	// asked to reclaim is about to pause, and may be stopped without running again.
	syscall.Sync()
	before := freeMemory()
	for done := uint64(0); most == 0 || done < most; done += reclaimStep {
		step := uint64(reclaimStep)
		if most != 0 && most-done < step {
			step = most - done
		}
		stalled, free := memoryStalls(), freeMemory()
		// Linux refuses a step it could not reclaim in full: nothing is left to take.
		if writeFile("/sys/fs/cgroup/memory.reclaim", strconv.FormatUint(step, 10)) != nil {
			break
		}
		if memoryStalls()-stalled > reclaimStall || freeMemory() < free+reclaimLeast {
			break
		}
	}
	if err := writeFile("/proc/sys/vm/compact_memory", "1"); err != nil {
		logf("compacting memory: %v", err)
	}
	if after := freeMemory(); after > before {
		return after - before
	}
	return 0
}

func writeFile(path, value string) error {
	file, err := os.OpenFile(path, os.O_WRONLY, 0)
	if err != nil {
		return err
	}
	defer file.Close()
	_, err = file.WriteString(value)
	return err
}

// dropCaches writes what Linux has not yet written to its disk, then drops the page cache and the
// kernel's caches of directories and files, and compacts free memory into the blocks the balloon
// reports.
func dropCaches() {
	syscall.Sync()
	if err := writeFile("/proc/sys/vm/drop_caches", "3"); err != nil {
		logf("dropping caches: %v", err)
	}
	if err := writeFile("/proc/sys/vm/compact_memory", "1"); err != nil {
		logf("compacting memory: %v", err)
	}
}

// freeMemory is MemFree from /proc/meminfo, in bytes.
func freeMemory() uint64 {
	file, err := os.Open("/proc/meminfo")
	if err != nil {
		return 0
	}
	defer file.Close()
	scanner := bufio.NewScanner(file)
	for scanner.Scan() {
		fields := strings.Fields(scanner.Text())
		if len(fields) >= 2 && fields[0] == "MemFree:" {
			kilobytes, _ := strconv.ParseUint(fields[1], 10, 64)
			return kilobytes << 10
		}
	}
	return 0
}

// memoryStalls is how long, in microseconds, some process has waited for memory since Linux
// started: the "some" line's total in /proc/pressure/memory.
func memoryStalls() uint64 {
	file, err := os.Open("/proc/pressure/memory")
	if err != nil {
		return 0
	}
	defer file.Close()
	scanner := bufio.NewScanner(file)
	for scanner.Scan() {
		fields := strings.Fields(scanner.Text())
		if len(fields) == 0 || fields[0] != "some" {
			continue
		}
		for _, field := range fields[1:] {
			if total, found := strings.CutPrefix(field, "total="); found {
				value, _ := strconv.ParseUint(total, 10, 64)
				return value
			}
		}
	}
	return 0
}

// reclaiming is true while reclaim runs.
var reclaiming atomic.Bool

// watchPressure sends Pressure with `send` each time Linux's processes have waited for memory for
// pressureStall within pressureWindow, except while reclaim runs.
func watchPressure(send func(kind uint32, payload []byte) error) {
	file, err := os.OpenFile("/proc/pressure/memory", os.O_RDWR, 0)
	if err != nil {
		logf("watching memory pressure: %v", err)
		return
	}
	defer file.Close()
	if _, err := fmt.Fprintf(file, "some %d %d", pressureStall, pressureWindow); err != nil {
		logf("watching memory pressure: %v", err)
		return
	}
	const (
		pollPriority = 0x2
		pollError    = 0x8
	)
	descriptor := struct {
		fd      int32
		events  int16
		revents int16
	}{fd: int32(file.Fd()), events: pollPriority}
	for {
		descriptor.revents = 0
		_, _, errno := syscall.Syscall6(syscall.SYS_PPOLL, uintptr(unsafe.Pointer(&descriptor)), 1, 0, 0, 0, 0)
		if errno == syscall.EINTR {
			continue
		}
		if errno != 0 || descriptor.revents&pollError != 0 {
			logf("watching memory pressure: %v", errno)
			return
		}
		if descriptor.revents&pollPriority == 0 || reclaiming.Load() {
			continue
		}
		// Without the control connection, the worker is not told.
		if err := send(messagePressure, nil); err != nil && err != errNotConnected {
			logf("telling the worker: %v", err)
		}
	}
}
