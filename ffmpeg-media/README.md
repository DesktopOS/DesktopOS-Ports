# ffmpeg-media

This port builds `FFmpegMedia`, a DesktopOS [media extension](https://github.com/desktopos/DesktopOS/blob/master/library/media/extensions.md):
FFmpeg 9.0.2's demuxers and decoders, from the same [submodule](../external/ffmpeg) as the
[ffmpeg](../ffmpeg/README.md) port, reading the containers and decoding the codecs that DesktopOS
names but does not read or decode itself. The Media service starts it for Previewer, which plays
films and recordings in the preview of Files and the file dialogs and in the Viewer; it is never
started from the launcher.

What it claims, from [port.py](port.py)'s `READS` and `DECODES`, which also choose what FFmpeg
builds:

| | |
|---|---|
| Containers | AVI, ASF (WMV and WMA), Flash video, MPEG transport streams and M2TS, MPEG program streams and MPEG video streams, Ogg (Theora), and AC-3, E-AC-3, DTS, Monkey's Audio, WavPack and AMR streams |
| Video | MPEG-1 and MPEG-2, MPEG-4 Part 2 (DivX, Xvid), Microsoft MPEG-4 v1 to v3, H.263 and Sorenson Spark, VP6, WMV 7 to 9 and VC-1, Theora, Motion JPEG, ProRes, DNxHD, DV, uncompressed |
| Sound | AC-3, E-AC-3, DTS (with DTS-HD's lossless extension), TrueHD, MP2, MP3, Apple Lossless, PCM, Microsoft and IMA ADPCM, WMA 1 and 2, Pro and Lossless, AMR and AMR-WB, Monkey's Audio, WavPack |

DesktopOS chooses its own readers and decoders first, so a stream in these containers that it
decodes itself, such as H.264 or AAC in a transport stream, is decoded by the system, and this
reads only the container. DesktopOS decodes MP3, MP2, PCM and Apple Lossless itself too, wherever
they are, so this decodes those only for a stream the system's decoder refuses.

## Building and installing

```sh
brew install nasm                          # once: x86_64's assembly
./ports.py build ffmpeg-media --arch all
```

stages `out/<arch>/FFmpegMedia`:

```
FFmpegMedia/FFmpegMedia                  the extension's program
FFmpegMedia/Libraries/libavformat.so.63  FFmpeg's libraries, shared
FFmpegMedia/Libraries/libavcodec.so.63
FFmpegMedia/Libraries/libswscale.so.10
FFmpegMedia/Libraries/libswresample.so.7
FFmpegMedia/Libraries/libavutil.so.61
FFmpegMedia/Manifest.json                its `media` section: what it reads and decodes
FFmpegMedia/Licenses/FFmpeg.txt          the LGPL 2.1
```

An extension is used only from `/User/Apps`. For a QEMU run, with the machine stopped,
`./ports.py install ffmpeg-media` puts it there in the production build's data volume; Settings'
Media Extensions page lists it and turns it off.

## How it is ported

[port.py](port.py) runs FFmpeg's `configure` with the SDK's tools, as the ffmpeg port does and with
its patch, which adds DesktopOS as a target (`PATCHES`), but in a build directory of its own
(`port.configure(..., name="ffmpeg")`), with `--disable-everything` and then only the demuxers,
decoders and parsers listed, and shared libraries. It refuses a build where `configure` left one of
those out, which it does for a name it does not know with no more than a warning. Then
[meson.build](meson.build) builds the program in [src](src) against those libraries and the SDK's
`mediaextension` package:

- [main.cpp](src/main.cpp) implements `Provider` from `<media/extension.h>` and calls `serve`.
- [reader.cpp](src/reader.cpp) reads a container with libavformat through an `AVIOContext` over
  the `Source` Previewer serves, since the extension opens no files. Each cursor opens a demuxer of
  its own, which reads only its stream, so a film's pictures and its sound are read apart, and
  finds its stream by index, or by identifier, as the first demuxer numbered them. Times are made
  microseconds from the container's start. A seek goes back to a key packet of the stream.
- [codecs.cpp](src/codecs.cpp) maps FFmpeg's codecs to the names `<media/streams.h>` gives them and
  makes each track's configuration the system's: an H.264 or HEVC stream with parameter sets in
  start-coded units has no configuration, AAC in ADTS frames, as a transport stream carries it, has
  its headers removed and an audio specific config made from the first, Theora's headers are laced
  as Matroska laces them, Apple Lossless keeps its ALACSpecificConfig alone, and FLAC's stream
  information follows the "fLaC" marker. It does the reverse to configure a decoder, so a track from
  the system's own MP4 and Matroska readers decodes too.
- [decoders.cpp](src/decoders.cpp) decodes with libavcodec, on up to sixteen threads for video.
  Pictures in gray, 4:2:0, 4:2:2 or 4:4:4 planes, little-endian at 8 to 16 bits, go as they are;
  any other layout, RGB and paletted pictures among them, is converted with libswscale to 8-bit 4:4:4
  or 4:2:0. Sound is converted with libswresample to 16-bit samples, mixed down to two channels from
  more.

It logs nothing, since an extension has no log.

## License

FFmpeg is built with only its LGPL parts: no `--enable-gpl`, `--enable-nonfree` or
`--enable-version3`, and `configure` builds nothing else. Its libraries are shared, in the bundle's
`Libraries`, which the Loader binds before anything else, so a person can replace them with a build
of their own, and the bundle carries the LGPL 2.1. The source is the submodule's revision and the
ffmpeg port's patch. The program in `src` is this repository's. DesktopOS links nothing of FFmpeg:
the extension runs in a process of its own and speaks the protocol DesktopOS defines.

## What doesn't work

- Decoding is on the processor only, since DesktopOS gives an extension no GPU.
- Subtitles, which DesktopOS's media engine has no tracks for.
- A file whose name does not give it a film or recording type is played with DesktopOS's own readers
  and decoders alone, since Previewer is offered the Media service only for those.
- Containers and codecs DesktopOS has no names for, such as RealMedia and Cinepak, even where FFmpeg
  reads or decodes them.
