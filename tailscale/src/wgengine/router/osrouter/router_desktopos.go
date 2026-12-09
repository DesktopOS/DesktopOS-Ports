package osrouter

import (
	"errors"
	"fmt"
	"net/netip"

	"tailscale.com/net/desktopnet"
	"tailscale.com/net/netmon"
	"tailscale.com/types/logger"
	"tailscale.com/wgengine/router"
)

func init() {
	router.HookNewUserspaceRouter.Set(func(opts router.NewOpts) (router.Router, error) {
		tunnel, ok := opts.Tun.(*desktopnet.Tunnel)
		if !ok {
			return nil, fmt.Errorf("%T is not a tunnel of the network service's", opts.Tun)
		}
		return &tunnelRouter{logf: opts.Logf, netMon: opts.NetMon, tunnel: tunnel}, nil
	})
}

// tunnelRouter gives the network service the addresses and routes of the
// tunnel, which go with it when this program ends. LocalRoutes are not needed:
// the subnets the machine is on come before a tunnel's routes.
type tunnelRouter struct {
	logf   logger.Logf
	netMon *netmon.Monitor // may be nil
	tunnel *desktopnet.Tunnel
}

func (r *tunnelRouter) Up() error { return nil }

func (r *tunnelRouter) Set(cfg *router.Config) error {
	if cfg == nil {
		cfg = &shutdownConfig
	}

	var addrs []netip.Addr
	var has4, has6 bool
	for _, prefix := range cfg.LocalAddrs {
		has := &has4
		if prefix.Addr().Is6() {
			has = &has6
		}
		if *has {
			return errors.New("a tunnel has at most one address of each family")
		}
		*has = true
		addrs = append(addrs, prefix.Addr())
	}

	// A route needs an address of its family to send from.
	var routes []netip.Prefix
	for _, route := range cfg.Routes {
		if route.Addr().Is4() && has4 || route.Addr().Is6() && has6 {
			routes = append(routes, route)
		}
	}

	before, _ := r.tunnel.Interface()
	if err := r.tunnel.Configure(addrs, routes); err != nil {
		return fmt.Errorf("configuring the tunnel with %d routes: %w", len(routes), err)
	}
	name, index := r.tunnel.Interface()
	if name == before {
		return nil
	}

	// The monitor may have seen the interface before it was told whose it is.
	r.logf("the interface is %q", name)
	netmon.SetTailscaleInterfaceProps(name, index)
	if r.netMon != nil {
		r.netMon.InjectEvent()
	}
	return nil
}

func (r *tunnelRouter) Close() error { return r.Set(nil) }
