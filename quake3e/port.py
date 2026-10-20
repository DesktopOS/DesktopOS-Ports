"""Quake 3: Quake3e with its Vulkan renderer, presenting into a native window. See README.md."""

UPSTREAM = "external/quake3e"
BUNDLE = "Quake3"

# Vulkan presents into windows only where the compositor composes on the AMD GPU, which RADV, the
# driver for it, supports only on x86_64.
ARCHITECTURES = ["x86_64"]

# A window drawn on the GPU, sound through the Audio service, and the network for multiplayer: servers
# and the master server on the internet, LAN discovery and hosting a server on the local network.
USES = ["windows", "devices:gpu", "audio", "network:internet", "network:local"]

# The x86_64 JIT compiles the game's bytecode into memory it then makes executable.
JIT = True

# Where it finds the game's paks and writes its configuration, screenshots and demos, which it makes if
# missing.
FILES = {"/Home/Quake3": "write"}

# The launcher's row, with the icon from icons.json.
APPLICATION = {
    "launch": [
        {
            "name": "Quake 3",
            "keywords": ["quake3", "quake iii arena", "game", "shooter", "fps"],
            "icon": "quake3",
        }
    ],
}


def build(port):
    port.meson(options={"upstream": str(port.source)})
    port.stage("Quake3", files={"Licenses/Quake3e.txt": port.source / "COPYING.txt"})
