# Quake 3

This port builds [Quake3e](../external/quake3e), a Quake III Arena engine, at its 2026-10-14
release, as the `Quake3` bundle for x86_64 and aarch64. The game draws with Quake3e's Vulkan
renderer and presents into a native window through `VK_DESKTOP_window_surface`, which only the
compositor's GPU path offers: today that is the AMD laptop under RADV, x86_64 only (see
[Buffers drawn on a GPU](../../DesktopOS/services/windows.md#buffers-drawn-on-a-gpu)). Elsewhere the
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
[executable memory](../../DesktopOS/library/loader.md#executable-memory)), its launcher entry, `Quake 3`
(`APPLICATION`), and `Icons.icons`, compiled from [icons/quake3.svg](icons/quake3.svg), a ring with
a nail through it after the Quake mark. `devices:gpu` is how a program reaches
a GPU to draw with; bundles may declare it and no other device access
([application bundles](../../DesktopOS/library/loader.md#application-bundles)). Copying the `Quake3`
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

Six [patches](patches) change upstream: DesktopOS is named as a platform; game data and
configuration are found in `$HOME/Quake3`; `__WORDSIZE`, which mlibc does not define, is
defined, since the bytecode interpreter passes system call arguments by it; the x86_64 JIT
writes its code into `mmap`ed pages that `mprotect` makes executable, as on Linux, since the heap
it uses otherwise is not executable (upstream's aarch64 JIT does so already); and the Vulkan renderer's shutdown releases its resources
only once it has a device, since a renderer that failed before making one would otherwise call
`vkDeviceWaitIdle` before loading it and fault at address zero instead of reporting the error;
and `logfile 2` and `4` make the log unbuffered before its first line is written rather than
after, since `setvbuf` on a stream already written to is undefined and stops the program under
mlibc.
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
[opened programs](../../DesktopOS/library/loader.md#opened-programs)).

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
([where windows go back to](../../DesktopOS/services/windows.md#where-windows-go-back-to)): one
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
([relative pointer capture](../../DesktopOS/services/windows.md#relative-pointer-capture)).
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

## Testing

On 2026-10-12, `./ports.py test quake3e --arch all` and `./ports.py build --all --arch all`
passed against SDKs exported from OS commit `4ed33a5abbb2`, which added what the port needed:
`devices:gpu` in bundle manifests, the Khronos Vulkan headers in the SDK, `getifaddrs` and
nonblocking standard streams.

The runs were the same day, against a production build of those sources before they were
committed, in x86_64 QEMU with four processors, 2 GiB, no GPU, user networking
forwarding UDP port 27960, and a private 1.5 GiB data volume holding the bundle and a retail
`baseq3` (`pak0.pk3` to `pak8.pk3`):

- `/User/Apps/Quake3/Quake3 +set dedicated 1 +set bot_minplayers 3 +map q3dm17` loaded 4,073 files
  from the nine pk3 files, listed the guest's IPv4 and IPv6 addresses through `getifaddrs`,
  and ran the map with three bots. A `getstatus` query from the Mac through the forwarded port
  answered with the server's settings and the bots, whose scores changed between queries. That
  was the bytecode interpreter, not the JIT: `vm_game` is an archived cvar, and an earlier
  `+set vm_game 1` run had left `seta vm_game "1"` in that volume's `q3config.cfg`. None of the
  logs left on the volume has the JIT's `compiled to ... bytes of code` line (found on
  2026-10-13 by searching the image's strings).
- The tty console read typed commands without holding up the server's frames.
- `/User/Apps/Quake3/Quake3` opened its window, made the window surface and stopped with
  `vkEnumeratePhysicalDevices returned VK_ERROR_INITIALIZATION_FAILED`, as there is no GPU.

On the AMD laptop the same day, a build against OS commit `a9ab4e01492c` opened its window at
1912×1010, chose the Vega 8 under RADV with FIFO presentation, finished `R_Init`, opened its sound
stream and compiled `ui.qvm`, then ended with a page fault fetching from the heap: the JIT's code,
then in `malloc`ed memory. The `mmap` patch and the larger stack followed and have not run yet,
so the JIT has not run anywhere. The OS's test suite checks that read/write memory faults when
called, in QEMU on both architectures.

On 2026-10-13, `./ports.py build --all --arch all` and `./ports.py test quake3e --arch all` passed
against SDKs exported from OS commit `67b0b5e0`, whose `Compositor.createWindow` takes a
`presentation` in place of its `fullscreen` flag; `window::Presentation` keeps its names, so the
port needed no change. That build has not been launched.

On 2026-10-13, `./ports.py test quake3e --arch all` passed against SDKs exported from OS commit
`b73f7007`, the first with the fullscreen request. Opening fullscreen has not run, since QEMU has no
GPU the port can draw with.

On 2026-10-13, `./ports.py build --all --arch all` also passed against SDKs exported from OS
commit `63b41461`, whose builtins add `__clear_cache`; that build has not been launched.

On 2026-10-13, `./ports.py test --all --arch all` passed against SDKs exported from OS commit `00619454`, the first with application icons, whose tree also held an uncommitted debugging change to libui's clipboard paste. In a
production x86_64 QEMU run of that tree, typing `quake` in the launcher offered **Quake 3** with its
icon. It was not launched, so its caption's icon has not been seen.

On 2026-10-16, `./ports.py test quake3e --arch all` passed against SDKs exported from OS commit
`85d3815f7086`, whose handles are 64 bits; the window surface's channel is passed with all of them.
That build has not run on the AMD laptop, so the window surface has not been tried with it. In a
production x86_64 QEMU run of that commit, with only a `default.cfg` and `+set fs_game x` to pass
the pak checks, `/User/Apps/Quake3/Quake3` opened its window and exited with `Sys_Error:
vkEnumeratePhysicalDevices returned VK_ERROR_INITIALIZATION_FAILED`, with no fault in the log.

Drawing past the first frames, input, capture, resizing, the clipboard and sound have not been
run. Nothing has been played. `./ports.py test quake3e` has no host checks to run.

On 2026-10-19, `./ports.py build --all --arch all` and `./ports.py test --all --arch all` passed
against SDKs exported from OS commit `e3de0de1`, the first that opens applications from the desktop
with a narrowed file view. Quake 3 opened that way has not been run.

On 2026-10-20, `./ports.py test quake3e --arch all` passed against SDKs exported from OS commit
`29e9e4a1`, which grants the internet and the local network as separate scopes. It was not run.

On 2026-11-05, `./ports.py build --all --arch all` built it for x86_64, the one architecture it
builds for, against SDKs exported from OS commit `7f48d7bd7` (recorded as `a8593a1af4d5-dirty`, the
export of its tree before the commits), whose toolchain is LLVM 23.1.5 and Rust 1.99.1. It was not
run against them.

On 2026-11-06, with Quake3e at its 2026-10-14 release, `./ports.py test quake3e --arch all` passed
against SDKs exported from OS commits `b9399afbc00a` (x86_64) and `7ae15296c2e5` (aarch64), the
latter the first whose `mmap` accepts `PROT_WRITE` alone, as upstream's aarch64 JIT asks for it.
A production aarch64 QEMU run of that commit (HVF, four processors, 2 GiB, no GPU), with a private
data volume holding the bundle and a retail `baseq3`:

- The launcher offered **Quake 3** with its icon; opened from there and from Terminal, the client
  opened its window and stopped with `vkEnumeratePhysicalDevices returned
  VK_ERROR_INITIALIZATION_FAILED`, too quickly for its caption to be seen.
- `/User/Apps/Quake3/Quake3 +set dedicated 1 +set vm_game 2 +set bot_minplayers 3 +set logfile 2
  +map q3dm17` compiled `qagame` with the aarch64 JIT (`VM file qagame compiled to 502028 bytes of
  code`) and ran the map with three bots, whose kills and scores the log and `status` showed. The
  same run against OS commit `b9399afbc00a` had printed `VM_Compile(qagame): mmap failed` and
  fallen back to the interpreter, and, before the log patch, exited with status 1 on opening its log.
- The x86_64 build was not run.

On 2026-11-07, the same bundle on a production aarch64 build of OS commit `f66ead360` ran
`+set dedicated 1 +map q3dm17` with the JIT, and its tty console ran `status` and `quit`, each
ended with Enter; the program exited with status 0. Before OS commit `3ff1ec393`, which translates
carriage returns outside canonical mode, only Ctrl+J ended a console command.
