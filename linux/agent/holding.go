package main

// Connections elsewhere, held until the host has made them. A connection succeeds in Linux once the agent's listener
// answers the packet that opens it (its SYN), so a program would be told it had connected whether or not the host
// could, and would not try the next of a name's addresses. A rule in nftables therefore queues that packet to the
// agent, which asks the worker for the connection and lets the packet go on once the host has made it. Where the host
// could not, the agent gives the packet a mark and has the rules see it again, and the one for the mark rejects it, so
// that the program's connect fails as the host's did.

import (
	"encoding/binary"
	"errors"
	"net"
	"net/netip"
	"os"
	"sync"
	"syscall"
	"time"
)

const (
	// Linux's protocol for netfilter, from <linux/netlink.h>.
	netlinkNetfilter = 12

	// The subsystems of it used, and what begins and ends a batch, from <linux/netfilter/nfnetlink.h>.
	subsystemQueue    = 3
	subsystemNftables = 10
	batchBegin        = 16
	batchEnd          = 17

	// The queue's messages and their attributes, from <linux/netfilter/nfnetlink_queue.h>.
	queuePacket           = 0
	queueVerdict          = 1
	queueConfigure        = 2
	queueCommand          = 1
	queueParameters       = 2
	queueCommandBind      = 1
	queueCopyPacket       = 2
	packetHeaderAttribute = 1
	verdictAttribute      = 2
	markAttribute         = 3
	payloadAttribute      = 10

	// What is done with a held packet, from <linux/netfilter.h>.
	verdictDrop   = 0
	verdictAccept = 1
	verdictRepeat = 4

	// The queue packets are held in.
	holdingQueue = 0

	// As much of a packet as the agent is given: its IP header at its longest, and TCP's ports.
	heldBytes = 64

	// How long the host's connection waits for the agent to accept the program's, which it does at once unless the
	// program has given up.
	heldWait = 5 * time.Second
)

// The marks that say how a packet is rejected, each with a rule in holdingRules.
const (
	markRefused = 0x64650001 + iota
	markNoRoute
	markUnreachable
	markProhibited
)

// A connection by its ends, as the program's socket has them.
type ends struct {
	source, destination netip.AddrPort
}

// endsOfSocket are the ends of a connection the agent accepted. A link-local address is without the zone a socket
// names, which a packet does not carry.
func endsOfSocket(connection *net.TCPConn) ends {
	end := func(address net.Addr) netip.AddrPort {
		found := address.(*net.TCPAddr).AddrPort()
		return netip.AddrPortFrom(found.Addr().WithZone(""), found.Port())
	}
	return ends{source: end(connection.RemoteAddr()), destination: end(connection.LocalAddr())}
}

// The connections held, from when their packet arrives until the agent accepts them. `host` is the host's connection,
// once it is made.
type heldConnection struct {
	host *os.File
}

var held = struct {
	sync.Mutex
	connections map[ends]*heldConnection
}{connections: map[ends]*heldConnection{}}

// takeHeld returns the host's connection for one the agent has accepted, or nil if it was not held.
func takeHeld(connection ends) *os.File {
	held.Lock()
	defer held.Unlock()
	found := held.connections[connection]
	if found == nil || found.host == nil {
		return nil
	}
	delete(held.connections, connection)
	return found.host
}

// holdConnections holds each connection for an address other than loopback's and the interface's from now on.
func holdConnections() error {
	socket, err := syscall.Socket(syscall.AF_NETLINK, syscall.SOCK_RAW|syscall.SOCK_CLOEXEC, netlinkNetfilter)
	if err != nil {
		return err
	}
	// The queue before the rules: a packet queued where nothing listens is dropped.
	if err = netlinkRequest(socket, queueRequest(), 1); err == nil {
		err = addHoldingRules()
	}
	if err != nil {
		syscall.Close(socket)
		return err
	}
	go receiveHeld(socket)
	return nil
}

// netfilterMessage is a message of a subsystem of netfilter's: struct nfgenmsg, then `body`.
func netfilterMessage(subsystem, kind uint16, flags uint16, sequence uint32, family byte, resource uint16,
	body []byte) []byte {
	header := binary.BigEndian.AppendUint16([]byte{family, 0}, resource)
	return netlinkMessage(subsystem<<8|kind, flags, sequence, append(header, body...))
}

// queueRequest asks for the queue's packets to be given to the socket it is sent on.
func queueRequest() []byte {
	body := attribute(queueCommand, []byte{queueCommandBind, 0, 0, 0})
	parameters := append(binary.BigEndian.AppendUint32(nil, heldBytes), queueCopyPacket)
	body = append(body, attribute(queueParameters, parameters)...)
	return netfilterMessage(subsystemQueue, queueConfigure, syscall.NLM_F_ACK, 1, syscall.AF_UNSPEC, holdingQueue, body)
}

