package dns

import (
	"fmt"

	"tailscale.com/control/controlknobs"
	"tailscale.com/health"
	"tailscale.com/net/desktopnet"
	"tailscale.com/types/logger"
	"tailscale.com/util/dnsname"
	"tailscale.com/util/eventbus"
	"tailscale.com/util/syspolicy/policyclient"
)

// NewOSConfigurator returns the configurator of the tunnel this program has
// open. Without one, in userspace networking mode or to clean up, there is
// nothing to configure: what a tunnel said of names went with it.
func NewOSConfigurator(logger.Logf, *health.Tracker, *eventbus.Bus, policyclient.Client, *controlknobs.Knobs, string) (OSConfigurator, error) {
	tunnel := desktopnet.Opened()
	if tunnel == nil {
		return NewNoopManager()
	}
	return &tunnelManager{tunnel: tunnel}, nil
}

// tunnelManager gives the network service the tunnel's DNS servers and
// domains. The service asks the machine's own servers about other names, and
// about every name this program looks up.
type tunnelManager struct {
	tunnel *desktopnet.Tunnel
}

func (m *tunnelManager) SupportsSplitDNS() bool { return true }

func (m *tunnelManager) SetDNS(cfg OSConfig) error {
	dns := desktopnet.DNS{
		Servers: cfg.Nameservers,
		Domains: names(cfg.MatchDomains),
		Search:  names(cfg.SearchDomains),
	}
	if err := m.tunnel.SetDNS(dns); err != nil {
		return fmt.Errorf("giving the tunnel %d DNS servers and %d domains: %w",
			len(dns.Servers), len(dns.Domains)+len(dns.Search), err)
	}
	return nil
}

func (m *tunnelManager) GetBaseConfig() (OSConfig, error) {
	return OSConfig{}, ErrGetBaseConfigNotSupported
}

func (m *tunnelManager) Close() error { return m.SetDNS(OSConfig{}) }

func names(domains []dnsname.FQDN) (names []string) {
	for _, domain := range domains {
		names = append(names, domain.WithoutTrailingDot())
	}
	return names
}
