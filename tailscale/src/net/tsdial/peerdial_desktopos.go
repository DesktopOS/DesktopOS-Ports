package tsdial

import (
	"context"
	"errors"
	"strings"
	"syscall"

	"tailscale.com/net/desktopnet"
)

func init() {
	peerDialControlFunc = func(*Dialer) func(context.Context, string, string, syscall.RawConn) error {
		return bindToTunnel
	}
}

// bindToTunnel has a socket of the daemon's own reach a peer through the tunnel,
// by binding it to the tunnel's address. The network service keeps what a
// provider sends out of every tunnel otherwise, since most of it is for the
// other side of one.
func bindToTunnel(_ context.Context, network, _ string, c syscall.RawConn) error {
	ipv6 := strings.HasSuffix(network, "6")
	tunnel := desktopnet.Opened()
	if tunnel == nil {
		return errors.New("there is no tunnel to reach a peer through")
	}
	addr := tunnel.Address(ipv6)
	if !addr.IsValid() {
		return errors.New("the tunnel has no address to reach a peer from")
	}
	var local syscall.Sockaddr
	if ipv6 {
		local = &syscall.SockaddrInet6{Addr: addr.As16()}
	} else {
		local = &syscall.SockaddrInet4{Addr: addr.As4()}
	}
	var bound error
	if err := c.Control(func(fd uintptr) { bound = syscall.Bind(int(fd), local) }); err != nil {
		return err
	}
	return bound
}
