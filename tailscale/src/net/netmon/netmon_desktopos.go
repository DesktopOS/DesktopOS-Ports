package netmon

import (
	"errors"
	"net/netip"
	"sync"

	"tailscale.com/net/desktopnet"
	"tailscale.com/types/logger"
	"tailscale.com/util/eventbus"
)

func init() {
	likelyHomeRouterIP = func() (gateway, self netip.Addr, ok bool) {
		route, err := desktopnet.ReadDefaultRoute()
		if err != nil || !route.Gateway.IsPrivate() {
			return gateway, self, false
		}
		return route.Gateway, route.Self, true
	}
}

func defaultRoute() (d DefaultRouteDetails, err error) {
	route, err := desktopnet.ReadDefaultRoute()
	if err != nil {
		return d, err
	}
	if route.Name == "" {
		return d, errors.New("no default route")
	}
	d.InterfaceName = route.Name
	d.InterfaceIndex = route.Index
	return d, nil
}

// serviceMon learns of changes from the network service, which answers a
// question about its configuration once it has another.
type serviceMon struct {
	closeOnce sync.Once
	stop      chan struct{}
	changes   chan error
}

func newOSMon(_ *eventbus.Bus, logf logger.Logf, m *Monitor) (osMon, error) {
	network, route, err := openNetwork()
	if err != nil {
		logf("the network service is out of reach, so polling: %v", err)
		return newPollingMon(logf, m)
	}
	mon := &serviceMon{stop: make(chan struct{}), changes: make(chan error)}
	go mon.watch(network, route.Generation)
	return mon, nil
}

func openNetwork() (*desktopnet.Network, desktopnet.DefaultRoute, error) {
	network, err := desktopnet.OpenNetwork()
	if err != nil {
		return nil, desktopnet.DefaultRoute{}, err
	}
	route, err := network.DefaultRoute(0)
	if err != nil {
		network.Close()
		return nil, route, err
	}
	return network, route, nil
}

// watch reports each change, or why there was no answer. Nothing interrupts a
// question, so after Close this stays until the next change.
func (m *serviceMon) watch(network *desktopnet.Network, since uint64) {
	for {
		var err error
		if network == nil {
			// The service has started again, and what it has now may differ.
			var route desktopnet.DefaultRoute
			network, route, err = openNetwork()
			since = route.Generation
		} else {
			var route desktopnet.DefaultRoute
			if route, err = network.DefaultRoute(since); err != nil {
				network.Close()
				network = nil
			}
			since = route.Generation
		}
		select {
		case m.changes <- err:
		case <-m.stop:
			if network != nil {
				network.Close()
			}
			return
		}
	}
}

func (m *serviceMon) Receive() (message, error) {
	select {
	case err := <-m.changes:
		if err != nil {
			return nil, err
		}
		return unspecifiedMessage{}, nil
	case <-m.stop:
		return nil, errors.New("closed")
	}
}

func (m *serviceMon) Close() error {
	m.closeOnce.Do(func() { close(m.stop) })
	return nil
}

type unspecifiedMessage struct{}

func (unspecifiedMessage) ignore() bool { return false }
