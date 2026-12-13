package main

// Servers in Linux, which the host can connect to. While commands run, and for a while after the last ends, the
// agent looks for TCP sockets listening on loopback or every address, other than its own, and tells the monitor
// which ports they are on whenever that changes. The monitor listens on the host's loopback at each, and passes each
// connection it takes to the agent's forward port, saying where to; the agent connects there and relays it. See
// DesktopOS's services/machines/agent.md.

import (
	"bufio"
	"encoding/binary"
	"encoding/hex"
	"net"
	"net/netip"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"
)

const (
	// How often the agent looks for listening sockets, and for how long after the last command has ended.
	listeningInterval = time.Second
	listeningAfter    = 5 * time.Second

	// How long connecting to a server in Linux may take.
	forwardTimeout = 5 * time.Second

	// /proc/net/tcp's state for a listening socket.
	stateListen = "0A"
)

var commands = struct {
	sync.Mutex
	running int
	ended   time.Time
	started chan struct{}
}{started: make(chan struct{}, 1)}

func commandStarted() {
	commands.Lock()
	commands.running++
	commands.Unlock()
	select {
	case commands.started <- struct{}{}:
	default:
	}
}

func commandEnded() {
	commands.Lock()
	commands.running--
	if commands.running == 0 {
		commands.ended = time.Now()
	}
	commands.Unlock()
}

// watchListening sends the ports Linux's servers listen on with `send` whenever they change, while commands run and
// for listeningAfter once the last has ended.
func watchListening(send func(kind uint32, payload []byte) error) {
	var told []uint16
	for {
		commands.Lock()
		looking := commands.running > 0 || time.Since(commands.ended) < listeningAfter
		commands.Unlock()
		if !looking {
			<-commands.started
			continue
		}
		ports := listeningPorts()
		if !slices.Equal(ports, told) {
			payload := binary.LittleEndian.AppendUint32(nil, uint32(len(ports)))
			for _, port := range ports {
				payload = binary.LittleEndian.AppendUint32(payload, uint32(port))
			}
			// Without the control connection, they are sent once it is back.
			if err := send(messageListening, payload); err == nil {
				told = ports
			}
		}
		time.Sleep(listeningInterval)
	}
}

// listeningPorts returns the ports, in order, of TCP sockets listening on loopback or every address, but for the
// agent's own.
func listeningPorts() []uint16 {
	own := ownSockets()
	found := map[uint16]bool{}
	for _, table := range []string{"/proc/net/tcp", "/proc/net/tcp6"} {
		file, err := os.Open(table)
		if err != nil {
			continue
		}
		lines := bufio.NewScanner(file)
		lines.Scan()
		for lines.Scan() {
			columns := strings.Fields(lines.Text())
			if len(columns) < 10 || columns[3] != stateListen || own[columns[9]] {
				continue
			}
			address, port, ok := parseEndpoint(columns[1])
			if ok && (address.IsLoopback() || address.IsUnspecified()) {
				found[port] = true
			}
		}
		file.Close()
	}
	ports := make([]uint16, 0, len(found))
	for port := range found {
		ports = append(ports, port)
	}
	slices.Sort(ports)
	return ports
}

// parseEndpoint reads /proc/net/tcp's "address:port": the address as the kernel's words in this machine's order, which
// is little-endian on both architectures, and the port in hexadecimal.
func parseEndpoint(text string) (netip.Addr, uint16, bool) {
	hexAddress, hexPort, found := strings.Cut(text, ":")
	bytes, err := hex.DecodeString(hexAddress)
	port, portErr := strconv.ParseUint(hexPort, 16, 16)
	if !found || err != nil || portErr != nil || (len(bytes) != 4 && len(bytes) != 16) {
		return netip.Addr{}, 0, false
	}
	for word := 0; word < len(bytes); word += 4 {
		value := binary.BigEndian.Uint32(bytes[word:])
		binary.LittleEndian.PutUint32(bytes[word:], value)
	}
	address, _ := netip.AddrFromSlice(bytes)
	return address.Unmap(), uint16(port), true
}

// ownSockets returns the inodes of the agent's sockets, as /proc/net/tcp names them.
func ownSockets() map[string]bool {
	own := map[string]bool{}
	links, _ := filepath.Glob("/proc/self/fd/*")
	for _, link := range links {
		target, err := os.Readlink(link)
		if inode, found := strings.CutPrefix(target, "socket:["); err == nil && found {
			own[strings.TrimSuffix(inode, "]")] = true
		}
	}
	return own
}

// serveForwards takes the monitor's connections to servers in Linux.
func serveForwards() {
	listener, err := vsockListen(forwardPort)
	if err != nil {
		logf("listening for forwarded connections: %v", err)
		return
	}
	for {
		connection, err := vsockAccept(listener, true)
		if err != nil {
			logf("accepting a forwarded connection: %v", err)
			time.Sleep(time.Second)
			continue
		}
		go forward(connection)
	}
}

// forward connects to the server a Forward message names, at the loopback address of the family the host's
// connection came in on and then of the other, and relays the host's connection to it. The host's is closed if
// neither can be had.
func forward(host *os.File) {
	request, err := readMessage(host)
	body := fields{bytes: request.payload}
	family := body.u32()
	port := body.u32()
	if err != nil || request.kind != messageForward || body.failed || port == 0 || port > 65535 {
		host.Close()
		return
	}
	addresses := []string{"127.0.0.1", "::1"}
	if family == 6 {
		addresses[0], addresses[1] = addresses[1], addresses[0]
	}
	for _, address := range addresses {
		server, err := net.DialTimeout("tcp", net.JoinHostPort(address, strconv.Itoa(int(port))), forwardTimeout)
		if err == nil {
			relay(server.(*net.TCPConn), host)
			return
		}
	}
	host.Close()
}
