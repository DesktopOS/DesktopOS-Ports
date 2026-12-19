package main

// Connections Linux makes elsewhere, which the worker makes on the host. Nothing leaves by a network interface:
// steer.go gives the agent what programs send to addresses other than Linux's own, and the agent relays each TCP
// connection, and each exchange of UDP datagrams between two endpoints, on a vsock connection of its own to the worker,
// which is told where it was for and answers whether the host could make it. See DesktopOS's services/vms/agent.md.

import (
	"encoding/binary"
	"errors"
	"io"
	"net"
	"net/netip"
	"os"
	"sync"
	"syscall"
	"time"
)

const (
	// How long an exchange of datagrams lasts once nothing has passed either way.
	exchangeIdle = 30 * time.Second
	// The most datagrams an exchange holds while they wait for the worker.
	exchangeBacklog = 64
)

// relayConnections steers connections elsewhere to the agent and relays them, once.
var relayConnections = sync.OnceFunc(func() {
	if err := addAnyRoute(syscall.AF_INET, net.IPv4(127, 0, 0, 1).To4()); err != nil {
		logf("routing IPv4 to loopback: %v", err)
		return
	}
	if err := addAnyRoute(syscall.AF_INET6, net.IPv6loopback); err != nil {
		logf("routing IPv6 to loopback: %v", err)
	}

	sockets := [slots]int{-1, -1, -1, -1}
	var closers []io.Closer
	descriptor := func(connection syscall.Conn) int {
		raw, err := connection.SyscallConn()
		found := -1
		if err == nil {
			raw.Control(func(fd uintptr) { found = int(fd) })
		}
		return found
	}
	for _, each := range []struct {
		slot                 int
		network, address     string
		datagrams            bool
		level, originalAsked int
	}{
		{slotTCP4, "tcp4", "127.0.0.1:0", false, 0, 0},
		{slotUDP4, "udp4", "127.0.0.1:0", true, syscall.SOL_IP, syscall.IP_RECVORIGDSTADDR},
		{slotTCP6, "tcp6", "[::1]:0", false, 0, 0},
		{slotUDP6, "udp6", "[::1]:0", true, syscall.SOL_IPV6, ipv6RecvOriginalDestination},
	} {
		var connection syscall.Conn
		if !each.datagrams {
			listener, err := net.Listen(each.network, each.address)
			if err != nil {
				logf("listening for relayed connections (%s): %v", each.network, err)
				continue
			}
			go acceptRelayed(listener)
			connection, closers = listener.(*net.TCPListener), append(closers, listener)
		} else {
			local, _ := net.ResolveUDPAddr(each.network, each.address)
			socket, err := net.ListenUDP(each.network, local)
			if err != nil {
				logf("listening for relayed datagrams (%s): %v", each.network, err)
				continue
			}
			raw, _ := socket.SyscallConn()
			raw.Control(func(fd uintptr) {
				err = syscall.SetsockoptInt(int(fd), each.level, each.originalAsked, 1)
			})
			if err != nil {
				logf("asking for datagrams' destinations (%s): %v", each.network, err)
				socket.Close()
				continue
			}
			go receiveRelayed(socket)
			connection, closers = socket, append(closers, socket)
		}
		sockets[each.slot] = descriptor(connection)
	}
	if err := steer(sockets); err != nil {
		logf("steering connections to the agent: %v", err)
		for _, closer := range closers {
			closer.Close()
		}
		return
	}
	if err := holdConnections(); err != nil {
		logf("holding connections until the host has made them: %v", err)
	}
	if err := addInterface(); err != nil {
		logf("adding the network interface: %v", err)
	}
})

// From <linux/in6.h>, which the syscall package lacks.
const (
	ipv6RecvOriginalDestination = 74
	ipv6OriginalDestination     = 74
	ipv6Freebind                = 78
)

// hostError is the error the host could not make a connection for, rather than one in asking for it.
type hostError syscall.Errno

func (e hostError) Error() string {
	return syscall.Errno(e).Error()
}

// openRelay asks the worker for a connection to `destination` over `protocol`, and returns the vsock connection it
// is relayed on once the host has made it, or a hostError if it could not.
func openRelay(protocol uint32, destination netip.AddrPort) (*os.File, error) {
	connection, err := vsockDial(relayPort)
	if err != nil {
		return nil, err
	}
	address := destination.Addr()
	family := uint32(4)
	if address.Is6() && !address.Is4In6() {
		family = 6
	}
	bytes := address.As16()
	if family == 4 {
		four := address.Unmap().As4()
		bytes = [16]byte{}
		copy(bytes[:], four[:])
	}
	payload := binary.LittleEndian.AppendUint32(nil, protocol)
	payload = binary.LittleEndian.AppendUint32(payload, family)
	payload = append(payload, bytes[:]...)
	payload = binary.LittleEndian.AppendUint32(payload, uint32(destination.Port()))
	if err := writeMessage(connection, messageConnect, payload); err != nil {
		connection.Close()
		return nil, err
	}
	answer, err := readMessage(connection)
	if err != nil {
		connection.Close()
		return nil, err
	}
	body := fields{bytes: answer.payload}
	errno := body.u32()
	if answer.kind != messageConnected || body.failed {
		connection.Close()
		return nil, errMalformed
	}
	if errno != 0 {
		connection.Close()
		return nil, hostError(errno)
	}
	return connection, nil
}

