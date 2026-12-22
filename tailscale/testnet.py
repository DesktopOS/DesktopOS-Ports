#!/usr/bin/env python3
"""A tailnet of its own for trying the port: a small Linux machine that is the whole network the OS is put on.

    testnet.py start        build what is missing and boot the machine
    testnet.py run CMD      run a shell command on it and print what it prints
    testnet.py stop         end it

The machine is a Linux kernel and a RAM disk under QEMU. It runs Headscale, which is the control server, a relay
(derper), and a Tailscale node named `peer`. Its one network device is a Unix socket, build/testnet/network, with no
other network behind it, so nothing on this network can reach this computer, the internet or anyone's real tailnet.
DesktopOS joins it with

    ../DesktopOS/tools/drive.py start aarch64 --no-build --private-network build/testnet/network

and gets an address by DHCP. On that network:

    192.168.77.1                the machine, also the DHCP server and a DNS server that knows only control.test
    http://control.test:8080    Headscale
    http://control.test/key     a reusable key that joins a node to the tailnet, for `tailscale up --auth-key`

On the tailnet, http://peer/ is a page the peer serves only at its tailnet address, which `testnet.py run peer-address`
prints. Nothing reaches that address except through the tailnet.

Nothing is kept: each start is a new tailnet with new keys. Alpine's packages are pinned by digest, and Headscale by
commit; the peer and the relay are built from external/tailscale. All of it is for aarch64, which an Apple silicon Mac
runs on its own processor and any other computer emulates.
"""

import argparse
import contextlib
import gzip
import hashlib
import io
import os
import platform
import re
import shlex
import shutil
import socket
import subprocess
import sys
import tarfile
import time
import urllib.request
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build" / "testnet"
GO = ROOT.parent / "DesktopOS" / "build" / "toolchain" / "install" / "go" / "bin" / "go"

ALPINE = "https://dl-cdn.alpinelinux.org/alpine/v3.25/main/aarch64/"
PACKAGES = {
    "linux-virt-7.3.10-r0.apk": "b0860e4ab2193fe3ff3e55e18d3647370dd942ec61a8733f455ee1ec0e014b5a",
    "busybox-static-1.38.0-r13.apk": "7b67f19e3bda637873475a1e7073c6f5e380ec34e12065865c58b9e308afdbcb",
    "busybox-extras-1.38.0-r13.apk": "35f7a674bf811e447a473e1795b221087eb7f372ab7cadbac886015622792b1b",
    "musl-1.2.6-r7.apk": "1940044c6e276d36caa76b930eed6b091509c0e016c8bad63ca7f39937bc25ec",
    "dnsmasq-2.93-r0.apk": "0cd91f511c025dcae2de96afdda46a9d873a559ea0cdfea15ba659c163bfdf5e",
}
HEADSCALE = ("https://github.com/juanfont/headscale.git", "v0.29.8", "5aeae67c551d681f79e14be45eddac093c604de8")

# The kernel modules the machine loads, in order.
MODULES = ["failover", "net_failover", "virtio_net", "af_packet", "tun"]

