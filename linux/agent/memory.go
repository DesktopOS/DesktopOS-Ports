package main

// Reclaim: making free the memory Linux can do without, which the balloon then reports to the
// host. The worker asks for it when the guest goes idle and when the host runs short of memory.
// Linux drops its caches first, then compresses programs' memory into zram, a swap device in memory,
// taking the pages the multi-gen LRU says were used least recently.
//
// Growth: Linux starts with part of the memory it may have and plugs in more through virtio-mem
// when the worker asks. A pressure trigger wakes the agent when Linux's processes wait for memory,
// and the agent tells the worker with Pressure. See DesktopOS's services/vms.md#memory.

import (
	"bufio"
	"encoding/binary"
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

	// So does a step of Linux's caches that frees less than this: Linux also counts as reclaimed what it keeps, such as
	// its record of the pages of files it maps directly, as it does the image's, and would be asked for more of that
	// without end.
	reclaimLeast = 4 << 20

	// A step of programs' memory frees what its pages do not take in zram, which is nothing for pages that do not
	// compress. Those stay in zram, so later steps reach other pages: the multi-gen LRU takes the oldest first,
	// whatever they hold. Reclaim stops once this many steps in a row have each freed less than reclaimLeast.
	reclaimPoorSteps = 8

	// How readily Linux's own reclaim takes programs' memory rather than its caches, from 0 to 200: low, so that a
	// guest short of memory grows into what the host can spare before it compresses what its programs use.
	swappiness = 10

	// The zram device, which Linux makes as it starts, and its controls.
	zramDevice  = "/dev/zram0"
	zramControl = "/sys/block/zram0/"
)

// prepareCompression makes zram's device Linux's swap, the size of the most memory Linux may grow to. zram takes memory
// for each page it holds, compressed with LZ4, and 16 bytes for each it could hold, so it costs little until reclaim
// fills it. It has no limit of its own: a write to it fails with an error past one, as a disk that fails would.
func prepareCompression() {
	if err := writeFile("/proc/sys/vm/swappiness", strconv.Itoa(swappiness)); err != nil {
		logf("setting swappiness: %v", err)
	}
	size := mostMemory() &^ uint64(os.Getpagesize()-1)
	if err := writeFile(zramControl+"disksize", strconv.FormatUint(size, 10)); err != nil {
		logf("sizing zram: %v", err)
		return
	}
	if err := makeSwap(zramDevice, size); err != nil {
		logf("making zram swap: %v", err)
		return
	}
	path, err := syscall.BytePtrFromString(zramDevice)
	if err != nil {
		return
	}
	if _, _, errno := syscall.Syscall(syscall.SYS_SWAPON, uintptr(unsafe.Pointer(path)), 0, 0); errno != 0 {
		logf("swapping to zram: %v", errno)
	}
}

// makeSwap writes the header Linux reads a swap device's size from, as mkswap does: in the first page, version 1 and
// the last page's number after the first kilobyte, and the signature at the page's end.
func makeSwap(device string, size uint64) error {
	page := os.Getpagesize()
	header := make([]byte, page)
	binary.LittleEndian.PutUint32(header[1024:], 1)
	binary.LittleEndian.PutUint32(header[1028:], uint32(size/uint64(page)-1))
	copy(header[page-10:], "SWAPSPACE2")
	file, err := os.OpenFile(device, os.O_WRONLY, 0)
	if err != nil {
		return err
	}
	defer file.Close()
	if _, err := file.WriteAt(header, 0); err != nil {
		return err
	}
	return file.Sync()
}

// reclaim writes what Linux has not yet written to its disk, then frees up to `most` bytes, or as
// much as it can with zero, through the root control group's memory.reclaim: first the page cache
// and other memory the kernel can drop, then programs' memory, which it compresses into zram.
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
	done := reclaimSteps(0, most, false)
	if most == 0 || done < most {
		reclaimSteps(done, most, true)
	}
	if err := writeFile("/proc/sys/vm/compact_memory", "1"); err != nil {
		logf("compacting memory: %v", err)
	}
	if after := freeMemory(); after > before {
		return after - before
	}
	return 0
}

// reclaimSteps asks memory.reclaim for reclaimStep at a time, of Linux's caches alone or, with `programs`, of
// programs' memory alone, from `done` bytes asked for until `most`, or without end if it is zero. It stops at the
// first step Linux cannot complete or that makes processes wait, and at the first that frees too little, or with
// `programs` the reclaimPoorSteps-th in a row. It returns the bytes asked for.
func reclaimSteps(done, most uint64, programs bool) uint64 {
	argument := " swappiness=0"
	if programs {
		argument = " swappiness=max"
	}
	poor := 0
	for ; most == 0 || done < most; done += reclaimStep {
		step := uint64(reclaimStep)
		if most != 0 && most-done < step {
			step = most - done
		}
		stalled, free := memoryStalls(), freeMemory()
		// Linux refuses a step it could not reclaim in full: nothing is left to take.
		if writeFile("/sys/fs/cgroup/memory.reclaim", strconv.FormatUint(step, 10)+argument) != nil {
			break
		}
		if memoryStalls()-stalled > reclaimStall {
			break
		}
		if freeMemory() >= free+reclaimLeast {
			poor = 0
			continue
		}
		poor++
		if !programs || poor == reclaimPoorSteps {
			break
		}
	}
	return done
}

// writeFile writes `value` to a file of the kernel's in one call. It uses the system calls themselves: os.File puts a
// file that can be polled, as the kernel's files in /proc and /sys can, in non-blocking mode, and takes EAGAIN for a
// file not ready, waiting for the poll to say so. memory.reclaim says with EAGAIN that it reclaimed less than it was
// asked for, and the poll never says anything, so the write would wait for good.
func writeFile(path, value string) error {
	descriptor, err := syscall.Open(path, syscall.O_WRONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return err
	}
	defer syscall.Close(descriptor)
	for {
		// The runtime's signals interrupt a long write, as reclaim can be.
		if _, err = syscall.Write(descriptor, []byte(value)); err != syscall.EINTR {
			return err
		}
	}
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
