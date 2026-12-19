package main

// What programs may use of the kernel: the limits distributions give them, where the kernel's own are lower or follow
// the memory Linux starts with rather than what it may grow to (memory.go).

import (
	"os"
	"strconv"
	"strings"
	"sync"
	"syscall"
)

const (
	// The files a process may open, and those it may if it asks, as systemd has them. A program that waits with
	// select() breaks with more, so most are given fewer.
	openFiles     = 1024
	mostOpenFiles = 512 << 10

	// RLIMIT_NPROC, which the syscall package lacks.
	limitProcesses = 6
)

// mostMemory is the most memory Linux may grow to, in bytes, which the worker says on the kernel's command line.
var mostMemory = sync.OnceValue(func() uint64 {
	line, _ := os.ReadFile("/proc/cmdline")
	for _, word := range strings.Fields(string(line)) {
		if value, found := strings.CutPrefix(word, "desktop.memory="); found {
			if bytes, err := strconv.ParseUint(value, 10, 64); err == nil {
				return bytes
			}
		}
	}
	var information syscall.Sysinfo_t
	if syscall.Sysinfo(&information) != nil {
		return 0
	}
	return information.Totalram * uint64(information.Unit)
})

// sized adds to a tmpfs's options how much it may hold: half the memory Linux may have, where the kernel would take
// half of what Linux has as it is mounted. Chromium keeps what it downloads in /dev/shm as it arrives, which is over
// 1 GB for a large page.
func sized(options string) string {
	return options + ",size=" + strconv.FormatUint(mostMemory()/2, 10)
}

// raiseOpenFiles raises how many files programs may open. The Go runtime keeps what it finds for the programs it
// starts and takes the most itself, so the agent starts again to have it find this.
func raiseOpenFiles() {
	var limit syscall.Rlimit
	if syscall.Getrlimit(syscall.RLIMIT_NOFILE, &limit) != nil || limit.Max >= mostOpenFiles {
		return
	}
	if err := syscall.Setrlimit(syscall.RLIMIT_NOFILE,
		&syscall.Rlimit{Cur: openFiles, Max: mostOpenFiles}); err != nil {
		logf("raising the limit on open files: %v", err)
		return
	}
	logf("starting again: %v", syscall.Exec(os.Args[0], os.Args, os.Environ()))
}

// raiseLimits raises the rest, once /proc is mounted.
func raiseLimits() {
	// As many threads as the kernel allows a computer with the memory Linux may have, and half for a user.
	threads := max(mostMemory()>>17, 8192)
	for name, value := range map[string]uint64{
		// Editors watch every directory of what they have open.
		"fs/inotify/max_user_watches":   512 << 10,
		"fs/inotify/max_user_instances": 1024,
		"vm/max_map_count":              1 << 20,
		"kernel/pid_max":                4 << 20,
		"kernel/threads-max":            threads,
	} {
		if err := writeFile("/proc/sys/"+name, strconv.FormatUint(value, 10)); err != nil {
			logf("setting %s: %v", name, err)
		}
	}
	if err := syscall.Setrlimit(limitProcesses, &syscall.Rlimit{Cur: threads / 2, Max: threads / 2}); err != nil {
		logf("raising the limit on processes: %v", err)
	}
}