// closeWrite ends what is sent on a vsock connection, as shutdown(SHUT_WR) does.
func closeWrite(connection *os.File) {
	if raw, err := connection.SyscallConn(); err == nil {
		raw.Control(func(fd uintptr) { syscall.Shutdown(int(fd), syscall.SHUT_WR) })
	}
}

func acceptRelayed(listener net.Listener) {
	for {
		connection, err := listener.Accept()
		if errors.Is(err, net.ErrClosed) {
			return
		}
		if err != nil {
			logf("accepting a relayed connection: %v", err)
			time.Sleep(100 * time.Millisecond)
			continue
		}
		go relayStream(connection.(*net.TCPConn))
	}
}

// relayStream relays a program's TCP connection, whose local address is where the program connected to, on the host's
// connection, which was made while it was held (holding.go). One that was not held, as when the rules that hold them
// have been removed, is made now, and reset if the host cannot make it.
func relayStream(guest *net.TCPConn) {
	connection := endsOfSocket(guest)
	if forContainerNames(connection.destination) {
		serveStream(guest)
		return
	}
	host := takeHeld(connection)
	if host == nil {
		var err error
		if host, err = openRelay(protocolTCP, connection.destination); err != nil {
			guest.SetLinger(0)
			guest.Close()
			return
		}
	}
	relay(guest, host)
}

// relay passes bytes both ways between a TCP connection in Linux and a vsock connection to the host until both ends
// have ended, each end of one ending the same of the other. Either failing resets the TCP connection and closes both.
func relay(guest *net.TCPConn, host *os.File) {
	var once sync.Once
	reset := func() {
		once.Do(func() {
			guest.SetLinger(0)
			guest.Close()
			host.Close()
		})
	}
	sent := make(chan error, 1)
	go func() {
		_, err := io.Copy(host, guest)
		if err == nil {
			closeWrite(host)
		}
		sent <- err
	}()
	_, err := io.Copy(guest, host)
	if err == nil {
		guest.CloseWrite()
	} else {
		reset()
	}
	if <-sent != nil {
		reset()
	}
	once.Do(func() {
		guest.Close()
		host.Close()
	})
}

// An exchange of datagrams between a program's endpoint and another, relayed on one vsock connection. The agent's
// socket for it is bound to the other endpoint and connected to the program's, so the program's later datagrams
// arrive there and its replies seem to come from where it sent.
type exchange struct {
	source, destination netip.AddrPort
	outgoing            chan []byte
	used                time.Time
	lock                sync.Mutex
}

var exchanges = struct {
	sync.Mutex
	open map[[2]netip.AddrPort]*exchange
}{open: map[[2]netip.AddrPort]*exchange{}}

func receiveRelayed(socket *net.UDPConn) {
	buffer := make([]byte, 65536)
	control := make([]byte, 128)
	for {
		count, controlCount, _, source, err := socket.ReadMsgUDPAddrPort(buffer, control)
		if errors.Is(err, net.ErrClosed) {
			return
		}
		if err != nil {
			continue
		}
		destination, found := originalDestination(control[:controlCount])
		if !found {
			continue
		}
		relayDatagram(source, destination, append([]byte(nil), buffer[:count]...))
	}
}

// originalDestination reads where a datagram was sent from its control messages.
func originalDestination(control []byte) (netip.AddrPort, bool) {
	messages, err := syscall.ParseSocketControlMessage(control)
	if err != nil {
		return netip.AddrPort{}, false
	}
	for _, message := range messages {
		data := message.Data
		switch {
		case message.Header.Level == syscall.SOL_IP && message.Header.Type == syscall.IP_ORIGDSTADDR &&
			len(data) >= syscall.SizeofSockaddrInet4:
			address := netip.AddrFrom4([4]byte(data[4:8]))
			return netip.AddrPortFrom(address, binary.BigEndian.Uint16(data[2:4])), true
		case message.Header.Level == syscall.SOL_IPV6 && message.Header.Type == ipv6OriginalDestination &&
			len(data) >= syscall.SizeofSockaddrInet6:
			address := netip.AddrFrom16([16]byte(data[8:24]))
			return netip.AddrPortFrom(address, binary.BigEndian.Uint16(data[2:4])), true
		}
	}
	return netip.AddrPort{}, false
}

