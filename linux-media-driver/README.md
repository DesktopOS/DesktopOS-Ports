# linux-media-driver

This port builds [Intel's media driver 26.4.4](https://github.com/intel/media-driver) (iHD), the
VA-API driver that decodes and encodes video on Intel's GPUs, with
[gmmlib 22.10.2](https://github.com/intel/gmmlib), for the programs that run in DesktopOS's Linux
([services/vms.md](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#the-gpu)). The
[linux](../linux/README.md) port puts it in its system image beside [linux-mesa](../linux-mesa/README.md)'s
drivers. No release holds the bundle.

Both are the releases DesktopOS's own are built from (`external/media-driver` and `external/gmmlib`
there), so move them together.

## Building

```sh
brew install cmake
./ports.py build linux-media-driver --arch x86_64
```

builds linux-mesa first, which needs [more](../linux-mesa/README.md#building), and stages
`out/x86_64/LinuxMediaDriver`:

```
gpu/lib/dri/iHD_drv_video.so   the driver
gpu/lib/libigdgmm.so.12        gmmlib, which lays out its surfaces
Licenses                       their licenses
```

## How it is built

- It is built with linux-mesa's sysroot and compilers, against libva 2.24.1's headers, and needs
  glibc 2.30. It has the GPUs and features DesktopOS's has: Panther Lake, whose media Wildcat Lake's
  is, and Meteor, Arrow and Lunar Lake, with the shaders Intel ships compiled among them.
- [patches](patches): the driver reaches the GPU through linux-mesa's `libintel_virtio.so`, which
  turns xe's requests into the native context's, as ANV does. It binds memory only at the PAT indices
  the host takes, and compresses surfaces only where the host's driver offers compression. It is the
  Linux side of the changes DesktopOS makes to its own
  ([ports/media-driver](https://github.com/desktopos/DesktopOS/blob/master/ports/media-driver/README.md)).
- A [patch](patches) names its entry point for VA-API 1.11, so that libva 2.11 and later find it: a
  libva looks for its own version's name and each older one's.

## What doesn't work

- A program whose libva is older than 2.11, as Debian 11's is, does not find the driver.
