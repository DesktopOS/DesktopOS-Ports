package main

// Names, looked up on the host: Linux's resolv.conf names the agent at 127.0.0.53, which answers DNS questions over
// UDP and TCP by asking the monitor on the control connection, so Linux sees the names the host does. It answers
// questions for addresses (A, AAAA) and the names of addresses (PTR), and no others.

import (
	"encoding/binary"
	"errors"
	"io"
	"net"
	"net/netip"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	stubAddress = "127.0.0.53:53"
	// How long Linux may keep an answer. The host keeps its own as long as the records allow.
	answerTTL = 10
	// How long a question waits for the monitor.
	questionWait = 15 * time.Second
	// How long a TCP connection waits for its next question.
	streamIdle = 10 * time.Second
)

// DNS's record types, classes and response codes.
const (
	typeA     = 1
	typeCNAME = 5
	typePTR   = 12
	typeAAAA  = 28
	typeOPT   = 41
	typeANY   = 255
	classIN   = 1

	codeFormat   = 1
	codeFailure  = 2
	codeMissing  = 3
	codeNotKnown = 4
	codeRefused  = 5
)

// The monitor's side of lookups: questions sent on the control connection and answered by ID.
var lookups = struct {
	sync.Mutex
	send    func(kind uint32, payload []byte) error
	ready   chan struct{}
	next    uint32
	waiting map[uint32]chan []byte
}{ready: make(chan struct{}), waiting: map[uint32]chan []byte{}}

// connectLookups sends questions with `send` from now on.
func connectLookups(send func(kind uint32, payload []byte) error) {
	lookups.Lock()
	first := lookups.send == nil
	lookups.send = send
	lookups.Unlock()
	if first {
		close(lookups.ready)
	}
}

// answerLookup passes the monitor's answer, Resolved's or ResolvedAddress's payload, to the question with its ID.
func answerLookup(payload []byte) {
	if len(payload) < 4 {
		return
	}
	id := binary.LittleEndian.Uint32(payload)
	lookups.Lock()
	waiting := lookups.waiting[id]
	delete(lookups.waiting, id)
	lookups.Unlock()
	if waiting != nil {
		waiting <- payload[4:]
	}
}

// ask sends the monitor a question of `kind`, `body` after its ID, and returns the answer after the ID, or nothing if
// none came.
func ask(kind uint32, body []byte) ([]byte, bool) {
	select {
	case <-lookups.ready:
	case <-time.After(questionWait):
		return nil, false
	}
	answer := make(chan []byte, 1)
	lookups.Lock()
	lookups.next++
	id := lookups.next
	lookups.waiting[id] = answer
	send := lookups.send
	lookups.Unlock()
	defer func() {
		lookups.Lock()
		delete(lookups.waiting, id)
		lookups.Unlock()
	}()
	if send(kind, append(binary.LittleEndian.AppendUint32(nil, id), body...)) != nil {
		return nil, false
	}
	select {
	case got := <-answer:
		return got, true
	case <-time.After(questionWait):
		return nil, false
	}
}

// codeFor is the response code for a lookup's status.
func codeFor(status uint32) int {
	switch status {
	case resolveFound:
		return 0
	case resolveMissing:
		return codeMissing
	case resolveRefused:
		return codeRefused
	}
	return codeFailure
}

// serveNames answers questions at stubAddress, over UDP and over TCP.
func serveNames() {
	local, _ := net.ResolveUDPAddr("udp4", stubAddress)
	datagrams, err := net.ListenUDP("udp4", local)
	if err != nil {
		logf("answering names: %v", err)
		return
	}
	go func() {
		buffer := make([]byte, 65536)
		for {
			count, peer, err := datagrams.ReadFromUDPAddrPort(buffer)
			if err != nil {
				continue
			}
			question := append([]byte(nil), buffer[:count]...)
			go func() {
				if answer := answerQuestion(question, true); answer != nil {
					datagrams.WriteToUDPAddrPort(answer, peer)
				}
			}()
		}
	}()

	streams, err := net.Listen("tcp4", stubAddress)
	if err != nil {
		logf("answering names over TCP: %v", err)
		return
	}
	go func() {
		for {
			connection, err := streams.Accept()
			if err != nil {
				time.Sleep(100 * time.Millisecond)
				continue
			}
			go serveStream(connection)
		}
	}()
}

// serveStream answers questions on a TCP connection, each preceded by its length, until it ends or idles.
func serveStream(connection net.Conn) {
	defer connection.Close()
	for {
		connection.SetReadDeadline(time.Now().Add(streamIdle))
		var length [2]byte
		if _, err := io.ReadFull(connection, length[:]); err != nil {
			return
		}
		question := make([]byte, binary.BigEndian.Uint16(length[:]))
		if _, err := io.ReadFull(connection, question); err != nil {
			return
		}
		answer := answerQuestion(question, false)
		if answer == nil {
			return
		}
		if _, err := connection.Write(append(binary.BigEndian.AppendUint16(nil, uint16(len(answer))), answer...)); err != nil {
			return
		}
	}
}

