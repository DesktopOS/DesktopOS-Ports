// The network service as cgo sees it, over <network/tunnel.h> and the Network interface.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Functions that can fail return an errno value, or zero.

// An address, IPv4 in the first four bytes, and how many of its leading bits matter.
typedef struct {
  uint8_t address[16];
  bool ipv6;
  uint8_t length;
} DesktopPrefix;

enum { kDesktopNameSize = 64 };

// What a tunnel is to be: desktop::network::TunnelConfiguration.
typedef struct {
  uint32_t mtu;
  const DesktopPrefix *addresses;
  size_t addressCount;
  const DesktopPrefix *routes;
  size_t routeCount;
  const DesktopPrefix *dnsServers;
  size_t dnsServerCount;
  // Domains, each with a newline after it.
  const char *dnsDomains;
  const char *searchDomains;
} DesktopTunnelConfiguration;

// A tunnel: desktop::network::TunnelProvider in <network/tunnel.h>, which says what each call does.
// One thread may receive while another sends and a third configures or closes. Nothing may be using
// a tunnel that is freed.
typedef struct DesktopTunnel DesktopTunnel;

int desktopTunnelOpen(DesktopTunnel **tunnel);
void desktopTunnelClose(DesktopTunnel *tunnel);
void desktopTunnelFree(DesktopTunnel *tunnel);

// `name` has room for kDesktopNameSize bytes. It is empty, and `index` zero, when the tunnel has no
// addresses and so no interface.
int desktopTunnelConfigure(DesktopTunnel *tunnel, const DesktopTunnelConfiguration *configuration,
                           char *name, uint32_t *index);

// `url` is empty once no one has to sign in.
int desktopTunnelSignIn(DesktopTunnel *tunnel, const char *url);

// ETIMEDOUT when there is no packet and `wait` is false.
int desktopTunnelReceive(DesktopTunnel *tunnel, uint8_t *packet, size_t capacity, bool wait,
                         size_t *length);
int desktopTunnelSend(DesktopTunnel *tunnel, const uint8_t *packet, size_t length, bool more);

// The interface packets for elsewhere leave by, which is never a tunnel. IPv4's when the machine
// has one, and otherwise IPv6's.
typedef struct {
  // Which configuration this is, for desktopNetworkDefaultRoute's `since`.
  uint64_t generation;
  // Empty, with a zero index, when the machine has no such interface.
  char name[kDesktopNameSize];
  uint32_t index;
  // For IPv4, the router, and this machine's address on the same interface.
  bool ipv4;
  uint8_t gateway[4];
  uint8_t address[4];
} DesktopDefaultRoute;

// A connection to the network service, which one thread uses at a time.
typedef struct DesktopNetwork DesktopNetwork;

int desktopNetworkOpen(DesktopNetwork **network);
void desktopNetworkFree(DesktopNetwork *network);

// With a zero `since`, the default route now. With a generation, waits until the machine's network
// configuration is another, in any respect.
int desktopNetworkDefaultRoute(DesktopNetwork *network, uint64_t since, DesktopDefaultRoute *route);

#ifdef __cplusplus
}
#endif
