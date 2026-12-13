package main

// How connections and datagrams for other addresses reach the agent. Every address is Linux's own, by a local
// route covering each family, so what a program sends anywhere arrives back on loopback. A BPF
// program in the kernel's socket lookup (sk_lookup) then gives what is for an address other than loopback's to one of
// the agent's sockets, from a socket map holding the four: TCP and UDP for IPv4 and IPv6. A connection the agent
// accepts has the address it was for as its local address, and a datagram carries its own.

import (
	"encoding/binary"
	"fmt"
	"net"
	"runtime"
	"syscall"
	"unsafe"
)

// bpf(2)'s commands, and the kinds of map, program and attachment used, from <linux/bpf.h>.
const (
	bpfMapCreate     = 0
	bpfMapUpdateElem = 2
	bpfProgLoad      = 5
	bpfLinkCreate    = 28

	mapTypeSockmap   = 15
	progTypeSkLookup = 30
	attachSkLookup   = 36

	helperMapLookupElem = 1
	helperSkRelease     = 86
	helperSkAssign      = 124

	// The verdict that lets the lookup go on, with the socket chosen if one was.
	skPass = 1
)

// The socket map's slots: TCP and UDP for IPv4, then for IPv6.
const (
	slotTCP4 = iota
	slotUDP4
	slotTCP6
	slotUDP6
	slots
)

// Offsets in struct bpf_sk_lookup.
const (
	lookupFamily    = 8
	lookupProtocol  = 12
	lookupLocalIPv4 = 40
	lookupLocalIPv6 = 44
)

// BPF registers and instruction codes.
const (
	r0, r1, r2, r3, r4, r5, r6, r7, r10 = 0, 1, 2, 3, 4, 5, 6, 7, 10

	codeLoadWord     = 0x61 // ldxw dst, [src+offset]
	codeStoreWord    = 0x63 // stxw [dst+offset], src
	codeMove         = 0xbf // dst = src
	codeMoveImmed    = 0xb7 // dst = immediate
	codeAddImmed     = 0x07
	codeAndImmed     = 0x57
	codeJumpEqual    = 0x15 // if dst == immediate
	codeJumpNotEqual = 0x55 // if dst != immediate
	codeJump         = 0x05
	codeLoadDouble   = 0x18 // a 64-bit immediate over two instructions
	codeCall         = 0x85
	codeExit         = 0x95

	// A 64-bit immediate that is a map's descriptor.
	pseudoMapFd = 1
)

// An assembler for a program short enough to write by hand, with jumps to labels.
type assembler struct {
	code   []uint64
	labels map[string]int
	fixups map[int]string
}

func (a *assembler) emit(code uint8, destination, source uint8, offset int16, immediate int32) {
	instruction := uint64(code) | uint64(destination&15)<<8 | uint64(source&15)<<12 | uint64(uint16(offset))<<16 |
		uint64(uint32(immediate))<<32
	a.code = append(a.code, instruction)
}

func (a *assembler) jump(code uint8, register uint8, immediate int32, label string) {
	a.fixups[len(a.code)] = label
	a.emit(code, register, 0, 0, immediate)
}

func (a *assembler) label(name string) {
	a.labels[name] = len(a.code)
}

func (a *assembler) bytes() []byte {
	for at, label := range a.fixups {
		offset := uint64(uint16(int16(a.labels[label] - at - 1)))
		a.code[at] = a.code[at]&^(0xffff<<16) | offset<<16
	}
	out := make([]byte, 0, 8*len(a.code))
	for _, instruction := range a.code {
		out = binary.LittleEndian.AppendUint64(out, instruction)
	}
	return out
}

