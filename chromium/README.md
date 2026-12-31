# chromium

Chromium for DesktopOS. This port builds Chromium's browser, `//chrome:chrome`, as the `Chromium`
bundle: Blink, V8, Viz and the rest of the content layer, with tabs, the omnibox, history,
bookmarks, downloads, profiles and settings over them, in windows of the OS's compositor, with a
renderer and helper processes of their own.

It also holds the gclient checkout and the patches from which
[base_unittests](../base_unittests/README.md) builds Chromium's `base_unittests` and
`mojo_unittests` (`CHECKOUT` in its recipe).

Both build for aarch64 and x86_64. On each, the browser opens a window and loads pages from the
internet, with each child process [confined](#how-it-is-ported) to what its type uses. It draws on
the GPU only where the OS offers window surfaces, on the laptops' AMD and Intel GPUs, and lacks much
of the desktop integration a browser expects;
[next steps](#next-steps) is the plan for those. Its optional features are off, but for the
patented codecs and the PDF viewer and printing to PDF.

Chromium is 156.0.8078.159 (`chromium/src` at `cabfd9f86d24cac5d80b14fe5922086df8517f4d`), an
Extended Stable release, checked out as a [gclient port](../README.md#gclient-ports).
The port follows the Extended Stable channel's milestones. Its
[DEPS](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.159/DEPS) pins the
rest, V8 15.6.75.113 among them. Upstream links are to the pinned release.

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build chromium --arch aarch64       # or x86_64
```

GN loads only `//chrome:chrome` and what it depends on (`labels` in [port.py](port.py)). The build
is in `build/gclient/chromium/src/out/chromium-<arch>`, and it stages `out/<arch>/Chromium`:

```
Chromium/Chromium                        the program, stripped (about 375 MB on aarch64, 350 MB on x86_64)
Chromium/resources.pak                   the browser's resources
Chromium/chrome_100_percent.pak          images at each scale
Chromium/chrome_200_percent.pak
Chromium/headless_command_resources.pak  what --headless's commands show
Chromium/locales/en-US.pak               American English, the only locale staged
Chromium/icudtl.dat                      ICU's data
Chromium/snapshot_blob.bin               V8's snapshot
Chromium/Manifest.json                   windows, local and internet networks, audio, the camera, the microphone, stats, open, launcher entries, the GPU, HID devices, phones' passkey advertisements, its secret, jit, Downloads
Chromium/Icons.icons                     its icon, for the launcher and the window's caption
Chromium/Licenses/Chromium.txt           Chromium's LICENSE
```

The other locales are built but not staged; together they are 118 MB. The browser falls back to
American English.

Both architectures build optimized (`is_debug` false), with enough symbols for stack traces
(`symbol_level` 1) and frame pointers in every function, as Linux builds have, so DesktopOS's
[sampling profiler](https://github.com/desktopos/DesktopOS/blob/master/library/trace.md#sampling) and crash reporter can walk
Chromium's stacks (`0081`), and keep CHECKs and their messages. Neither has DCHECKs
(`dcheck_always_on` in [port.py](port.py)), which Chromium's builds have by default but for official
ones. With them would come V8's debug mode, which verifies Blink's heap and puts checks in the code
V8 compiles, ANGLE's assertions and PartitionAlloc's own checks, and they slow the browser too much
to use. Code under `DCHECK_IS_ON()` behaves as it does in Chromium's release builds: Viz, for one,
does not clear an opaque window's undrawn areas to blue.

The x86_64 build is also linked with ThinLTO (`use_thin_lto`), as Chromium's official builds are:
every object, C++ and Rust, is LLVM bitcode, and the link imports functions from one file into
another to inline them, then optimizes the program again as a whole, at `-O2`
(`thin_lto_enable_optimizations`, which Chromium otherwise turns on only for official builds). That
is for speed, and it costs size: the program is about 9% larger than without ThinLTO, nearly all of
it small functions inlined across files, each copied into its callers. It has a fifth fewer
functions, and its large ones are larger. Official builds also have profiles (PGO), which steer
inlining toward the code that runs most; this build has none. ThinLTO costs build time too. A change
to any compiler flag compiles every object again, and the link optimizes the whole program, which
takes several minutes and up to about 8 GB of memory. The link's `thinlto-cache`, in the build
directory, makes later links quicker, since a module whose inputs did not change keeps its code.
Chromium runs a ThinLTO backend on every hardware thread; `desktopos_thinlto_jobs` (a patch) limits
them to what the build machine's memory has room for, four on one with 16 GB, since each holds a
module and what it imports.
aarch64, the build tested under QEMU, links without ThinLTO, which is quicker to build.

With the machine stopped, `./ports.py install chromium --arch <arch>` puts the bundle in the
production build's data volume as `/User/Apps/Chromium`. The launcher lists it as Chromium, and
the first time it is opened the OS asks, on its review sheet, whether to allow what the manifest
declares that a person is asked about: the internet, the local network, the camera, the microphone,
HID devices and writing its downloads folder. From a Terminal it is `/User/Apps/Chromium/Chromium`, which takes Chromium's switches
and a URL; Chromium's logging goes to standard error with `--enable-logging=stderr`. The browser
keeps its profiles in `/User/State/Chromium`.

### Google API keys

The build has no Google API keys, which sync and [other services](#limitations) need. A person can
give the installed browser [keys of their
own](https://www.chromium.org/developers/how-tos/api-keys/) in
`/User/State/Chromium/GoogleKeys.json`, so no build or repository holds them:

```json
{
  "api_keys": {
    "GOOGLE_API_KEY": "...",
    "GOOGLE_DEFAULT_CLIENT_ID": "...",
    "GOOGLE_DEFAULT_CLIENT_SECRET": "..."
  }
}
```

The browser reads the file each time it starts, however it is started (`0109`). The names are those
of the environment variables Chromium takes keys from. The file has the form of the one
`--gaia-config` names, of which only `api_keys` is read, and may also hold comments and trailing
commas. A key from the environment, `--gaia-config` or a switch is used instead of the file's, as it
is instead of one in `Info.plist` on macOS, whose place in Chromium's order the file takes.

- **Who can read the keys.** Other applications opened from the desktop do not see the browser's
  state directory, but a full-access program, such as a Terminal's shell, does. The keys stay in the
  browser's own process: its sandboxed children do not see the file, where `--gaia-config` would put
  what its file holds in each renderer's arguments.
- **A file it cannot use.** The browser logs why, with the line and column where the JSON is wrong
  but nothing the file holds, and starts without the keys.
- **Starting without the keys signs out.** Chromium signs a profile out when it starts with no OAuth
  client, so after the file is removed or broken a person signs in again.
- **Who can sign in.** Google gives a Chromium build the tokens for sign-in and sync only for
  accounts in its `google-browser-signin-testaccounts@chromium.org` group, whatever the keys.

## The checkout

`build/gclient/chromium` holds the whole `chromium/src` tree without history and every
dependency its DEPS pins, less what `exclude` in [port.py](port.py) leaves out: the Rust and
Swift toolchains (the SDK's Rust replaces Chromium's), prebuilt Google programs, and benchmark
suites and their data, and with libdrm, which DEPS fetches only for Linux, for `drm_fourcc.h`
(`fetch` in [port.py](port.py)). It adds Crubit, which Chromium's Rust toolchain carries built, at the
revision Chromium builds it from, in `third_party/rust-toolchain-intermediate/crubit`. Of the
hooks only `lastchange` and the three that write the GPU lists', Skia's and Dawn's version
headers run (`hooks` in [port.py](port.py)). The checkout is about 23 GB.

## How it is ported

The patches in [patches/src](patches/src) add a `desktopos` target to Chromium's `build/`
(`is_desktopos`, `BUILDFLAG(IS_DESKTOPOS)`) that is otherwise POSIX (`is_posix`), give base and the
layers above it DesktopOS files where POSIX's assume Linux, and add a native Ozone platform for the
window system, `ui/ozone/platform/desktopos`. [V8's](#v8) are in [patches/src/v8](patches/src/v8),
and the other repositories' under [patches/src/third_party](patches/src/third_party).

These choices shape the whole checkout:

- **The build machine is a Mac or an x86_64 Linux PC.** Chromium's GN restricts the build machine only
  for Android, Apple and Fuchsia targets, and every host tool a desktop build runs (GN, Ninja,
  `mksnapshot`, Torque, `protoc`, the Python generators, Node) builds or ships for both.
- **The SDK's libc++** keeps its default, stable ABI, where Chromium's uses version 2, so a
  process has one C++ library when Chromium calls the OS's C++ libraries. Code that takes
  `std::string_view`'s iterators for `std::string`'s, or a `std::vector<bool>`'s elements for
  `bool`s, is patched (`0017`). Host tools keep Chromium's libc++.
- **The SDK's Rust** compiles all of Chromium's Rust, which C++ calls through Crubit's generated
  bindings in CBOR, Web Bundles and Blink's font checks (see [Rust](#rust)). Rust's `libc` crate
  is built from the SDK's release of it, which has DesktopOS's module, rather than Chromium's
  vendored copy (`0023`).
- **aarch64's extension checks** in zlib, BoringSSL, libvpx and libaom read the auxiliary vector
  as on Linux, since the kernel gives `AT_HWCAP` and `AT_HWCAP2` in Linux's encoding.
- **System libraries.** zstd, brotli, libwebp, dav1d and opus are DesktopOS system libraries,
  which the SDK exports with their upstream pkg-config packages, so Chromium links those rather
  than building its own copies, as Linux distributions build it (`0026`). `use_system_zstd` and
  its four siblings, true for the DesktopOS target, make each library's `BUILD.gn` define the
  targets `//build/linux/unbundle` has for it, over the SDK's package, which `pkg_config` finds
  through the SDK's `desktop-pkg-config`. Host tools keep Chromium's copies. The versions are the
  system's releases rather than the revisions Chromium pins, and a fix to one of them reaches
  Chromium through the system rather than through a Chromium update. Chromium builds its own
  Skia, ICU, HarfBuzz, FreeType, BoringSSL, SQLite and the rest of its DEPS; the system's ports of
  those serve the OS's own programs.
- **Bundles on the user volume.** Each port installs as a bundle in `/User/Apps`, so the system
  volume's 256 MB slots do not limit it.

### Fuchsia as the template

Fuchsia is the one platform upstream Chromium supports that is built, as DesktopOS is, on
handles, channels, memory objects and address-space reservations rather than descriptors, `fork`
and signals. The port follows it where DesktopOS is like it, and Linux or macOS where DesktopOS is
a Unix and its C library gives Chromium what it expects:

| Area | DesktopOS | Follows |
|---|---|---|
| Build target | A `desktopos` OS and toolchain of its own, otherwise POSIX | Fuchsia, which is a target of its own |
| Process launch | The OS's `spawn`, with no zygote | macOS's `launch_mac.cc` |
| Mojo transport | The POSIX channel over `AF_UNIX` socket pairs | POSIX |
| Shared memory | Pagesets, in POSIX's pair of descriptors | Fuchsia's VMOs |
| Message pump | epoll, woken through `eventfd` | Linux |
| V8's platform | `platform-desktopos.cc`, over reservations ([V8](#v8)) | Fuchsia's `platform-fuchsia.cc` |
| V8's sampler | Suspends the thread and reads its registers | Fuchsia |
| PartitionAlloc | POSIX pages, in V8's sandbox through lent reservations | POSIX |
| Windows | A native Ozone platform, under desktop Aura ([how it is ported](#how-it-is-ported)) | Fuchsia's use of desktop Aura |
| Fonts | The OS's font manager, through Skia alone | Fuchsia |
| Crash capture | The OS's [crash reporter](https://github.com/desktopos/DesktopOS/blob/master/services/crashreporter.md), with children as the browser's helpers | Neither: Fuchsia's is Crashpad's backend over its exception channels |
| Sandbox | A [restricted launch](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#restricted-launch) per process type | Fuchsia's [sandbox/policy/fuchsia](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.159/sandbox/policy/fuchsia/), which grants each child only the services it may use |

Fuchsia's window and service integration (Flatland, FIDL, its component framework) does not
carry over; Ozone, the compositor and Cap'n Proto services replace them.

### The toolchain

`//build/toolchain/desktopos` (`0001`) compiles and links with the SDK's clang, for its triple and,
on x86_64, `-march=x86-64-v3`, against the SDK as sysroot. Host tools keep the checkout's clang: GN
declares every toolchain in the default toolchain's context, so `clang_base_path` stays Chromium's,
and `current_clang_base_path` names the SDK's toolchain where a config needs the compiler of the OS
being built.

- **C and C++.** `build/config/desktopos:compiler` defines `_GNU_SOURCE`, which clang predefines for
  C++ on Linux and mlibc needs for its extensions, and asks for an 8 MB main-thread stack with
  `-z stack-size`, as Fuchsia's config does. Programs use the SDK's libc++ with Chromium's extensive
  hardening, and its compiler-rt, and are compiled without Chromium's clang plugins. The SDK's clang
  is a release older than Chromium's, so `-Wno-stringop-overread`, which it does not know, is left
  out.
- **Rust** comes from the SDK through `rust_sysroot_absolute` ([Rust](#rust)). The DesktopOS triples
  are among those Chromium knows. The SDK has no `profiler_builtins` and no `rustfmt`, so bindgen's
  output is left as it is, and Rust is not checked against the release Chromium pins. Functions in
  the allocator shim are not merged, since Mach-O would otherwise make its empty weak functions
  local in a Mac's host tools.

### base and Mojo

The port keeps Chromium's POSIX paths wherever the OS's C library gives them the behavior they
expect:

- **Processes** launch through the OS's spawn operations (`base/process/launch_desktopos.cc`, after
  `launch_mac.cc`), since there is no fork or exec, and `posix_spawn` cannot ask for a restricted
  launch. Above the standard streams, a descriptor in
  `fds_to_remap` reaches the child if it is a local socket, a handle descriptor or a regular
  file. Waiting for a child with a timeout waits on its process handle (`WaitpidWithTimeout` in
  `process_posix.cc`), and the process list gives other processes' IDs, parents, memory,
  processor time and creation time (`process_handle_desktopos.cc`,
  `process_iterator_desktopos.cc`, `process_metrics_desktopos.cc`, `process_desktopos.cc`). A
  child a signal or a crash ended is reported as one, through `waitpid`'s `WIFSIGNALED`.
- **Memory pressure** comes from the OS's pressure object, which a thread of the browser's watches
  with the OS's executor (`system_memory_pressure_evaluator_desktopos.cc`, after Fuchsia's): its
  warning level is Chromium's moderate and its critical level Chromium's critical, renotified while
  either lasts, as on the other systems with an evaluator.
- **Mojo's channels** are its POSIX channel over `AF_UNIX` socket pairs, which are kernel
  channels underneath; `SCM_RIGHTS` passes sockets, handle descriptors and regular files, so a
  `base::File` travels as Mojo's platform handle. A passed file starts at the sender's position
  and keeps its own from then on, where Linux shares one offset
  ([local sockets](https://github.com/desktopos/DesktopOS/blob/master/services/local-sockets.md#what-can-be-passed)). A socket arrives
  blocking in the process that receives it, since `O_NONBLOCK` is each process's own, so
  `channel_posix.cc` sets it again there. Any other descriptor, such as a directory's, fails the
  message it is in, and the channel then writes nothing more while it goes on reading, as it does
  on any platform when a write fails; on DesktopOS that is logged ("A message's descriptors cannot
  be passed"), since the peer only sees its replies stop coming.
- **Shared memory regions** are pagesets wrapped as handle descriptors
  (`platform_shared_memory_region_desktopos.cc`). A writable region keeps POSIX's pair of
  descriptors: its read-only one holds a duplicate with read rights alone, and mapping it
  writable is refused. Regions map with `mmap`.
- **Message pumps** are base's epoll pump, woken through `eventfd`.
- **File path watching** follows the path with the OS's `desktop::vfs::PathWatch`, over
  `Directory.watch` (`file_path_watcher_desktopos.cc`): its own name, the directory it names,
  and each directory above it, since `PathWatch` does not notice a directory above its own
  being renamed, and for a recursive watch every directory below it. The `PathWatch`es run on a
  thread of their own. A change is reported once a burst of changes has been quiet for 100 ms,
  so creating and writing a file is one change, as FSEvents coalesces them on macOS; a symbolic
  link's target is not followed.
- **Thread types** map onto the scheduler's priorities and latencies
  (`platform_thread_desktopos.cc`). A process can lower its children's priority but not raise
  its own, so `RaiseProcessToHighPriority` does nothing.
- **Left out:** the allocator shim (malloc stays the C library's), PartitionAlloc as malloc, the
  signal-based stack copier the sampling profiler uses, crash keys (stubs, as on Fuchsia)
  and Perfetto's IPC.

`getppid` and the kernel's parent ID name the Loader, which builds every process, so
`GetParentProcessId` reports the caller as a child's parent when it holds the child's process
handle.

### V8

V8 follows its Fuchsia port on memory and sampling, and is otherwise a POSIX platform
(`V8_OS_DESKTOPOS` in `v8config.h`, `src/base/platform/platform-desktopos.cc`):

- **Memory** is placed in reservations with `vmarReserve`, `vmarAlloc`, `vmarProtect`,
  `vmarDecommit` and `vmarFree`, and shared memory is a pageset mapped with `vmarMap`. DesktopOS's
  reservations are not nested, so `OS::Allocate` uses one 1 TB reservation of its own where Fuchsia
  uses the root VMAR, and a sub-reservation is a range of its parent's. Every reservation is
  recorded, so the `OS::` calls, which are given only an address, find it. One that is never to be
  executable, such as the sandbox's, keeps a handle without `kExecute`, so the kernel refuses
  executable memory in it. Each is also lent to the C library with V8's rights, so that
  PartitionAlloc can commit the ArrayBuffer pool Chromium places in the sandbox (V8's `0003`).
- **The sampler** suspends the profiled thread and reads its registers instead of signaling it.
- **Stack traces** are left to the OS's crash reporter, as Fuchsia's are to its crash logger.
- **WebAssembly's trap handler** is V8's POSIX one, as on Linux, since the C library delivers faults
  to `sigaction` handlers with Linux's `siginfo_t` and `ucontext_t` and resumes the context they
  leave. V8 enables it on aarch64 only for Linux, Windows and macOS, so there WebAssembly checks its
  bounds in code.
- **Metagen's instance types** are off, since Metagen parses headers with a libclang that does not
  know the target, and Torque's are used instead. They are off in the host toolchains too, so
  `mksnapshot` agrees with the target.
- **Host tools**, `mksnapshot` above all, are told that the target is DesktopOS (V8's `0004`), so a
  snapshot does not assume the processor features of the build machine's own system.

### ANGLE and Dawn

ANGLE, Chromium's OpenGL ES, and Dawn, its WebGPU, each draw with their Vulkan backend over the
system's Vulkan loader and driver. DesktopOS is a POSIX platform of its own to both
(`ANGLE_PLATFORM_DESKTOPOS`, `DAWN_PLATFORM_IS(DESKTOPOS)`), where a program's path is its
`AT_EXECFN`. SwiftShader, which does not build for DesktopOS, is off in both. How the browser uses
them is under [the GPU and WebGPU](#the-browser).

- **ANGLE** has Linux's system utilities, and takes its system information from Vulkan, as on
  Fuchsia. The OS's `dladdr` names an object by its soname and not its path, so where it gives no
  path a module's directory is the program's. The Vulkan validation layers, which do not build for
  DesktopOS, are off, as are the GL and WebGPU backends. ANGLE's `0001` also has its end-to-end
  tests build and run for DesktopOS (`//third_party/angle/src/tests:angle_end2end_tests`).
- **ANGLE's display** is DesktopOS's own by default. A native window is a channel to a DesktopOS
  window, presented through `VK_DESKTOP_window_surface`
  ([windows](https://github.com/desktopos/DesktopOS/blob/master/ports/mesa/README.md#windows)) where
  the loader offers it. Its BGRA, BGRX and BGR10_A2 configs draw into windows: a surface with eight
  bits of alpha is presented premultiplied, for the compositor to blend over what is beneath it, and
  the others are opaque. The Linux Vulkan displays that need no window system are there too:
  headless (`angle_vulkan_display_mode`), offscreen, and dma-buf import.
- **Dawn** opens `libvulkan.so` by name alone, which the Loader resolves in the bundle's `Libraries`
  and then the system's. The module's and the executable's directories are not searched, since the
  Loader logs every path it cannot open. RenderDoc's in-process capture is off.
- **Dawn's shared images** are Linux's and ChromeOS's (Dawn's `0002`): its dma-buf and opaque-fd
  memory services and its fd semaphore service are built, so it imports dma-bufs
  (`SharedTextureMemoryDmaBuf`) and takes and gives sync files (`SharedFenceSyncFD`) where the
  driver does. A sync file is the only semaphore handle type, as on ChromeOS.

### The browser

Above base and Mojo, the content layer and `//chrome` follow Fuchsia where DesktopOS is like it and
Linux where it is a Unix:

- **Windows.** The Ozone platform opens a compositor window for each platform window. One thread per
  process runs the OS's coroutine executor, which owns those windows; Chromium's threads post work
  to it, and it posts configuration, input and closing back to the UI thread. A top-level window
  opens tiled the first time Chromium shows it, and stays on the screen if Chromium hides it, since
  the compositor has no hidden tiled windows. The window's logical size and scale give its bounds in
  pixels, and the screen is the window's, since the window protocol cannot be asked about the
  output. Views runs over desktop Aura and `DesktopWindowTreeHostPlatform`, as on Fuchsia. A browser
  window is an ordinary window of the Ozone platform, in a frame the compositor draws with the
  title, the icon and the buttons. The browser draws the tab strip and toolbar inside it, with no
  caption buttons or frame edge of its own, and has no system menu. Fullscreen is the compositor's
  ([fullscreen](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#layout-and-decorations)): Chromium's request
  changes the platform window's state at once, as Views expects, and asks the compositor, whose
  answer and then configuration decide from there. The browser's window host follows a change the
  compositor makes, as Linux's follows a window manager's, so Super+Enter takes a fullscreen page
  out of fullscreen with the window, and a window the compositor opens fullscreen, as it does where
  the browser's last window closed fullscreen, is in the browser's fullscreen. A window the
  compositor takes off screen, as a tab of a stack behind another or in a hidden workspace
  ([input](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#input)), reports itself occluded until it is shown,
  so its pages are hidden as a background tab's are and stop drawing; Aura applies a window's hidden
  state to its pages only on ChromeOS.
- **Popups.** A menu, a `<select>` list, a bubble or a tooltip is an anchored popup of the window
  that owns it: the tiled window, or for a submenu, or a menu or tooltip of a bubble, the popup it
  belongs to ([anchored popups](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#anchored-popups)). It is open
  while Chromium shows it, at its bounds relative to the top-level window, below the rectangle it
  was opened from when Chromium gives one, or for a submenu beside its item on the side Chromium
  asks for; the compositor may move it to fit, or flip a submenu to the other side. Its compositor
  window opens the first time Chromium shows it, and after that is hidden, shown again and moved
  with new bounds without closing, so what draws it lasts as long as the platform window. Shown
  again, it is placed again first, since its owner may have moved meanwhile, and a popup the
  compositor will not show again, as for an owner that has lost the focus, is dismissed, as one it
  will not open is. A window the compositor never shows, such as a drag image or a popup of a
  window that cannot own one, opens none. A menu's or a `<select>` list's keys
  go up its chain of owners to the first window that keeps its own, where Chromium looks for them,
  and the top-level window stays active while one of its popups has the focus. A press on the
  top-level window that dismisses its popups is dropped with its release; a press on a menu with
  its submenu open reaches the menu, which closes the submenu itself. A menu's first window holds
  Chromium's capture for the whole menu, so a popup's motion, buttons and scrolling go to the popup
  of its chain that has capture, as a pointer grab sends them on other platforms. A window Chromium
  asks to be translucent, such as a menu with rounded corners, is. The compositor fades windows and
  popups in and out ([GPU desktop effects](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#gpu-desktop-effects)),
  so Aura makes no visibility controller of its own on DesktopOS (`0088`), which elsewhere fades a
  translucent widget's content, menus among them, as it is shown and hidden.
- **Extension features.** Chromium's own pages reach the browser through private extension APIs,
  several of which are limited to a list of platforms. DesktopOS counts as Linux for those lists.
- **Drawing** is by Viz in the GPU process. The browser process opens every compositor window and
  gives the GPU process a channel of its own to each (`Window.connect`,
  [buffers drawn on a GPU](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#buffers-drawn-on-a-gpu)), wrapped in
  a handle descriptor for Mojo, through an interface the Ozone platform adds to the GPU process,
  which takes them on a thread of its own. A GPU process started again after a crash is given a new
  channel to every open window, and a popup opened again gives one for its new compositor window.
  Viz composites a window on the GPU where it can, top-level windows, menus, bubbles and other
  popups alike: the GPU process asks for another channel to the window, waiting for the browser's
  if it has not come yet, and ANGLE's DesktopOS window surface presents on it, through Mesa's
  `VK_DESKTOP_window_surface` ([windows](https://github.com/desktopos/DesktopOS/blob/master/ports/mesa/README.md#windows)), which
  the OS offers where the compositor composes on the AMD or Intel GPU. An opaque window draws with an EGL
  config without alpha, and a translucent one, such as a menu with rounded corners, with one that
  has alpha, which ANGLE presents premultiplied for the compositor to blend. Viz draws only what
  changed since the back buffer was last shown and presents what changed since the last frame
  (`0083`): the surface swaps with `eglSwapBuffersWithDamageKHR`, which ANGLE turns into
  `VK_KHR_incremental_present`'s regions and the OS's window surface into the commit's damage,
  so the compositor redraws only that much of the window; and the surface reports its back
  buffer's age (`EGL_EXT_buffer_age`), from which `SkiaOutputDeviceGL` works out what the buffer
  lacks. The browser tells the
  GPU process when a window closes, so a GPU surface still waiting for its channel stops waiting
  and draws nowhere: Viz takes a surface that cannot be made to mean the GPU cannot composite.
  Tooltips Viz composites in software, as on every platform, and so a window the compositor never
  shows. So does every window where a window cannot have a GPU surface, as where no Vulkan driver
  offers window surfaces: Viz then turns GPU compositing off. A window composited in software is
  drawn through the platform's
  canvas, which keeps Viz's frame in a bitmap and copies what changed into a buffer it acquires on
  the channel the browser gave, redrawing what a reused buffer lacks from its age and a history of
  damage. One frame is in flight at a time, acknowledged once the compositor has it. A frame for a
  window no channel reaches yet, or whose channel has ended, waits for the next one.
- **Colors.** A window's configuration gives the color space its output composes in
  ([window colors](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#window-colors)), which the Ozone window
  gives Aura as the window's display color spaces, so Viz draws the window in it, and which the
  screen's display takes from the last window configured, as it takes the scale, for pages to be
  rasterized in and CSS's `color-gamut` to report (`0086`). A window Viz composites on the GPU
  presents those pixels as they are: its EGL surface names no color space, so ANGLE's swapchain is
  in `VK_COLOR_SPACE_PASS_THROUGH_EXT`, which leaves it to the GPU surface to tell the compositor
  that they are in the output's space, over a connection to the window of its own
  (`desktop_window_surface_set_color`). Composited in software, pages are rasterized and composited
  in sRGB whatever the display says, as on every platform, and the compositor converts the frames. A
  window moved to an output that composes in another space draws in the new one from its next
  configuration; a frame Viz drew before then is shown in the wrong colors.
- **HDR.** On an output [lit in HDR](https://github.com/desktopos/DesktopOS/blob/master/services/color.md#hdr-displays),
  or a [built-in panel](https://github.com/desktopos/DesktopOS/blob/master/services/color.md#hdr-on-the-built-in-panel)
  whose backlight can rise, a window's configuration says how many times brighter than ordinary white the output gets, its
  headroom, and the window's display color spaces then offer HDR (`0117`): pages see it in CSS's
  `dynamic-range`, and Viz draws HDR video, pictures and canvases up to the headroom, tone mapping
  what is brighter. Diffuse white in PQ, 203 cd/m², is drawn as ordinary white. While HDR content is
  on a window, Viz draws it in what the compositor composes the output in, the output's primaries on
  sRGB's curve carried on to the headroom and divided so that the brightest is one. Ordinary colors
  are then what they are without HDR content divided by one number, so Viz blends to the same
  colors, where drawing in PQ would take a half-float layer to blend in, and the compositor converts
  nothing, except on such a panel, which it composes with more range than the headroom. The GPU surface tells the compositor so and draws in ten bits a component, in a config
  [ANGLE's `0006`](patches/src/third_party/angle) adds; it is made again as HDR content comes and
  goes and as the headroom changes, after the last frame drawn the other way. A translucent window,
  as a menu is, draws HDR content in eight bits. Without HDR content on it, a window is drawn as on
  any other output.
- **Frame rate.** A window's configuration also gives how often its output refreshes
  ([window and buffer lifetime](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#window-and-buffer-lifetime)),
  which the Ozone window reports through its `DesktopOSExtension`, and the tree host gives the
  window's compositor (`0104`): the period of the output's fastest rate as Viz's vsync interval,
  and where the output is lit with variable refresh, the period of its slowest as the longest
  interval Viz may leave between frames, as ChromeOS does. Without a rate, Viz takes 60 Hz. The
  screen's display takes the fastest rate as its frequency. A vsync provider on the GPU surface
  and the software canvas (`DesktopOSVSyncProvider`, `0105`) keeps Viz's begin frames in phase
  with the output's refreshes. It gives the latest refresh the compositor knows the time of
  ([keeping in step with the refreshes](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#keeping-in-step-with-the-refreshes))
  and the fastest rate's period, as the window's presenter in the GPU process last asked them,
  and has it ask again once that is half a second old. The GPU surface's presentation feedback
  snaps each frame's time to the next refresh from them, which sets the phase; the software
  canvas gives them to Viz after each frame. Where the compositor composes on the CPU, as under
  QEMU, it knows no refresh, and the phase is arbitrary.
- **The GPU.** GL is ANGLE, linked into Chromium, on its Vulkan backend over the system's Vulkan
  loader and driver (the [Mesa port](https://github.com/desktopos/DesktopOS/blob/master/ports/mesa/README.md): RADV on the HP laptop's
  AMD GPU, ANV on the XPS 13's Intel GPU, Venus under UTM), through ANGLE's DesktopOS display; the manifest declares
  `devices:gpu`, which the review sheet asks for with its caution. The GPU process asks for OpenGL
  ES 3.0. Where it cannot have it, as with no Vulkan device or one on which ANGLE offers only ES 2,
  it ends at startup and Chromium carries on as it would with `--disable-gpu`: WebGL is unavailable
  and everything draws in software. Where it can, WebGL draws on the GPU, and so does Chromium's
  compositing and rasterization of the windows Viz composites on the GPU; a WebGL canvas in a window
  composited in software has its frames read back. ANGLE's system information lists the Vulkan
  driver's devices, as on Fuchsia. Chromium rasterizes on the GPU by default only on Windows, macOS,
  ChromeOS and Android, and elsewhere through a field trial, so `0052` turns it on for DesktopOS.
  Chromium times each frame a GPU surface presents with a GPU timer query where the context has
  one, and reading its result asks for `GL_TIMESTAMP`, which ANGLE's Vulkan backend answers by
  submitting a timestamp write and waiting for everything queued before it: the GPU then idles
  until the GPU process's main thread submits again. So `0072` times them with a GL fence on that
  backend, as Chromium does where there are no timer queries. A WebGL page that reads
  `TIMESTAMP_EXT` itself still makes ANGLE wait that way.
- **WebGPU** is Dawn's, on its Vulkan backend over the same driver as ANGLE, in the GPU process, and
  on by default, as on Chromium's other platforms (`0069`). Pages are given Dawn's adapter for the
  Vulkan device: Venus under UTM, and RADV on AMD graphics. Where the
  driver shares images, as RADV does, an image WebGPU shares with the rest of Chromium, such as a
  WebGPU canvas's frame, is a native pixmap that Dawn and ANGLE both import, as on ChromeOS
  (`0070`). The Ozone platform makes it in the GPU process through a Vulkan device of its own
  (`DesktopOSPixmapAllocator`), linear, with its memory exported as the libgpu descriptor that
  stands for a dma-buf, wherever that device exports and imports such memory and takes and gives
  sync files, ANGLE imports dma-bufs and ANGLE offers EGL native fence syncs ([its
  `0005`](patches/src/third_party/angle)). Dawn's and ANGLE's work on it is ordered by the OS's
  [sync files](https://github.com/desktopos/DesktopOS/blob/master/library/gpu/README.md#sync-files), which Dawn's
  [`0002`](patches/src/third_party/dawn) takes and gives for its semaphores; the WebGPU decoder then
  takes only an adapter that does. The three devices share the process's one RADV context, so one
  waits for another's work without the processor where both are on one ring ([the
  port](https://github.com/desktopos/DesktopOS/blob/master/ports/mesa/README.md#radv)). `libsync` is DesktopOS's own
  (`third_party/libsync/desktopos`): `sync_wait` polls a sync file, and `sync_merge`, which nothing
  on DesktopOS does without the processor, waits for one of the two unless either has signaled.
  Where images cannot be shared, as under Venus, which imports no memory, the image is an ANGLE
  texture that Dawn reaches through copies, Chromium's fallback for an image Dawn cannot share
  (`DawnFallbackImageRepresentation`): when Dawn's access begins, the texture is read back and
  uploaded to one of Dawn's, if it holds anything, and when it ends, Dawn's is read back through a
  buffer and uploaded to ANGLE's, so each frame of a canvas, which is only written, is one copy out
  of Dawn. A video frame reaches WebGPU as on Linux, drawn into such an image. Where Viz composites
  in software, Chromium's compositor draws no image of the GPU's, so a WebGPU canvas is not shown
  there, as on any platform, and when Viz turns GPU compositing off while a page runs, as it does at
  startup where windows cannot have GPU surfaces, the renderer's GPU channel is lost, and with it
  the page's WebGPU device and adapter.
- **Video decoding on the GPU** is Chromium's VA-API decoder, built as for Linux (`0058` in
  [patches/src](patches/src)), where the OS has a VA-API driver for the GPU: radeonsi
  for an AMD GPU and Intel's media driver for an Intel one
  ([video](https://github.com/desktopos/DesktopOS/blob/master/drivers/video.md)), which libva-desktop chooses. The GPU process opens
  the OS's display, libva-desktop's `vaGetDisplayDesktop()`, when a decoder or its list of
  profiles is first needed, and closes it when the last decoder ends. As on Linux, the driver
  allocates each frame and exports it, here as libgpu descriptors, and the Ozone platform imports
  those into ANGLE as dma-bufs (`EGL_EXT_image_dma_buf_import`, `0057`), as one NV12 or P010 image
  that the Vulkan driver, RADV or ANV, samples through a YCbCr conversion (ANV's P010 through
  [the OS's Mesa port](https://github.com/desktopos/DesktopOS/blob/master/ports/mesa/README.md#anv)), with the frame's own matrix:
  BT.709 too, which upstream passes as BT.601 to match ChromeOS's display overlays. ANGLE imports
  P010 through [its `0004`](patches/src/third_party/angle). Nothing makes the compositor's reads
  of a frame wait for its decode, as the fences on a dma-buf do on Linux, so the decoder waits for
  each frame (`vaSyncSurface`) before it goes out. It waits after submitting the next picture while
  more input is queued (`0082`), so the video engine goes from one decode to the next without
  waiting for the processor.
  Where the display cannot be made, as under QEMU and UTM and on aarch64, which has no VA-API
  driver, FFmpeg decodes in software. Encoding through VA-API is off by default, behind
  `AcceleratedVideoEncoder`, as on Linux.
- **Input.** Keys arrive by name and become DomCodes, with the modifiers tracked and the text from
  the key's character, through an input method of the platform's own
  (`DesktopOSInputMethod`, `0106` and `0107`).
  A key pressed with Super, which the compositor sends as an
  [editing request or a chord](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#input),
  arrives as Control with the key, whatever has the focus: Super+C copies, Super+Z undoes, Super+F
  finds, Super+T opens a tab and Super+W closes it. Three Control keys Chromium has no use for on
  Linux are accelerators here: Control+[ and Control+] go back and forward, and Control+, opens the
  settings, so Super with each does. Super+Shift+O does nothing. While text has the focus, in a page
  or in Chromium's own fields, the input method makes the [editing keys the OS's text
  has](https://github.com/desktopos/DesktopOS/blob/master/library/ui/README.md#text-editing) the keys
  that do the same on Linux: Control+A, E, B, F, P and N become Home, End and the arrows, Control+H
  and D become Backspace and Delete, and Alt with Left, Right, Backspace and Delete becomes Control
  with the same key, which goes or deletes to a word's start or its end. Control+K becomes Shift+End
  and then Delete, or Delete alone where something is selected.
  Pages see the keys it becomes, so it works in an editor written in JavaScript, which would
  otherwise take Control+B as Linux's bold. A terminal in a page is text too, so the program in it
  gets those keys in place of the nine Control keys, such as the shell's Control+D. Super with the
  letter sends it the Control key, except Super+N, which opens a window. Without text to edit,
  Control+F finds and Alt+Left goes back, as on Linux. [Text no key
  typed](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#inserted-text), such
  as an emoji a person picked, goes into the field with the focus as an input method's would, and
  nowhere where none has it (`0118`). The input method tells the window where the caret of what has
  the focus is, for the emoji picker to open beside (`0119`). Pointer buttons, motion
  and wheel steps become Chromium's events. Chromium counts double and triple clicks as on Linux,
  from presses within 500 ms and two pixels of the last. A mouse's side buttons are its back and
  forward buttons, which go back and forward as they come up. A wheel's detent is one of Chromium's
  wheel ticks, as on Windows and Linux, and scrolls 120 DIPs. Two fingers' scrolling on a touchpad or a
  touchscreen, which the compositor reports in the [phases of its gesture](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#scrolling), becomes scroll events
  with the phases Windows gives a precision touchpad's, with the momentum the compositor computes
  and no scroll end before it, as Windows sends none when momentum follows. It moves content 40 DIPs
  a detent, as the native toolkit does, so on a touchscreen content stays under the fingers; a
  touchpad's detent is 3 mm of finger travel. As on Windows, each event carries whole DIPs and the
  fraction left over goes into the next. Like Windows, too, a gesture that starts mostly across or
  mostly down keeps to that axis, so a swipe across doesn't scroll a page down a little, which would
  make the whole gesture the page's. A two-finger swipe that scrolls a page past its edge goes back
  or forward, with Chromium's arrow showing as it goes, once it has scrolled past the edge by 30% of
  the display's longer side in DIPs (touchpad overscroll history navigation, on as on Linux,
  `0079`). A window holds pointer
  capture until it releases it, another window takes it, or it stops being active. Cursors are
  those of the OS's Cursors icon set nearest to Chromium's, or pictures for custom ones: copy and
  alias are the OS's `drag-copy` and `drag-link`, and a context menu's has nothing near it and shows
  the arrow.
- **The clipboard** is the compositor's, which every program shares
  ([clipboard](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#clipboard)), reached through any of the browser's
  windows. The compositor holds at most 64 MB in at most 16 formats, each named by a lower-case
  MIME type, so a copy goes to it in the formats that fit, plain text first, then HTML and a URI
  list, then the rest smallest first, with a token of that copy's own; the X11 names Chromium gives
  plain text besides `text/plain`, and formats the compositor does not take, such as a page's own
  `web ` formats, are left out. Chromium keeps the whole copy, and while the compositor still holds the token it pastes its
  own, formats that did not fit included, such as a copied image; other programs see what fit, or
  nothing when even the text did not. A copy Chromium marks confidential, a password copied from
  its password manager, is written as a secret, and one it marks off the record, an Incognito
  window's, as current, so neither joins the OS's
  [clipboard history](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#clipboard-history); `Privacy` in
  `PlatformClipboard` carries that from `ClipboardOzone`. Chromium hears of a change when a browser
  window hears the compositor's `clipboardChanged`, and reads the clipboard's token then to learn
  whether the copy is still its own. There is no selection clipboard.
- **Drag and drop** goes through the compositor
  ([drag and drop](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#drag-and-drop)), which carries a drag from any
  program to any window, Chromium's own included, and draws its icon. The platform window is
  Views' `WmDragHandler`: a drag a page or the browser starts goes to the compositor from the window
  holding the press, carrying what other programs read of its data (`DragItems` in
  `desktopos_drag.cc`): files in the OS's file managers' format and as a `text/uri-list` of `file:`
  URIs, a link as its URI, HTML, plain text and a page's own data, under the clipboard's bounds,
  whatever does not fit left out. Its image is drawn into the icon window the compositor gives, at
  most 256 units a side, shrunk to fit. `StartDrag` runs a nested loop until the compositor says the
  drag ended, with the action the target took, after which the press the drag took is released.
  A drag over a window goes to its `WmDropHandler`, and its answer to the compositor. A drag this
  process started is given to its own windows whole; one from another program holds only stand-ins
  of the kinds its formats name until the drop, since the compositor hands its data over only then,
  which is all a page sees of a drag over it anyway. The drop reads the items, and a patch to
  `WebContentsViewAura` has the page dropped on given those in place of what entering prepared from
  the stand-ins.
- **Dragging tabs** out of the strip is a drag through the compositor that carries a window
  ([carrying a window](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#carrying-a-window)), Chromium's way of
  dragging tabs where a window cannot move itself, as on Wayland without a window drag protocol: the
  platform window says it cannot (`IsClientControlledWindowMovementSupported`). Dragged out of the
  strip, the tabs move to a new browser window, not yet shown, and the drag starts from the window
  holding the press, with the tab's picture for its icon when Chromium has drawn it by then. The
  screen's window at a point is the browser window the pointer or the drag is over
  (`DesktopOSScreen`), so over another browser window's tab strip, which takes the drag, the tabs
  join that strip and follow the pointer along it, and dragged off it they go back into a new
  window. While no window takes the drag, the compositor shows where a window would go, and released
  there, the window holding the tabs goes there as it is shown: the new window opens there, or one
  whose every tab was dragged moves there. A window whose every tab is dragged stays where it was
  during the drag (`0090`), as one dragged by its caption does, where Chromium elsewhere hides it.
  Released on a tab strip, the tabs stay in it. Released where no window can go, such as over the
  panel, or ended by Escape, which the compositor keeps from the browser during a drag, the drag
  ends with nothing done, which `0090` has the tab drag take as canceled: the tabs go back.
- **File dialogs** are the OS's own, which its Open service draws in a dialog of the browser's
  window, the powerbox ([dialogs](https://github.com/desktopos/DesktopOS/blob/master/library/ui/files.md#dialogs)), asked for through a
  `DesktopOSExtension` of the window's platform window. The file the person chooses is added to what
  the browser sees before Chromium hears its path. The dialog opens or saves one file, a choice of
  several files being one, or chooses one folder in its Choose Folder mode, for a folder upload, the
  downloads folder in settings or a page's directory picker: the browser is given the folder whole,
  to read for an upload and to change as well for the others, and sees it every time it starts until
  the person revokes it in the OS's Settings > Privacy
  ([chosen folders](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#chosen-folders)). It does not say which kind of
  file was chosen, so Chromium hears the one it asked to start with, which is how a page is saved,
  HTML only or complete. Of the browser's
  processes, the browser sees the file; it opens the file for its children, as for an upload.
- **Opening files and links in other programs** goes through the OS's
  [Open service](https://github.com/desktopos/DesktopOS/blob/master/services/open.md), which the manifest declares (`open`): a download
  opened, or one of its type opened when done, with the application chosen for its type; the folder
  of a download whose folder is shown, which Files opens, without the download selected; and a link
  whose scheme the browser does not show, with the application chosen for the scheme (`Open.url`),
  once the person agrees in Chromium's prompt, which names that application (`Open.urlHandlers`).
  Chromium shows no prompt, and opens nothing, for a scheme nothing installed opens. A file or
  folder is given to the program to write where the browser may write it, and to read otherwise.
  When nothing installed opens a file, the browser logs so and shows nothing.
- **Web pages other programs open** come to the browser: the manifest declares the `http` and
  `https` schemes, so a web address the Open service opens, such as a Terminal's link or text
  plumbed with Super+Shift+O, opens in a new tab, in the running browser through the
  [process singleton](#how-it-is-ported) or in one the service starts with the address
  ([intents](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#intents)). A person who chose another application
  for a scheme in `system.opening` keeps that choice.
- **Files other programs open** come to the browser the same way, each in a new tab: the manifest
  declares web pages, PDFs, pictures, and the sound and video formats the browser plays (MP4 and
  QuickTime, WebM, Ogg, MP3, AAC, FLAC and WAVE), each format by name where the browser shows only
  some of its family, since a file it cannot show it would download. A system program declaring the
  same type comes before the browser ([choosing an application](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#choosing-an-application)),
  and so does whatever a person chose for it.
- **Installed web apps** each get a launcher entry the browser keeps for itself through the OS's
  Open service ([kept entries](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#kept-entries)), which the manifest
  declares (`open:entries`): the shortcut hooks Linux writes desktop files from keep, update and
  forget it (`web_app_os_integration_desktopos.cc`). Its id is the profile's directory name and
  the app's id, its name the app's, cut to 64 bytes, with the site's host to be found by, its
  icon the app's at 16, 32, 48 and 64 pixels, and its arguments `--profile-directory` and
  `--app-id`, as a desktop file's command line has, so choosing it opens the app in the running
  browser through the [process singleton](#how-it-is-ported), or starts the browser with them.
  The app's windows name the entry
  ([where windows go back to](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#where-windows-go-back-to)), as
  Linux's name the desktop file in their Wayland app id, so the desktop shows them with the app's
  name and icon, keeps their place apart from the browser's and pins the app to Quick Launch. An
  entry only ever opens the browser, so an app has the browser's permissions and profile and no
  others. Removing an app forgets its entry, as does removing it on the OS's Privacy page, after
  which the browser offers to make it again.
- **Files and links web apps open**: an app's entry carries the file types and URL schemes its
  manifest's file handlers and protocol handlers declare, less those the person turned off in the
  app's settings, as a Mac app shim's `Info.plist` does, so the entry is kept again when they
  change (`shortcut_sub_manager.cc`) and once more after an update that changes what entries carry
  (`kCurrentAppShortcutsVersion`). The OS keeps the types it knows and those the extensions name,
  so a type it does not know is opened by its extensions. It lists the entry beside the
  applications that open those files and links, after all of them
  ([what kept entries open](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#kept-entries)): it opens them where a
  person chooses the app in the Files window's Open With dialog or on the Default Apps page, or
  where nothing else does, as for `web+` schemes. The browser is then opened with the entry's
  arguments and the file or URL, and Chromium's own launch hands them to the app's file handler or
  protocol handler, asking the person first as it does on Linux.
- **Crash reports** are the OS's [crash reporter](https://github.com/desktopos/DesktopOS/blob/master/services/crashreporter.md)'s.
  Chromium installs no handler of its own that prints a stack trace and raises the signal again, so
  the reporter captures each crashed process as it faulted: it logs every thread's frames, and writes
  a text report and a minidump to `/User/State/CrashReporter`. The browser's crash brings the
  desktop's notice, with Restart; a renderer's or another child's is a helper's
  ([helpers](https://github.com/desktopos/DesktopOS/blob/master/services/crashreporter.md#helpers)), which the reporter records without
  a notice, and the browser shows its own page for it, such as "Aw, Snap!". Frames in Chromium are
  named only within an exported function and given as `Chromium+0x` and an offset otherwise, which
  `llvm-symbolizer` resolves against the unstripped `out/chromium-<arch>/chrome` of the build that
  ran. Crashpad is not built, so `chrome://crashes` lists nothing.
- **Processes.** There is no fork, so no zygote: each child is the program launched afresh with
  the OS's `spawn`, the Mojo endpoint and shared files mapped to Chromium's global descriptors. The
  program's path is the one the Loader started the browser from, not resolved through links, so a
  child of the installed bundle is `/User/Apps/Chromium/Chromium` as the browser is, and the OS takes
  it for the same application.
- **Confinement.** Each child is started with a
  [restricted launch](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#restricted-launch) for its sandbox type,
  from `sandbox/policy/desktopos`, which follows Fuchsia's policy. What a child may do is decided
  before its first instruction, so it has nothing to enter at startup. Every child keeps `logger`,
  `time` and `vfs`, reads the bundle through a
  [file view](https://github.com/desktopos/DesktopOS/blob/master/services/files.md#file-views) and sees nothing else of the namespace,
  `/tmp` included, but for what its type adds:

  | Sandbox type | Adds | Compiles code |
  |---|---|---|
  | Renderer | `/User/Fonts` and `/Desktop/Fonts`, to read | Yes |
  | Network | `network:local`, `network:internet` and `stats`, and the directories it keeps cookies and caches in, to write | No |
  | GPU, and encoding video through VA-API | `loader`, `devices:gpu`, and `/Desktop` to read | No |
  | Audio, if run in a process of its own | `audio` and `microphone` | No |
  | Video capture | `camera` | No |
  | Service with JIT (the proxy resolver) | Nothing | Yes |
  | Every other utility | Nothing | No |

  `network:local`, `network:internet`, `devices:gpu`, `camera` and `microphone` are asked for as `optional`, since
  a person may decline them on the [review sheet](https://github.com/desktopos/DesktopOS/blob/master/services/policy.md#the-review-sheet): the
  network service then goes without that reach, the GPU process draws in software and pages find no
  camera or microphone. A directory the browser does not see is left out of a child's view. A child of a type with
  no sandbox, and every child under `--no-sandbox`, has the browser's authority. Random bytes come
  from `getentropy` rather than `/dev/urandom`, which no view holds. Only the browser makes the
  profile directory.
- **Address randomization.** The OS randomizes where it places programs, libraries and memory
  ([address randomization](https://github.com/desktopos/DesktopOS/blob/master/library/address-randomization.md)). Chromium gets one
  random base for as long as any of its processes runs, so its 11.5 MB of RELRO is relocated once
  and shared by all of them rather than copied into each, and a later child process binds nothing.
  The desktopos clang driver links it with `-z now`, as the OS's own images are, so its PLT's slots
  are read-only once it starts, and `build/config/compiler/BUILD.gn` adds
  `-z pack-relative-relocs`, which the driver does not, so its million relative relocations are
  about 200 KB of `DT_RELR` rather than 25 MB of RELA that the Loader read at the first launch
  after boot.
- **Preallocated files.** `base::AllocateFileRegion` calls `posix_fallocate`, one `File.allocate`
  round trip to the volume, where upstream's fallback for a platform without `fallocate` writes a
  byte per block: a thousand round trips for the browser's 4 MB metrics file.
- **Fonts** come from the OS's own font manager ([its Skia port](https://github.com/desktopos/DesktopOS/blob/master/ports/skia/README.md#text)),
  compiled against Chromium's Skia from the SDK's `share/skia/fonts.cpp`: the person's fonts in
  `/User/Fonts`, then the system's in `/Desktop/Fonts`. Its aliases give Times New Roman, Arial
  and Courier New, Chromium's defaults for the generic families, to Tinos, Arimo and Cousine, and
  its fallback follows the page's language, so Han characters take the forms of the language the
  page declares. Its typefaces are FreeType's rather than Fontations', so Chromium's FreeType keeps
  COLR color layers for the system's COLRv1 emoji. Blink and gfx take fonts through Skia alone, as
  on Fuchsia. Pages are drawn with `gfx`'s Skia defaults, which `0059` hands to the renderers:
  slight hinting, which FreeType's autohinter applies vertically only, with subpixel positioning
  and linear advances, at every display scale.
  Glyphs' coverage is [corrected for the text's
  color](https://github.com/desktopos/DesktopOS/blob/master/ports/skia/README.md#coverage) with the
  settings the OS's own Skia is built with (`0111`), web fonts' included, which Fontations draws.
- **PDF** documents open in Chromium's PDF viewer, which PDFium draws in a renderer, running the
  JavaScript of a document's forms on the renderer's V8. XFA forms are not built: PDFium builds
  them only for Windows, macOS, Linux and ChromeOS, where Chromium leaves them off at run time.
  PDFium's own platform layer is Linux's, which looks for fonts in `/User/Fonts` and then
  `/Desktop/Fonts` (the one patch in [patches/src/third_party/pdfium](patches/src/third_party/pdfium)),
  but Chromium replaces it (`0076`): a font a document names without embedding it comes from the
  OS's font manager, as Blink's do. The standard fonts are asked for as Arial, Times New Roman and
  Courier New, which the manager's aliases give as Arimo, Tinos and Cousine. Any other family is
  asked for by its name, then by its PostScript name with its words spaced, so `ComicSansMS` is
  Comic Sans MS and so Comic Relief. Text in a script other than Latin, in a family the system
  lacks, takes the generic family the document asks for if that has the script, and otherwise the
  font the system draws the script with, in the forms of the language PDFium names by the font's
  character set: Japanese, Korean and Chinese text takes the matching face of Noto Sans CJK.
  Latin text in a family the system lacks is left to PDFium's built-in fonts, which it fits to the
  widths the document gives.
- **Printing** is to PDF files only. DesktopOS has no printers and no system print dialog, so print
  preview offers Save as PDF alone, written where the person chooses in the OS's file dialog, and
  the Manage button of its list of destinations does nothing (`0077`). The print compositor, which
  makes the PDF, is a utility like any other ([confinement](#how-it-is-ported)) and reads no fonts:
  the typefaces of the pages it is sent come with their data.
- **Networking.** Names are resolved by the system through `getaddrinfo`, certificates are checked
  against the Chrome Root Store alone, and network changes are not followed: the connection's type
  is always unknown, which Chromium and pages take as online.
- **Identity.** The User-Agent names the platform `X11; DesktopOS x86_64` on both architectures,
  since Google Search gives a bare `(DesktopOS)` a simplified results page (`0060`).
  `navigator.platform` is `DesktopOS` and the `Sec-CH-UA-Platform` client hint is `"DesktopOS"`.
- **Sound.** Chromium's audio manager plays each of its output streams through the OS's
  [audio service](https://github.com/desktopos/DesktopOS/blob/master/services/audio.md), on a connection and a thread of its own,
  as signed 16-bit samples at the stream's own rate, one or two channels, which the service mixes
  with other programs' sound and converts to the device's rate. The service's finishing reading a
  submitted buffer is what asks the page for more, so its mixer paces the stream. Chromium mixes
  more channels down to two first. Its buffers are 10 ms by default and at most 1,024 frames; the
  stream gathers small ones into each submission, so that two of the service's periods stay queued.
  Calls and Web Audio are
  [interactive](https://github.com/desktopos/DesktopOS/blob/master/services/audio.md#latency) streams, with two
  buffers queued. A page's media is not, nor is Web Audio whose `latencyHint` is `playback` or 20 ms or
  more.
  Chromium's volume is the stream's gain; the OS's master volume applies on top. The delay reported
  to the page, by which a video keeps to its sound, is what is queued with the service plus how long
  the service says that takes to be heard
  ([latency](https://github.com/desktopos/DesktopOS/blob/master/services/audio.md#latency)), through
  Bluetooth headphones too. A stream that cannot open, as on a machine with no sound device, plays
  to nothing instead. The browser process holds the streams, since Chromium's audio service runs
  inside it as on Fuchsia, and the manifest declares `audio`. There is one output, the service's.
- **Microphones.** `getUserMedia` records from the microphones of the OS's
  [microphone service](https://github.com/desktopos/DesktopOS/blob/master/services/microphones.md), which the
  manifest's `microphone` reaches and the review sheet asks about; the browser asks again for each
  site. The default one is the microphone the person chose in the OS, which a recording follows as
  that changes, and pages can choose another by name. `AudioInputStreamDesktopOS` (`0116`) records
  each stream over a connection and a thread of its own, in 10 ms periods at 48 kHz, which the
  service converts from the device's, and only between a stream's start and stop, so the OS's bar
  names Chromium only while a page hears something. Muting the microphones in the OS gives pages
  silence and a muted track. The level is the OS's and Chromium does not change it; its own
  processing, echo cancellation included, runs on what it records. `DeviceMonitorDesktopOS` follows
  microphones coming and going as it does cameras. Pages cannot record what other programs play.
- **Media keys.** A keyboard's play/pause, next, previous and stop keys reach what plays in the
  browser as they reach any program's: while the browser has the focus and something to play, or
  when it started playing last
  ([media keys](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#media-keys)).
  `SystemMediaControlsDesktopOS` (`0108`) is Chromium's system media controls on DesktopOS, as its
  MPRIS player is on Linux: it tells the OS whether the active media session plays, through the
  window library's `MediaSession`, and gives the session each key. A page hears next and previous
  through its Media Session action handlers. Where several tabs play, Chromium chooses the session.
  The OS shows no title or picture of what plays, so those go nowhere. Chromium handles the keys
  only with `kHardwareMediaKeyHandling`, on by default here as on Windows and macOS.
- **Codecs.** The patented ones are built, as in Google's Chrome (`proprietary_codecs` and FFmpeg's
  `Chrome` configuration in [port.py](port.py)): MP4 and HLS, H.264 and AAC, which FFmpeg decodes
  in software, and H.264 encoding for WebRTC through OpenH264, built without the assembly
  Chromium gives it only on x86 Windows, macOS, Linux and ChromeOS, and counting processors as on
  Fuchsia (its one patch). HEVC plays in Chromium only through a platform's decoder: it is
  offered where VA-API decodes it ([video decoding](#how-it-is-ported)), and not elsewhere.
- **Cameras.** `getUserMedia` shows the cameras of the OS's
  [camera service](https://github.com/desktopos/DesktopOS/blob/master/drivers/camera.md#the-camera-service), which the manifest's
  `camera` reaches and the review sheet asks about; the browser asks again for each site.
  `VideoCaptureDeviceFactoryDesktopOS` lists them, passing over infrared sensors, and
  `VideoCaptureDeviceDesktopOS` starts the one a page chose in its format nearest to the size and
  rate asked for (`0113`). Both run in the video capture service's process, which has a sandbox type here as
  on Fuchsia. The OS shares a camera between programs, so its pictures may come in the format
  another program chose, and Chromium scales them to what the page asked for. `takePhoto` answers
  with a picture of the video. The page has no controls of the camera, such as zoom or exposure.
  `DeviceMonitorDesktopOS` follows cameras coming and going in the browser, from the first page
  that lists them, so pages hear `devicechange`.
- **HID devices.** WebHID, and WebAuthn's security keys, which Chromium also reaches through the
  device service, open the OS's HID devices (`0067`). DesktopOS names each function of a HID
  device, whether on USB, Bluetooth or I2C, in the device registry's `hid` class
  ([programs](https://github.com/desktopos/DesktopOS/blob/master/drivers/i2c.md#programs)), and `HidServiceDesktopOS` watches the
  class and opens each function with the `devices:hid` the manifest declares, which the review
  sheet asks about. A function is a platform device, as a top-level collection is on Windows, so
  the functions of a device that has several, each one application collection, are merged by the
  OS's name for the device. `HidConnectionDesktopOS` reads each function's input reports and sends
  output and feature reports to the function their ID belongs to, all on one thread running the
  OS's executor. Whatever a page is allowed, the OS keeps keyboards', pointers', digitizers' and
  system controls' input and output reports from the browser, which Chromium protects from pages
  anyway but for digitizers'. A USB device's serial number string is its serial number. Chromium
  keeps a page's permission across restarts only for a device with one, so a Bluetooth device's
  lasts until the browser ends or the OS takes the device away. No security key has been tried.
- **Gamepads.** `navigator.getGamepads()` reads joysticks, gamepads and multi-axis controllers
  through the same HID devices (`0095`): `HidGamepadDataFetcher` finds them through the device
  service's HID manager, as `NintendoDataFetcher`, also registered, finds Nintendo's, and
  `HidGamepadDevice` lays out their buttons and axes as macOS's HID manager presents them, so
  macOS's standard mappings apply unchanged; a controller none of them names has the empty
  mapping. DualShock 4 reports, and DualShock 4, Xbox and other HID gamepads' rumble, go through
  the device's reports. Xbox controllers on USB speak their own protocol rather than HID, so only
  those on Bluetooth are read. A bonded Bluetooth controller keeps its device while it sleeps, so a
  page sees it disconnect only when it is forgotten. Only a simulated Bluetooth gamepad
  (`tools/drive.py --bluetooth` in DesktopOS) has been tried.
- **Serial ports and USB devices.** There are none, since DesktopOS gives programs no serial ports
  or USB devices to open: Web Serial's port manager lists no ports and opens none, and WebUSB's
  service lists no devices. Chromium builds
  its serial code only where it can enumerate ports, so DesktopOS's port manager is a small one of
  its own in the device service (`device_service.cc`).
- **Passkeys from a phone.** WebAuthn's dialog offers an iPhone, iPad or Android device, whose
  passkey signs in through FIDO's hybrid transport (`0102`): the browser shows a QR code, the
  phone scans it and broadcasts Bluetooth advertisements that only this browser can decrypt, and
  the rest goes through a tunnel server on the internet. Hearing those broadcasts is all the
  browser does with Bluetooth, and all DesktopOS gives it: `bluetooth.passkeys`, which the
  manifest declares and every bundle is given without asking
  ([passkeys from a phone](https://github.com/desktopos/DesktopOS/blob/master/drivers/bluetooth.md#passkeys-from-a-phone)), reports
  whether Bluetooth is present and on, and the hybrid transport's service data, without the
  phone's address. `BluetoothAdapterDesktopOS`, with DesktopOS added to the platforms
  `BluetoothAdapterFactory` supports, follows the first and, while a discovery session runs, asks
  for the second two seconds at a time on one thread running the OS's executor, so caBLE's
  discovery sees each distinct advertisement as a device with that service data under a made-up
  address. The OS scans while asked and for five seconds after. The adapter cannot be powered,
  so with Bluetooth off the dialog should show its step asking the person to turn Bluetooth on
  themselves; nothing connects, pairs or reads through it. Web Bluetooth
  stays off: `ChromeBluetoothDelegate` refuses it whatever the flags say.
  `tools/drive.py --bluetooth` in DesktopOS simulates a phone's broadcasts, which caBLE's
  discovery hears but cannot decrypt.
- **The battery.** The device service has only its default battery reader, which reads nothing, so
  every page's `navigator.getBattery()` answers with the values the service gives when it cannot
  read: a full battery on charge, which needs no time to fill and never runs out. Upstream's
  service gives them only to its first consumer, which in `//chrome` is the browser's own battery
  metrics, kept for the whole run; `0073` gives them to every consumer, so a page's request
  resolves.
- **Memory.** Every process allocates its shared memory itself, whatever its sandbox, rather than
  through Mojo's broker. ArrayBuffers live in a PartitionAlloc pool inside V8's sandbox, which
  PartitionAlloc commits and frees with `mprotect`, `madvise` and `mmap`; V8 lends each reservation
  it makes to the C library, through a handle without `kExecute` for the sandbox, so those calls
  reach it ([lent reservations](https://github.com/desktopos/DesktopOS/blob/master/library/README.md#the-c-library)).
- **Paths.** The profile directory is `/User/State/Chromium`, the program's state directory, and the
  cache is in the profile. Documents, downloads, music, pictures and videos are folders of those
  names in the home directory, Linux's choices when XDG names none. Of those, the manifest declares
  only the downloads folder, `/Home/Downloads`, which the browser makes if it is not there, so
  opened from the launcher it sees no other folder of the home directory. External extensions are
  read from `extensions` beside the program, in the bundle, which the browser does not make, since
  a directory added there would change the bundle (`0099`).
- **Storage.** The storage service, which keeps local storage, session storage and the other
  per-site stores, runs in a process of its own, as on Linux, and reaches the profile through the
  browser's filesystem interface. LevelDB there syncs no directory: `fsync()` of a directory does
  nothing on DesktopOS, and the browser would have to send the service the directory's descriptor,
  which cannot pass between processes.
- **Saved passwords and cookies** are encrypted with a key DesktopOS's key agent keeps for the
  browser: a [secret](https://github.com/desktopos/DesktopOS/blob/master/services/keys.md#secrets) the agent makes the first time the
  browser asks for it, by the name `safe-storage`, and gives to it alone, which the manifest declares
  (`keys:secret/safe-storage`). Chromium encrypts with it as AES-256-GCM, under the tag `v11`
  (`DesktopOSKeyProvider`, `0056` in [patches/src](patches/src)), and with no other key. The fixed
  key of Chromium's POSIX key provider, which Linux encrypts with when it has no key store, is in
  every copy of Chromium, so the browser only decrypts with it (`0096`). What is under that key,
  tagged `v10`, is encrypted again under the agent's: passwords and their notes when the browser
  opens the password database (`0097`), and each cookie as it is loaded (`0098`). Other stores, such
  as autofill's cards, keep a value under `v10` until they write it again.
- **Without the key.** The agent gives a secret only to an installed application opened as itself
  or started by the Loader, so a browser run from a Terminal or from outside `/User/Apps` has none,
  and encrypts nothing: its password store reports itself unavailable, so it offers to save no
  password; it keeps cookies only until it ends; and what the agent's key encrypted stays in the
  profile unread, for the next browser that has the key. The cookie store would otherwise delete
  every cookie of a domain one of whose cookies failed to decrypt, so `0098` has it leave a cookie
  whose key is only unavailable for now, which is safe because nothing can be stored in its place
  while nothing encrypts.
- **What the key protects.** It keeps a profile's passwords and cookies from a program that can
  read its files but cannot ask the agent as the browser. The agent's store is encrypted once the
  person has a password ([keys.md](https://github.com/desktopos/DesktopOS/blob/master/services/keys.md#the-store)); without one it is
  hidden but in the clear, so it does not keep them from whatever can read the disk.
- **Notifications and downloads** are the browser windows'
  [status](https://github.com/desktopos/DesktopOS/blob/master/services/status.md), since DesktopOS has no
  notifications: a mark on the window, with a line, which `WindowStatusDesktopOS` makes from both
  (`window_status_desktopos.h`). A site's or an extension's notification gives New, with the title of
  the latest and how many others are still open, to the last used window with a tab of the site, or else to the
  profile's last used window. Choosing it on the desktop shows the site's tab and clicks the notification.
  One that comes from a background tab of the window a person is using marks that tab in the tab strip, and
  one from a site with no tab waits until they leave the window. A notification closes once its tab, or
  without one its window, has been looked at. Its body, picture, sound and buttons are not shown. The
  few notifications of the browser's own that ask something still come from its message center.
  A download gives Working with its progress to the window it was started in once it has run for two
  seconds, Waiting for you while it needs keeping, and New or Failed as it ends.
- **The process singleton** is the OS's: the browser declares a
  [single instance](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#single-instances), and its own
  `process_singleton_desktopos.cc` stands in for Linux's socket in `/tmp` and links in the profile:
  a browser opened from the launcher sees a private `/tmp` and one run from a Terminal the shared
  one, so no socket there reaches both. Opened by the Open service, the browser is started only when
  none runs, and the URL and files of the opening it was started with join its command line. Run
  any other way, it claims the instance as it starts, before the browser's threads exist, or hands
  what it was asked to the running browser and ends with `PROCESS_NOTIFIED`: its switches and URLs
  as the opening's arguments, and arguments naming files it sees as the opening's files, which the
  Open service gives the running browser to read. A thread of its own reads the running browser's
  later openings and posts each to the main thread as a second launch's command line, so one with
  nothing to act on, as the launcher's Chromium row sends, opens a new window, and a page opened in a
  window the browser has brings that window forward
  ([activation](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#activation)), which the compositor allows just
  after an opening and refuses otherwise. An opening arriving as the browser shuts down is dropped.
  A browser that is not the installed bundle claims nothing and runs on its own, as does one that
  could not reach the Open service, so whichever way a browser runs, it also holds an exclusive lock
  on `SingletonLock` in the profile. A second browser on the same profile, which the roster cannot
  stop when it runs outside it, finds the lock held and ends with `PROFILE_IN_USE`, saying why in the
  log but showing nothing.
- **After a restart** its windows are where they were, asleep, until one is shown
  ([restore.md](https://github.com/desktopos/DesktopOS/blob/master/services/restore.md)). The browser gives each
  window an id, its profile's folder and its first session ID, and what the window held is in Chromium's
  own last session of the profile (`windows_asleep.h`), with the id as the window's workspace, so that
  the window keeps it each time it is restored. As the computer stops, the browser ends through
  `chrome::SessionEnding`, as when a session does on other platforms, so that every window stays in
  that session, and no page is asked whether it may be left. A browser that starts with windows
  asleep, whatever it was opened for, first restores all of them, web apps' windows and those of
  every profile that was open among them, each into its own place, and leaves out windows a person
  closed while they were asleep; a link or the launcher's row then opens as in a running browser. It
  does so after a crash or a power cut too, without the bubble that asks. A window whose session is gone
  comes back with a new tab. Private windows, the developer tools' and other windows that no session holds do
  not come back, and their titles are not saved. With **Reopen windows** turned off, Chromium starts
  as its own settings say.

`//chrome` chooses desktop behavior through lists of platforms that name Windows, macOS and Linux;
DesktopOS joins those lists where it shares the behavior, such as the browser window, the tab
strip, profiles, sign-in and the settings pages, and has its own files where Linux's integrate
with the desktop through XDG, D-Bus or GTK.

Turning an optional feature off needs the browser's sources to be built without it. These are
guarded on their build flags where upstream did not: PDF and printing, the watermark, What's New
in the first-run flow, Legacy Browser Support, the app settings and updater pages and the
on-device translation internals page. Others cannot be turned off without changing much of
`//chrome`, so they are on for DesktopOS by the defaults in the `.gni` files that declare them:
Dice sign-in, supervised users, the certificate manager's page, the WebUI new tab page and history,
the screen AI service's client, on-device translation, Compose, Chrome's message-center
notifications, and the enterprise data controls, cache encryption, cloud content analysis, proxy
and client certificates.

### Rust

Chromium builds its Rust with the SDK's toolchain (`rust_sysroot_absolute`), as it would with
its own, apart from these:

- **Crubit.** C++ calls Rust through bindings Crubit's `cc_bindings_from_rs` generates. It links
  rustc's own libraries, so it is built with the compiler that compiles the crates: `ports.py`
  builds it with the SDK's rustc and its `rustc-dev`
  ([For Chromium](https://github.com/desktopos/DesktopOS/blob/master/toolchain/README.md#for-chromium)) from the checkout's copy,
  `third_party/rust-toolchain-intermediate/crubit` at the revision Chromium builds it from, into
  `build/crubit` (`Port.crubit`), again whenever the SDK's Rust or Crubit changes. Crubit picks
  between rustc's API versions by the compiler's commit date, and a release reports the date it
  was released rather than the date its code is from, so one import is chosen by whether the trait
  is there instead. The SDK's rustc can be newer than the one Crubit's revision is written for, and
  the other patches follow its interfaces
  ([patches/src/third_party/rust-toolchain-intermediate/crubit](patches/src/third_party/rust-toolchain-intermediate/crubit)).
  The build finds it through `crubit_root`, which `ports.py` sets, and runs no rustfmt over its
  output, since the SDK has none (`0034`). Being outside the tree, its support library is named
  from the build directory in `__FILE__`, panics and debug data, as the tree's own files are,
  rather than by its absolute path (`0103`).
- **The standard library** is compiled from the SDK's source with `//build/rust/std/rules`, for
  everything but the build machine's build tools, which take the SDK's prebuilt one, as with
  Chromium's toolchain (`rust_std_from_source`, `0033`). Crubit needs this, since it generates
  bindings to `core`, `alloc` and `std` themselves. Its files are named `/rustc/<commit>/library/...`
  in panics and debug data, as the SDK's prebuilt standard library names them, rather than by the
  OS checkout's directory (`rust_std_source_name`, which `ports.py` takes from the SDK's description, `0103`;
  [file names](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md#file-names)). The rules are generated from the SDK's
  library, with its libc crate, by [std_rules.py](std_rules.py), which runs Chromium's gnrt as
  `tools/rust/gnrt_stdlib.py` does and names the files under `$rust_sysroot`. Run it after moving
  the SDK's Rust, with the checkout on its `desktopos` branch, and commit what it writes into
  `0033`. It needs gnrt to know DesktopOS (`0032`), and a download of the release's own `rustc`,
  since gnrt asks rustc about every target Chromium knows and the SDK's has LLVM's AArch64 and x86
  backends only.

[base_unittests](../base_unittests/README.md) builds its Rust this way too, though only the
browser's code calls Crubit. Updating Chromium means updating Crubit with it (the revision in
`tools/rust/update_rust.py`, in [port.py](port.py)), and Chromium may use Rust features newer than
the SDK's release has.

## Limitations

- **Confinement.** The network service writes the whole profile, since a view cannot be widened for
  a profile made later, so a compromised one reaches what the profile holds. The GPU process keeps
  `loader` for its drivers' `dlopen`, so it can start programs, each with no more than it has. That
  its restriction is enough for RADV and VA-API on the laptop is assumed.
- **HDR** is shown only in windows composited on the GPU. Composited in software, pages see a
  standard dynamic range, and HDR video is shown with its PQ or HLG values taken for sRGB's.
- **The GPU.** Tooltips are composited in software ([drawing](#how-it-is-ported)). The GPU needs a
  Vulkan device on which ANGLE offers OpenGL ES 3.0: none under QEMU's own virtio-gpu, and under UTM
  none with the MoltenVK driver it uses ([GPU](#how-it-is-ported)). WebGL runs on the laptop's RADV.
- **WebGL and WebGPU under UTM**, over Venus and MoltenVK on an Apple GPU, have faults of their own.
  - *Wrong pixels or values.* In WebGL, instanced draws of triangle fans. In WebGPU, copies of depth
    and depth-stencil textures, immediate data, resource tables, and some sampling, multisampling
    and depth.
  - *Failures.* ANGLE cannot initialize an image's memory for multisampled rendering to a texture
    (`VK_ERROR_FEATURE_NOT_PRESENT`). Some of Dawn's texture copies and resource tables take too
    long or never finish.
  - *Crashes.* MoltenVK fails to build some shaders, among them GLSL that writes `gl_FragData` and
    WGSL with clip distances. The host then ends the process's Venus context and Venus aborts the
    process ([a crashed render
    worker](https://github.com/desktopos/DesktopOS/blob/master/tools/utm/README.md#a-crashed-render-worker)).
    Workgroup atomic arrays, timestamp queries and some compute memory layouts in WebGPU abort it
    too, which is assumed to be the same fault.
- **WebGPU.** Where images are shared, as on RADV, they are linear rather than in the GPU's tiled
  layouts. Under Venus every image WebGPU shares with the rest of
  Chromium is copied through memory ([WebGPU](#how-it-is-ported)): each frame of a WebGPU canvas is
  read back from Dawn's texture on the processor and uploaded to ANGLE's, and Dawn's queue is waited
  for on the processor to do it. A sync file says nothing of when it signaled, so nothing that times
  frames by their fences learns it.
- **Fonts.** No installed family stands in for Chromium's `cursive` and `fantasy` defaults,
  Script and Impact. Chinese, Japanese and Korean have a regular weight only, so their bold is
  Skia's emboldened outline, and a sans-serif face only, so a PDF's Mincho or Song text that is not
  embedded is drawn sans-serif.
- **Printing** goes to PDF files only, and print preview's Manage button does nothing. PDF
  documents' XFA forms do not work.
- **Desktop integration.** No dead keys or input methods.
- **Drag and drop** shares at most 64 MB, in at most 16 formats, with other programs, as the
  clipboard does: an image dragged out of a page carries its link and not its pixels. A file
  dropped from another program is added to nothing the browser sees, so one outside what it may
  read, such as a file from Files dropped on a page's upload, is named but cannot be read. The drag
  image is the one the drag starts with; Chromium changing it during the drag changes nothing, so a
  tab dragged out of the strip before Chromium has drawn its picture has no icon.
- **The clipboard** shares at most 64 MB, in at most 16 formats, with other programs: a larger copy
  pastes only within the browser ([clipboard](#how-it-is-ported)). Only the copies Chromium itself
  marks are kept out of the OS's clipboard history: an Incognito window's copies from its pages,
  omnibox and bookmarks, and passwords copied from the password manager. What is copied from an
  Incognito window's other text fields, such as the find bar's, joins it. A copied password does
  not expire; it stays on the clipboard until something replaces it or the session locks.
- **File dialogs** choose one file or one folder. Of where a chosen file is, the browser is given
  only the file, so what writes beside it fails: a link saved outside the downloads folder ("Save link as…"), which
  Chromium writes as a `.crdownload` file beside it first, fails as "Insufficient permissions". A
  page saved complete there writes its HTML; its folder of resources beside it is
  expected to fail the same way. Tokens the Open service gives for a chosen file are not kept, so
  the file is the browser's only until it ends: the next run's downloads list shows a page saved
  that way as "Deleted", and a page's file handle does not last to the next run.
- **Popups.** A window has one menu, list or bubble open at a time, and one tooltip besides, so a
  second bubble of the browser window closes the first. Chromium places menus within the window,
  which it takes for the screen, and the compositor holds them within the screen, so a menu taller
  than the window is cut off at the window's bottom with a scroll arrow. Menus have no outline, so a
  white menu over a white page shows only its items. A popup shown again shows what it last drew
  until it draws again, which can be its old contents for a frame.
- **Video decoding on the GPU.** An HEVC clip has stayed on its first frame in some launches, with
  no VA error. The cause is not known; a video follows its audio clock, so losing the audio stream
  would look the same. Each frame is waited for on the processor before it goes out, which holds
  the decoder's thread, and Chromium's lock on VA-API with it, while the engine decodes. A frame made elsewhere cannot be given to the
  decoder or its image processor: Chromium sizes a dma-buf with `lseek`, which a libgpu descriptor
  refuses. So VA-API cannot convert a format the compositor cannot import; the frames it decodes
  into, NV12 and P010, both import. Below 360 lines Chromium chooses software unless given
  `--disable-features=ResolutionBasedDecoderPriority`, and it downloads MPEG-2 in a transport stream
  rather than playing it. `chrome://media-internals` names the decoder a stream uses.
- **Sound** has one output, the OS's. The delay the browser reports for synchronizing sound with
  video is an estimate ([sound](#how-it-is-ported)). Flushing a stream cannot take back what is
  already queued with the audio service, which plays out.
- **Opening files and links.** Showing a download in its folder opens the folder without selecting
  it, and only for a folder the browser sees: the downloads folder, not the folder of a file saved
  elsewhere, which fails with a line in the log. A link whose scheme nothing installed opens does
  nothing, with no message.
- **Crash reports.** Chromium's frames are named on the machine only within its exported functions
  ([crash reports](#how-it-is-ported)), and `chrome://crashes` lists none of the OS's reports.
- **Web apps** get a launcher entry and open the files and links their manifests declare, but do
  not start at login: DesktopOS starts no programs at login, and installing reports success without
  it. A file type the OS's registry does not know, with an extension it does not know either, opens
  with nothing. Their shortcut menus are not in the
  launcher, and there are no desktop shortcuts. A browser run from outside `/User/Apps` keeps no
  entries, and an app named like a program of the system's, such as Files, gets none.
- **No status tray.** Background apps and capture indicators have no icon in the shell's bar.
- **File icons.** Every file in the downloads list has the browser's generic icon.
- **Device signals.** The enterprise device signals report no serial number, model, MAC addresses,
  screen lock, disk encryption, DNS servers or firewall.
- **The battery.** Pages see a full, charging battery whatever the machine's
  ([the battery](#how-it-is-ported)): Chromium does not read the OS's power service, which reports
  the laptop's.
- **Processor times.** `chrome.system.cpu` reports none.
- **Removable storage.** `chrome.imageWriterPrivate` lists no devices.
- **Proxy settings.** The settings page's link to the system's proxy settings does nothing.
- **Locales.** Only American English is staged.
- **Stores made just before a stop.** An IndexedDB store the browser makes within a minute of the
  machine's power being cut can come back empty, its LevelDB files gone but for `LOG` and `LOCK`
  ([next steps](#1-what-the-fundamentals-left-open)). It is intermittent, and the cause, in the
  browser's writes or the OS's file system, is not known.
- **Google services.** The build has no Google API keys, so sync, translation, safe browsing's
  lookups and the other services that need them are off, and an infobar says so, unless a person
  [gives the browser keys](#google-api-keys).
- **The log.** Expect Chromium's notes about what DesktopOS's Ozone platform and base do not
  implement (the screen saver and idle time, modal windows, the battery, resident page counts), a
  missing `liboptimization_guide_internal.so`, which it loads only if it is there, and a repeated
  "Requested load of chrome://newtab/ for incorrect profile type".

## Next steps

This section is a proposal. The steps are in order; staying current runs beside them.

### 1. What the fundamentals left open

These come before the rest:

- **A store made just before a power cut.** An IndexedDB store the browser made within a minute of
  a power cut has come back with only LevelDB's `LOG` and `LOCK`, while the volume checked sound and
  stores made earlier kept nearly everything. A shell loop making, writing, renaming and removing
  files in a new directory the same way kept them all, and most cuts of the browser lose nothing.
  What differs is that the browser makes the store's files for the storage service and passes their
  descriptors to it; whether the names are lost in the browser's writes or in the file system is
  the question.
- **A kernel panic on aarch64.** Running V8's own tests, mjsunit, on aarch64, the kernel has stopped
  with a page fault on an unmapped page of its own pool while V8 shells that had aborted were
  ending. It has not recurred on a production kernel that prints the faulting instruction.
- **Directories between processes.** No directory's descriptor can pass between processes, so the
  sandboxed storage service syncs no directory ([how it is ported](#how-it-is-ported)), and a
  service that is given a directory would have to be given it by path.

### 2. Desktop integration

The clipboard, file dialogs, opening files and links in other programs and crash reports go
through the OS's services, and other programs' web pages open in the browser
([how it is ported](#how-it-is-ported)). The rest of what the browser goes without
([limitations](#limitations)) needs the OS first, then the Ozone platform:

- folder choice and several files in the OS's file dialog, and for a download saved outside the
  downloads folder either a way to give a program the folder of a file it saves or, in the port
  alone, Chromium writing such a download in place rather than beside its final name;
- dead keys and input methods ([keyboard text](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#keyboard-text));
- more than one menu or bubble open at a time per window
  ([anchored popups](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#anchored-popups));
- a file dropped from another program added to what the browser sees, as the file dialog adds the
  file chosen;
- the output's size, which the window protocol cannot be asked for, so the screen is the window's;
- a status icon, as a [bar item](https://github.com/desktopos/DesktopOS/blob/master/library/bar/README.md).

### 3. The GPU process and acceleration

Viz draws in the GPU process, into the windows the browser process opens and gives it channels
to, on the GPU through ANGLE's Vulkan backend where it can and in software elsewhere
([how it is ported](#how-it-is-ported)). Chromium's GPU process needs OpenGL ES 3.0,
which ANGLE offers on the laptop's RADV, where WebGL 1 and 2 draw, but not on Venus over UTM's
MoltenVK: ANGLE offers it only with `VK_EXT_provoking_vertex`'s `provokingVertexLast`, and MoltenVK
does not have the extension for the M4.
Then:

- a Vulkan driver under UTM that ANGLE offers ES 3 on, for trying the GPU without the laptop:
  KosmicKrisp offers it, but UTM's renderer cannot make the memory ANGLE maps: the host's
  `RESOURCE_CREATE_BLOB` fails on the context's first draw, and ANGLE stops on an assertion in its
  buffer pool's error path. Meanwhile `--enable-angle-features=exposeES32ForTesting` has ANGLE
  claim ES 3.2 on MoltenVK, which brings the GPU process up there for trying WebGPU and WebGL,
  with flat-shaded varyings taken from the wrong vertex, and `--disable-gpu-compositing` keeps
  Viz from turning GPU compositing off at startup, which takes the renderers' GPU channels with
  it;
- checking on the laptop that translucent popups clear around their corners. The OS offers window
  surfaces only where the compositor composes on the AMD or Intel GPU
  ([buffers drawn on a GPU](https://github.com/desktopos/DesktopOS/blob/master/services/windows.md#buffers-drawn-on-a-gpu)), so under
  QEMU and UTM Viz goes on compositing in software;
- WebGPU on the laptop: its adapter, a canvas shown through GPU compositing, and its images shared
  with ANGLE without copies; then images in the GPU's tiled layouts, which ANGLE,
  Dawn and the allocator would have to agree on, in place of linear ones.

### 4. Media and the rest

Video playback: FFmpeg decodes VP9, H.264 and AAC; H.264, HEVC and VP9 decode on the laptop's GPU
through VA-API ([how it is ported](#how-it-is-ported)), and the HEVC freeze in the
[limitations](#limitations) is unresolved. Recording sound once the OS does. Then
accessibility, printing to printers once DesktopOS has them, and the locales other than American
English (118 MB, built but not staged).

### Staying current

Chromium's stable releases carry its security fixes, so the port has to follow them. Moving to a
new release means a new `revision` and Crubit revision in [port.py](port.py), the patches brought
onto it, the standard library's rules regenerated with [std_rules.py](std_rules.py), and both
architectures built again. A patch that no longer applies is fixed in the checkout with
`./ports.py edit chromium` and written back with `./ports.py save chromium`. The SDK's Rust may be
older than a new release needs.

Run [base_unittests](../base_unittests/README.md), both of its programs, after moving to a new
release, and after a change to how the OS's C library passes descriptors between processes or
launches them. The browser depends on the limits they test but rarely reaches them, and shows only a
hang when it does.

Builds set the pace. A release update rebuilds `chrome` for aarch64 in about three hours on the
16 GB Mac mini. How long a full build takes, and what an SDK export rebuilds, should be measured on
each architecture. On the Mac, ccache has missed nearly every compile in a rebuild after a clean
build, for a reason not found. On an x86_64 Linux PC, a rebuild of V8 from nothing found every
compile in the cache.

Measure, once the browser is in daily use: cold start, resident memory per process, idle
processor time, input and frame latency, and IPC load ([tracing](https://github.com/desktopos/DesktopOS/blob/master/library/trace.md)).
QEMU runs get the build's `qemu_memory`, 2,048 MB by default, unless `tools/run.py --memory` asks
for more; give the browser 4 GB.

### Electron on top

Electron runs Node in its main process beside Chromium's renderer and helper processes
([process model](https://www.electronjs.org/docs/latest/tutorial/process-model)). It pins its own
Chromium and Node and patches both ([DEPS](https://github.com/electron/electron/blob/main/DEPS)), so
choosing it means moving the Chromium port to its pin. Beyond the browser it needs:

- **libuv and Node.js:** libuv's event loop on epoll watch sets, its streams, files, watchers and
  child processes (extra stdio descriptors reach a child through `posix_spawn` only if each is a
  local socket, a handle descriptor or a regular file), then Node's OS-specific code over
  Chromium's BoringSSL. Node on its own, over the system's OpenSSL, is the smaller first port.
- **Main-process APIs:** BrowserWindow, preload and `contextBridge`, IPC between main and
  renderer, and menus and dialogs mapped onto the native ones.
- **Packaging:** a platform identifier, the application's layout as a bundle, its profile and
  cache paths, and a manifest. A packaged application's `.node` addons, native executables and
  updaters are part of that application's port.

Its first result would be a packaged local application with a BrowserWindow, a preload script,
messages between main and renderer, Node file I/O and a clean shutdown.
