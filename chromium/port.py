"""Chromium: the browser, //chrome:chrome, from the checkout the other Chromium ports build from too. See README.md."""

import subprocess
from pathlib import Path

# Chromium 156.0.8078.149, checked out with gclient.
GCLIENT = {
    "name": "src",
    "url": "https://chromium.googlesource.com/chromium/src.git",
    "revision": "9f3bdf990179fe1c34dbeb23fef51d8b854c6410",
    # What DEPS pins that is not fetched: toolchains the SDK's replace or that build only for Apple systems,
    # prebuilt Google programs, and benchmarks and their data.
    "exclude": [
        "src/third_party/rust-toolchain",
        "src/third_party/swift-format",
        "src/third_party/swift-toolchain",
        "src/third_party/enterprise_companion/*",
        "src/third_party/screen-ai/*",
        "src/third_party/updater/*",
        "src/chrome/test/data/perf/*",
        "src/third_party/crossbench*",
        "src/third_party/jetstream/*",
        "src/third_party/speedometer/*",
        "src/third_party/webpagereplay",
        "src/tools/perf/*",
    ],
    # Crubit, which Chromium's own Rust toolchain package carries built and DEPS does not name, at the revision
    # Chromium builds it from (CRUBIT_REVISION in tools/rust/update_rust.py). ports.py builds it with the SDK's
    # Rust (Port.crubit).
    "custom_deps": {
        "src/third_party/rust-toolchain-intermediate/crubit": (
            "https://chromium.googlesource.com/external/github.com/google/crubit"
            "@a355b02da81bc9f350925c73ec0322ce4d5140f1"
        ),
    },
    # What DEPS fetches only for Linux that DesktopOS builds use too: libdrm, for drm_fourcc.h, the formats and
    # modifiers of the GPU buffers VA-API decodes into and ANGLE imports.
    "fetch": ["src/third_party/libdrm/src"],
    # The DEPS hooks that run; every other one is left out. The last three write the version headers the GPU
    # lists, Skia and Dawn include.
    "hooks": ["lastchange", "gpu_lists_version", "lastchange_skia", "lastchange_dawn"],
}
BUNDLE = "Chromium"

# V8 compiles JavaScript and WebAssembly to machine code.
JIT = True

# Pages from the network, a window to show them in, the audio service to play their sound, the camera and microphone
# services, whose cameras and microphones a page may ask to use, the statistics service, which statvfs asks for a
# volume's free space, the Open service, which shows file dialogs, opens downloads, folders and links in other programs
# and keeps a launcher entry for each installed web app, the GPU, which WebGL and WebGPU draw with through ANGLE and
# Dawn over the system's Vulkan driver, the HID devices WebHID and security keys reach, the advertisements of phones
# offering passkeys, which WebAuthn hears through the bluetooth service, and the key agent's secret for the browser,
# which saved passwords and cookies are encrypted with.
USES = [
    "windows",
    "network:local",
    "network:internet",
    "audio",
    "camera",
    "microphone",
    "stats",
    "open",
    "open:entries",
    "devices:gpu",
    "devices:hid",
    "bluetooth.passkeys",
    "keys:secret/safe-storage",
]

# Where downloads go, which the browser makes if it is not there. A file chosen in a file dialog is added to what it
# sees as the person chooses it.
FILES = {"/Home/Downloads": "write"}

# One browser runs at a time, which the OS's Open service gives each later opening, as a second launch's command line
# reaches the running browser on other platforms; opened again with nothing to act on, it opens a new window. Web
# addresses other programs open, such as a Terminal's links, open in it, and so do web pages. It declares the other
# files it shows itself too, PDFs, pictures, and the sound and video its media pipeline plays, so a person can open
# them in it, though the OS's Viewer, which declares most of them, comes first. Each type is named rather than its
# family where the browser shows only some of the family, since a file it cannot show it would download.
APPLICATION = {
    "launch": [{"name": "Chromium", "keywords": ["browser", "web", "chrome"], "icon": "chromium"}],
    "instances": "single",
    "opens": {
        "schemes": ["http", "https"],
        "types": [
            "text/html",
            "application/pdf",
            "image/*",
            "audio/mpeg",
            "audio/mp4",
            "audio/aac",
            "audio/ogg",
            "audio/flac",
            "audio/wav",
            "audio/webm",
            "video/mp4",
            "video/quicktime",
            "video/webm",
        ],
    },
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
    args = {
        "is_debug": False,
        "is_component_build": False,
        "symbol_level": 1,
        # No DCHECKs, which Chromium's builds have by default but for official ones. They bring V8's debug mode with
        # them, which verifies Blink's heap and puts checks in the code V8 compiles, and slow the browser too much.
        "dcheck_always_on": False,
        "enable_nocompile_tests": False,
        # The generator of V8's context snapshot links Blink, which would then be built a second time, for the
        # build machine. V8's own snapshot is used instead, and Blink makes its contexts at startup.
        "use_v8_context_snapshot": False,
        # Optional features, off. Those the browser cannot be built without on a desktop, such as Dice sign-in,
        # supervised users and the screen AI service's client, are on by DesktopOS's defaults in the .gni files
        # that declare them. The PDF viewer and printing to PDF, with the plugin support the viewer is built on,
        # are on by Chromium's defaults.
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
    }
    if port.architecture == "x86_64":
        # ThinLTO across the whole browser, its Rust included, as Chromium's official builds are linked: functions
        # are inlined across files, and the program is optimized again as a whole. Chromium's ThinLTO link optimizes
        # at -O0 unless the build is official; thin_lto_enable_optimizations makes it -O2. Each of the link's
        # backends holds a module, what it imports and the code made from them. As many run at once as memory has room
        # for, and no more than there are processors: four on a 16 GB Mac, whose link took up to 8 GB, and 36 on a
        # 62 GB PC, whose link from an empty cache took up to 9 GB and 7 minutes (2026-12-17).
        backends = port.jobs(1, reserved_gb=12)
        args.update(use_thin_lto=True, thin_lto_enable_optimizations=True, desktopos_thinlto_jobs=str(backends))
    port.gn(["chrome"], labels=["//chrome:chrome"], args=args)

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
