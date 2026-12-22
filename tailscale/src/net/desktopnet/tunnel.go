// Package desktopnet is Tailscale's side of DesktopOS's network service: a
// tunnel as a [tun.Device], and the machine's default route.
package desktopnet

/*
#cgo CXXFLAGS: -std=c++23
#cgo pkg-config: base-cpp capnp-network
#include "desktopnet.h"
#include <stdlib.h>
*/
import "C"

import (
	"errors"
	"fmt"
	"net/netip"
	"os"
	"runtime"
	"slices"
	"strings"
	"sync"
	"sync/atomic"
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

	// mu is also held while the network service is told of a change, so that
	// the last told is the last made.
	mu     sync.Mutex
	name   string
	index  int
	addrs  []netip.Addr
	routes []netip.Prefix
	dns    DNS
}

var _ tun.Device = (*Tunnel)(nil)

// DNS is what a tunnel says of names.
type DNS struct {
	// Servers are asked about the names in Domains, or about every name
	// when there are no domains.
	Servers []netip.Addr
	Domains []string
	// Search are the domains a name without a dot is looked up in.
	Search []string
}

// opened is the program's tunnel, while it has one.
var opened atomic.Pointer[Tunnel]

// Opened returns the tunnel that [OpenTunnel] last opened, or nil when it has
// opened none or the tunnel is closed. It is for what Tailscale gives no more
// than the interface's name, which a tunnel lacks at first.
func Opened() *Tunnel { return opened.Load() }

// OpenTunnel opens a tunnel for packets of up to mtu bytes. The error is
// [syscall.EACCES] when the program may not provide one, as nothing started
// from a Terminal may.
func OpenTunnel(mtu int) (*Tunnel, error) {
	var tunnel *C.DesktopTunnel
	if err := errorOf(C.desktopTunnelOpen(&tunnel)); err != nil {
		return nil, fmt.Errorf("opening a tunnel: %w", err)
	}
	t := &Tunnel{
		mtu:    mtu,
		events: make(chan tun.Event, 1),
		tunnel: tunnel,
	}
	t.events <- tun.EventUp
	opened.Store(t)
	return t, nil
}

// Configure replaces the tunnel's addresses, at most one of each family, and
// its routes, each of a family with an address. With no address the machine has
// no interface for the tunnel.
func (t *Tunnel) Configure(addrs []netip.Addr, routes []netip.Prefix) error {
	t.mu.Lock()
	defer t.mu.Unlock()
	if err := t.apply(addrs, routes, t.dns); err != nil {
		return err
	}
	t.addrs, t.routes = slices.Clone(addrs), slices.Clone(routes)
	return nil
}

// SetDNS replaces what the tunnel says of names, which counts while it has an
// address.
func (t *Tunnel) SetDNS(dns DNS) error {
	t.mu.Lock()
	defer t.mu.Unlock()
	if err := t.apply(t.addrs, t.routes, dns); err != nil {
		return err
	}
	t.dns = dns
	return nil
}

// apply gives the network service a whole configuration, which is the only kind
// it takes. t.mu is held.
func (t *Tunnel) apply(addrs []netip.Addr, routes []netip.Prefix, dns DNS) error {
	t.using.RLock()
	defer t.using.RUnlock()
	if t.tunnel == nil {
		return os.ErrClosed
	}
	if len(addrs) == 0 {
		dns = DNS{}
	}

	var pinner runtime.Pinner
	defer pinner.Unpin()
	prefixes := func(list []C.DesktopPrefix) (*C.DesktopPrefix, C.size_t) {
		if len(list) == 0 {
			return nil, 0
		}
		pinner.Pin(&list[0])
		return &list[0], C.size_t(len(list))
	}
	lines := func(list []string) *C.char {
		var text strings.Builder
		for _, each := range list {
			text.WriteString(each + "\n")
		}
		return C.CString(text.String())
	}

	configuration := C.DesktopTunnelConfiguration{mtu: C.uint32_t(t.mtu)}
	configuration.addresses, configuration.addressCount = prefixes(hosts(addrs))
	configuration.dnsServers, configuration.dnsServerCount = prefixes(hosts(dns.Servers))
	var croutes []C.DesktopPrefix
	for _, route := range routes {
		croutes = append(croutes, prefixOf(route))
	}
	configuration.routes, configuration.routeCount = prefixes(croutes)
	configuration.dnsDomains = lines(dns.Domains)
	defer C.free(unsafe.Pointer(configuration.dnsDomains))
	configuration.searchDomains = lines(dns.Search)
	defer C.free(unsafe.Pointer(configuration.searchDomains))

	var name [C.kDesktopNameSize]C.char
	var index C.uint32_t
	if err := errorOf(C.desktopTunnelConfigure(t.tunnel, &configuration, &name[0], &index)); err != nil {
		return err
	}
	t.name, t.index = C.GoString(&name[0]), int(index)
	return nil
}

// SignIn says at which page a person signs in to the tunnel's network, for
// Settings to open, or with "" that no one has to.
func (t *Tunnel) SignIn(page string) error {
	t.using.RLock()
	defer t.using.RUnlock()
	if t.tunnel == nil {
		return os.ErrClosed
	}
	cpage := C.CString(page)
	defer C.free(unsafe.Pointer(cpage))
	return errorOf(C.desktopTunnelSignIn(t.tunnel, cpage))
}

// Interface returns the name and index of the tunnel's interface, which are ""
// and 0 while it has none.
func (t *Tunnel) Interface() (name string, index int) {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.name, t.index
}

// Address returns the tunnel's address of one family. It is not valid while the
// tunnel has none.
func (t *Tunnel) Address(ipv6 bool) netip.Addr {
	t.mu.Lock()
	defer t.mu.Unlock()
	for _, addr := range t.addrs {
		if addr.Is6() == ipv6 {
			return addr
		}
	}
	return netip.Addr{}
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
		opened.CompareAndSwap(t, nil)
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

func hosts(addrs []netip.Addr) (prefixes []C.DesktopPrefix) {
	for _, addr := range addrs {
		prefixes = append(prefixes, prefixOf(netip.PrefixFrom(addr, addr.BitLen())))
	}
	return prefixes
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
