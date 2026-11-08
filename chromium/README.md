# chromium

Chromium for DesktopOS. Five ports build from one gclient checkout and one set of patches:

- this one, which holds the checkout and the patches, and builds Chromium's `base_unittests` and
  `mojo_unittests` as the `base_unittests` bundle;
- [v8](../v8/README.md), V8's `d8` shell;
- [chrome](../chrome/README.md), Chromium's browser, `//chrome:chrome`, as the `Chromium` bundle;
- [angle](../angle/README.md) and [dawn](../dawn/README.md), the end-to-end tests of ANGLE and
  Dawn, Chromium's OpenGL ES and WebGPU, over the OS's Vulkan drivers.

Each builds for aarch64 and x86_64. aarch64 is tested first, since QEMU runs it on the Apple
silicon Mac's own processor. On both, base's and Mojo's tests run with their tests in child
processes ([results](#results)), and the browser opens a window and loads pages from the internet
([its results](../chrome/README.md#results)). It has no sandbox, draws on the GPU only where the
OS offers window surfaces, on the laptop's AMD GPU, and lacks much of the desktop integration a
browser expects; [next steps](#next-steps) is the plan for those.

Chromium is 156.0.8078.88 (`chromium/src` at `8954d18543712dc11b97c3aca0a6e714aa2d7dcd`), the
Extended Stable release on 2026-11-06, checked out as a [gclient port](../README.md#gclient-ports).
The port follows the Extended Stable channel's milestones. Its
[DEPS](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.88/DEPS) pins the
rest, V8 15.6.75.36 among them. Upstream links are to the pinned release.

## The checkout

`build/gclient/chromium` holds the whole `chromium/src` tree without history and every
dependency its DEPS pins, less what `exclude` in [port.py](port.py) leaves out: the Rust and
Swift toolchains (the SDK's Rust replaces Chromium's), prebuilt Google programs, and benchmark
suites and their data, and with libdrm, which DEPS fetches only for Linux, for `drm_fourcc.h`
(`fetch` in [port.py](port.py)). It adds Crubit, which Chromium's Rust toolchain carries built, at the
revision Chromium builds it from, in `third_party/rust-toolchain-intermediate/crubit`. Of the
hooks only `lastchange` and the three that write the GPU lists', Skia's and Dawn's version
headers run (`hooks` in [port.py](port.py)). On 2026-10-22 that came to about 23 GB, 1.4 GB of it
the `src` repository's history-free objects.

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build chromium --arch aarch64     # or x86_64
```

GN loads only the two tests and what they depend on (`labels` in [port.py](port.py)), not the
whole tree. The build is in `build/gclient/chromium/src/out/chromium-<arch>`. It stages
`out/<arch>/base_unittests`:

```
base_unittests/base_unittests      the program, stripped
base_unittests/mojo_unittests      Mojo's tests, beside it
base_unittests/test_child_process  a program base's tests launch
base_unittests/Libraries/          shared libraries the tests link
base_unittests/lib*.so             libraries the tests load by path, beside the program
base_unittests/icudtl.dat          ICU's data
base_unittests/base, mojo, gen ... test data, at the paths the tests look for it
```

The staging, `port.stage_gn_tests`, follows GN's `.runtime_deps` for each test, less the Python
runners. A DesktopOS test's source and generated data roots are the directory it runs from, as a
Fuchsia test's are its package.

For a QEMU run, with the machine stopped, `./ports.py install chromium --arch <arch>` puts the
bundle in the production build's data volume as `/User/Apps/base_unittests`, growing the volume to
fit. In Terminal:

```sh
/User/Apps/base_unittests/base_unittests
/User/Apps/base_unittests/mojo_unittests
```

## Results

Each run installed the bundle in the production data volume, and a script run from Terminal ran
each test program in full with `--test-launcher-jobs=2`. The test launcher runs every batch of
tests in a child process, and Mojo's multi-process tests start further children with channels
passed at launch. QEMU ran the build's `qemu-command.txt` with 4 processors and 4 GB on the Apple
silicon Mac. On 2026-10-28 both architectures ran bundles built against the SDK of DesktopOS
`d5a75f40`, in its production images: aarch64 under Hypervisor.framework, x86_64 emulated.

| Program | Architecture | Tests | Passed | Failed | Timed out | Crashed | Time |
|---|---|---|---|---|---|---|---|
| `base_unittests` | aarch64 | 8,414 | 8,398 | 13 | 1 | 2 | 217 s |
| `base_unittests` | x86_64 | 8,430 | 8,415 | 13 | 0 | 2 | 272 s |
| `mojo_unittests` | aarch64 | 1,502 | 1,502 | 0 | 0 | 0 | 36 s |
| `mojo_unittests` | x86_64 | 1,502 | 1,502 | 0 | 0 | 0 | 42 s |

The tests that fail are the same on both architectures, but for the symbolic link watcher, which
timed out on aarch64 and passed on x86_64 in 12 seconds.

Not run: 80 to 95 of base's tests and 8 of Mojo's, which upstream disables, or the port does because
they test what DesktopOS does not have: permission bits and ACLs, named pipes, `/proc` and access
times (`0015` in [patches/src](patches/src)), which also leaves out a test of the kernel's
version.

Mojo's handle passing takes time in proportion to the files passed: its test passed 64, 128, 255
and 512 files in 49, 95, 190 and 434 ms on aarch64, and in 436, 840, 1,664 and 3,210 ms on
x86_64.

What fails, by cause:

- **File watching through a symbolic link.** `FilePathWatcherTest.RecursiveWithSymLink` watches
  a link and expects to hear of changes where it leads, which `desktop::vfs::PathWatch` does not
  follow ([how it is ported](#how-it-is-ported)). It timed out on aarch64; why it passed on
  x86_64 has not been looked into.
- **Unix file semantics the OS doesn't have:**
  - `FD_CLOEXEC`, which isn't kept (`OpenFileNoInheritance`);
  - one large `SetLength` (`FileTest.Length`).
- **Process behavior:**
  - `posix_spawn` refuses to give a child a device stream, such as `/dev/null`, above the
    standard streams (`FDRemapping`, `FDRemappingIncludesStdio`);
  - a missing program fails the launch instead of the child
    (`GetAppOutputWithInvalidExecutableShouldFail`);
  - a child's working directory reads back as its full path under `/Volumes/Data`
    (`CurrentDirectory`);
  - there's no pre-exec hook (`PreExecHook`), and no `fork`, which
    `CheckCausesDistinctBreakpoints` calls.
- **Sockets:** there's no `SCM_CREDENTIALS` (`RecvPid`, `RecvPidWithMaxDescriptors`).
- **Thread types:** a thread's scheduling class can't be read back, and one thread can't change
  another's (`SetDefaultThreadTypeTest`, `BoostableTest`).
- **Diagnostics:**
  - stack traces name only exported symbols (`OutputToStream`);
  - no resident-page counts, since there's no `mincore` (`CountResidentBytes`,
    `CountResidentBytesInSharedMemory`).

Where DesktopOS differs by design, the tests expect it (`0010` and `0015`): no desktop folder or
cache directory (`PathServiceTest.Get`), nothing said about what a volume is stored on
(`DriveInfoTest`), a working directory that stays readable once removed
(`MakeAbsoluteFilePathNoResolveSymbolicLinks`), and a path's `..` removed as text
(`ImportantFileWriterTest.FailedWriteWithObserver`).

On 2026-11-05, `./ports.py build --all --arch all` built it for both architectures against SDKs
exported from OS commit `7f48d7bd7` (recorded as `a8593a1af4d5-dirty`, the export of its tree before
the commits), whose toolchain is LLVM 23.1.5 and Rust 1.99.1. It was not run against them.

## How it is ported

The patches in [patches/src](patches/src) add a `desktopos` target to Chromium's `build/`
(`is_desktopos`, `BUILDFLAG(IS_DESKTOPOS)`) that is otherwise POSIX (`is_posix`), and give base
DesktopOS files where POSIX's assume Linux. V8's are in [patches/src/v8](patches/src/v8), and the
other repositories' under [patches/src/third_party](patches/src/third_party). The `desktopos`
toolchain and the host tools' compilers are described with the
[v8](../v8/README.md#how-it-is-ported) port, the content layer, the Ozone platform and the browser
with the [chrome](../chrome/README.md#how-it-is-ported) port. For base and Mojo the port keeps
Chromium's POSIX paths wherever the OS's C library gives them the behavior they expect:

- **Processes** launch through `posix_spawn` (`base/process/launch_desktopos.cc`, after
  `launch_mac.cc`), since there is no fork or exec. Above the standard streams, a descriptor in
  `fds_to_remap` reaches the child if it is a local socket, a handle descriptor or a regular
  file. Waiting for a child with a timeout waits on its process handle (`WaitpidWithTimeout` in
  `process_posix.cc`), and the process list gives other processes' IDs, parents, memory,
  processor time and creation time (`process_handle_desktopos.cc`,
  `process_iterator_desktopos.cc`, `process_metrics_desktopos.cc`, `process_desktopos.cc`). A
  child a signal or a crash ended is reported as one, through `waitpid`'s `WIFSIGNALED`.
- **Mojo's channels** are its POSIX channel over `AF_UNIX` socket pairs, which are kernel
  channels underneath; `SCM_RIGHTS` passes sockets, handle descriptors and regular files, so a
  `base::File` travels as Mojo's platform handle. A passed file starts at the sender's position
  and keeps its own from then on, where Linux shares one offset
  ([local sockets](../../DesktopOS/services/local-sockets.md#what-can-be-passed)). A socket arrives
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
  signal-based stack copier the sampling profiler uses, crash keys (stubs, as on Fuchsia),
  Perfetto's IPC, and Mojo's Blink bindings in the tests' build
  (`mojo_blink_bindings`, a build argument the patches add).

`getppid` and the kernel's parent ID name the Loader, which builds every process, so
`GetParentProcessId` reports the caller as a child's parent when it holds the child's process
handle. The tests' source and generated data roots are the directory the program runs from
(`base_paths_posix.cc`). The vendored `small_ctor` crate runs its constructors on DesktopOS as
on Linux, which is how the Rust tests in `base_unittests` register with gtest.

These choices shape the whole checkout:

- **The build machine is the Mac.** Chromium's GN restricts the build machine only for Android,
  Apple and Fuchsia targets, and every host tool a desktop build runs (GN, Ninja, `mksnapshot`,
  Torque, `protoc`, the Python generators, Node) builds or ships for macOS.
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
| Process launch | `posix_spawn`, with no zygote | macOS's `launch_mac.cc` |
| Mojo transport | The POSIX channel over `AF_UNIX` socket pairs | POSIX |
| Shared memory | Pagesets, in POSIX's pair of descriptors | Fuchsia's VMOs |
| Message pump | epoll, woken through `eventfd` | Linux |
| V8's platform | `platform-desktopos.cc`, over reservations ([v8](../v8/README.md#how-it-is-ported)) | Fuchsia's `platform-fuchsia.cc` |
| V8's sampler | Suspends the thread and reads its registers | Fuchsia |
| PartitionAlloc | POSIX pages, in V8's sandbox through lent reservations | POSIX |
| Windows | A native Ozone platform, under desktop Aura ([chrome](../chrome/README.md#how-it-is-ported)) | Fuchsia's use of desktop Aura |
| Fonts | The OS's font manager, through Skia alone | Fuchsia |
| Crash capture | The OS's [crash reporter](../../DesktopOS/services/crashreporter.md), with children as the browser's helpers | Neither: Fuchsia's is Crashpad's backend over its exception channels |
| Sandbox | None | Proposed: a [restricted launch](../../DesktopOS/library/loader.md#restricted-launch) per process type, as [sandbox/policy/fuchsia](https://chromium.googlesource.com/chromium/src/+/refs/tags/156.0.8078.88/sandbox/policy/fuchsia/) grants each child only the services it may use |

Fuchsia's window and service integration (Flatland, FIDL, its component framework) does not
carry over; Ozone, the compositor and Cap'n Proto services replace them.

### Rust

Chromium builds its Rust with the SDK's toolchain (`rust_sysroot_absolute`), as it would with
its own, apart from these:

- **Crubit.** C++ calls Rust through bindings Crubit's `cc_bindings_from_rs` generates. It links
  rustc's own libraries, so it is built with the compiler that compiles the crates: `ports.py`
  builds it with the SDK's rustc and its `rustc-dev`
  ([For Chromium](../../DesktopOS/toolchain/README.md#for-chromium)) from the checkout's copy,
  `third_party/rust-toolchain-intermediate/crubit` at the revision Chromium builds it from, into
  `build/crubit` (`Port.crubit`), again whenever the SDK's Rust or Crubit changes. Crubit picks
  between rustc's API versions by the compiler's commit date, and a release reports the date it
  was released rather than the date its code is from, so one import is chosen by whether the trait
  is there instead ([patches/src/third_party/rust-toolchain-intermediate/crubit](patches/src/third_party/rust-toolchain-intermediate/crubit)).
  The build finds it through `crubit_root`, which `ports.py` sets, and runs no rustfmt over its
  output, since the SDK has none (`0034`).
- **The standard library** is compiled from the SDK's source with `//build/rust/std/rules`, for
  everything but the build machine's build tools, which take the SDK's prebuilt one, as with
  Chromium's toolchain (`rust_std_from_source`, `0033`). Crubit needs this, since it generates
  bindings to `core`, `alloc` and `std` themselves. The rules are generated from the SDK's
  library, with its libc crate, by [std_rules.py](std_rules.py), which runs Chromium's gnrt as
  `tools/rust/gnrt_stdlib.py` does and names the files under `$rust_sysroot`. Run it after moving
  the SDK's Rust, with the checkout on its `desktopos` branch, and commit what it writes into
  `0033`. It needs gnrt to know DesktopOS (`0032`), and a download of the release's own `rustc`,
  since gnrt asks rustc about every target Chromium knows and the SDK's has LLVM's AArch64 and x86
  backends only.

On 2026-10-26, on aarch64 built against the SDK of DesktopOS `8f2aa3c6`, the 117 tests
`base_unittests '--gtest_filter=*Rust*:*rust*:JSONReaderTest*:*JsonReader*:*JSONParser*'` runs
passed, base's Rust tests and its test of Crubit's bindings (`RustCcBindingsFromRs`) among them.

Every Rust port of this checkout builds this way, V8's `d8` among them, though only Chromium's
code calls Crubit. Updating Chromium means updating Crubit with it (the revision in
`tools/rust/update_rust.py`, in [port.py](port.py)), and Chromium may use Rust features newer
than the SDK's release has.

## Milestones

The port was planned in six milestones on 2026-10-21. Where each stands:

| Milestone | Exit evidence | Where it stands |
|---|---|---|
| 1. The build | A `desktopos` GN toolchain, and `d8` cross-built against the SDK | Done for both architectures; `d8` runs on both ([v8](../v8/README.md#what-was-tried)) |
| 2. Runtime primitives | V8's JIT and WebAssembly; memory protection, aligned reservations, threads, timers, nonblocking streams, child exit and IPC | `d8`'s JIT compiles and runs code on both, WebAssembly traps out-of-bounds loads (through the trap handler on x86_64, by checks in code on aarch64), and mjsunit passes but for the tests [v8](../v8/README.md#what-was-tried) names. Whether the V8 sandbox gets its full reservation has not been checked, and test262 has not been run |
| 3. base and Mojo | `base_unittests` and `mojo_unittests`, with handles passed at launch | Done on both ([results](#results)) |
| 4. The content layer | A page rendered in a native window, with input, resizing and multiple processes; shared buffers released, and crashed children cleaned up | Done on aarch64: pages render and take clicks and keys, the window resizes, each site has a renderer, and closing a tab or killing or crashing a renderer gives its memory back and lets the tab reload ([chrome](../chrome/README.md#results)) |
| 5. A usable browser | `//chrome:chrome` with HTTPS, persistent storage, confined renderers and desktop integration; a profile survives a restart; a compromised child is denied | Builds and runs on both with the optional features off: tabs, windows, menus, settings, history, bookmarks, downloads, local storage and IndexedDB, and a profile that lasts from one boot to the next, whose SQLite databases came through three power cuts intact. The clipboard, file dialogs, opening downloads and links in other programs, and crash reports go through the OS. No sandbox, and not the rest of the integration the [chrome limitations](../chrome/README.md#limitations) name |
| 6. Expand and maintain | Acceleration, media, accessibility, [Electron](#electron-on-top), release updates | Pages play sound through the OS's audio service ([chrome](../chrome/README.md#results)). Viz runs in a GPU process of its own, and composites, rasterizes and draws WebGL on the laptop's GPU through ANGLE's Vulkan backend ([GPU](#4-the-gpu-process-and-acceleration)). The rest not started |

## Next steps

This section is a proposal. The steps are in order; staying current runs beside them.

### 1. What the fundamentals left open

Trying the browser's fundamentals on 2026-10-28 ([chrome results](../chrome/README.md#results))
left these, which come before the rest:

- **A store made just before a power cut.** Twice of three times, an IndexedDB store the browser
  made 45 to 50 seconds before QEMU was quit came back with only LevelDB's `LOG` and `LOCK`, while
  the volume checked sound and stores made earlier kept nearly everything. A shell loop making,
  writing, renaming and removing files in a new directory the same way kept them all, once. What
  differs is that the browser makes the store's files for the storage service and passes their
  descriptors to it; whether the names are lost in the browser's writes or in the file system is
  the question.
- **A kernel panic on aarch64.** Once in two of aarch64's mjsunit runs on 2026-10-29 the kernel
  stopped with a page fault on an unmapped page of its own pool while `d8`s that had aborted were
  ending ([v8](../v8/README.md#mjsunit)). x86_64's panic in the same place on 2026-10-28 was a slab
  allocator race, since fixed; this one has not been seen with a production kernel that prints the
  faulting instruction, which they have since DesktopOS `77c5a506`.
- **Directories between processes.** No directory's descriptor can pass between processes, so the
  sandboxed storage service syncs no directory ([how it is ported](#how-it-is-ported)), and a
  service that is given a directory would have to be given it by path. Confining the processes
  (step 3) may want the OS to pass one as it passes a file, as a new channel on it.

### 2. Desktop integration

The clipboard, file dialogs, opening files and links in other programs and crash reports go
through the OS's services ([chrome](../chrome/README.md#how-it-is-ported)). Taking an intent is
port work alone: the browser would declare `http` and `https` and take the URL it is opened with
([intents](../../DesktopOS/services/open.md#intents)), and a later one would reach the running
browser through the process singleton, so other programs open web pages in it. The rest of what
the browser goes without ([chrome limitations](../chrome/README.md#limitations)) needs the OS
first, then the Ozone platform:

- a clipboard that holds more than 32 KiB, for copied images, and tells a program when another
  writes;
- folder choice and several files in the OS's file dialog, and for a download saved outside the
  downloads folder either a way to give a program the folder of a file it saves or, in the port
  alone, Chromium writing such a download in place rather than beside its final name;
- dead keys and input methods ([keyboard text](../../DesktopOS/services/windows.md#keyboard-text));
- more than one menu or bubble open at a time per window
  ([anchored popups](../../DesktopOS/services/windows.md#anchored-popups));
- drag and drop;
- the output's size, which the window protocol cannot be asked for, so the screen is the window's;
- a status icon, since a bundle provides no services and only services publish
  [bar items](../../DesktopOS/library/bar/README.md);
- notifications to the desktop, and launcher entries and file handlers for installed web apps.

### 3. Confining the processes

Every child runs with the browser's authority. Launch each with a
[restricted launch](../../DesktopOS/library/loader.md#restricted-launch) for its process type,
written as a DesktopOS policy in `sandbox/policy`, as Fuchsia's grants services per type:

- `launch_desktopos.cc` would start children through `base::spawn`, which takes a
  `SpawnRestriction`, since `posix_spawn` cannot ask for one;
- a renderer would keep `jit` for V8 but no network and no `loader`, and see only a
  [file view](../../DesktopOS/services/files.md#file-views) of the bundle and the fonts;
- the network, storage, audio and GPU processes would keep what each uses;
- what a confined renderer still needs from outside would go through the browser, as Chromium
  brokers it on other platforms.

Show it with a deliberately compromised renderer, a debugging change that is not committed: it
cannot open files outside its view, reach the network, start programs, or widen itself through a
service that opens others for it, such as the service registry, a device service or the Open
service.

The OS randomizes where it places programs, libraries and memory, which hardens the same boundary
([address randomization](../../DesktopOS/library/address-randomization.md)). Chromium gets one
random base for as long as any of its processes runs, so its 11.5 MiB of RELRO is relocated once
and shared by all of them rather than copied into each, and a later child process binds nothing.
The desktopos clang driver links it with `-z now`, as the OS's own images are, so its PLT's slots
are read-only once it starts. Phase 4 of the
[large reservations proposal](../../DesktopOS/kernel/memory/large-reservations-proposal.md#phases)
holds the measurements that wait on a running browser: contention for each address space's one
region lock, a lazy `MADV_FREE` and large pages.

### 4. The GPU process and acceleration

Viz draws in the GPU process, into the windows the browser process opens and gives it channels
to, on the GPU through ANGLE's Vulkan backend where it can and in software elsewhere
([chrome](../chrome/README.md#how-it-is-ported)). Chromium's GPU process needs OpenGL ES 3.0,
which ANGLE offers on the laptop's RADV, where WebGL 1 and 2 draw, but not on Venus over UTM's
MoltenVK, which lacks `VK_EXT_provoking_vertex` ([ANGLE's results](../angle/README.md#results)).
Then:

- a Vulkan driver under UTM that ANGLE offers ES 3 on, for trying the GPU without the laptop:
  KosmicKrisp offers it, but UTM's renderer could not make the memory ANGLE maps
  ([chrome](../chrome/README.md#results));
- compositing and rasterization on the GPU, which Viz does over ANGLE for top-level windows and
  popups, presenting through `VK_DESKTOP_window_surface`
  ([buffers drawn on a GPU](../../DesktopOS/services/windows.md#buffers-drawn-on-a-gpu)), and which
  composite and rasterize top-level windows and popups on the laptop
  ([chrome](../chrome/README.md#results)), though translucent popups' clear corners there have
  not been seen yet. The OS offers window
  surfaces only where the compositor composes on the AMD GPU, so under QEMU and UTM Viz goes on
  compositing in software, and tooltips composite in software everywhere, as on every platform;
- Dawn for WebGPU. Chromium builds no Dawn for DesktopOS; the [dawn](../dawn/README.md) port builds
  its Vulkan backend with its end-to-end tests, of which 9,536 of 10,291 passed over Venus under
  UTM on 2026-11-04 and 558 were skipped ([Dawn's results](../dawn/README.md#results)). RADV has
  not been tried. Dawn builds none of its Vulkan external memory or semaphore services for
  DesktopOS, which a GPU process sharing images with the compositor would need.

### 5. Media and the rest

Video playback: FFmpeg decodes VP9, H.264 and AAC, and plays them
([chrome](../chrome/README.md#results)); H.264, HEVC and VP9 decode on the laptop's GPU through
VA-API ([chrome](../chrome/README.md#how-it-is-ported)), and HEVC has sometimes frozen on its first
frame ([results](../chrome/README.md#results)). Capture once the OS records sound and has cameras, with
permission prompts. Then accessibility, printing and PDF (built off now), and the locales other
than American English (118 MB, built but not staged).

### Staying current

Chromium's stable releases carry its security fixes, so the port has to follow them. Moving to a
new release means a new `revision` and Crubit revision in [port.py](port.py), the patches brought
onto it (72, in 12 repositories), the standard library's rules regenerated with
[std_rules.py](std_rules.py), and both architectures built again. A patch that no longer applies
is fixed in the checkout with `./ports.py edit chromium` and written back with
`./ports.py save chromium`. On 2026-11-06 the port moved from 156.0.8078.47 to 156.0.8078.88,
whose Rust and Crubit revisions were unchanged, and every patch applied as it was, so how
`ports.py` stops on one that does not has not been tried. The SDK's Rust may be older than a new
release needs.

Builds set the pace. How long a full build of the browser takes on the 16 GB Mac mini has not been
recorded; measure it on each architecture, and what an SDK export and a release update each
rebuild. The move to 156.0.8078.88 rebuilt `chrome` for aarch64 in 11,410 s (about 3 h 10 min) on
2026-11-06, with other builds running on the machine. In one rebuild after a clean build, ccache missed nearly every compile, for a reason not
found.

Measure, once the browser is in daily use: cold start, resident memory per process, idle
processor time, input and frame latency, and IPC load ([tracing](../../DesktopOS/library/trace.md)).
QEMU runs get 1,024 MB unless `tools/run.py --memory` asks for more; the browser's runs used 4 GB.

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
