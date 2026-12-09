#include "desktopnet.h"
#include <algorithm>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <errno.h>
#include <exception>
#include <network.capnp.h>
#include <network.rpc.h>
#include <network/tunnel.h>
#include <string.h>
#include <string>
#include <string_view>
#include <vector>

using namespace desktop;

struct DesktopTunnel {
  network::TunnelProvider provider;
};

struct DesktopNetwork {
  explicit DesktopNetwork(base::Channel channel)
      : transport(std::move(channel), rpc::Network::kInterfaceId), client(transport) {}

  base::rpc::Client transport;
  rpc::Network::Client client;
};

namespace {
// No exception may reach Go.
template <typename Body> int guarded(Body &&body) {
  try {
    return body();
  } catch (const std::bad_alloc &) {
    return ENOMEM;
  } catch (const std::exception &) {
    return EIO;
  }
}

network::Prefix prefixOf(const DesktopPrefix &prefix) {
  network::Prefix result;
  result.address.ipv6 = prefix.ipv6;
  std::copy_n(prefix.address, prefix.ipv6 ? 16 : 4, result.address.bytes.begin());
  result.length = prefix.length;
  return result;
}

std::vector<std::string> linesOf(std::string_view text) {
  std::vector<std::string> lines;
  for (size_t end = 0; (end = text.find('\n')) != text.npos; text.remove_prefix(end + 1)) {
    lines.emplace_back(text.substr(0, end));
  }
  return lines;
}

void setName(char (&destination)[kDesktopNameSize], std::string_view name) {
  auto length = std::min(name.size(), sizeof(destination) - 1);
  memcpy(destination, name.data(), length);
  destination[length] = 0;
}

bool isTunnel(std::string_view name) { return name.starts_with("tunnel/"); }
} // namespace

int desktopTunnelOpen(DesktopTunnel **tunnel) {
  return guarded([&] {
    auto opened = std::make_unique<DesktopTunnel>();
    if (auto error = opened->provider.open()) {
      return error;
    }
    *tunnel = opened.release();
    return 0;
  });
}

void desktopTunnelClose(DesktopTunnel *tunnel) { tunnel->provider.close(); }
void desktopTunnelFree(DesktopTunnel *tunnel) { delete tunnel; }

int desktopTunnelConfigure(DesktopTunnel *tunnel, const DesktopTunnelConfiguration *given,
                           char *name, uint32_t *index) {
  return guarded([&] {
    network::TunnelConfiguration configuration;
    configuration.mtu = given->mtu;
    for (size_t at = 0; at < given->addressCount; ++at) {
      configuration.addresses.push_back(prefixOf(given->addresses[at]).address);
    }
    for (size_t at = 0; at < given->routeCount; ++at) {
      configuration.routes.push_back(prefixOf(given->routes[at]));
    }
    for (size_t at = 0; at < given->dnsServerCount; ++at) {
      configuration.dnsServers.push_back(prefixOf(given->dnsServers[at]).address);
    }
    configuration.dnsDomains = linesOf(given->dnsDomains);
    configuration.searchDomains = linesOf(given->searchDomains);
    if (auto error = tunnel->provider.configure(configuration)) {
      return error;
    }
    setName(*reinterpret_cast<char (*)[kDesktopNameSize]>(name), tunnel->provider.name());
    *index = tunnel->provider.index();
    return 0;
  });
}

int desktopTunnelSignIn(DesktopTunnel *tunnel, const char *url) {
  return guarded([&] { return tunnel->provider.signIn(url); });
}

int desktopTunnelReceive(DesktopTunnel *tunnel, uint8_t *packet, size_t capacity, bool wait,
                         size_t *length) {
  return guarded([&] {
    return tunnel->provider.receive({packet, capacity}, *length,
                                    wait ? base::kForever : base::Deadline{});
  });
}

int desktopTunnelSend(DesktopTunnel *tunnel, const uint8_t *packet, size_t length, bool more) {
  return guarded([&] { return tunnel->provider.send({packet, length}, more); });
}

int desktopNetworkOpen(DesktopNetwork **network) {
  return guarded([&] {
    auto reached = base::openService("network");
    if (!reached.ok()) {
      return reached.status() == SystemCallError::kAccessDenied ? EACCES : ENETDOWN;
    }
    *network = new DesktopNetwork(reached.handles.service.take());
    return 0;
  });
}

void desktopNetworkFree(DesktopNetwork *network) { delete network; }

int desktopNetworkDefaultRoute(DesktopNetwork *network, uint64_t since,
                               DesktopDefaultRoute *route) {
  return guarded([&] {
    auto request = network->client.configurationRequest();
    request.setSince(since);
    auto answered = request.send().wait();
    if (!answered.ok()) {
      return ENETDOWN;
    }
    auto configuration = answered.results();
    *route = {};
    route->generation = configuration.getGeneration();

    for (auto candidate : configuration.getRoutes()) {
      auto destination = candidate.getDestination();
      std::string_view name = candidate.getInterface().cStr();
      if (candidate.getPrefixLength() || !candidate.isGateway() || isTunnel(name)) {
        continue;
      }
      if (route->ipv4 || (destination.isIpv6() && route->name[0])) {
        continue;
      }
      setName(route->name, name);
      if (destination.isIpv4() && candidate.getGateway().isIpv4() &&
          candidate.getGateway().getIpv4().size() == sizeof(route->gateway)) {
        route->ipv4 = true;
        memcpy(route->gateway, candidate.getGateway().getIpv4().begin(), sizeof(route->gateway));
      }
    }

    for (auto interface : configuration.getInterfaces()) {
      if (!route->name[0] || std::string_view(interface.getName().cStr()) != route->name) {
        continue;
      }
      route->index = interface.getIndex();
      for (auto assigned : interface.getAddresses()) {
        auto address = assigned.getAddress();
        if (address.isIpv4() && address.getIpv4().size() == sizeof(route->address)) {
          memcpy(route->address, address.getIpv4().begin(), sizeof(route->address));
        }
      }
    }
    return 0;
  });
}
