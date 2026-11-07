# ffmpeg

This port builds [FFmpeg 9.0.2](../external/ffmpeg)'s command-line programs, `ffmpeg` and
`ffprobe`, as the `ffmpeg` bundle for aarch64 and x86_64, with upstream's own configure script and
Makefile. They decode on the GPU through VA-API, over DesktopOS's
[libva](../../DesktopOS/ports/libva/README.md) and radeonsi's VA driver, where the AMD GPU driver
serves one; see DesktopOS's [drivers/video.md](../../DesktopOS/drivers/video.md).

## Building and installing

```sh
brew install nasm                          # once: x86_64's assembly
./ports.py build ffmpeg --arch all
```

stages `out/<arch>/ffmpeg`:

```
ffmpeg/ffmpeg                            the program
ffmpeg/ffprobe
ffmpeg/Manifest.json                     declares `devices:gpu`
ffmpeg/Licenses/FFmpeg.txt               the LGPL 2.1
```

For a QEMU run, with the machine stopped, `./ports.py install ffmpeg` puts it in the production
build's data volume as `/User/Apps/ffmpeg`. zsh does not search bundles, so run it by its path or
put `/User/Apps/ffmpeg` on the path.

## How it is ported

[port.py](port.py) runs upstream's `configure` with the SDK's compiler driver, archiver, `ranlib`,
`strip` and `pkg-config` wrapper, and the toolchain's `nm`, through `port.configure()` in
[ports.py](../ports.py). The libraries are static and linked into each program, as upstream builds
them by default, and only the LGPL parts are built. Autodetection is off, so nothing is found on
the build machine by itself; zlib, dav1d (AV1 in software) and VA-API come from the SDK, with
POSIX threads. `ffplay` and `libavdevice`, which have nothing to show or capture with here, are
not built. x86_64's assembly needs the host's `nasm`; aarch64's is assembled by the compiler.

[The patch](patches/0001-Open-a-VA-API-display-on-DesktopOS.patch) adds DesktopOS as a target:
`configure` asks for X/Open's interfaces, which mlibc shows only when asked, as for glibc (`M_PI`
among them), finds the VA-API display in the SDK's `libva-desktop` and links it where libavutil is
linked. The VA-API device opens the display with `vaGetDisplayDesktop()`, by default or with
`-init_hw_device vaapi=va:,connection_type=desktop`; a device path, which it names none of, is
ignored with a warning.

## Running

Decoding through VA-API, with the frames kept on the GPU until they are downloaded:

```sh
/User/Apps/ffmpeg/ffmpeg -hwaccel vaapi -hwaccel_output_format vaapi -i clip.mp4 \
    -vf hwdownload,format=nv12 -f framemd5 -
```

`ffmpeg -hwaccels` lists `vaapi`. On a machine with no GPU a VA driver serves, as under QEMU, the
device cannot be made: libva reports that `vaGetDriverNames()` failed, and the decoder has no
device.

## Checking VA-API decoding

[vaapi-check.sh](vaapi-check.sh) decodes Chromium's `bear` clips on the GPU and in software and
compares the frames. H.264, HEVC and VP9 define their decoding exactly, so each frame's MD5 must
match. MPEG-2 bounds its inverse DCT's error instead of defining it, so correct decoders differ in
the last bits, and each frame must be within 45 dB PSNR of the software decode's: two of FFmpeg's
own inverse DCTs differ by 63 to 66 dB on that clip, measured with a host build of this FFmpeg on
2026-11-07. The MPEG-2 clip is encoded from the H.264 one on first run. Staged beside the script
(the clips are in Chromium's checkout, `build/gclient/chromium/src/media/test/data`):

```sh
mkdir -p out/vaapi-check && cp ffmpeg/vaapi-check.sh out/vaapi-check/
for clip in bear-1280x720.mp4 bear-1280x720-hevc.mp4 bear-1280x720-hevc-10bit.mp4 \
    bear-vp9.webm bear-320x240-vp9_profile2.webm; do
  cp build/gclient/chromium/src/media/test/data/$clip out/vaapi-check/
done
```

then, with that directory copied to the machine, `zsh vaapi-check.sh` there. It prints a line
for each clip and exits with the number that failed. It needs only zsh and toybox's `grep`,
`cmp`, `cat` and `tail`; DesktopOS's toybox builds no `diff`.

## Results

On 2026-11-07, on aarch64 under Hypervisor.framework with no window, driven by DesktopOS's
`tools/drive.py` at 1280x800, in the production images of DesktopOS `0c57a2816` with a bundle
built against the SDK of `9cf70d8b1` (recorded as `9cf70d8b1b77-dirty`): from a Terminal,
`ffmpeg` decoded Chromium's `bear` clips in software to per-frame MD5s, H.264 and HEVC at
1280x720, HEVC's 10-bit too, and VP9 profiles 0 and 2, and encoded the H.264 clip as MPEG-2.
Asked to decode them through VA-API, it reported no VA driver, as it must where there is no AMD
GPU. x86_64's bundle from the same tree built and was not run.

On 2026-11-07, on the laptop (Picasso, VCN 1.0) in the production build of DesktopOS
`09a7f7f48`, with that x86_64 bundle: the check's first version decoded the H.264, HEVC, HEVC
10-bit, VP9 and VP9 profile 2 clips through VA-API to frames identical to the software decode's.
The MPEG-2 clip's frames differed, which that version, comparing MD5s, counted as a failure; the
PSNR comparison above replaced it and has not yet run there.
