"""Chromium's content_shell, the fourth step of the Chromium port. See README.md."""

import subprocess
from pathlib import Path

# Built from the chromium port's checkout, where its patches are.
CHECKOUT = "chromium"
BUNDLE = "ContentShell"

# V8 compiles JavaScript and WebAssembly to machine code.
JIT = True

# Pages from the network, a window to show them in, and the statistics service, which statvfs asks
# for a volume's free space.
USES = ["windows", "network:local", "network:internet", "stats"]

APPLICATION = {
    "launch": [{"name": "Content Shell", "keywords": ["browser", "web", "chromium"], "icon": "contentshell"}],
}

# What the program reads from its own directory.
DATA = ["content_shell.pak", "icudtl.dat", "snapshot_blob.bin"]


def build(port):
    port.gn(
        ["content_shell"],
        labels=["//content/shell:content_shell"],
        args={
            "is_debug": False,
            "is_component_build": False,
            "symbol_level": 1,
            "enable_nocompile_tests": False,
            # The generator of V8's context snapshot links Blink, which would then be built a second time, for the
            # build machine. V8's own snapshot is used instead, and Blink makes its contexts at startup.
            "use_v8_context_snapshot": False,
            # Features with nothing under them on DesktopOS yet.
            "enable_pdf": False,
            "enable_printing": False,
            "enable_plugins": False,
            "enable_vr": False,
            "enable_screen_ai_service": False,
            "enable_widevine": False,
            "enable_library_cdms": False,
            "proprietary_codecs": False,
            "use_cups": False,
            "use_dbus": False,
            "use_udev": False,
            "use_alsa": False,
            "use_pulseaudio": False,
            "use_kerberos": False,
            "enable_vulkan": False,
        },
    )

    # The program and the data it reads from beside it: its resource pack, which holds every other pack it builds,
    # ICU's data and V8's snapshot. Everything else is linked in, but for the shared libraries the program names,
    # such as the trace processor content_shell's web test support links, which go in Libraries.
    readelf = Path(port.sdk.description["tools"]["objcopy"]["resolved"]).with_name("llvm-readelf")
    listing = subprocess.run(
        [readelf, "--needed-libs", port.build / "content_shell"], capture_output=True, text=True, check=True
    ).stdout
    needed = [line.strip() for line in listing.splitlines()[1:] if line.strip() not in ("", "]")]
    libraries = [port.split(name) for name in needed if (port.build / name).is_file()]
    files = {name: port.build / name for name in DATA}
    files["Licenses/Chromium.txt"] = port.source / "LICENSE"
    port.stage(port.split("content_shell"), libraries=libraries, files=files)
