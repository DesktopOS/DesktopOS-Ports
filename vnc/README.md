# VNC

This port builds a VNC viewer over the client library of
[LibVNCServer 0.9.15](../external/libvncserver), libvncclient, as the `VNC` bundle for
aarch64 and x86_64. It connects and authenticates on the terminal it was started from,
then shows the remote screen in a window and sends the window's keyboard and pointer
input to the server until the window is closed or the connection ends.

## Building and installing

```sh
./ports.py build vnc --arch all
```

stages `out/<arch>/VNC/VNC` with a `Manifest.json` declaring `network` and `windows`, the
services it opens beyond the baseline (see `USES` in [port.py](port.py)). For a QEMU run,
with the machine stopped, `./ports.py install vnc` puts it in the production build's data
volume.

[port.py](port.py) builds upstream's CMake project unpatched with the SDK toolchain, as
static libraries, with the SDK's zlib, libjpeg-turbo and OpenSSL and every other optional
dependency turned off. It builds libvncserver too, since upstream has no option to leave
it out; nothing links it. [meson.build](meson.build) builds the viewer in [src](src) and
links `libvncclient.a`; its shared libraries all come from the SDK.

With that configuration, upstream's client has the Raw, CopyRect, RRE, CoRRE, Hextile,
Zlib, ZRLE, ZYWRLE, Tight (with JPEG) and Ultra (with its bundled miniLZO) encodings,
and OpenSSL as its crypto and TLS backend, which enables VeNCrypt and anonymous TLS, Apple
Remote Desktop and UltraVNC MSLogon II authentication beside the VNC password. Only no
authentication and the VNC password have been tried.

The bundle includes upstream's GPL license text in `Licenses/`.

## Running

zsh does not search bundles, so from Terminal the program is named by path:

```sh
/User/Apps/VNC/VNC 10.0.2.2:7               # display 7, port 5907
/User/Apps/VNC/VNC 10.0.2.2:5908            # port 5908
/User/Apps/VNC/VNC -encodings "zrle copyrect" host
```

libvncclient's `rfbInitClient` parses the address and the options before it, which also
include `-compress` and `-quality` for Tight. A number after the host below 5900 is a
display, adding 5900; any other is a port; without one the port is 5900. `host::port` is
not understood. `--help` prints usage.

A password, or a user name and password, is asked for on the terminal when the server's
security type needs one, with echo off. A VeNCrypt X509 server is verified against
OpenSSL's default trust store, with no client certificate. libvncclient logs the handshake
to the terminal. The viewer exits with status 0 when its window is closed, and 1 when it
cannot connect or the connection ends.

## The window

The window is titled with the server's desktop name, and asks for the remote screen's size
for when it floats. The remote screen is scaled to fit the window, keeping its shape, and
centered between black bars: nearest-neighbor at exactly one window pixel per remote
pixel, linear filtering otherwise. The server is asked for 32-bit pixels in the window's
own layout, so nothing is converted.

[The connection](src/connection.cpp) runs libvncclient on a thread of its own, the only one
that reads from or writes to the server, so a large update or a slow server never holds up
the window. At the end of each framebuffer update it copies the changed rectangles into a
second image the [window](src/viewer.cpp) draws from, and signals an event the window's
executor watches. The window redraws only what changed, scaled to its pixels, along with
what its buffer's age says it lacks, and commits that as damage; a resize, a new
configuration or an unknown buffer age redraws everything. Input is queued for the
connection's thread, which a pipe wakes from its `poll`; pointer motion with unchanged
buttons replaces motion still queued.

Input:

- **Pointer**: positions are mapped through the scaling and clamped to the remote screen,
  so the bars reach its edges. Left, middle and right are buttons 1 to 3.
- **Scrolling**: each whole notch, 120 of the window's scroll units, is a press and release
  of buttons 4 and 5 (vertical) or 6 and 7 (horizontal), at most 10 per event.
- **Keys** are sent as X keysyms read from a US layout ([keys.cpp](src/keys.cpp)): a
  printable key sends the character Shift and Caps Lock make of it, with Shift sent too, as
  servers expect. Caps Lock is tracked from its presses and assumed off at start. A repeat
  sends the key down again. A key's release sends the keysym its press sent.
- Losing focus, gaining it, and an input reset release every held key and button.

## Limitations

- **Keys**: the OS keyboard protocol has no function keys, keypad, Print Screen, Pause,
  Menu or Num and Scroll Lock, and the compositor keeps Super and every key pressed with it,
  so none of them reach the server. There is no layout other than US.
- **Cursor**: the window shows the system arrow. The viewer asks for no cursor
  pseudo-encodings, so the remote cursor is seen only where the server draws it into the
  screen; windows cannot set a cursor from pixels or hide theirs.
- **Clipboard**: not shared; Super+C, X and V do nothing.
- **Connecting** happens only from a terminal: there is no connection or password dialog,
  so the panel's launcher cannot start it usefully.
- **Sizing**: the viewer never asks the server to resize its desktop to the window. A size
  change the server makes is followed, but has not been tried.
- Queued input that the connection's thread has not sent when the window closes is
  dropped.

## Testing

On 2026-10-10 the port built for both architectures against SDKs exported from OS commit
`58bf9e5c1422`, and ran on both against that commit in production QEMU 11.1.1 machines with
their usual user-mode network, started from `qemu-command.txt` with `-display none` and
QMP, and driven by QMP keys, pointer events and screenshots.

- **Against a test server**: a temporary Python RFB 3.8 server on the host (not committed),
  serving a 1024×768 Raw image of red, green, blue and white quadrants with a square moving
  every half second, and logging what it received, reached as `10.0.2.2:5908`. On both
  architectures the window showed the quadrants in their colors, scaled into a tab of the
  2560×1920 screen, and the square moving. Typing `aB1!` and Ctrl+C sent `a`, Shift `B`,
  `1`, Shift `!`, Control `c`, each down then up; a click at the image's center arrived at
  511,383 with button 1; and the window's close button ended it with status 0. On aarch64
  the fullscreen button redrew the image at the new size.
- **Earlier the same day**, with a revision of the viewer that differed only in
  how the present task records a configuration change and where the window title comes
  from: on x86_64, which QEMU emulates, the test server's first frame took about 15 seconds
  to arrive. On aarch64, against the test server, Caps Lock then `x` sent `X`, Escape sent
  Escape, a wheel notch up sent button 4 and a right click button 3; of 35,602 pointer
  moves sent through QMP in 20 seconds 35,588 arrived, the rest merged while queued, with
  the square still moving; and stopping the server closed the window with status 1. Against QEMU's own VNC
  server, with `-vnc 127.0.0.1:7,password=on` and a password set through QMP
  `change-vnc-password`, `/User/Apps/VNC/VNC 10.0.2.2:7` passed VNC password authentication
  and showed the guest's own 2560×1920 screen scaled into its window, recursively, updating
  continuously. Which encodings QEMU chose was not recorded. That server injects the
  viewer's input into the same machine, so pointer and keys there loop back into the viewer.

`./ports.py test vnc` builds the port; it has no host checks.
