"""qemu: the QEMU machine emulator, for x86_64 and aarch64 machines. See README.md."""

ARCHIVE = {
    "url": "https://download.qemu.org/qemu-11.2.0.tar.xz",
    "sha256": "baae6eac4a6dbeffaff194e23f0fe7f72514480071bb2d0f0e9b70c3b4aaded5",
}

PIXMAN = {
    "url": "https://www.cairographics.org/releases/pixman-0.46.4.tar.xz",
    "sha256": "a098c33924754ad43f981b740f6d576c70f9ed1006e12221b1845431ebce1239",
}

DTC = {
    "url": "https://www.kernel.org/pub/software/utils/dtc/dtc-1.8.1.tar.xz",
    "sha256": "23526015a6f1550e0541a53fe7acea1b5a11e3697cdf3a3bdc076abc38f6045d",
}

BUNDLE = "qemu"

# The machine's processor and memory where the computer can run guests, and its network, through the user-mode network
# and the VNC server.
USES = ["vms.guests", "network:internet", "network:local"]

# Its translator, which runs what the kernel's hypervisor does not.
JIT = True

# A command for Terminal.
APPLICATION = None

# The machines emulated, by the name of QEMU's target for each.
TARGETS = ["x86_64", "aarch64"]

# The repository a request for source goes to.
REPOSITORY = "https://github.com/DesktopOS/DesktopOS-Ports"

# What QEMU reads of its firmware for the machines emulated: PC and UEFI firmware, and what cards and `-kernel` start
# from.
FIRMWARE = [
    "bios-256k.bin",
    "bios-microvm.bin",
    "bios.bin",
    "kvmvapic.bin",
    "linuxboot_dma.bin",
    "multiboot_dma.bin",
    "pvh.bin",
    "qboot.rom",
    *[
        f"efi-{card}.rom"
        for card in ("e1000", "e1000e", "eepro100", "ne2k_pci", "pcnet", "rtl8139", "virtio", "vmxnet3")
    ],
    *[
        f"vgabios{card}.bin"
        for card in ("", "-ati", "-bochs-display", "-cirrus", "-ramfb", "-stdvga", "-virtio", "-vmware")
    ],
]


# The headers of an empty store of UEFI's variables, by their offsets in it, and its size: what
# OvmfPkg/Include/Fdf/VarStore.fdf.inc in roms/edk2 gives for firmware of 4 MB. The rest is erased flash.
VARIABLES = {
    0x0: "00000000000000000000000000000000"
    "8d2bf1ff96768b4ca9852747075b4f50"
    "00400800000000005f465648fffe0400"
    "4800afb8000000028400000000100000"
    "0000000000000000782cf3aa7b949a43"
    "a1802e144ec37792b8ff03005afe000000000000",
    0x41000: "2b29589e687c7d49a0ce6500fd9f1b952caf2c64feffffffe00f000000000000",
}
VARIABLES_SIZE = 528 * 1024


