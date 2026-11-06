# VNC

This port builds a VNC viewer over the client library of
[LibVNCServer 0.9.15](../external/libvncserver), libvncclient, as the `VNC` bundle for
aarch64 and x86_64. Its window asks for a server, or connects to the one named on the
command line, asks for a password when the server wants one, then shows the remote screen
with the server's cursor and sends it the window's keyboard and pointer input, the
clipboard, and the window's size.

## Building and installing

```sh
./ports.py build vnc --arch all
```

stages `out/<arch>/VNC/VNC` with a `Manifest.json` declaring `network:local`, `network:internet`
and `windows`, the services it opens beyond the baseline, the internet scope for servers beyond
the local network and for looking up any server's name (see `USES` in [port.py](port.py)), its launcher entry
(`APPLICATION`), and `Icons.icons`, compiled from [icons/vnc.svg](icons/vnc.svg), a screen showing
another screen. For a QEMU run,
with the machine stopped, `./ports.py install vnc` puts it in the production build's data
volume.

[port.py](port.py) builds upstream's CMake project with the SDK toolchain, as static
libraries, with the SDK's zlib, libjpeg-turbo and OpenSSL and every other optional
dependency turned off. It builds libvncserver too, since upstream has no option to leave
it out; nothing links it. [meson.build](meson.build) builds the viewer in [src](src) and
links `libvncclient.a`; its shared libraries all come from the SDK, the form's controls
from `libui.so`.

Two [patches](patches) change libvncclient:

- ExtendedDesktopSize screens are accepted whatever their id. QEMU reports its screen as
  id 0, which upstream took for an invalid screen, so it neither followed QEMU's size nor
  could ask for one. SetDesktopSize sends the server's screen at the new size rather than
  uninitialized fields, and a size change asks for the whole framebuffer.
- An empty cursor shape, which is how a server hides its cursor, is passed to the
  application rather than dropped.

With that configuration, upstream's client has the Raw, CopyRect, RRE, CoRRE, Hextile,
Zlib, ZRLE, ZYWRLE, Tight (with JPEG) and Ultra (with its bundled miniLZO) encodings,
and OpenSSL as its crypto and TLS backend, which enables VeNCrypt and anonymous TLS, Apple
Remote Desktop and UltraVNC MSLogon II authentication beside the VNC password. Only no
authentication and the VNC password have been tried.

The bundle includes upstream's GPL license text in `Licenses/`.

## Running

Open the launcher (Super+Space), type `VNC` and press Enter, or choose it under **Apps**. The window asks for a server: a host, or a
host followed by a number after a colon. A number below 5900 is a display, adding 5900;
any other is a port; without one the port is 5900. `host::port` is not understood. If the
connection fails or later ends, the form comes back with the reason and the host.

zsh does not search bundles, so from Terminal the program is named by path, and may be
given the host and libvncclient's own options before it, such as `-encodings`, and
`-compress` and `-quality` for Tight:

```sh
/User/Apps/VNC/VNC                          # ask for the server in the window
/User/Apps/VNC/VNC 10.0.2.2:7               # display 7, port 5907
/User/Apps/VNC/VNC 10.0.2.2:5908            # port 5908
/User/Apps/VNC/VNC -encodings "zrle copyrect" host
```

`--help` prints usage. Given a host, the viewer writes libvncclient's log to the terminal,
and exits with status 0 when its window is closed and 1 when it cannot connect, the
password prompt is cancelled, or the connection ends. Without one it writes nothing, since
a program the panel starts has no terminal of its own and writing would open the shared
one, and it exits with status 0 when its window is closed.

A password, or a user name and password, is asked for in the window when the server's
security type needs one. Cancel ends the attempt. A VeNCrypt X509 server is verified
against OpenSSL's default trust store, with no client certificate.

## The window

While connected, the window is titled with the server's desktop name. The remote screen is
scaled to fit the window, keeping its shape, and centered between black bars: with the
nearest pixel at a whole number of window pixels per remote pixel, and linear filtering
otherwise. The server is asked for 32-bit pixels in the window's own layout, so nothing is
converted.

