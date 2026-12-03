# Quake 3

This port builds [Quake3e](../external/quake3e), a Quake III Arena engine, at its 2026-10-14
release, as the `Quake3` bundle for x86_64 and aarch64. The game draws with Quake3e's Vulkan
renderer and presents into a native window through `VK_DESKTOP_window_surface`, which only the
compositor's GPU path offers: today that is the AMD laptop under RADV and the XPS 13 under ANV,
x86_64 only (see
[Buffers drawn on a GPU](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#buffers-drawn-on-a-gpu)). Elsewhere the
client stops while starting its renderer: in QEMU on either architecture, where that has been
tried, and presumably under UTM's Venus, where it has not. The same program runs a dedicated
server anywhere, since a server draws nothing.

## Building and installing

```sh
./ports.py build quake3e --arch all
```

stages `out/<arch>/Quake3/Quake3` with a `Manifest.json` declaring `windows`, `devices:gpu`,
`audio`, `network:internet` for servers and the master server, and `network:local` for LAN
discovery and hosting a server (see `USES` in [port.py](port.py)), `jit` for the bytecode compiler (see
[executable memory](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#executable-memory)), its launcher entry, `Quake 3`
(`APPLICATION`), and `Icons.icons`, compiled from [icons/quake3.svg](icons/quake3.svg), a ring with
a nail through it after the Quake mark. `devices:gpu` is how a program reaches
a GPU to draw with; bundles may declare it and no other device access
([application bundles](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#application-bundles)). Copying the `Quake3`
directory into `/User/Apps` installs it.

The [build](meson.build) compiles upstream's engine, server, bot library and Vulkan renderer, the
renderer linked into the program rather than loaded at run time, with upstream's Unix system layer
(`unix_main.c` and `unix_shared.c`) and the bytecode compiler for the processor (`vm_x86.c` or
`vm_aarch64.c`). The sound mixer ends in upstream's SSE loop on x86_64 and its C loop on aarch64.
JPEG decoding uses the SDK's libjpeg-turbo. Upstream's CMake and Makefile choose only SDL, X11 or Win32 for the window, input
and sound, so the recipe has its own Meson build, and [src](src) replaces that layer:

- [platform.c](src/platform.c) has the engine's hooks: the Vulkan loader, `libvulkan.so`,
  opened at run time; the window surface; input; the clipboard; and the sound device.
- [window.cpp](src/window.cpp) runs the window on a thread of its own, translating its input into
  Quake's key numbers and queueing it for the engine's frame, and serves capture and clipboard
  requests.
- [sound.cpp](src/sound.cpp) and [playback.cpp](src/playback.cpp), the latter Doom's, feed the
  engine's mixing ring to an Audio stream from a thread of its own.

Seven [patches](patches) change upstream: DesktopOS is named as a platform; game data and
configuration are found in `$HOME/Quake3`; `__WORDSIZE`, which mlibc does not define, is
defined, since the bytecode interpreter passes system call arguments by it; the x86_64 JIT
writes its code into `mmap`ed pages that `mprotect` makes executable, as on Linux, since the heap
it uses otherwise is not executable (upstream's aarch64 JIT does so already); and the Vulkan renderer's shutdown releases its resources
only once it has a device, since a renderer that failed before making one would otherwise call
`vkDeviceWaitIdle` before loading it and fault at address zero instead of reporting the error;
`logfile 2` and `4` make the log unbuffered before its first line is written rather than
after, since `setvbuf` on a stream already written to is undefined and stops the program under
mlibc; and the Vulkan renderer names its geometry buffer memory and capture image with their own
object types rather than a buffer's and an image view's, since Mesa's runtime asserts that a
named object is of the type given, which stopped the game where the driver offers
`VK_EXT_debug_marker`, as ANV does.
The program asks for an 8 MiB main stack, as upstream has on Linux, where the Loader's default
is 1 MiB: some of the engine's frames are hundreds of KiB.

Downloads through libcurl, Ogg Vorbis music and the OpenGL renderers are not built. The bundle
includes upstream's GPL license text in `Licenses/`.

## Game data

Supply the game's data separately; none is bundled or downloaded. Quake3e reads `pak0.pk3` to
`pak8.pk3` of the retail game, with the 1.32 point release, from `$HOME/Quake3/baseq3`, or
`/Home/Quake3/baseq3` when `HOME` is absent or empty. The same directory is the home path, where
`q3config.cfg`, screenshots and demos are written; it is made if it is missing. Mods go beside
`baseq3`, as elsewhere. Opened from the launcher, it sees only `/Home/Quake3` of the home
directory, which its manifest declares (see
[opened programs](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#opened-programs)).

`pak0.pk3` is 479 MB, more than the OS build's 64 MiB `Data.img` holds, so `ports.py install
--entry` cannot place it there. For a QEMU run, a larger data volume can be made with the OS
checkout's `tools/mkdesktopfs.py --output` (label `Data` and the data volume's UUID from its
`meson.build`) and booted in place of `Data.img`. On a machine, copying `baseq3` from a USB
volume under `/Volumes` should work; it has not been tried.

## Running

Open the launcher (Super+Space), type `Quake` and press Enter, or choose **Quake 3** under
**Apps**. zsh does not search bundles, so from Terminal the
program is named by path, and takes Quake3e's usual `+set` and `+` commands:

```sh
/User/Apps/Quake3/Quake3
/User/Apps/Quake3/Quake3 +set dedicated 1 +set bot_minplayers 3 +map q3dm17
```

Quake3e's console output goes to standard error: the Terminal's when started from one, and the
log otherwise. From a Terminal, a dedicated server reads console commands from it (upstream's tty
console; `+set ttycon 0` reads whole lines instead). `--version` prints the build.

## The window

The window is titled after `cl_title`, `Quake 3: Arena` by default, and the renderer draws at the
window's size in pixels. It asks to open fullscreen while `r_fullscreen` is 1, its default; set
it to 0 for a tiled window. The request is read once, when the window first opens, so changing
`r_fullscreen` later, as Alt+Enter does, has no effect; Super+Enter takes the window in and out of
fullscreen instead. Where the window was when Quake 3 last closed outweighs the request
([where windows go back to](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#where-windows-go-back-to)): one
taken out of fullscreen opens that way next time. The window asks for 1280×960, which it has when
floating; tiled, the layout decides. When the window's size changes and then holds for 300 ms, the client runs
`vid_restart` for the new size, but not while connecting or loading a map. A renderer restart
keeps the window. Presentation is first in, first out at the compositor's pace, the only mode
the window surface offers, so `r_swapInterval` has no effect.

There is no hardware gamma ramp. The renderer applies `r_gamma` itself: in a post-processing pass
with `r_fbo 1`, and otherwise to textures as they load.

## Input

Keys arrive as Quake's key numbers, with letters, digits and punctuation named by their unshifted
US-layout characters for binding. Typed characters follow the US layout, Shift and Caps Lock;
Control with a letter types its control character, as the console's editing expects. F1 to F15,
the keypad, Print Screen, Scroll Lock, Pause and Menu are their Quake keys. Held keys repeat in
the console and menus, not in play. **`** or **~**, or whatever `cl_consoleKeys` names, opens the
console and types nothing. Super+V pastes into a console field, as Control+V does; Quake3e reads
the clipboard's first line.

The pointer is captured while the window has focus, the console is closed, `in_mouse` is 1 and
`in_nograb` is 0, menus included, since Quake's menus move their cursor by relative motion.
Captured motion is device counts. Left, right and middle are `MOUSE1` to `MOUSE3`, and each wheel
detent presses and releases `MWHEELUP` or `MWHEELDOWN`; there are no side buttons.
**Super+Escape** releases the pointer, and it stays released until a left click in the window or
a change of focus, as it does after any other end of capture, such as a dialog
([relative pointer capture](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#relative-pointer-capture)).
Losing focus releases held keys and buttons.

## Sound

Effects and music go to one stereo stream of 16-bit samples through the Audio service, at the
rate `s_khz` names: 22,050 Hz by default, or 8, 11, 44 or 48 kHz. The engine mixes ahead into a
ring of between half and three quarters of a second; the stream's thread copies each packet the
service asks for out of it, under the lock the engine's mixing takes. Without an output device,
sound is off with a message and the game goes on. A failed stream is not reopened by itself;
`snd_restart` closes it and opens it again.

## Limits

- The client needs `VK_DESKTOP_window_surface`, so it runs only where the compositor composes on
  the AMD GPU. Elsewhere it stops with `vkEnumeratePhysicalDevices returned
  VK_ERROR_INITIALIZATION_FAILED` where there is no Vulkan device, and should stop while choosing a
  device where there is one that cannot present to windows, as under UTM's Venus.
- No IPv6 multicast, which DesktopOS's sockets do not offer, so IPv6 LAN server discovery is off
  (`NET_JoinMulticast6` says so). The sockets offer IPv4 broadcast, which LAN discovery also
  uses; LAN discovery has not been tried.
- zsh cannot run jobs in the background, so a server and anything else need two Terminals.
- The tty console misdraws its first line: `Started tty console` begins at the right edge of the
  line before.
- Nothing has been played. On the AMD laptop the client has reached its renderer and its sound
  stream; drawing past the first frames, input, pointer capture, resizing, the clipboard, sound and
  opening fullscreen have not been run.
- The x86_64 JIT has not run in its `mmap`ed pages. The aarch64 JIT runs a dedicated server's game
  code.
