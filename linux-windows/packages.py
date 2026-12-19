#!/usr/bin/env python3
"""Writes packages.json: the Debian packages the port is built from and takes files from, with their digests.

    linux-windows/packages.py PACKAGES.amd64 PACKAGES.arm64

Each argument is a release's Packages index for the architecture, uncompressed, from the archive port.py names. Run it
to move to another snapshot or after changing what is wanted, and build both architectures after it. See README.md."""

import json
import sys
from pathlib import Path

# What the bridge is built against.
DEVELOPMENT = (
    "libc6-dev",
    "libgcc-14-dev",
    "libwayland-dev",
    "wayland-protocols",
    "libpixman-1-dev",
    "libxkbcommon-dev",
    "libdrm-dev",
    "libegl-dev",
    "libgles-dev",
    "libgbm-dev",
    "libsystemd-dev",
    "libxcb1-dev",
    "libxcb-composite0-dev",
    "libxcb-ewmh-dev",
    "libxcb-icccm4-dev",
    "libxcb-render0-dev",
    "libxcb-res0-dev",
    "libxcb-xfixes0-dev",
)

# The programs the session runs, and the data they read. Xwayland runs xkbcomp with a shell, and resvg draws
# applications' icons. base-files has the licenses that the other packages' own name.
PROGRAMS = (
    "xwayland",
    "x11-xkb-utils",
    "xkb-data",
    "dash",
    "dbus-daemon",
    "pipewire-bin",
    "pipewire-pulse",
    "wireplumber",
    "resvg",
    "base-files",
    # What Xwayland tells programs of OpenGL where there is no GPU.
    "libgl1-mesa-dri",
)

# The libraries the GPU's drivers load, which linux-mesa builds, and Vulkan's loader, which OpenGL on Intel's GPUs
# is drawn through.
DRIVERS = (
    "libvulkan1",
    "libx11-xcb1",
    "libxcb-dri3-0",
    "libxcb-present0",
    "libxcb-randr0",
    "libxcb-shm0",
    "libxcb-sync1",
    "libxcb-xfixes0",
    "libxshmfence1",
)

# Dependencies that nothing the session runs loads. port.py stops when a library it needs is missing.
UNWANTED = {
    "adduser",
    "dbus-bin",
    "debconf",
    "dconf-gsettings-backend",
    "default-dbus-session-bus",
    "gsettings-backend",
    "init-system-helpers",
    "libasan8",
    "libcap-dev",
    "libdrm-intel1",
    "libdrm-nouveau2",
    "libdrm-radeon1",
    "libebur128-1",
    "libegl-mesa0",
    "libffado2",
    "libfftw3-single3",
    "libglx-mesa0",
    "libgomp1",
    "libhwasan0",
    "libitm1",
    "liblilv-0-0",
    "liblsan0",
    "libmysofa1",
    "libquadmath0",
    "libreadline8t64",
    "libroc0.4",
    "libsm6",
    "libtsan2",
    "libubsan1",
    "libwebrtc-audio-processing-1-3",
    "libxaw7",
    "libxmu6",
    "libxpm4",
    "libxrandr2",
    "libxt6t64",
    "lsb-base",
    "mesa-libgallium",
    "openssl-provider-legacy",
    "sysvinit-utils",
    "x11-common",
    "xserver-common",
}


def read(index):
    """The packages of an index, by name."""
    packages = {}
    for paragraph in Path(index).read_text().split("\n\n"):
        fields = {}
        for line in paragraph.splitlines():
            name, separator, value = line.partition(": ")
            if separator and not line.startswith(" "):
                fields[name] = value
        if "Package" in fields:
            packages[fields["Package"]] = fields
    return packages


def closure(packages, wanted):
    """The packages `wanted` names and all they depend on, the first of each choice."""
    found, waiting = {}, list(wanted)
    while waiting:
        name = waiting.pop()
        if name in found or name in UNWANTED:
            continue
        if name not in packages:
            raise SystemExit(f"packages.py: no package {name}")
        package = packages[name]
        found[name] = {"path": package["Filename"], "sha256": package["SHA256"]}
        for dependency in package.get("Depends", "").split(","):
            choices = [choice.split()[0].split(":")[0] for choice in dependency.split("|") if choice.strip()]
            present = [choice for choice in choices if choice in packages and choice not in UNWANTED]
            waiting.extend(present[:1])
    return dict(sorted(found.items()))


def main():
    listed = {}
    for architecture, index in zip(("x86_64", "aarch64"), sys.argv[1:3], strict=True):
        listed[architecture] = closure(read(index), DEVELOPMENT + PROGRAMS + DRIVERS)
    path = Path(__file__).with_name("packages.json")
    path.write_text(json.dumps(listed, indent=2) + "\n")


if __name__ == "__main__":
    main()