// lookupProgram chooses the agent's socket for the family and protocol of anything for an address other than
// 127.0.0.0/8 and ::1, from the socket map `socketMap`.
func lookupProgram(socketMap int) []byte {
	a := &assembler{labels: map[string]int{}, fixups: map[int]string{}}
	a.emit(codeMove, r6, r1, 0, 0)
	a.emit(codeLoadWord, r2, r6, lookupFamily, 0)
	a.emit(codeLoadWord, r3, r6, lookupProtocol, 0)
	a.emit(codeMoveImmed, r7, 0, 0, slotTCP4)
	a.jump(codeJumpEqual, r2, syscall.AF_INET, "ipv4")
	a.jump(codeJumpNotEqual, r2, syscall.AF_INET6, "pass")

	// IPv6: anything but ::1, whose last word is 1 in network order.
	for word := int16(0); word < 3; word++ {
		a.emit(codeLoadWord, r4, r6, lookupLocalIPv6+4*word, 0)
		a.jump(codeJumpNotEqual, r4, 0, "ipv6")
	}
	a.emit(codeLoadWord, r4, r6, lookupLocalIPv6+12, 0)
	a.jump(codeJumpEqual, r4, 0x01000000, "pass")
	a.label("ipv6")
	a.emit(codeMoveImmed, r7, 0, 0, slotTCP6)
	a.jump(codeJump, 0, 0, "protocol")

	// IPv4: anything outside 127.0.0.0/8, whose first byte is the word's lowest.
	a.label("ipv4")
	a.emit(codeLoadWord, r4, r6, lookupLocalIPv4, 0)
	a.emit(codeAndImmed, r4, 0, 0, 0xff)
	a.jump(codeJumpEqual, r4, 127, "pass")

	a.label("protocol")
	a.jump(codeJumpNotEqual, r3, syscall.IPPROTO_UDP, "lookup")
	a.emit(codeAddImmed, r7, 0, 0, 1)

	// The socket in the slot, assigned and released.
	a.label("lookup")
	a.emit(codeStoreWord, r10, r7, -4, 0)
	a.emit(codeLoadDouble, r1, pseudoMapFd, 0, int32(socketMap))
	a.emit(0, 0, 0, 0, 0)
	a.emit(codeMove, r2, r10, 0, 0)
	a.emit(codeAddImmed, r2, 0, 0, -4)
	a.emit(codeCall, 0, 0, 0, helperMapLookupElem)
	a.jump(codeJumpEqual, r0, 0, "pass")
	a.emit(codeMove, r7, r0, 0, 0)
	a.emit(codeMove, r1, r6, 0, 0)
	a.emit(codeMove, r2, r7, 0, 0)
	a.emit(codeMoveImmed, r3, 0, 0, 0)
	a.emit(codeCall, 0, 0, 0, helperSkAssign)
	a.emit(codeMove, r1, r7, 0, 0)
	a.emit(codeCall, 0, 0, 0, helperSkRelease)

	a.label("pass")
	a.emit(codeMoveImmed, r0, 0, 0, skPass)
	a.emit(codeExit, 0, 0, 0, 0)
	return a.bytes()
}

// bpf calls bpf(2) with `attributes`, a union bpf_attr's first bytes, and returns the descriptor it gives.
func bpf(command uintptr, attributes []byte) (int, error) {
	result, _, errno := syscall.Syscall(systemCallBPF, command, uintptr(unsafe.Pointer(&attributes[0])),
		uintptr(len(attributes)))
	runtime.KeepAlive(attributes)
	if errno != 0 {
		return -1, errno
	}
	return int(result), nil
}

func pointer[T any](value *T) uint64 {
	return uint64(uintptr(unsafe.Pointer(value)))
}

// steer has the kernel's socket lookup give the agent's sockets, one descriptor for each slot or -1 for none, what is
// for addresses other than loopback's, from now until the agent ends.
func steer(sockets [slots]int) error {
	attributes := make([]byte, 128)
	put := binary.NativeEndian.PutUint32
	put(attributes[0:], mapTypeSockmap)
	put(attributes[4:], 4)
	put(attributes[8:], 8)
	put(attributes[12:], slots)
	socketMap, err := bpf(bpfMapCreate, attributes)
	if err != nil {
		return fmt.Errorf("making the socket map: %w", err)
	}
	for slot, socket := range sockets {
		if socket < 0 {
			continue
		}
		key, value := uint32(slot), uint64(socket)
		clear(attributes)
		put(attributes[0:], uint32(socketMap))
		binary.NativeEndian.PutUint64(attributes[8:], pointer(&key))
		binary.NativeEndian.PutUint64(attributes[16:], pointer(&value))
		_, err := bpf(bpfMapUpdateElem, attributes)
		runtime.KeepAlive(&key)
		runtime.KeepAlive(&value)
		if err != nil {
			return fmt.Errorf("adding socket %d to the map: %w", slot, err)
		}
	}

	program := lookupProgram(socketMap)
	license := []byte("MIT\x00")
	log := make([]byte, 0)
	load := func(level uint32) (int, error) {
		clear(attributes)
		put(attributes[0:], progTypeSkLookup)
		put(attributes[4:], uint32(len(program)/8))
		binary.NativeEndian.PutUint64(attributes[8:], pointer(&program[0]))
		binary.NativeEndian.PutUint64(attributes[16:], pointer(&license[0]))
		if level != 0 {
			log = make([]byte, 64<<10)
			put(attributes[24:], level)
			put(attributes[28:], uint32(len(log)))
			binary.NativeEndian.PutUint64(attributes[32:], pointer(&log[0]))
		}
		copy(attributes[48:64], "desktop_steer")
		put(attributes[68:], attachSkLookup)
		// The verifier gives up with EAGAIN when a signal is pending, as the Go runtime's preemption
		// signals often are.
		descriptor, err := bpf(bpfProgLoad, attributes)
		for tries := 1; err == syscall.EAGAIN && tries < 10; tries++ {
			descriptor, err = bpf(bpfProgLoad, attributes)
		}
		runtime.KeepAlive(program)
		runtime.KeepAlive(license)
		runtime.KeepAlive(log)
		return descriptor, err
	}
	loaded, err := load(0)
	if err != nil {
		// Loaded again for the verifier's reasons.
		_, _ = load(1)
		end := 0
		for end < len(log) && log[end] != 0 {
			end++
		}
		return fmt.Errorf("loading the lookup program: %w: %s", err, log[:end])
	}

	namespace, err := syscall.Open("/proc/self/ns/net", syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return fmt.Errorf("opening the network namespace: %w", err)
	}
	clear(attributes)
	put(attributes[0:], uint32(loaded))
	put(attributes[4:], uint32(namespace))
	put(attributes[8:], attachSkLookup)
	if _, err := bpf(bpfLinkCreate, attributes); err != nil {
		return fmt.Errorf("attaching the lookup program: %w", err)
	}
	// The link, and with it the program, the map and the sockets, last as long as the agent.
	return nil
}

