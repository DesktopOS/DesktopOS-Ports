# VNC

This port builds the client library of [LibVNCServer 0.9.15](../external/libvncserver),
libvncclient, and a command-line program over it, as the `VNC` bundle for aarch64 and
x86_64. The program connects to a VNC server, authenticates, waits for the first
complete framebuffer update and reports the desktop it describes, then exits. It opens
no window and sends no input; there is no viewer yet.

## Building and installing

```sh
./ports.py build vnc --arch all
```

stages `out/<arch>/VNC/VNC` with a `Manifest.json` declaring `network`, the only service
it opens beyond the baseline (see `USES` in [port.py](port.py)). For a QEMU run, with the
machine stopped, `./ports.py install vnc` puts it in the production build's data volume.

[port.py](port.py) builds upstream's CMake project unpatched with the SDK toolchain, as
static libraries, with the SDK's zlib, libjpeg-turbo and OpenSSL and every other optional
dependency turned off. It builds libvncserver too, since upstream has no option to leave
it out; nothing links it. [The program](src/main.cpp) is built by [meson.build](meson.build)
and links `libvncclient.a`; its shared libraries all come from the SDK.

With that configuration, upstream's client has the Raw, CopyRect, RRE, CoRRE, Hextile,
Zlib, ZRLE, ZYWRLE, Tight (with JPEG) and Ultra (with its bundled miniLZO) encodings,
and OpenSSL as its crypto and TLS backend, which enables VeNCrypt and anonymous TLS, Apple
Remote Desktop and UltraVNC MSLogon II authentication beside the VNC password. Only the
VNC password has been tried.

The bundle includes upstream's GPL license text in `Licenses/`.

## Running

zsh does not search bundles, so from Terminal the program is named by path:

```sh
/User/Apps/VNC/VNC 10.0.2.2:7               # display 7, port 5907
/User/Apps/VNC/VNC host::5900               # a port
/User/Apps/VNC/VNC -encodings "zrle copyrect" host:0
```

The address and the options before it are parsed by libvncclient's `rfbInitClient`,
which also takes `-compress` and `-quality` for Tight. `--help` prints usage. A password,
or a user name and password, is asked for on the terminal when the server's security type
needs one, with echo off. A VeNCrypt X509 server is verified against OpenSSL's default
trust store, with no client certificate. libvncclient logs the handshake to the terminal.

The program prints the server's name, address, protocol version, size and pixel format,
then the number of rectangles and pixels in the first complete update and how long it took
after authentication. It exits with status 0 then, and 1 if it cannot connect, the
connection fails, or no complete update arrives within 30 seconds.

## Testing

On 2026-10-09 the port built for both architectures against SDKs exported from OS commit
`58bf9e5c1422`, and ran on both against that commit. Each run was a production QEMU 11.1.1
machine with its usual user-mode network, started from `qemu-command.txt` with
`-display none` and `-vnc 127.0.0.1:7,password=on`, with a password set through QMP
`change-vnc-password`. In Terminal, `/User/Apps/VNC/VNC 10.0.2.2:7` reached QEMU's own VNC
server through the host, negotiated RFB 3.8, passed VNC password authentication, and
reported the desktop `QEMU` at 2560×1920, 32 bits per pixel, depth 24. The first update,
one rectangle covering the screen, arrived and the program exited with status 0. Which
encoding QEMU chose was not recorded, and no other server has been tried.

`./ports.py test vnc` builds the port; it has no host checks.
