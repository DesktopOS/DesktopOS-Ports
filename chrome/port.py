"""Chromium's browser, //chrome:chrome, the fifth step of the Chromium port. See README.md."""

import subprocess
from pathlib import Path

# Built from the chromium port's checkout, where its patches are.
CHECKOUT = "chromium"
BUNDLE = "Chromium"

# V8 compiles JavaScript and WebAssembly to machine code.
JIT = True

# Pages from the network, a window to show them in, the audio service to play their sound, the statistics service,
# which statvfs asks for a volume's free space, the Open service, which shows file dialogs and opens downloads, folders
# and links in other programs, the GPU, which WebGL draws with through ANGLE and the system's Vulkan driver, and the
# key agent's secret for the browser, which saved passwords and cookies are encrypted with.
USES = [
    "windows",
    "network:local",
    "network:internet",
    "audio",
    "stats",
    "open",
    "devices:gpu",
    "keys:secret/safe-storage",
]

# Where downloads go, which the browser makes if it is not there. A file chosen in a file dialog is added to what it
# sees as the person chooses it.
FILES = {"/Home/Downloads": "write"}

APPLICATION = {
    "launch": [{"name": "Chromium", "keywords": ["browser", "web", "chrome"], "icon": "chromium"}],
}

# What the program reads from its own directory: its resource packs, ICU's data and V8's snapshot. Of the locales,
# only American English, which the browser falls back to, is staged; all of them together are 118 MB.
DATA = [
    "resources.pak",
    "chrome_100_percent.pak",
    "chrome_200_percent.pak",
    "headless_command_resources.pak",
    "locales/en-US.pak",
    "icudtl.dat",
    "snapshot_blob.bin",
]


def build(port):
    port.gn(
        ["chrome"],
        labels=["//chrome:chrome"],
        args={
            "is_debug": False,
            "is_component_build": False,
            "symbol_level": 1,
            "enable_nocompile_tests": False,
            # The generator of V8's context snapshot links Blink, which would then be built a second time, for the
            # build machine. V8's own snapshot is used instead, and Blink makes its contexts at startup.
            "use_v8_context_snapshot": False,
            # Optional features, off. Those the browser cannot be built without on a desktop, such as Dice sign-in,
            # supervised users and the screen AI service's client, are on by DesktopOS's defaults in the .gni files
            # that declare them.
            "enable_pdf": False,
            "enable_printing": False,
            "enable_plugins": False,
            "enable_vr": False,
            "enable_widevine": False,
            "enable_library_cdms": False,
            "use_cups": False,
            "use_dbus": False,
            "use_udev": False,
            "use_alsa": False,
            "use_pulseaudio": False,
            "use_kerberos": False,
            "enable_vulkan": False,
            # The patented codecs, as Google builds Chrome: MP4 and HLS, H.264 and AAC, which FFmpeg's "Chrome"
            # configuration decodes, and H.264 encoding through OpenH264. HEVC, which Chromium plays only through a
            # platform's decoder, is decoded through VA-API, which the patches turn on for DesktopOS
            # (../DesktopOS/drivers/video.md).
            "proprietary_codecs": True,
            "ffmpeg_branding": "Chrome",
        },
    )

    # The program and the data it reads from beside it. Everything else is linked in, but for the shared libraries
    # the program names, which go in Libraries.
    readelf = Path(port.sdk.description["tools"]["objcopy"]["resolved"]).with_name("llvm-readelf")
    listing = subprocess.run(
        [readelf, "--needed-libs", port.build / "chrome"], capture_output=True, text=True, check=True
    ).stdout
    needed = [line.strip() for line in listing.splitlines()[1:] if line.strip() not in ("", "]")]
    libraries = [port.split(name) for name in needed if (port.build / name).is_file()]
    files = {name: port.build / name for name in DATA}
    files["Licenses/Chromium.txt"] = port.source / "LICENSE"
    port.stage(port.split("chrome"), libraries=libraries, files=files)