[The connection](src/connection.cpp) runs libvncclient on a thread of its own, the only one
that reads from or writes to the server, so connecting, a large update or a slow server
never holds up the window. Authentication's prompts wait on that thread for the window's
answer. At the end of each framebuffer update it copies the changed rectangles into a
second image the [window](src/viewer.cpp) draws from, and signals an event the window's
executor watches. The window redraws only what changed, scaled to its pixels, along with
what its buffer's age says it lacks, and commits that as damage; a resize, a new
configuration or an unknown buffer age redraws everything. Input is queued for the
connection's thread, which a pipe wakes from its `poll`; pointer motion with unchanged
buttons replaces motion still queued. Closing the window while the thread is still
connecting leaves the thread to the end of the process rather than waiting for the network.

- **Size**: when the server takes SetDesktopSize (it has described its screen with
  ExtendedDesktopSize), the viewer asks it for a desktop the window's size in logical
  units, 400 ms after the size last changed, so a remote pixel is drawn as large as a
  logical unit of the interface around it. It asks again only when the window's size
  changes, so a server that refuses or changes its own size keeps the size it chose, which
  the window follows. The window then floats at the remote screen's size in logical units.
  Otherwise it floats at one window pixel per remote pixel.
- **Cursor**: the viewer asks for the cursor pseudo-encodings, and shows the server's
  cursor over the window with the compositor's `setCursorImage`, scaled as the screen is.
  A server that hides its cursor hides it over the window. A cursor larger than the
  compositor takes (256 pixels a side, 48 KiB) is shown as the arrow. A server that does
  not send its cursor shows the arrow, with the cursor drawn into the screen if it draws
  one.
- **Clipboard**: text the server puts on its clipboard is put on the desktop's. The
  desktop's clipboard is sent to the server when the window gains focus and on Super+V
  (while the keyboard is not captured), unless it is what was last exchanged. Super+C and
  Super+X put the last exchanged text back. RFB carries Latin-1: characters it lacks are
  sent as `?`, and text over the desktop clipboard's 32 KiB is cut short. Paste in the
  remote session with its own keys.

Input:

- **Pointer**: positions are mapped through the scaling and clamped to the remote screen,
  so the bars reach its edges. Left, middle and right are buttons 1 to 3.
- **Scrolling**: each whole notch, 120 of the window's scroll units, is a press and release
  of buttons 4 and 5 (vertical) or 6 and 7 (horizontal), at most 10 per event.
- **Keyboard capture**: while the window has focus and shows a remote screen it captures
  the keyboard, so Super and the keys pressed with it, the desktop's shortcuts included,
  go to the server. Super+Escape gives the keyboard back to the desktop; a click in the
  screen, or focus leaving and returning, captures it again.
- **Keys** are sent as X keysyms read from a US layout ([keys.cpp](src/keys.cpp)): a
  printable key sends the character Shift and Caps Lock make of it, with Shift sent too, as
  servers expect. F1 to F24, the keypad, Print Screen, Scroll Lock, Pause, Menu and Super
  are sent as their keysyms. Caps Lock and Num Lock are tracked from their presses,
  assumed off and on at start; with Num Lock off the keypad sends its editing keysyms. A
  repeat sends the key down again. A key's release sends the keysym its press sent.
- Losing focus, gaining it, a change of keyboard capture and an input reset release every
  held key and button.

## Limitations

- **Keys**: there is no layout other than US. Brightness and volume keys stay with the
  desktop. The lock states are guesses, not read from the keyboard or the server.
- **Clipboard**: Latin-1 only; the extended clipboard is not used, since libvncclient
  implements only part of it. The desktop's clipboard reaches the server only on focus and
  Super+V, since the desktop announces no changes.
- **Connecting**: the form takes only a server; libvncclient's options come only from the
  command line. There is no list of recent servers and no way to cancel a connection
  attempt but closing the window.
- Queued input that the connection's thread has not sent when the window closes is
  dropped.

## Testing

On 2026-10-13, `./ports.py build --all --arch all` and `./ports.py test vnc --arch all` passed
against SDKs exported from OS commit `67b0b5e0`, whose `Compositor.createWindow` takes a
`presentation` in place of its `fullscreen` flag; `window::Presentation` keeps its names, so the
port needed no change. That build has not been launched.

On 2026-10-13 the port built for both architectures against SDKs exported from OS commit `00619454`, the first with application icons, whose tree also held an uncommitted debugging change to libui's clipboard paste. In a production
aarch64 QEMU run of that tree, the launcher's **Apps** listed VNC with its icon, and choosing it
opened the form, with the icon in the window's caption. x86_64 was built but not launched.

