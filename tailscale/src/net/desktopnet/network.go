package desktopnet

// #include "desktopnet.h"
import "C"

import (
	"net/netip"
)

// DefaultRoute is the interface packets for elsewhere leave by. It is never a
// tunnel, this program's or another's.
type DefaultRoute struct {
	// Name and Index are "" and 0 when there is none.
	Name  string
	Index int

	// Gateway is the IPv4 router and Self this machine's address on the same
	// interface, where it has an IPv4 default route.
	Gateway, Self netip.Addr

	// Generation numbers the network configuration this was read from.
	Generation uint64
}

// Network is a connection to the network service. One goroutine uses it at a
// time.
type Network struct {
	network *C.DesktopNetwork
}

// OpenNetwork connects to the network service.
func OpenNetwork() (*Network, error) {
	var opened *C.DesktopNetwork
	if err := errorOf(C.desktopNetworkOpen(&opened)); err != nil {
		return nil, err
	}
	return &Network{opened}, nil
}

// DefaultRoute returns the default route now, if since is 0, and otherwise once
// the machine's network configuration is another than the one since numbers,
// whether or not its default route is.
func (n *Network) DefaultRoute(since uint64) (DefaultRoute, error) {
	var read C.DesktopDefaultRoute
	if err := errorOf(C.desktopNetworkDefaultRoute(n.network, C.uint64_t(since), &read)); err != nil {
		return DefaultRoute{}, err
	}
	route := DefaultRoute{
		Name:       C.GoString(&read.name[0]),
		Index:      int(read.index),
		Generation: uint64(read.generation),
	}
	if read.ipv4 {
		route.Gateway = addrOf(read.gateway)
		route.Self = addrOf(read.address)
	}
	return route, nil
}

// Close closes the connection.
func (n *Network) Close() { C.desktopNetworkFree(n.network) }

// ReadDefaultRoute returns the default route now, through a connection of its
// own.
func ReadDefaultRoute() (DefaultRoute, error) {
	n, err := OpenNetwork()
	if err != nil {
		return DefaultRoute{}, err
	}
	defer n.Close()
	return n.DefaultRoute(0)
}

func addrOf(bytes [4]C.uint8_t) netip.Addr {
	return netip.AddrFrom4([4]byte{byte(bytes[0]), byte(bytes[1]), byte(bytes[2]), byte(bytes[3])})
}
