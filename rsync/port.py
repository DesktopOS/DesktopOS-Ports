"""rsync: openrsync, the rsync protocol's ISC-licensed implementation. See README.md."""

UPSTREAM = "external/openrsync"
BUNDLE = "rsync"

# Remote hosts over the ssh it starts, and rsync:// daemons, on the internet or the local network.
USES = ["network:internet", "network:local"]

# A command for Terminal, which the launcher has no use for.
APPLICATION = None


def build(port):
    port.meson(options={"upstream": str(port.source)})
    port.stage("rsync", files={"Licenses/openrsync.txt": port.source / "LICENSE.md"})