On 2026-10-13 the port built for both architectures against SDKs exported from OS commit
`63b41461`, whose builtins add `__clear_cache`. It was not run against that commit.

On 2026-10-12 the port built for both architectures against SDKs exported from OS commit
`4ed33a5abbb2`, whose text fields take their options as `ui::FieldOptions`. It was not run
against that commit.

On 2026-10-10 the port built for both architectures against SDKs exported from OS commit
`6bfb74f0442b`. Its runs were the same day, against production builds of that commit's
sources, in QEMU 11.1.1 machines with their usual user-mode network, started from
`qemu-command.txt` with `-display none` and QMP, and driven by QMP keys, pointer events
and screenshots. The server was a temporary Python RFB 3.8 server on the host (not
committed) reached as `10.0.2.2:5908`: VNC password authentication, red, green, blue and
white quadrants with a square moving every half second as Raw, a RichCursor shape, an
ExtendedDesktopSize screen with id 0 as QEMU's, SetDesktopSize followed, and keys that
made it resize itself, send its clipboard and hide its cursor. It logged what it received.

- **aarch64**: launched from the panel, the window showed the form; the host typed into it
  and Enter connected; the password form appeared with its field focused, and the password
  was accepted. The server then sent its desktop name, which titled the window, was asked
  for the window's logical size, 1274×905, and the screen filled the window with the
  server's cursor drawn crisply at two screen pixels per cursor pixel. F1, F12, keypad 1,
  divide and Enter, Print Screen, Pause, Scroll Lock, Menu, Super and Super+Q arrived as
  their keysyms, the window staying open; after Num Lock, keypad 1 and the decimal point
  sent KP_End and KP_Delete. Super+Escape released Super at the server, Super+X then
  reached no server, and a click captured the keyboard again. The server's ASCII clipboard
  pasted into the panel's field with Super+V; text copied from that field reached the
  server when the window was clicked; the server's Latin-1 text was not sent back on
  refocusing. The server resizing itself to 800×600 was followed, and its empty cursor hid
  the pointer. Floating the window with Super+Space asked the server for the floating size.
  The server ending the connection brought the form back with libvncclient's reason. From
  Terminal with a host, the log went to the terminal, Cancel at the password prompt exited
  with status 1, and closing the window with Super+Q after connecting exited with 0. Before
  the floating size followed the remote screen, floating asked the server for half its
  size; the run after that fix floated at the remote's size and asked for nothing.
- **x86_64**, which QEMU emulates: launched from the panel, the form connected with the
  password, the server was asked for 1274×905, the screen and the server's cursor were
  shown, and F5, Super and keypad 7 arrived. Keypad 7 typed into the form's field before
  that run. A first attempt ended right after the resize because the test server wrote
  from two threads at once; with its writes serialized the run above passed.

Earlier, on 2026-10-10, against OS commit `e6abef2279a4`: on aarch64, against QEMU's own
VNC server, with `-vnc 127.0.0.1:7,password=on` and a password set through QMP
`change-vnc-password`, the viewer passed VNC password authentication and showed the
guest's own screen, recursively, updating continuously. That has not been repeated with
this revision. Of 35,602 pointer moves sent through QMP in 20 seconds then, 35,588
arrived, the rest merged while queued.

`./ports.py test vnc` builds the port; it has no host checks.

On 2026-10-19, `./ports.py build --all --arch all` and `./ports.py test --all --arch all` passed
against SDKs exported from OS commit `e3de0de1`, the first that opens applications from the desktop
with a narrowed file view. In a production aarch64 QEMU run of that commit, VNC opened from the
launcher showed its server form with its caption icon; no server was connected.

On 2026-10-20, `./ports.py test vnc --arch all` passed against SDKs exported from OS commit
`29e9e4a1`, which grants the internet and the local network as separate scopes. It was not run.

On 2026-11-05, `./ports.py build --all --arch all` built it for both architectures against SDKs
exported from OS commit `7f48d7bd7` (recorded as `a8593a1af4d5-dirty`, the export of its tree before
the commits), whose toolchain is LLVM 23.1.5 and Rust 1.99.1. It was not run against them.
