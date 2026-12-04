"""ffmpeg-media: FFmpeg's demuxers and decoders as a DesktopOS media extension. See README.md."""

UPSTREAM = "external/ffmpeg"
# The DesktopOS target that the ffmpeg port's patch adds to configure.
PATCHES = "ffmpeg"
BUNDLE = "FFmpegMedia"

# The Media service starts it for Previewer; the launcher has no use for it.
APPLICATION = None

# The containers it reads, by the media types DesktopOS's <media/streams.h> names them by, each with
# the demuxers that read it. Previewer asks it only for what the system does not read itself.
READS = {
    "video/x-msvideo": ["avi"],
    "video/x-ms-asf": ["asf"],
    "video/x-flv": ["flv"],
    "video/mp2t": ["mpegts"],
    "video/mpeg": ["mpegps", "mpegvideo"],
    "video/ogg": ["ogg"],
    "audio/ac3": ["ac3"],
    "audio/eac3": ["eac3"],
    "audio/vnd.dts": ["dts"],
    "audio/x-ape": ["ape"],
    "audio/x-wavpack": ["wv"],
    "audio/amr": ["amr", "amrnb", "amrwb"],
}

# The codecs it decodes, by their manifest names in <media/streams.h>, each with FFmpeg's decoders as
# configure names them, which is not always the name the decoder gives itself.
DECODES = {
    "mpeg1-video": ["mpeg1video"],
    "mpeg2-video": ["mpeg2video"],
    "mpeg4-part2": ["mpeg4"],
    "msmpeg4v1": ["msmpeg4v1"],
    "msmpeg4v2": ["msmpeg4v2"],
    "msmpeg4v3": ["msmpeg4v3"],
    "h263": ["h263"],
    "sorenson-spark": ["flv"],
    "vp6": ["vp6", "vp6f", "vp6a"],
    "wmv1": ["wmv1"],
    "wmv2": ["wmv2"],
    "wmv3": ["wmv3"],
    "vc1": ["vc1"],
    "theora": ["theora"],
    "mjpeg": ["mjpeg"],
    "prores": ["prores"],
    "dnxhd": ["dnxhd"],
    "dv": ["dvvideo"],
    "raw-video": ["rawvideo"],
    "ac3": ["ac3"],
    "eac3": ["eac3"],
    "dts": ["dca"],
    "truehd": ["truehd"],
    "mp2": ["mp2"],
    "mp3": ["mp3"],
    "alac": ["alac"],
    "pcm": [
        "pcm_u8",
        "pcm_s8",
        *[
            f"pcm_{kind}{bits}{order}"
            for kind in "sf"
            for bits in (16, 24, 32, 64)
            for order in ("le", "be")
            if not (kind == "f" and bits in (16, 24)) and not (kind == "s" and bits == 64)
        ],
    ],
    "adpcm-ms": ["adpcm_ms"],
    "adpcm-ima": ["adpcm_ima_wav", "adpcm_ima_qt"],
    "wma1": ["wmav1"],
    "wma2": ["wmav2"],
    "wma-pro": ["wmapro"],
    "wma-lossless": ["wmalossless"],
    "amr-nb": ["amrnb"],
    "amr-wb": ["amrwb"],
    "ape": ["ape"],
    "wavpack": ["wavpack"],
}

# What the demuxers above split streams with, for those the system decodes too.
PARSERS = [
    "aac",
    "aac_latm",
    "ac3",
    "dca",
    "flac",
    "h263",
    "h264",
    "hevc",
    "mlp",
    "mpeg4video",
    "mpegaudio",
    "mpegvideo",
    "opus",
    "vc1",
    "vorbis",
    "vp3",
]

MEDIA = {"reads": list(READS), "decodes": list(DECODES)}

# FFmpeg's libraries, each shared so that a person can put another build of them in the bundle's
# Libraries, as the LGPL asks of a program using them.
LIBRARIES = ["avformat", "avcodec", "swscale", "swresample", "avutil"]


def build(port):
    arch = {"aarch64": "aarch64", "x86_64": "x86_64"}[port.architecture]
    demuxers = sorted({name for names in READS.values() for name in names})
    decoders = sorted({name for names in DECODES.values() for name in names})
    ffmpeg = port.configure(
        [
            "--enable-cross-compile",
            "--target-os=desktopos",
            f"--arch={arch}",
            # The tools by name, found on the PATH configure runs with: FFmpeg records its configuration in the
            # libraries, where a path would name this machine's directories.
            f"--cc={port.tool('cc').name}",
            f"--cxx={port.tool('c++').name}",
            f"--ar={port.tool('ar').name}",
            f"--ranlib={port.tool('ranlib').name}",
            f"--nm={port.tool('nm').name}",
            f"--strip={port.tool('strip').name}",
            f"--pkg-config={port.tool('pkg-config').name}",
            # Only the LGPL parts: nothing is enabled that would make the whole GPL, or nonfree.
            "--enable-shared",
            "--disable-static",
            "--disable-programs",
            "--disable-doc",
            "--disable-debug",
            "--disable-stripping",
            # Nothing found on this machine by itself, and nothing but what is listed: no protocols,
            # since the extension reads the file through Previewer, no encoders, muxers or filters.
            "--disable-autodetect",
            "--disable-everything",
            "--disable-network",
            "--disable-avdevice",
            "--disable-avfilter",
            "--enable-pthreads",
            "--enable-avcodec",
            "--enable-avformat",
            "--enable-swscale",
            "--enable-swresample",
            f"--enable-demuxer={','.join(demuxers)}",
            f"--enable-decoder={','.join(decoders)}",
            f"--enable-parser={','.join(PARSERS)}",
        ],
        name="ffmpeg",
    )
    # configure leaves out a component it does not know by that name with no more than a warning.
    enabled = (ffmpeg / "config_components.h").read_text()
    for kind, names in (("DECODER", decoders), ("DEMUXER", demuxers), ("PARSER", PARSERS)):
        for name in names:
            if f"#define CONFIG_{name.upper()}_{kind} 1" not in enabled:
                raise SystemExit(f"ports: configure did not enable the {name} {kind.lower()}")
    port.meson(options={"ffmpeg_source": str(port.source), "ffmpeg_build": str(ffmpeg)})
    port.stage(
        "FFmpegMedia",
        libraries=[str(ffmpeg / f"lib{name}" / f"lib{name}.so") for name in LIBRARIES],
        files={"Licenses/FFmpeg.txt": port.source / "COPYING.LGPLv2.1"},
    )
