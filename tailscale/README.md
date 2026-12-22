# Tailscale

This port builds [Tailscale 1.106.4](../external/tailscale), a mesh VPN client built on WireGuard and
written in Go, as the `tailscale` bundle for aarch64 and x86_64, with the SDK's `desktop-go` and cgo
(see [Go ports](../README.md#go-ports)). The tailnet is a
[tunnel](https://github.com/desktopos/DesktopOS/blob/master/services/network.md#tunnels) of the network
service's, which any program reaches with ordinary sockets. Started from a Terminal, where no program may
provide a tunnel, `tailscaled` uses its own network stack instead, its userspace networking mode, and
can offer programs a proxy.

## Building and installing

```sh
./ports.py build tailscale --arch all
```

stages `out/<arch>/tailscale`:

```
tailscale/tailscale                the daemon and the command
tailscale/tailscaled               a link to it
tailscale/Icons.icons              its pictures on the bar, from icons.json
tailscale/Licenses/Tailscale.txt   upstream's LICENSE
```

It is one program, as upstream's `build_dist.sh --box` builds it: the command when it is run as
`tailscale`, and the daemon otherwise.

For a QEMU run, with the machine stopped, `./ports.py install tailscale` puts it in the production
build's data volume as `/User/Apps/tailscale`.

## Running it

Turn it on in Settings, on the VPN page. The network service then keeps it running as a
[tunnel provider](https://github.com/desktopos/DesktopOS/blob/master/services/network.md#providers). The
first time, the system asks whether it may route the computer's traffic. Until the device is signed in,
the page has a Sign In button, which opens Tailscale's page in the browser. What the daemon prints goes to
the system's log.

The tailnet names the device after the computer's
[host name](https://github.com/desktopos/DesktopOS/blob/master/services/network.md#the-host-name), Host
name on Settings' Network page, which the daemon reads as it starts. After changing it, turn Tailscale off
and on again for the tailnet to hear it.

Programs then reach the tailnet's devices by name, in full or by the first part alone. Other names are
looked up as they are without Tailscale, unless the tailnet's DNS settings name global nameservers and
say to use them in place of the device's own. Tailscale then answers every lookup. A program with its
own resolver in place of the C library's finds the tailnet's names only in that second case; see
[names in tunnels](https://github.com/desktopos/DesktopOS/blob/master/services/network.md#names-in-tunnels).

While it is on, the command works from a Terminal:

```sh
/User/Apps/tailscale/tailscale status
```

They meet at `/dev/tailscale`, a
[socket](https://github.com/desktopos/DesktopOS/blob/master/services/local-sockets.md) only the
installed bundle may listen on. Whoever may connect to it may also change Tailscale's settings. `tailscale
down` disconnects and leaves the daemon running, and `tailscale up` connects again. `tailscale up
--login-server=<address>` signs in to a coordination server other than Tailscale's, which `tailscale
logout` forgets.

The daemon is started with `--no-logs-no-support`, which tells the coordination server that this device
sends Tailscale no logs. The code that sends them is not in the build either way.

Its state is in `/User/State/tailscale`, in a file encrypted under a
[secret](https://github.com/desktopos/DesktopOS/blob/master/services/keys.md#secrets) that the key agent
keeps for the installed bundle. A state file that cannot be decrypted, or was never encrypted, is set aside
as `tailscaled.state.unread`, and the device has to sign in again. Only one daemon may use the state at a
time, and nothing checks that.

Two of the device's private keys are not in it, or in the daemon's memory, because the agent
[holds them](https://github.com/desktopos/DesktopOS/blob/master/services/keys.md#application-keys) and uses
them for the daemon. `keys application-keys` lists them:

| Key | What it is for |
|---|---|
| `machine` | Identifies the device to the coordination server |
| `tailnet-lock` | Signs other devices' keys, in a tailnet that uses Tailnet Lock and trusts this device to |

The node key, which encrypts traffic between devices, is in the state file and in the daemon's memory. The
agent's keys are in software, so the daemon does not offer the coordination server a hardware attestation key.

### Files

Taildrop sends files between the person's own devices, and to and from others the tailnet's policy
allows. The tailnet has to have it turned on, as Send Files in the admin console.

Files that other devices send go to `/Home/Downloads`, which the daemon makes if it is not there. The
bundle's review sheet asks about that folder. Without it nothing can be received. A name
that is taken gets a number, as `photo (1).jpg`, unless the file there is the same. One still arriving
has a name ending in `.partial`, and one that stopped halfway is removed after an hour. `tailscale file
get` finds nothing, since no file waits to be collected.

**Send File…** in a device's menu on the bar sends one file, chosen in the
[system's file dialog](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#the-powerbox),
and the command sends any number:

```sh
/User/Apps/tailscale/tailscale file cp <file>... <device>:
```

A device that is offline cannot be sent to.

### On the bar

While the daemon runs, Tailscale's dots are on the bar, faint until it is connected. Its menu says
whether it is connected, connects and disconnects, and has these, each opening a menu of its own:

- **This Device**, with its first address beside it, whose menu copies its IPv4 and IPv6 addresses
  and its MagicDNS name.
- **Network Devices**, with how many are online: the person's own, then other people's by owner,
  then tagged ones, each saying whether it is online and copying its addresses and name as This
  Device does, after **Send File…** for one that takes [files](#files). It lists at most 75, so that the
  item stays within one message.
- **Account**, the accounts signed in, which switches to another.

Above them are the files being sent from the menu, each with how much of it has gone, and the last three
sent or received. Nothing else says that a file has arrived. Below them are **Use Tailscale DNS** and **Use Tailscale Subnets**, the settings `tailscale set
--accept-dns` and `--accept-routes` change, the **Admin Console**, which opens the coordination server's
admin page in the browser, and **VPN Settings**, the page in Settings. Signed out, the menu has **Sign
In** in place of Connect, which opens that page too. The daemon reads all of this through `/dev/tailscale`,
as the command does, after each change it reports, at most once a second.

### In a Terminal

A daemon started in a Terminal, with the one in Settings turned off, reaches the tailnet only for itself
and what uses its proxy. It may not listen in `/dev`, so both it and the command are told of another
socket. The key agent keeps nothing for it, so it keeps no state: with `--state=mem:` its keys are in its
memory alone, and each start signs in as a new device. Without that it says so and ends.

```sh
/User/Apps/tailscale/tailscaled --no-logs-no-support --state=mem: --socket=/tmp/tailscaled.sock --socks5-server=localhost:1055 > /tmp/tailscaled.log 2>&1 &
/User/Apps/tailscale/tailscale --socket=/tmp/tailscaled.sock up
curl --proxy socks5h://localhost:1055 http://<device>/
```

The system's resolver does not know the tailnet's names then. The proxy does, and `socks5h` leaves the
lookup to it. `/tmp` and loopback belong to one
[sandbox](https://github.com/desktopos/DesktopOS/blob/master/services/network.md#reach), so the command
and the proxy serve programs in the sandbox the daemon was started in.

## How it is ported

- [src](src) is laid out as upstream's tree, and the build adds it to the patched copy.
  - `net/desktopnet` is the network service through cgo: a tunnel as wireguard-go's device, over the SDK's
    `TunnelProvider`, and the machine's default route.
  - `net/tsdial` binds the sockets that the daemon itself reaches peers with to the tunnel's address, as when
    it sends a file. The service keeps a provider's other sockets out of every tunnel.
  - `net/tstun` opens the tunnel, and `wgengine/router/osrouter` gives it its addresses and routes. The
    interface has no name until then, so the router tells the rest of Tailscale what it is called.
  - `net/dns` gives the tunnel its DNS servers, which are Tailscale's own resolver at 100.100.100.100 and
    its IPv6 address, and the domains they answer for.
  - `net/netmon` has the default route, the home router that port mapping asks, and changes to the
    machine's network, which the service reports as they happen.
  - `cmd/tailscaled` makes `tailscale daemon` the daemon, since a provider is started by the bundle's
    program, and leaves out of what it prints the messages meant for `--verbose`. Its extension of the
    daemon starts signing in when the device has to, without waiting for `tailscale up`, and gives the
    service the page to do it on. After `tailscale up --auth-key` it leaves signing in again to the
    command until the daemon restarts, since the daemon would use the same key with no one asking. It also
    has the encrypted state file, and as it opens that it has the key agent forget the keys the state does
    not name, such as a deleted profile's.
  - `util/desktopkeys` is the key agent through cgo. `types/key` and `control/controlclient` have it make the
    machine key and the Tailnet Lock key.
  - `util/desktopbar` is an [item on the bar](https://github.com/desktopos/DesktopOS/blob/master/library/bar/README.md#items-of-applications)
    through cgo, published from a thread of its own, and put back on the bar when the Shell lets go of it.
    `cmd/tailscaled` has the extension that builds Tailscale's menu and sends files from it.
  - `util/desktopfiles` is the system's file dialog through cgo.
- Nothing keeps the daemon's own packets out of the tunnel, because the service does.
- [patches](patches) leaves those files room with build tags, gives `tailscaled` default paths for its state
  and its socket, has it try a tunnel and then userspace networking, puts received files in the downloads
  folder, has one route cover the tailnet's IPv4 addresses, as on macOS, and has the daemon look names up
  through the system's resolver, which asks the machine's own DNS servers for it. A second patch lets
  upstream's types for those two private keys stand for one the key agent holds. They then have only the
  public half, and using one as bytes panics.
- The patch in [modules](../modules) for `github.com/tailscale/wireguard-go` gives it the stand-in for
  the error codes of a configuration socket, which Tailscale does not use.
- `OMITTED` in [port.py](port.py) lists the optional features left out, with upstream's `ts_omit_` build
  tags. They are log uploads, what is for other systems, updating itself, exit nodes, and everything
  that serves other devices, such as the SSH server, `serve` and advertising routes.

## A tailnet to test on

[testnet.py](testnet.py) boots a small Linux machine with a coordination server
([Headscale](https://github.com/juanfont/headscale)), a relay and a Tailscale device named `peer`, on
a network with nothing else on it. DesktopOS joins that network in place of QEMU's usual one, through
which a guest reaches this computer's networks, including a tailnet this computer is on. Try the port
there rather than on a real tailnet:

```sh
tailscale/testnet.py start
../DesktopOS/tools/drive.py start aarch64 --no-build --private-network build/testnet/network
```

and in the guest, with Tailscale turned on in Settings:

```sh
/User/Apps/tailscale/tailscale up --login-server=http://control.test:8080 --auth-key=$(curl -s http://control.test/key)
```

`curl http://peer/` then reaches the peer, as does the address that
`tailscale/testnet.py run peer-address` prints. `tailscale/testnet.py run 'cat /run/dnsmasq.log'` shows
which names the network's ordinary DNS server was asked about.

To try the Sign In button, leave out `--auth-key`, and approve the device with the command that the page
shows, through `tailscale/testnet.py run`. Headscale answers there only on port 8080. The daemon asks only
port 443 within two minutes of its last connection to the server, so signing in again that soon fails.
To start over, turn Tailscale off, remove `/User/State/tailscale` and turn it on again.

Its own description, at the top of the script, has the rest. It needs QEMU, and builds with
the Go in the OS checkout's toolchain. The computer it starts is an aarch64 one, which is slow but on
an Apple silicon Mac.