// relayDatagram sends a datagram from `source` to `destination` on their exchange, starting it if there is none. One
// that finds the exchange's backlog full is dropped, as UDP may.
func relayDatagram(source, destination netip.AddrPort, datagram []byte) {
	key := [2]netip.AddrPort{source, destination}
	exchanges.Lock()
	found := exchanges.open[key]
	if found == nil {
		found = &exchange{source: source, destination: destination, outgoing: make(chan []byte, exchangeBacklog),
			used: time.Now()}
		exchanges.open[key] = found
		go found.run()
	}
	exchanges.Unlock()
	select {
	case found.outgoing <- datagram:
	default:
	}
}

func (e *exchange) touch() {
	e.lock.Lock()
	e.used = time.Now()
	e.lock.Unlock()
}

func (e *exchange) idle() bool {
	e.lock.Lock()
	defer e.lock.Unlock()
	return time.Since(e.used) >= exchangeIdle
}

func (e *exchange) run() {
	defer func() {
		exchanges.Lock()
		if exchanges.open[[2]netip.AddrPort{e.source, e.destination}] == e {
			delete(exchanges.open, [2]netip.AddrPort{e.source, e.destination})
		}
		exchanges.Unlock()
	}()

	family := "udp4"
	level, freebind := syscall.SOL_IP, syscall.IP_FREEBIND
	if e.destination.Addr().Is6() && !e.destination.Addr().Is4In6() {
		family, level, freebind = "udp6", syscall.SOL_IPV6, ipv6Freebind
	}
	dialer := net.Dialer{
		LocalAddr: net.UDPAddrFromAddrPort(e.destination),
		Control: func(_, _ string, raw syscall.RawConn) error {
			var err error
			raw.Control(func(fd uintptr) {
				if err = syscall.SetsockoptInt(int(fd), syscall.SOL_SOCKET, syscall.SO_REUSEADDR, 1); err == nil {
					err = syscall.SetsockoptInt(int(fd), level, freebind, 1)
				}
			})
			return err
		},
	}
	connected, err := dialer.Dial(family, e.source.String())
	if err != nil {
		logf("answering from %v: %v", e.destination, err)
		return
	}
	reply := connected.(*net.UDPConn)
	defer reply.Close()
	if forContainerNames(e.destination) {
		go e.read(reply)
		e.answerNames(reply)
		return
	}
	host, err := openRelay(protocolUDP, e.destination)
	if err != nil {
		// Held until idle, so that what the program sends meanwhile is dropped rather than asked for again.
		e.drop(reply)
		return
	}
	defer host.Close()

	go e.read(reply)
	// What the host receives, from where the program sent.
	go func() {
		for {
			received, err := readMessage(host)
			if err != nil {
				reply.Close()
				return
			}
			if received.kind == messageDatagram {
				e.touch()
				reply.Write(received.payload)
			}
		}
	}()

	check := time.NewTicker(exchangeIdle / 3)
	defer check.Stop()
	for {
		select {
		case datagram := <-e.outgoing:
			e.touch()
			if writeMessage(host, messageDatagram, datagram) != nil {
				return
			}
		case <-check.C:
			if e.idle() {
				return
			}
		}
	}
}

// read passes the program's later datagrams, which arrive on the connected socket `reply`, to the exchange until it
// is closed.
func (e *exchange) read(reply *net.UDPConn) {
	buffer := make([]byte, 65536)
	for {
		count, err := reply.Read(buffer)
		if err != nil {
			if !errors.Is(err, net.ErrClosed) && !errors.Is(err, os.ErrDeadlineExceeded) {
				continue
			}
			return
		}
		select {
		case e.outgoing <- append([]byte(nil), buffer[:count]...):
		default:
		}
	}
}

// answerNames answers each question the program sends, as names.go does, until the exchange is idle.
func (e *exchange) answerNames(reply *net.UDPConn) {
	check := time.NewTicker(exchangeIdle / 3)
	defer check.Stop()
	for {
		select {
		case question := <-e.outgoing:
			e.touch()
			go func() {
				if answer := answerQuestion(question, true); answer != nil {
					reply.Write(answer)
				}
			}()
		case <-check.C:
			if e.idle() {
				return
			}
		}
	}
}

// drop reads and discards what the program sends until it has sent nothing for a while.
func (e *exchange) drop(reply *net.UDPConn) {
	buffer := make([]byte, 65536)
	for {
		reply.SetReadDeadline(time.Now().Add(exchangeIdle))
		select {
		case <-e.outgoing:
			continue
		default:
		}
		if _, err := reply.Read(buffer); err != nil {
			return
		}
	}
}
