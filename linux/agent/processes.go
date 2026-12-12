package main

// The processes the monitor lists under the guest, read from /proc.

import (
	"bytes"
	"encoding/binary"
	"os"
	"strconv"
)

const (
	// Linux counts processor time in these, whatever its own tick: USER_HZ.
	ticksPerSecond = 100

	// kthreadd, whose children are the kernel's threads, which are left out.
	kernelThreads = 2
)

// processList is ProcessList's payload: a u32 count, then each process's u32 ID, u32 parent's ID,
// u64 processor time in nanoseconds, u64 resident bytes and text name. The kernel's threads are left
// out, and so are processes that would not fit in one message.
func processList() []byte {
	entries, err := os.ReadDir("/proc")
	if err != nil {
		logf("listing processes: %v", err)
	}
	var list []byte
	count := uint32(0)
	for _, entry := range entries {
		id, err := strconv.ParseUint(entry.Name(), 10, 32)
		if err != nil {
			continue
		}
		stat, err := os.ReadFile("/proc/" + entry.Name() + "/stat")
		if err != nil {
			continue // It ended.
		}
		// The name is in parentheses and can hold anything, so the fields after it are found from
		// the last closing one: state, parent, ..., user time (14), system time (15), ..., resident
		// pages (24).
		open := bytes.IndexByte(stat, '(')
		close := bytes.LastIndexByte(stat, ')')
		if open < 0 || close < open {
			continue
		}
		name := stat[open+1 : close]
		fields := bytes.Fields(stat[close+1:])
		if len(fields) < 22 {
			continue
		}
		parent, _ := strconv.ParseUint(string(fields[1]), 10, 32)
		if id == kernelThreads || parent == kernelThreads {
			continue
		}
		user, _ := strconv.ParseUint(string(fields[11]), 10, 64)
		system, _ := strconv.ParseUint(string(fields[12]), 10, 64)
		resident, _ := strconv.ParseUint(string(fields[21]), 10, 64)
		if 4+len(list)+28+len(name) > mostPayload {
			break
		}
		list = binary.LittleEndian.AppendUint32(list, uint32(id))
		list = binary.LittleEndian.AppendUint32(list, uint32(parent))
		list = binary.LittleEndian.AppendUint64(list, (user+system)*(1_000_000_000/ticksPerSecond))
		list = binary.LittleEndian.AppendUint64(list, resident*uint64(os.Getpagesize()))
		list = binary.LittleEndian.AppendUint32(list, uint32(len(name)))
		list = append(list, name...)
		count++
	}
	return append(u32Bytes(count), list...)
}