var errQuestion = errors.New("a malformed question")

// readName reads an uncompressed name at `at`, as text and as the labels' bytes, and returns where it ends.
func readName(message []byte, at int) (string, int, error) {
	var labels []string
	total := 0
	for {
		if at >= len(message) {
			return "", 0, errQuestion
		}
		length := int(message[at])
		at++
		if length == 0 {
			break
		}
		if length > 63 || at+length > len(message) {
			return "", 0, errQuestion
		}
		label := string(message[at : at+length])
		at += length
		total += length + 1
		if total > 254 {
			return "", 0, errQuestion
		}
		labels = append(labels, label)
	}
	return strings.Join(labels, "."), at, nil
}

// encodeName writes `name` as DNS does, uncompressed.
func encodeName(name string) []byte {
	var out []byte
	for _, label := range strings.Split(strings.TrimSuffix(name, "."), ".") {
		if label == "" || len(label) > 63 {
			continue
		}
		out = append(out, byte(len(label)))
		out = append(out, label...)
	}
	return append(out, 0)
}

// usableName says whether a name can be asked about: labels of visible characters, none holding a dot.
func usableName(name string, labels int) bool {
	if name == "" {
		return false
	}
	for i := 0; i < len(name); i++ {
		if name[i] <= ' ' || name[i] > '~' {
			return false
		}
	}
	return strings.Count(name, ".")+1 == labels
}

// reverseAddress is the address a name under in-addr.arpa or ip6.arpa stands for.
func reverseAddress(name string) (netip.Addr, bool) {
	lower := strings.ToLower(name)
	if parts, found := strings.CutSuffix(lower, ".in-addr.arpa"); found {
		octets := strings.Split(parts, ".")
		if len(octets) != 4 {
			return netip.Addr{}, false
		}
		var address [4]byte
		for i, octet := range octets {
			value, err := strconv.ParseUint(octet, 10, 8)
			if err != nil {
				return netip.Addr{}, false
			}
			address[3-i] = byte(value)
		}
		return netip.AddrFrom4(address), true
	}
	if parts, found := strings.CutSuffix(lower, ".ip6.arpa"); found {
		nibbles := strings.Split(parts, ".")
		if len(nibbles) != 32 {
			return netip.Addr{}, false
		}
		var address [16]byte
		for i, nibble := range nibbles {
			value, err := strconv.ParseUint(nibble, 16, 4)
			if err != nil || len(nibble) != 1 {
				return netip.Addr{}, false
			}
			at := 31 - i
			address[at/2] |= byte(value) << (4 * (1 - at%2))
		}
		return netip.AddrFrom16(address), true
	}
	return netip.Addr{}, false
}

// A record of an answer: its name as bytes (a pointer or a name), its type, and its data.
type record struct {
	name  []byte
	kind  uint16
	value []byte
}

