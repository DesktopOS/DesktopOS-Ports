"""ffmpeg: FFmpeg's command-line programs, with VA-API decoding on the GPU. See README.md."""

UPSTREAM = "external/ffmpeg"
BUNDLE = "ffmpeg"

# The GPU, which VA-API decodes and encodes on through radeonsi.
USES = ["devices:gpu"]

# Commands for Terminal, which the launcher has no use for.
APPLICATION = None


def build(port):
    arch = {"aarch64": "aarch64", "x86_64": "x86_64"}[port.architecture]
    port.configure(
        [
            "--enable-cross-compile",
            "--target-os=desktopos",
            f"--arch={arch}",
            f"--cc={port.tool('cc')}",
            f"--cxx={port.tool('c++')}",
            f"--ar={port.tool('ar')}",
            f"--ranlib={port.tool('ranlib')}",
            f"--nm={port.tool('nm')}",
            f"--strip={port.tool('strip')}",
            f"--pkg-config={port.tool('pkg-config')}",
            # Programs linked against static libraries of their own, as upstream builds by default. Only the LGPL
            # parts: nothing is enabled that would make the whole GPL.
            "--disable-shared",
            "--enable-static",
            "--disable-doc",
            "--disable-debug",
            "--disable-stripping",
            "--disable-ffplay",
            # Nothing found on this machine by itself: what is wanted is enabled below, from the SDK.
            "--disable-autodetect",
            "--disable-avdevice",
            "--enable-pthreads",
            "--enable-zlib",
            "--enable-libdav1d",
            "--enable-vaapi",
        ]
    )
    files = {
        "ffprobe": port.build / "ffprobe",
        "Licenses/FFmpeg.txt": port.source / "COPYING.LGPLv2.1",
    }
    port.stage("ffmpeg", files=files)