def variables():
    """edk2-i386-vars.fd: the variables an x86 machine with UEFI firmware starts with, a copy for each. QEMU's firmware
    descriptions name it and its release does not have it."""
    store = bytearray(b"\xff" * VARIABLES_SIZE)
    for offset, header in VARIABLES.items():
        store[offset : offset + len(header) // 2] = bytes.fromhex(header)
    return bytes(store)


def source_offer(glib):
    """Source.txt: where the source of what is under the GPL and the LGPL is, and the written offer of it that version 2
    of the GPL asks for (section 3b)."""
    return "\n".join(
        [
            "This bundle holds programs under the GNU General Public License and the GNU Lesser General Public",
            "License: QEMU, with the GLib it is linked with and the firmware beside it. This file says where their",
            "source is, and offers it.",
            "",
            "For at least three years after the release that holds this bundle was published, anyone who asks is",
            "given a complete machine-readable copy of the corresponding source, for no more than the cost of",
            "sending it. Ask by opening an issue that names the release:",
            f"    {REPOSITORY}/issues",
            "",
            "QEMU, and its firmware in its roms directory:",
            f"    {ARCHIVE['url']}",
            f"    SHA-256 {ARCHIVE['sha256']}",
            "GLib:",
            f"    {glib.recipe.ARCHIVE['url']}",
            f"    SHA-256 {glib.recipe.ARCHIVE['sha256']}",
            "",
            "The patches and the scripts that build them are in the directories qemu and glib at the release's tag in",
            f"    {REPOSITORY}",
            "",
        ]
    )


def build(port):
    glib = port.other("glib")
    pixman, dtc = port.archive("pixman", PIXMAN), port.archive("dtc", DTC)
    slirp = port.directory.parent / "external" / "libslirp"
    port.library(pixman, "pixman", {"tests": "disabled", "demos": "disabled", "gtk": "disabled", "libpng": "disabled"})
    port.library(slirp, "slirp", uses=[glib.prefix])
    options = {"tools": "false", "yaml": "disabled", "python": "disabled", "tests": "false", "valgrind": "disabled"}
    port.library(dtc, "dtc", options)
    prefix = port.library(port.directory / "src", "desktop-guest")

    prefixes = [prefix, glib.prefix]
    port.configure(
        [
            # The SDK's tools by the names QEMU gives a cross compiler's.
            f"--cross-prefix={port.sdk.path / 'bin'}/",
            f"--cc={port.tool('cc')}",
            f"--cxx={port.tool('c++')}",
            f"--objcc={port.tool('cc')}",
            "--host-cc=cc",
            f"--cpu={port.architecture}",
            f"--prefix=/User/Apps/{BUNDLE}",
            f"--bindir=/User/Apps/{BUNDLE}",
            f"--extra-cflags={' '.join(f'-I{path}/include' for path in prefixes)}",
            f"--extra-ldflags={' '.join(f'-L{path}/lib' for path in prefixes)}",
            f"--target-list={','.join(f'{target}-softmmu' for target in TARGETS)}",
            "--disable-download",
            "--disable-docs",
            "--enable-pie",
            # Everything not named below is off, rather than left to what the script finds.
            "--without-default-features",
            "--enable-system",
            "--enable-hmp",
            "--enable-tools",
            "--enable-tcg",
            "--enable-fdt=system",
            "--enable-pixman",
            "--enable-png",
            "--enable-slirp",
            "--enable-tpm",
            "--enable-vnc",
            "--enable-vnc-jpeg",
            "--enable-zstd",
            # Formats of disk images.
            "--enable-qcow1",
            "--enable-vdi",
            "--enable-vhdx",
            "--enable-vmdk",
            "--enable-vpc",
        ],
        environment={
            "DESKTOP_PKG_CONFIG_PATH": ":".join(f"{path}/lib/pkgconfig" for path in prefixes),
            "PKG_CONFIG": str(port.tool("pkg-config")),
        },
    )
    files = {f"share/qemu/{name}": port.source / "pc-bios" / name for name in FIRMWARE}
    files |= {
        f"share/qemu/{path.name}": path
        for path in sorted((port.build / "pc-bios").glob("edk2-*.fd"))
        if path.name.startswith(tuple(f"edk2-{target}" for target in TARGETS))
    }
    files |= {
        f"share/qemu/keymaps/{path.name}": path
        for path in sorted((port.source / "pc-bios" / "keymaps").iterdir())
        if path.name != "meson.build"
    }
    store = port.build / "edk2-i386-vars.fd"
    store.write_bytes(variables())
    offer = port.build / "Source.txt"
    offer.write_text(source_offer(glib))
    files |= {
        "share/qemu/edk2-i386-vars.fd": store,
        "qemu-img": port.build / "qemu-img",
        "Licenses/Source.txt": offer,
        "Licenses/QEMU.txt": port.source / "COPYING",
        "Licenses/QEMU-LGPL.txt": port.source / "COPYING.LIB",
        "Licenses/QEMU-files.txt": port.source / "LICENSE",
        "Licenses/EDK2.txt": port.source / "pc-bios" / "edk2-licenses.txt",
        "Licenses/pixman.txt": pixman / "COPYING",
        "Licenses/libslirp.txt": slirp / "COPYRIGHT",
        "Licenses/libfdt.txt": dtc / "BSD-2-Clause",
        **glib.recipe.licenses(glib),
    }
    # The bundle's program emulates the computer's own kind of machine.
    others = [target for target in TARGETS if target != port.architecture]
    files |= {f"qemu-system-{target}": port.build / f"qemu-system-{target}" for target in others}
    port.stage(f"qemu-system-{port.architecture}", files=files, links={f"qemu-system-{port.architecture}": BUNDLE})