// bringUpLoopback sets the loopback interface going, which gives it 127.0.0.1 and ::1.
func bringUpLoopback() error {
	socket, err := syscall.Socket(syscall.AF_INET, syscall.SOCK_DGRAM|syscall.SOCK_CLOEXEC, 0)
	if err != nil {
		return err
	}
	defer syscall.Close(socket)
	// struct ifreq: the name, then the flags.
	var request [40]byte
	copy(request[:], "lo")
	call := func(number uintptr) error {
		if _, _, errno := syscall.Syscall(syscall.SYS_IOCTL, uintptr(socket), number,
			uintptr(unsafe.Pointer(&request[0]))); errno != 0 {
			return errno
		}
		return nil
	}
	if err := call(syscall.SIOCGIFFLAGS); err != nil {
		return err
	}
	flags := binary.NativeEndian.Uint16(request[16:])
	binary.NativeEndian.PutUint16(request[16:], flags|syscall.IFF_UP)
	return call(syscall.SIOCSIFFLAGS)
}

// addAnyRoute makes every address of `family` local, by a route for the whole family to the loopback interface,
// sending from `source`. It is in the main table, not the local one, so that a more specific route there, such as
// that of Docker's bridge, still takes what is for its addresses.
func addAnyRoute(family int, source net.IP) error {
	loopback, err := net.InterfaceByName("lo")
	if err != nil {
		return err
	}
	socket, err := syscall.Socket(syscall.AF_NETLINK, syscall.SOCK_RAW|syscall.SOCK_CLOEXEC, syscall.NETLINK_ROUTE)
	if err != nil {
		return err
	}
	defer syscall.Close(socket)

	attribute := func(kind uint16, value []byte) []byte {
		out := binary.NativeEndian.AppendUint16(nil, uint16(4+len(value)))
		out = binary.NativeEndian.AppendUint16(out, kind)
		out = append(out, value...)
		for len(out)%4 != 0 {
			out = append(out, 0)
		}
		return out
	}
	// struct rtmsg: the family, no prefix, the main table, a host-scoped local route.
	body := []byte{byte(family), 0, 0, 0, syscall.RT_TABLE_MAIN, syscall.RTPROT_STATIC, syscall.RT_SCOPE_HOST,
		syscall.RTN_LOCAL, 0, 0, 0, 0}
	body = append(body, attribute(syscall.RTA_OIF, binary.NativeEndian.AppendUint32(nil, uint32(loopback.Index)))...)
	body = append(body, attribute(syscall.RTA_PREFSRC, source)...)

	message := binary.NativeEndian.AppendUint32(nil, uint32(16+len(body)))
	message = binary.NativeEndian.AppendUint16(message, syscall.RTM_NEWROUTE)
	message = binary.NativeEndian.AppendUint16(message,
		syscall.NLM_F_REQUEST|syscall.NLM_F_ACK|syscall.NLM_F_CREATE|syscall.NLM_F_EXCL)
	message = binary.NativeEndian.AppendUint32(message, 1)
	message = binary.NativeEndian.AppendUint32(message, 0)
	message = append(message, body...)
	if err := syscall.Sendto(socket, message, 0, &syscall.SockaddrNetlink{Family: syscall.AF_NETLINK}); err != nil {
		return err
	}
	reply := make([]byte, 4096)
	count, _, err := syscall.Recvfrom(socket, reply, 0)
	if err != nil {
		return err
	}
	if count < 20 || binary.NativeEndian.Uint16(reply[4:]) != syscall.NLMSG_ERROR {
		return fmt.Errorf("an unexpected answer")
	}
	if errno := -int32(binary.NativeEndian.Uint32(reply[16:])); errno != 0 && syscall.Errno(errno) != syscall.EEXIST {
		return syscall.Errno(errno)
	}
	return nil
}