// receiveHeld takes each packet the queue on `socket` holds.
func receiveHeld(socket int) {
	buffer := make([]byte, 65536)
	for {
		count, _, err := syscall.Recvfrom(socket, buffer, 0)
		if err != nil {
			// ENOBUFS says packets were dropped for want of room, which Linux sends again.
			if err != syscall.EINTR && err != syscall.ENOBUFS {
				logf("receiving held connections: %v", err)
				time.Sleep(100 * time.Millisecond)
			}
			continue
		}
		messages, err := syscall.ParseNetlinkMessage(buffer[:count])
		if err != nil {
			continue
		}
		for _, message := range messages {
			if message.Header.Type != subsystemQueue<<8|queuePacket || len(message.Data) < 4 {
				continue
			}
			var id uint32
			var packet []byte
			attributes(message.Data[4:], func(kind uint16, value []byte) {
				switch {
				case kind == packetHeaderAttribute && len(value) >= 4:
					id = binary.BigEndian.Uint32(value)
				case kind == payloadAttribute:
					packet = value
				}
			})
			hold(socket, id, packet)
		}
	}
}

// decide says what is done with the held packet `id`. One not dropped has the mark `mark`.
func decide(socket int, id, verdict, mark uint32) {
	body := binary.BigEndian.AppendUint32(nil, verdict)
	body = attribute(verdictAttribute, binary.BigEndian.AppendUint32(body, id))
	body = append(body, attribute(markAttribute, binary.BigEndian.AppendUint32(nil, mark))...)
	message := netfilterMessage(subsystemQueue, queueVerdict, 0, 0, syscall.AF_UNSPEC, holdingQueue, body)
	if err := syscall.Sendto(socket, message, 0, &syscall.SockaddrNetlink{Family: syscall.AF_NETLINK}); err != nil {
		logf("deciding a held connection: %v", err)
	}
}

// hold asks for the connection the packet `id` opens, and decides the packet once the host has answered.
func hold(socket int, id uint32, packet []byte) {
	connection, found := endsOfPacket(packet)
	if !found || forContainerNames(connection.destination) {
		decide(socket, id, verdictAccept, 0)
		return
	}
	held.Lock()
	if earlier := held.connections[connection]; earlier != nil {
		// Linux has sent the packet again: the first is still held, or was let go on.
		made := earlier.host != nil
		held.Unlock()
		if made {
			decide(socket, id, verdictAccept, 0)
		} else {
			decide(socket, id, verdictDrop, 0)
		}
		return
	}
	asked := &heldConnection{}
	held.connections[connection] = asked
	held.Unlock()

	go func() {
		host, err := openRelay(protocolTCP, connection.destination)
		held.Lock()
		if err != nil {
			delete(held.connections, connection)
		} else {
			asked.host = host
		}
		held.Unlock()
		if err != nil {
			verdict, mark := rejection(err)
			decide(socket, id, verdict, mark)
			return
		}
		time.AfterFunc(heldWait, func() {
			held.Lock()
			waiting := held.connections[connection] == asked
			if waiting {
				delete(held.connections, connection)
			}
			held.Unlock()
			if waiting {
				host.Close()
			}
		})
		decide(socket, id, verdictAccept, 0)
	}()
}

// rejection is the verdict and mark for a packet whose connection openRelay could not have for `err`.
func rejection(err error) (verdict, mark uint32) {
	var host hostError
	if !errors.As(err, &host) {
		// The worker did not answer, as when the guest was saved meanwhile. Linux sends the packet again.
		return verdictDrop, 0
	}
	switch syscall.Errno(host) {
	case syscall.ETIMEDOUT:
		// The program's connect times out in its turn.
		return verdictDrop, 0
	case syscall.ENETUNREACH:
		return verdictRepeat, markNoRoute
	case syscall.EHOSTUNREACH, syscall.EHOSTDOWN:
		return verdictRepeat, markUnreachable
	case syscall.EACCES, syscall.EPERM:
		return verdictRepeat, markProhibited
	}
	return verdictRepeat, markRefused
}