INIT = """#!/bin/sh
/bin/busybox.static --install -s /bin
export PATH=/bin:/usr/bin:/usr/sbin HOME=/root
mkdir -p /proc /sys /dev
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev
mkdir -p /dev/pts /dev/net /run /tmp /root /var/lib/headscale /var/run/headscale /var/lib/tailscale /etc
mount -t devpts devpts /dev/pts
for module in {modules}; do insmod /modules/$module.ko; done
[ -e /dev/net/tun ] || mknod /dev/net/tun c 10 200
hostname peer
ip link set lo up
ip address add 192.168.77.1/24 dev eth0
ip link set eth0 up
# Linux answers for any of its addresses on every interface. Tailnet addresses are to be reached only through the
# tailnet, so packets for them that arrive here are dropped, before the table of the machine's own addresses is read.
for family in "-4 100.64.0.0/10" "-6 fd7a:115c:a1e0::/48"; do
  set -- $family
  ip $1 rule add iif eth0 to $2 pref 5 type blackhole
  ip $1 rule add pref 10 lookup local
  ip $1 rule del pref 0
done
echo "127.0.0.1 localhost" > /etc/hosts
echo "nameserver 127.0.0.1" > /etc/resolv.conf
echo "root:x:0:0::/root:/bin/sh" > /etc/passwd
echo "root:x:0:" > /etc/group

dnsmasq --user=root --no-resolv --no-hosts --interface=eth0 --interface=lo --bind-dynamic \\
  --address=/control.test/192.168.77.1 --dhcp-range=192.168.77.50,192.168.77.99,12h \\
  --dhcp-leasefile=/run/leases --log-facility=/run/dnsmasq.log --log-dhcp --log-queries

derper --hostname=192.168.77.1 --certmode=manual --certdir=/run/derper --a=:443 --http-port=-1 \\
  -c /run/derper.key > /run/derper.log 2>&1 &
while ! grep -q sha256-raw /run/derper.log; do sleep 0.2; done
certificate=$(sed -n 's/.*"\\(sha256-raw:[0-9a-f]*\\)".*/\\1/p' /run/derper.log | head -n 1)
sed "s/CERTIFICATE/$certificate/" /etc/headscale/derp.yaml.in > /etc/headscale/derp.yaml

headscale serve > /run/headscale.log 2>&1 &
while ! headscale users list > /dev/null 2>&1; do sleep 0.5; done
headscale users create test > /dev/null
mkdir -p /www /peer
headscale preauthkeys create --user 1 --reusable --expiration 24h 2> /dev/null | tail -n 1 > /www/key
busybox-extras httpd -p 192.168.77.1:80 -h /www

tailscaled --state=/var/lib/tailscale/state --socket=/run/tailscaled.sock --no-logs-no-support \\
  > /run/tailscaled.log 2>&1 &
while [ ! -S /run/tailscaled.sock ]; do sleep 0.2; done
tailscale up --login-server=http://192.168.77.1:8080 --auth-key=$(cat /www/key) --hostname=peer \\
  --netfilter-mode=off --accept-dns=false
echo "This page is served by the peer, on its tailnet address." > /peer/index.html
busybox-extras httpd -p $(peer-address):80 -h /peer
echo "The test network is ready."
while true; do setsid cttyhack sh; done
"""

TAILSCALE = """#!/bin/sh
TS_BE_CLI=1 exec /usr/sbin/tailscaled --socket=/run/tailscaled.sock "$@"
"""

PEER_ADDRESS = """#!/bin/sh
exec tailscale ip -4
"""

HEADSCALE_CONFIG = """server_url: http://control.test:8080
listen_addr: 0.0.0.0:8080
metrics_listen_addr: 127.0.0.1:9090
grpc_listen_addr: 127.0.0.1:50443
noise:
  private_key_path: /var/lib/headscale/noise_private.key
prefixes:
  v4: 100.64.0.0/10
  v6: fd7a:115c:a1e0::/48
  allocation: sequential
derp:
  server:
    enabled: false
  urls: []
  paths:
    - /etc/headscale/derp.yaml
  auto_update_enabled: false
disable_check_updates: true
database:
  type: sqlite
  sqlite:
    path: /var/lib/headscale/db.sqlite
log:
  level: info
policy:
  mode: file
  path: ""
dns:
  magic_dns: true
  base_domain: tail.test
  override_local_dns: false
  nameservers:
    global: []
unix_socket: /var/run/headscale/headscale.sock
unix_socket_permission: "0770"
logtail:
  enabled: false
"""

# The relay's certificate is its own, made as it starts, so nodes are told its digest (tailcfg.DERPNode.CertName).
DERP_MAP = """regions:
  900:
    regionid: 900
    regioncode: test
    regionname: Test
    nodes:
      - name: 900a
        regionid: 900
        hostname: 192.168.77.1
        ipv4: 192.168.77.1
        certname: CERTIFICATE
        stunport: 3478
        derpport: 443
"""


