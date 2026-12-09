package tstun

import (
	"errors"
	"syscall"

	"github.com/tailscale/wireguard-go/tun"
	"tailscale.com/net/desktopnet"
	"tailscale.com/types/logger"
)

// New returns a tunnel of the network service's. tunName is ignored: the service
// names the interface, once the router gives it an address, so the name returned
// is "".
func New(logf logger.Logf, tunName string) (tun.Device, string, error) {
	dev, err := desktopnet.OpenTunnel(int(DefaultTUNMTU()))
	if err != nil {
		return nil, "", err
	}
	return dev, "", nil
}

// Diagnose explains why New failed.
func Diagnose(logf logger.Logf, tunName string, err error) {
	if errors.Is(err, syscall.EACCES) {
		logf("only a tailscaled the system starts, as an approved tunnel provider, may have a tunnel")
	}
}