// endsOfPacket reads the ends of the connection a TCP packet is of.
func endsOfPacket(packet []byte) (ends, bool) {
	var source, destination netip.Addr
	var ports []byte
	switch {
	case len(packet) >= 20 && packet[0]>>4 == 4 && packet[9] == syscall.IPPROTO_TCP:
		source, destination = netip.AddrFrom4([4]byte(packet[12:16])), netip.AddrFrom4([4]byte(packet[16:20]))
		ports = packet[min(int(packet[0]&15)*4, len(packet)):]
	case len(packet) >= 40 && packet[0]>>4 == 6 && packet[6] == syscall.IPPROTO_TCP:
		source, destination = netip.AddrFrom16([16]byte(packet[8:24])), netip.AddrFrom16([16]byte(packet[24:40]))
		ports = packet[40:]
	}
	if len(ports) < 4 {
		return ends{}, false
	}
	return ends{
		netip.AddrPortFrom(source, binary.BigEndian.Uint16(ports)),
		netip.AddrPortFrom(destination, binary.BigEndian.Uint16(ports[2:])),
	}, true
}

// nftables' messages, attributes and values, from <linux/netfilter/nf_tables.h>.
const (
	nftNewTable = 0
	nftNewChain = 3
	nftNewRule  = 6

	nftTableName       = 1
	nftChainTable      = 1
	nftChainName       = 3
	nftChainHook       = 4
	nftChainType       = 7
	nftHookNumber      = 1
	nftHookPriority    = 2
	nftRuleTable       = 1
	nftRuleChain       = 2
	nftRuleExpressions = 4

	nftListElement    = 1
	nftExpressionName = 1
	nftExpressionData = 2
	nftDataValue      = 1
	nftDataVerdict    = 2
	nftVerdictCode    = 1
	nftVerdictChain   = 2

	nftRegisterVerdict = 0
	nftRegister1       = 1

	nftReturn = -5
	nftJump   = -3

	nftMetaMark     = 3
	nftMetaFamily   = 15
	nftMetaProtocol = 16

	nftNetworkHeader   = 1
	nftTransportHeader = 2

	nftRejectReset       = 1
	nftRejectUnreachable = 2

	nftNoRoute     = 0
	nftUnreachable = 2
	nftProhibited  = 3

	// Netfilter's families and the hook for packets this computer takes, from <linux/netfilter.h>.
	familyInet = 1
	familyIPv4 = 2
	familyIPv6 = 10
	hookInput  = 1
)

func bigEndian(value uint32) []byte {
	return binary.BigEndian.AppendUint32(nil, value)
}

func terminated(text string) []byte {
	return append([]byte(text), 0)
}

// expression is one step of a rule, which ends at the first that does not match.
func expression(name string, data ...[]byte) []byte {
	return nested(nftListElement, attribute(nftExpressionName, terminated(name)), nested(nftExpressionData, data...))
}

// Each expression's own attributes are given by number, in the order its enum in nf_tables.h has them.

// loadMeta loads what `key` names of a packet, and loadPayload `length` bytes of one of its headers.
func loadMeta(key uint32) []byte {
	return expression("meta", attribute(1, bigEndian(nftRegister1)), attribute(2, bigEndian(key)))
}

func loadPayload(header, offset, length uint32) []byte {
	return expression("payload", attribute(1, bigEndian(nftRegister1)), attribute(2, bigEndian(header)),
		attribute(3, bigEndian(offset)), attribute(4, bigEndian(length)))
}

// masked keeps the bits of `mask` of what was loaded.
func masked(mask byte) []byte {
	return expression("bitwise", attribute(1, bigEndian(nftRegister1)), attribute(2, bigEndian(nftRegister1)),
		attribute(3, bigEndian(1)), nested(4, attribute(nftDataValue, []byte{mask})),
		nested(5, attribute(nftDataValue, []byte{0})))
}

// equals matches when what was loaded is `value`.
func equals(value ...byte) []byte {
	return expression("cmp", attribute(1, bigEndian(nftRegister1)), attribute(2, bigEndian(0)),
		nested(3, attribute(nftDataValue, value)))
}

// nftVerdict ends the rule with `code`, a jump to `chain` where that names one.
func nftVerdict(code int32, chain string) []byte {
	parts := [][]byte{attribute(nftVerdictCode, bigEndian(uint32(code)))}
	if chain != "" {
		parts = append(parts, attribute(nftVerdictChain, terminated(chain)))
	}
	return expression("immediate", attribute(1, bigEndian(nftRegisterVerdict)),
		nested(2, nested(nftDataVerdict, parts...)))
}

// reject answers the packet with a TCP reset, or with the ICMP error for `code` in its family.
func reject(how uint32, code byte) []byte {
	return expression("reject", attribute(1, bigEndian(how)), attribute(2, []byte{code}))
}

