# linux-windows

This port builds the window bridge, which shows the windows of programs in DesktopOS's Linux as
windows of DesktopOS's own
([services/vms/bridge.md](https://github.com/desktopos/DesktopOS/blob/master/services/vms/bridge.md)),
and the session those programs expect of a desktop: X, a message bus and a sound server. The bridge
is written here, on [wlroots 0.19.3](https://gitlab.freedesktop.org/wlroots/wlroots), and the rest
is [Debian 13](https://www.debian.org)'s. They are programs of Linux's, not of DesktopOS's: the
[linux](../linux/README.md) port puts them in its system image. No release holds the bundle.

## Building

```sh
./ports.py build linux-windows --arch all
```

stages `out/<arch>/LinuxWindows`:

```
session                  a root file system of its own, /usr/lib/desktop/session in the image
session/usr/bin          desktop-windows, the bridge; Xwayland; dbus-daemon; PipeWire, its PulseAudio
                         server and WirePlumber; resvg, which draws the agent's SVG icons
Licenses                 wlroots's license, and those of each Debian package the root has files of
```

`./ports.py build linux` builds it too.

## How it is built

- **With glibc, in a root of its own.** The system image is Alpine's, whose C library is musl, and
  the GPU's drivers need glibc ([linux-mesa](../linux-mesa/README.md)). So the session's programs run
  chrooted in Debian's, wherever the programs they serve come from.
- **Debian's packages** are the files [packages.json](packages.json) names with their digests, from
  [snapshot.debian.org](https://snapshot.debian.org). They are the sysroot the bridge is built
  against, and the root's other programs. The root takes from them the programs
  [port.py](port.py) names, the libraries those load, and the data they read, and nothing else.
  `python3 -I packages.py PACKAGES.amd64 PACKAGES.arm64` writes `packages.json` again from the
  archive's two package indexes, unpacked.
- **With the SDK's compilers.** clang and lld build for Linux against the sysroot. `vms/bridge.h`,
  the protocol the bridge speaks to the host, is the SDK's, so a change to it there reaches both
  ends.
- **wlroots** is linked in, with its GLES 2 renderer, its GBM allocator and Xwayland, and without its
  backends, which drive screens and other compositors. Its [patches](patches) have Xwayland take the
  sockets the agent listens on, name it as the root has it rather than the sysroot, leave what a
  see-through window does not draw clear, and have an X11 window open in the states its program gave
  it, fullscreen among them, however soon it maps it.

## The bridge

[src](src) is in C, as wlroots is. The bridge is a wlroots *backend* that has no screen: every window
of the host's is an output of its own ([output.c](src/output.c)), whose scene holds the program's
surfaces. The output has the scale of the window's display, or 1 where an X11 program draws in the
display's pixels. wlroots draws each window only where it changed, and hands over a program's own buffer
where that is all there is in the window. Each output's frame goes to the host, and the host's
answer is the output's next frame.

A frame is the GPU memory it was drawn in, where the host takes that, and otherwise pixels. The
bridge connects to the host before it chooses a renderer: GLES 2 on the GPU, through the drivers in
`/usr/lib/desktop/gpu`, or pixman. Vulkan's loader is in the root because OpenGL on Intel's GPUs is
drawn through it. Without a GPU, Xwayland offers GLX by Debian's `swrast_dri.so`. X11's programs need
GLX to draw with OpenGL, which each then does with its own library.

| File | What it does |
| --- | --- |
| [host.c](src/host.c) | The connection to the host, and its messages |
| [window.c](src/window.c), [output.c](src/output.c) | A host window, and what it shows |
| [xdg.c](src/xdg.c), [x11.c](src/x11.c) | The programs' windows: Wayland's and X11's |
| [input.c](src/input.c) | The keyboard, the pointer, cursors and captures |
| [insert.c](src/insert.c) | [Text no key typed](https://github.com/desktopos/DesktopOS/blob/master/services/vms/bridge.md#input), such as an emoji, and where the caret is |
| [transfer.c](src/transfer.c) | The clipboard and drags |
| [bus.c](src/bus.c) | The connection to the message bus |
| [portal.c](src/portal.c) | What programs ask of a desktop on it: its dialogs, links, colors and fonts |
| [notices.c](src/notices.c) | The notifications they send, which are the [status](https://github.com/desktopos/DesktopOS/blob/master/services/vms/bridge.md#notifications) of their windows and tray icons |
| [tray.c](src/tray.c) | Their [tray icons](https://github.com/desktopos/DesktopOS/blob/master/services/vms/bridge.md#tray-icons) and the menus of those |
| [program.c](src/program.c) | Which window belongs to a program on the bus |

Windows' numbers are never used twice in a run of the bridge, which tells each worker it connects to a
number of its own drawn at random, so the host knows a window again after the guest has been saved and
resumed ([windows that come
back](https://github.com/desktopos/DesktopOS/blob/master/services/vms/bridge.md#windows-that-come-back)).

The agent runs it with the sockets programs connect to, `LISTEN_FDNAMES` saying which is which. It
ends when no program has been connected to it, nor had a tray icon, for half a minute. Started with `--wake`, it connects to
its own socket and ends, which has the agent start it: the message bus does so for a program that
asks for the portal, sends a notification or has a tray icon before it opens a window. With `DESKTOP_BRIDGE_DEBUG`
set, it logs all wlroots says.

## What doesn't work

- Screen capture and the portals other than file dialogs, links and settings, through which Flatpak's
  programs notify.
- Tray icons in X11's system tray, and the pictures of those that only name one.
- Pictures and sounds of notifications.
- Input methods of Linux's, and accessibility. Programs are offered text-input-v3 only for the text the host inserts and
  where it goes.
- X11 programs are not told of the display's scale, and are enlarged unless they
  [cover the display](https://github.com/desktopos/DesktopOS/blob/master/services/vms/bridge.md#x11-programs-that-cover-the-display).
- Programs that need a Wayland protocol beyond xdg-shell and what wlroots's small compositors have,
  such as layer-shell, for panels.