def fetch(name: str, digest: str) -> Path:
    path = BUILD / "packages" / name
    if not path.is_file():
        path.parent.mkdir(parents=True, exist_ok=True)
        print(f"Fetching {name}", flush=True)
        with urllib.request.urlopen(ALPINE + name) as response:
            data = response.read()
        path.write_bytes(data)
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise SystemExit(f"{path} is not the package this script names")
    return path


def package_files(path: Path) -> dict[str, tarfile.TarInfo | bytes]:
    """The regular files of an Alpine package, which is three gzip streams, the last a tar of its files."""
    data = path.read_bytes()
    for _ in range(2):
        stream = zlib.decompressobj(31)
        stream.decompress(data)
        data = stream.unused_data
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
        return {
            member.name: archive.extractfile(member).read()
            for member in archive
            if member.isfile() and not member.name.startswith(".")
        }


def build_programs() -> dict[str, Path]:
    """Headscale, the relay and the peer's Tailscale, for Linux."""
    environment = dict(
        os.environ,
        GOOS="linux",
        GOARCH="arm64",
        CGO_ENABLED="0",
        GOTOOLCHAIN="local",
        GOWORK="off",
        GOFLAGS="-modcacherw",
        GOPATH=str(BUILD / "go"),
        GOCACHE=str(BUILD / "go-cache"),
    )
    url, tag, commit = HEADSCALE
    headscale = BUILD / "headscale"
    if not headscale.is_dir():
        subprocess.run(
            ["git", "clone", "-q", "-c", "advice.detachedHead=false", "--depth", "1", "--branch", tag, url, headscale],
            check=True,
        )
    found = subprocess.run(["git", "-C", headscale, "rev-parse", "HEAD"], check=True, capture_output=True, text=True)
    if found.stdout.strip() != commit:
        raise SystemExit(f"{headscale} is not at {tag}, {commit}")

    tailscale = ROOT / "external" / "tailscale"
    programs = {}
    for name, source, package, tags in [
        ("headscale", headscale, "./cmd/headscale", ""),
        ("derper", tailscale, "./cmd/derper", ""),
        ("tailscaled", tailscale, "./cmd/tailscaled", "ts_include_cli"),
    ]:
        programs[name] = BUILD / "bin" / name
        command = [GO, "build", "-trimpath", "-ldflags", "-s -w", "-tags", tags, "-o", programs[name], package]
        subprocess.run(command, cwd=source, env=environment, check=True)
    return programs


class RamDisk:
    """A cpio archive in the format the kernel unpacks (newc)."""

    def __init__(self):
        self.data = bytearray()
        self.count = 0
        self.directories = set()

    def add(self, name: str, mode: int, data: bytes = b"") -> None:
        parent = os.path.dirname(name)
        if parent and parent not in self.directories:
            self.directories.add(parent)
            self.add(parent, 0o040755)
        self.count += 1
        fields = [self.count, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(name) + 1, 0]
        self.data += b"070701" + "".join(f"{field:08x}" for field in fields).encode() + name.encode() + b"\0"
        self.data += bytes(-len(self.data) % 4) + data
        self.data += bytes(-len(self.data) % 4)

    def finish(self) -> bytes:
        self.add("TRAILER!!!", 0)
        return gzip.compress(bytes(self.data), 1)


