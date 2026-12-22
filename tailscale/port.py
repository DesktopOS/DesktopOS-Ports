"""Tailscale: a mesh VPN client built on WireGuard, written in Go. See README.md."""

import shutil

UPSTREAM = "external/tailscale"
BUNDLE = "tailscale"

# Peers are on the local network and the internet, and other devices' packets arrive at a port it opens. The tailnet
# is an interface of the machine's. The daemon listens on /dev/tailscale, where the command finds it. The key agent has
# the secret its state is encrypted under, and two of its keys. The daemon puts its menu on the bar, and asks for a file
# to send with the system's file dialog.
USES = [
    "network:local",
    "network:internet",
    "network:tunnel",
    "sockets:dev/tailscale",
    "keys:secret/state",
    "keys:own",
    "windows",
    "windows:bar",
    "open",
]

# Where the files other devices send go. A file chosen to send is added to what it sees as the person chooses it.
FILES = {"/Home/Downloads": "write"}

# The daemon, which ends if it cannot have the tunnel rather than do without, and whose device sends Tailscale no logs.
TUNNEL = ["daemon", "--tun=tunnel", "--no-logs-no-support"]

# A daemon and a command for Terminal, which the launcher has no use for. The desktop calls it by its name rather
# than its program's, on the bar and on the VPN page.
APPLICATION = None
NAME = "Tailscale"

VERSION = "1.106.4"

# Upstream's optional features the port leaves out, each a ts_omit_<name> build tag (feature/featuretags).
OMITTED = [
    # Sending logs to Tailscale, and network flow logs, which go the same way.
    "logtail",
    "netlog",
    # For other systems, clouds and appliances.
    "androidbin",
    "androiddns",
    "aws",
    "bird",
    "cloud",
    "dbus",
    "desktop_sessions",
    "flashappliance",
    "iptables",
    "kube",
    "linkspeed",
    "linuxdnsfight",
    "listenrawdisco",
    "networkmanager",
    "resolved",
    "sdnotify",
    "synology",
    "syslog",
    "systray",
    "tap",
    "tundevstats",
    # Telling the tailnet's administrator of a key in the machine's hardware. The key agent's are not in hardware.
    "tpm",
    # Serving other devices, rather than reaching them or taking the files they send.
    "acme",
    "advertiseexitnode",
    "advertiseroutes",
    "appconnectors",
    "conn25",
    "drive",
    "relayserver",
    "serve",
    "ssh",
    "wakeonlan",
    "webclient",
    # Telling apart who uses the daemon's socket: a peer's credentials are always the one user's here.
    "unixsocketidentity",
    # Telling the tailnet's administrator the machine's serial numbers, which nothing here reads.
    "posture",
    # Updating itself, and being configured by the tailnet's administrator.
    "clientupdate",
    "remoteconfig",
    # Exit nodes.
    "exitnodehealth",
    "useexitnode",
]


def build(port):
    # DesktopOS's own files, each in the package it belongs to.
    shutil.copytree(port.directory / "src", port.source, dirs_exist_ok=True)

    # As upstream's build_dist.sh --box builds it: one program, which is the command when it is run as `tailscale` and
    # the daemon otherwise, with the version in it.
    revision = port.upstream_revision()[:9]
    port.go(
        {"tailscale": "./cmd/tailscaled"},
        tags=["ts_include_cli", *(f"ts_omit_{feature}" for feature in OMITTED)],
        ldflags=[
            "-s",
            "-w",
            f"-X tailscale.com/version.longStamp={VERSION}-t{revision}",
            f"-X tailscale.com/version.shortStamp={VERSION}",
        ],
    )
    port.stage(
        "tailscale",
        links={"tailscaled": "tailscale"},
        files={"Licenses/Tailscale.txt": port.source / "LICENSE"},
    )
