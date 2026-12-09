// Package desktopnet is Tailscale's side of DesktopOS's network service: a
// tunnel as a [tun.Device], and the machine's default route.
package desktopnet

/*
#cgo CXXFLAGS: -std=c++23
#cgo pkg-config: base-cpp capnp-network
#include "desktopnet.h"
*/
import "C"

import (
	"errors"
	"fmt"
	"net/netip"
	"os"
	"sync"
	"syscall"
	"unsafe"

	"github.com/tailscale/wireguard-go/tun"
)

// batchSize is how many packets one Read or Write takes at most.
const batchSize = 128

// Tunnel is a tunnel the network service has, with this program as its
// provider. It is an interface of the machine's from when [Tunnel.Configure]
// gives it an address.
type Tunnel struct {
	mtu       int
	events    chan tun.Event
	closeOnce sync.Once

	// using is held for reading by whatever uses tunnel, and for writing to
	// free it.
	using  sync.RWMutex
	tunnel *C.DesktopTunnel // nil once closed

	mu    sync.Mutex
	name  string
	index int
}

var _ tun.Device = (*Tunnel)(nil)

// OpenTunnel opens a tunnel for packets of up to mtu bytes. The error is
// [syscall.EACCES] when the program may not provide one, as nothing started
// from a Terminal may.
func OpenTunnel(mtu int) (*Tunnel, error) {
	var opened *C.DesktopTunnel
	if err := errorOf(C.desktopTunnelOpen(&opened)); err != nil {
		return nil, fmt.Errorf("opening a tunnel: %w", err)
	}
	t := &Tunnel{
		mtu:    mtu,
		events: make(chan tun.Event, 1),
		tunnel: opened,
	}
	t.events <- tun.EventUp
	return t, nil
}

// Configure replaces the tunnel's addresses, at most one of each family, and
// its routes, each of a family with an address. With no address the machine has
// no interface for the tunnel.
func (t *Tunnel) Configure(addrs []netip.Addr, routes []netip.Prefix) error {
	t.using.RLock()
	defer t.using.RUnlock()
	if t.tunnel == nil {
		return os.ErrClosed
	}

	caddrs := make([]C.DesktopPrefix, 0, len(addrs))
	for _, addr := range addrs {
		caddrs = append(caddrs, prefixOf(netip.PrefixFrom(addr, addr.BitLen())))
	}
	croutes := make([]C.DesktopPrefix, 0, len(routes))
	for _, route := range routes {
		croutes = append(croutes, prefixOf(route))
	}

	var name [C.kDesktopNameSize]C.char
	var index C.uint32_t
	if err := errorOf(C.desktopTunnelConfigure(t.tunnel, C.uint32_t(t.mtu),
		unsafe.SliceData(caddrs), C.size_t(len(caddrs)),
		unsafe.SliceData(croutes), C.size_t(len(croutes)),
		&name[0], &index)); err != nil {
		return err
	}

	t.mu.Lock()
	defer t.mu.Unlock()
	t.name, t.index = C.GoString(&name[0]), int(index)
	return nil
}

// Interface returns the name and index of the tunnel's interface, which are ""
// and 0 while it has none.
func (t *Tunnel) Interface() (name string, index int) {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.name, t.index
}

// Name implements [tun.Device]. The name is "" until the tunnel has an address.
func (t *Tunnel) Name() (string, error) {
	name, _ := t.Interface()
	return name, nil
}

// Read implements [tun.Reader]. It waits for one packet, and takes with it
// those that are there already and surely fit.
func (t *Tunnel) Read(slab []byte, packets []tun.ReadPacket) (n int, err error) {
	t.using.RLock()
	defer t.using.RUnlock()
	if t.tunnel == nil {
		return 0, os.ErrClosed
	}

	offset := tun.ReadPacketSpacing
	for n < min(len(packets), batchSize) {
		room := len(slab) - tun.ReadPacketSpacing - offset
		if room < t.mtu && n > 0 {
			break
		}
		if room <= 0 {
			return n, tun.ErrTooManySegments
		}
		var length C.size_t
		switch err := errorOf(C.desktopTunnelReceive(t.tunnel, (*C.uint8_t)(&slab[offset]), C.size_t(room),
			C.bool(n == 0), &length)); err {
		case nil:
		case syscall.ETIMEDOUT:
			return n, nil
		case syscall.EMSGSIZE:
			// The packet was dropped.
			continue
		case syscall.ENETDOWN:
			// Either this end was closed or the service has gone.
			return n, os.ErrClosed
		default:
			return n, err
		}
		packets[n] = tun.ReadPacket{Offset: offset, Size: int(length)}
		offset += int(length) + tun.ReadPacketSpacing
		n++
	}
	return n, nil
}

// Write implements [tun.Device].
func (t *Tunnel) Write(bufs [][]byte, offset int) (int, error) {
	t.using.RLock()
	defer t.using.RUnlock()
	if t.tunnel == nil {
		return 0, os.ErrClosed
	}

	var errs []error
	written := 0
	for i, buf := range bufs {
		packet := buf[offset:]
		if len(packet) == 0 {
			continue
		}
		// The last tells the service of them all.
		more := i+1 < len(bufs)
		switch err := errorOf(C.desktopTunnelSend(t.tunnel, (*C.uint8_t)(&packet[0]), C.size_t(len(packet)),
			C.bool(more))); err {
		case nil:
			written++
		case syscall.ENETDOWN:
			return written, os.ErrClosed
		default:
			errs = append(errs, err)
		}
	}
	return written, errors.Join(errs...)
}

// MTU implements [tun.Device].
func (t *Tunnel) MTU() (int, error) { return t.mtu, nil }

// File implements [tun.Queue]. A tunnel has no file.
func (t *Tunnel) File() *os.File { return nil }

// Events implements [tun.Device].
func (t *Tunnel) Events() <-chan tun.Event { return t.events }

// BatchSize implements [tun.Device].
func (t *Tunnel) BatchSize() int { return batchSize }

// Close implements [tun.Device]. It takes the interface away and ends a Read
// that waits.
func (t *Tunnel) Close() error {
	t.closeOnce.Do(func() {
		C.desktopTunnelClose(t.tunnel)
		close(t.events)

		t.using.Lock()
		defer t.using.Unlock()
		C.desktopTunnelFree(t.tunnel)
		t.tunnel = nil
	})
	return nil
}

func errorOf(code C.int) error {
	if code == 0 {
		return nil
	}
	return syscall.Errno(code)
}

func prefixOf(prefix netip.Prefix) (p C.DesktopPrefix) {
	addr := prefix.Addr()
	for i, b := range addr.AsSlice() {
		p.address[i] = C.uint8_t(b)
	}
	p.ipv6 = C.bool(addr.Is6())
	p.length = C.uint8_t(prefix.Bits())
	return p
}