def build() -> None:
    packages = {name: package_files(fetch(name, digest)) for name, digest in PACKAGES.items()}
    programs = build_programs()
    kernel, busybox, extras, musl, dnsmasq = packages.values()
    (BUILD / "vmlinuz").write_bytes(kernel["boot/vmlinuz-virt"])

    disk = RamDisk()
    disk.add("init", 0o100755, INIT.format(modules=" ".join(MODULES)).encode())
    disk.add("bin/busybox.static", 0o100755, busybox["bin/busybox.static"])
    disk.add("bin/sh", 0o120777, b"busybox.static")
    disk.add("bin/busybox-extras", 0o100755, extras["bin/busybox-extras"])
    disk.add("lib/ld-musl-aarch64.so.1", 0o100755, musl["lib/ld-musl-aarch64.so.1"])
    disk.add("usr/sbin/dnsmasq", 0o100755, dnsmasq["usr/sbin/dnsmasq"])
    for module in MODULES:
        (data,) = [data for name, data in kernel.items() if name.endswith(f"/{module}.ko.gz")]
        disk.add(f"modules/{module}.ko", 0o100644, gzip.decompress(data))
    for name, path in programs.items():
        disk.add(f"usr/sbin/{name}", 0o100755, path.read_bytes())
    disk.add("bin/tailscale", 0o100755, TAILSCALE.encode())
    disk.add("bin/peer-address", 0o100755, PEER_ADDRESS.encode())
    disk.add("etc/headscale/config.yaml", 0o100644, HEADSCALE_CONFIG.encode())
    disk.add("etc/headscale/derp.yaml.in", 0o100644, DERP_MAP.encode())
    (BUILD / "initramfs").write_bytes(disk.finish())


def connect() -> socket.socket:
    console = socket.socket(socket.AF_UNIX)
    console.connect(str(BUILD / "console"))
    return console


def start() -> None:
    if (BUILD / "pid").exists():
        raise SystemExit("It is already running: testnet.py stop ends it")
    build()
    for name in ("network", "console", "log"):
        (BUILD / name).unlink(missing_ok=True)
    os.chdir(BUILD)  # A Unix socket's path has to be short.
    native = sys.platform == "darwin" and platform.machine() == "arm64"
    processor = ["-accel", "hvf", "-cpu", "host"] if native else ["-accel", "tcg", "-cpu", "max"]
    command = ["qemu-system-aarch64", "-machine", "virt", *processor, "-smp", "2", "-m", "1G"]
    command += ["-nodefaults", "-display", "none", "-kernel", "vmlinuz", "-initrd", "initramfs"]
    command += ["-append", "console=ttyAMA0 quiet panic=-1", "-no-reboot"]
    command += ["-chardev", "socket,id=console,path=console,server=on,wait=off,logfile=log"]
    command += ["-serial", "chardev:console"]
    command += ["-netdev", "stream,id=net0,server=on,addr.type=unix,addr.path=network"]
    command += ["-device", "virtio-net-pci,netdev=net0,mac=52:54:00:77:00:01"]
    subprocess.run([*command, "-daemonize", "-pidfile", "pid"], check=True)
    deadline = time.monotonic() + 120
    while b"The test network is ready." not in (BUILD / "log").read_bytes():
        if time.monotonic() > deadline:
            raise SystemExit(f"It did not come up: see {BUILD / 'log'}")
        time.sleep(0.5)
    print(f"The test network is ready, at {BUILD / 'network'}")


def run_command(command: str) -> int:
    # The console echoes what is typed, so each marker is typed split, and appears whole only in the output.
    tag = f"-{os.getpid()}"
    typed = f"echo begin''{tag}; sh -c {shlex.quote(command)}; echo end''{tag} $?\n"
    pattern = re.compile(rf"begin{tag}\r\n(.*)end{tag} (\d+)\r\n".encode(), re.DOTALL)
    output = b""
    with connect() as console:
        console.settimeout(120)
        console.sendall(typed.encode())
        while not (match := pattern.search(output)):
            received = console.recv(65536)
            if not received:
                raise SystemExit("The machine ended")
            output += received
    print(match[1].decode(errors="replace").replace("\r\n", "\n"), end="")
    return int(match[2])


def stop() -> None:
    pid = BUILD / "pid"
    if pid.exists():
        with contextlib.suppress(ProcessLookupError):
            os.kill(int(pid.read_text()), 15)
        pid.unlink(missing_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("start")
    commands.add_parser("run").add_argument("shell", metavar="CMD")
    commands.add_parser("stop")
    arguments = parser.parse_args()
    if arguments.command == "run":
        return run_command(arguments.shell)
    if not shutil.which("qemu-system-aarch64"):
        raise SystemExit("qemu-system-aarch64 is not installed")
    start() if arguments.command == "start" else stop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