// answerQuestion answers a DNS message holding one question, or returns nothing for one too malformed to answer.
// `datagram` limits the answer to what fits in one, setting the truncation bit when it does not.
func answerQuestion(message []byte, datagram bool) []byte {
	if len(message) < 12 || message[2]&0x80 != 0 {
		return nil
	}
	flags := binary.BigEndian.Uint16(message[2:])
	opcode := (flags >> 11) & 15
	questions := binary.BigEndian.Uint16(message[4:])
	reply := func(code int, question []byte, answers []record, extended bool, limit int) []byte {
		out := append([]byte(nil), message[0:2]...)
		// A response, the question's opcode and recursion bit, recursion available.
		out = binary.BigEndian.AppendUint16(out, 0x8000|opcode<<11|flags&0x0100|0x0080|uint16(code))
		count := uint16(0)
		if question != nil {
			count = 1
		}
		out = binary.BigEndian.AppendUint16(out, count)
		out = binary.BigEndian.AppendUint16(out, uint16(len(answers)))
		out = binary.BigEndian.AppendUint16(out, 0)
		additional := uint16(0)
		if extended {
			additional = 1
		}
		out = binary.BigEndian.AppendUint16(out, additional)
		out = append(out, question...)
		start := len(out)
		for _, answer := range answers {
			out = append(out, answer.name...)
			out = binary.BigEndian.AppendUint16(out, answer.kind)
			out = binary.BigEndian.AppendUint16(out, classIN)
			out = binary.BigEndian.AppendUint32(out, answerTTL)
			out = binary.BigEndian.AppendUint16(out, uint16(len(answer.value)))
			out = append(out, answer.value...)
		}
		if extended {
			// EDNS: the room this side takes in a datagram, as an OPT record.
			out = append(out, 0)
			out = binary.BigEndian.AppendUint16(out, typeOPT)
			out = binary.BigEndian.AppendUint16(out, 1232)
			out = binary.BigEndian.AppendUint32(out, 0)
			out = binary.BigEndian.AppendUint16(out, 0)
		}
		if limit > 0 && len(out) > limit {
			out = append(out[:start], []byte(nil)...)
			binary.BigEndian.PutUint16(out[2:], binary.BigEndian.Uint16(out[2:])|0x0200)
			binary.BigEndian.PutUint16(out[6:], 0)
			binary.BigEndian.PutUint16(out[10:], 0)
		}
		return out
	}
	if opcode != 0 {
		return reply(codeNotKnown, nil, nil, false, 0)
	}
	if questions != 1 {
		return reply(codeFormat, nil, nil, false, 0)
	}
	name, end, err := readName(message, 12)
	if err != nil || end+4 > len(message) {
		return reply(codeFormat, nil, nil, false, 0)
	}
	kind := binary.BigEndian.Uint16(message[end:])
	class := binary.BigEndian.Uint16(message[end+2:])
	question := message[12 : end+4]

	// EDNS, if the question offers it, sets how large a datagram may be.
	limit := 0
	extended := false
	if datagram {
		limit = 512
		if binary.BigEndian.Uint16(message[6:]) == 0 && binary.BigEndian.Uint16(message[8:]) == 0 &&
			binary.BigEndian.Uint16(message[10:]) >= 1 && end+4+11 <= len(message) && message[end+4] == 0 &&
			binary.BigEndian.Uint16(message[end+5:]) == typeOPT {
			extended = true
			if size := int(binary.BigEndian.Uint16(message[end+7:])); size > limit {
				limit = min(size, 1232)
			}
		}
	}

	labels := 0
	for at := 12; message[at] != 0; at += int(message[at]) + 1 {
		labels++
	}
	if class != classIN {
		return reply(codeNotKnown, question, nil, extended, limit)
	}
	switch kind {
	case typeA, typeAAAA, typeANY:
		if !usableName(name, labels) {
			return reply(codeMissing, question, nil, extended, limit)
		}
		answer, answered := ask(messageResolve, append(binary.LittleEndian.AppendUint32(nil, uint32(len(name))), name...))
		if !answered {
			return reply(codeFailure, question, nil, extended, limit)
		}
		body := fields{bytes: answer}
		status := body.u32()
		canonical := body.text()
		count := body.u32()
		if body.failed || count > 1024 {
			return reply(codeFailure, question, nil, extended, limit)
		}
		var records []record
		// The question's name, by a pointer to it.
		owner := []byte{0xc0, 12}
		if canonical != "" && !strings.EqualFold(strings.TrimSuffix(canonical, "."), name) {
			target := encodeName(canonical)
			records = append(records, record{owner, typeCNAME, target})
			// The alias's target, by a pointer to the record's data after the question and the record's fields.
			at := 12 + len(question) + 2 + 10
			owner = []byte{0xc0 | byte(at>>8), byte(at)}
		}
		for i := uint32(0); i < count && !body.failed; i++ {
			family := body.u32()
			address := body.take(16)
			switch {
			case body.failed:
			case family == 4 && (kind == typeA || kind == typeANY):
				records = append(records, record{owner, typeA, append([]byte(nil), address[:4]...)})
			case family == 6 && (kind == typeAAAA || kind == typeANY):
				records = append(records, record{owner, typeAAAA, append([]byte(nil), address...)})
			}
		}
		if status != resolveFound {
			records = nil
		}
		return reply(codeFor(status), question, records, extended, limit)
	case typePTR:
		address, found := reverseAddress(name)
		if !found {
			return reply(codeMissing, question, nil, extended, limit)
		}
		family := uint32(4)
		bytes := address.As16()
		if address.Is4() {
			four := address.As4()
			bytes = [16]byte{}
			copy(bytes[:], four[:])
		} else {
			family = 6
		}
		body := binary.LittleEndian.AppendUint32(nil, family)
		answer, answered := ask(messageResolveAddress, append(body, bytes[:]...))
		if !answered {
			return reply(codeFailure, question, nil, extended, limit)
		}
		reader := fields{bytes: answer}
		status := reader.u32()
		named := reader.text()
		if reader.failed {
			return reply(codeFailure, question, nil, extended, limit)
		}
		var records []record
		if status == resolveFound && named != "" {
			records = append(records, record{[]byte{0xc0, 12}, typePTR, encodeName(named)})
		}
		return reply(codeFor(status), question, records, extended, limit)
	}
	return reply(codeNotKnown, question, nil, extended, limit)
}