// addHoldingRules adds the rules that queue the packets that open connections elsewhere, whether programs' or
// containers', as nft would these:
//
//	table inet desktop {
//		chain input {
//			type filter hook input priority 0;
//			meta l4proto tcp tcp flags & (fin | syn | rst | ack) == syn jump opening
//		}
//		chain opening {
//			meta mark <markRefused> reject with tcp reset
//			meta mark <markNoRoute> reject with icmpx no-route
//			meta mark <markUnreachable> reject with icmpx host-unreachable
//			meta mark <markProhibited> reject with icmpx admin-prohibited
//			ip daddr 127.0.0.0/8 return
//			ip daddr <interfaceIPv4> return
//			ip6 daddr ::1 return
//			ip6 daddr <interfaceIPv6> return
//			queue to 0
//		}
//	}
func addHoldingRules() error {
	const table, input, opening = "desktop", "input", "opening"
	marked := func(mark uint32, rejecting []byte) [][]byte {
		return [][]byte{loadMeta(nftMetaMark), equals(binary.NativeEndian.AppendUint32(nil, mark)...), rejecting}
	}
	loopback := netip.IPv6Loopback().As16()
	rules := []struct {
		chain       string
		expressions [][]byte
	}{
		{input, [][]byte{loadMeta(nftMetaProtocol), equals(syscall.IPPROTO_TCP),
			loadPayload(nftTransportHeader, 13, 1), masked(0x17), equals(0x02), nftVerdict(nftJump, opening)}},
		{opening, marked(markRefused, reject(nftRejectReset, 0))},
		{opening, marked(markNoRoute, reject(nftRejectUnreachable, nftNoRoute))},
		{opening, marked(markUnreachable, reject(nftRejectUnreachable, nftUnreachable))},
		{opening, marked(markProhibited, reject(nftRejectUnreachable, nftProhibited))},
		{opening, [][]byte{loadMeta(nftMetaFamily), equals(familyIPv4),
			loadPayload(nftNetworkHeader, 16, 1), equals(127), nftVerdict(nftReturn, "")}},
		{opening, [][]byte{loadMeta(nftMetaFamily), equals(familyIPv4),
			loadPayload(nftNetworkHeader, 16, 4), equals(interfaceIPv4.AsSlice()...), nftVerdict(nftReturn, "")}},
		{opening, [][]byte{loadMeta(nftMetaFamily), equals(familyIPv6),
			loadPayload(nftNetworkHeader, 24, 16), equals(loopback[:]...), nftVerdict(nftReturn, "")}},
		{opening, [][]byte{loadMeta(nftMetaFamily), equals(familyIPv6),
			loadPayload(nftNetworkHeader, 24, 16), equals(interfaceIPv6.AsSlice()...), nftVerdict(nftReturn, "")}},
		{opening, [][]byte{expression("queue",
			attribute(1, binary.BigEndian.AppendUint16(nil, holdingQueue)))}},
	}

	sequence := uint32(1)
	batch := netfilterMessage(0, batchBegin, 0, sequence, syscall.AF_UNSPEC, subsystemNftables, nil)
	asking := 0
	add := func(kind, flags uint16, body ...[]byte) {
		var joined []byte
		for _, each := range body {
			joined = append(joined, each...)
		}
		sequence++
		asking++
		batch = append(batch, netfilterMessage(subsystemNftables, kind, syscall.NLM_F_ACK|syscall.NLM_F_CREATE|flags,
			sequence, familyInet, 0, joined)...)
	}
	add(nftNewTable, 0, attribute(nftTableName, terminated(table)))
	add(nftNewChain, 0, attribute(nftChainTable, terminated(table)), attribute(nftChainName, terminated(input)),
		nested(nftChainHook, attribute(nftHookNumber, bigEndian(hookInput)), attribute(nftHookPriority, bigEndian(0))),
		attribute(nftChainType, terminated("filter")))
	add(nftNewChain, 0, attribute(nftChainTable, terminated(table)), attribute(nftChainName, terminated(opening)))
	for _, rule := range rules {
		add(nftNewRule, syscall.NLM_F_APPEND, attribute(nftRuleTable, terminated(table)),
			attribute(nftRuleChain, terminated(rule.chain)), nested(nftRuleExpressions, rule.expressions...))
	}
	batch = append(batch, netfilterMessage(0, batchEnd, 0, sequence+1, syscall.AF_UNSPEC, subsystemNftables, nil)...)

	socket, err := syscall.Socket(syscall.AF_NETLINK, syscall.SOCK_RAW|syscall.SOCK_CLOEXEC, netlinkNetfilter)
	if err != nil {
		return err
	}
	defer syscall.Close(socket)
	return netlinkRequest(socket, batch, asking)
}
