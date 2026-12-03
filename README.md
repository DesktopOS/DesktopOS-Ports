# DesktopOS ports

Third-party software built for [DesktopOS](https://github.com/desktopos/DesktopOS) against its SDK and staged as
application bundles. Nothing here is part of the OS. The SDK, the compiler driver and
the bundle layout are described in the OS checkout's
[library/sdk.md](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md) and
[library/loader.md](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#application-bundles).

There is no compatibility promise in either direction: a port is built against the SDK
of the OS build it will run on, and an OS change that breaks a port is fixed here.

| Port | Bundle | Upstream |
|---|---|---|
| [angle](angle/README.md) | `angle_end2end_tests` | [ANGLE](https://chromium.googlesource.com/angle/angle), from chromium's checkout |
| [base_unittests](base_unittests/README.md) | `base_unittests` | [Chromium](https://chromium.googlesource.com/chromium/src.git), from chromium's checkout |
| [chromium](chromium/README.md) | `Chromium` | [Chromium](https://chromium.googlesource.com/chromium/src.git), a [gclient checkout](#gclient-ports) |
| [dawn](dawn/README.md) | `dawn_end2end_tests` | [Dawn](https://dawn.googlesource.com/dawn), from chromium's checkout |
| [doom](doom/README.md) | `Doom` | [DoomGeneric](external/doomgeneric) |
| [eza](eza/README.md) | `eza` | [eza](external/eza) |
| [ffmpeg](ffmpeg/README.md) | `ffmpeg` | [FFmpeg](external/ffmpeg) |
| [ffmpeg-media](ffmpeg-media/README.md) | `FFmpegMedia` | [FFmpeg](external/ffmpeg), as a media extension |
| [fzf](fzf/README.md) | `fzf` | [fzf](external/fzf) |
| [git](git/README.md) | `git` | [Git](external/git) |
| [quake3e](quake3e/README.md) | `Quake3` | [Quake3e](external/quake3e) |
| [v8](v8/README.md) | `d8` | [V8](https://chromium.googlesource.com/v8/v8.git), from chromium's checkout |
| [vnc](vnc/README.md) | `VNC` | [LibVNCServer](external/libvncserver) |

## Layout

```
ports.py
external/<upstream>             one submodule per upstream, never modified
<port>/port.py                  the recipe: how to build and stage the port
<port>/patches/*.patch          changes to upstream, applied to a copy
<port>/patches/<repository>/    a gclient port's changes, per repository of its checkout
<port>/src/                     DesktopOS-specific code, such as Doom's adapter
<port>/icons.json, icons/       the bundle's icon set: its manifest and SVGs
<port>/meson.build              only when upstream's build cannot be used
<port>/README.md                the port: building, running, how it is ported, what is unresolved
crates/<name>-<version>/*.patch changes to crates.io crates, for every Rust port that locks them
modules/<module>@<version>/     changes to Go modules, for every Go port that locks them
build/source/<port>/            the patched copy of upstream
build/<arch>/<port>/            the port's build
build/crates/<port>/            a Rust port's crates, vendored from its Cargo.lock
build/go/modules/               the Go module cache Go ports vendor through
build/go/vendor/<port>/         a Go port's modules, vendored from its go.sum
out/<arch>/<Bundle>/            the staged bundles
work/<port>/                    an upstream checkout being edited
work/crates/<name>-<version>/   a crate being edited
work/modules/<module>@<version>/ a Go module being edited
build/gclient/<port>/           a gclient port's checkout, patched in place
build/gclient/depot_tools/      depot_tools at the revision ports.py pins
```

`build/`, `out/` and `work/` are not tracked.

## Building

```sh
git submodule update --init
./ports.py build doom                      # aarch64
./ports.py build --all --arch all
./ports.py test doom                       # build, then run the port's checks on this machine
```

The SDK comes from `../DesktopOS/out/<arch>/sdk`, which the OS build writes, the same for
both of its modes; `--os` names another checkout, and `--sdk` an SDK directory directly.
Export one in the OS checkout with `ninja -C build/aarch64 sdk`.

Each build first copies the upstream into `build/source/<port>` and applies the patches
with `git apply`, rewriting only files whose contents changed, so an incremental build
recompiles only what a patch or an upstream update reached. Files keep their modes, so a
build's own scripts run. The port's build directory
is configured once with the SDK's cross file. It is configured again when the SDK path
changes, and cleaned when the SDK's libraries or description change, since nothing in a
port's own build tracks the base libraries the driver adds to every link.

`build --all --arch all` is how an OS change that breaks a port is found.

## Installing

Copying a bundle from `out/<arch>` into `/User/Apps` installs it; anywhere else on a
volume it runs by path. For a QEMU run, with the machine stopped:

```sh
./ports.py install doom                    # build, then replace /Apps/Doom in Data.img
./ports.py install doom --entry /Home/Doom/doom1.wad doom1.wad
```

`install` takes the same options as `build`, and writes a data volume image of the OS
build whose SDK it used: by default the production media's,
`../DesktopOS/out/<arch>/production/Data.img`, `--mode test` the test media's, or the one
`--image` names. On that volume, which is `/User`, it removes the bundle's old
copy from `/Apps` and places the new one, keeping everything else; `--entry` adds a file
of the port's own, such as game data. It refuses an image another process has open.
A volume the bundles no longer fit is grown, with room to spare, and the image stays
sparse. It works through the OS checkout's `tools/mkdesktopfs.py --update --grow`, described in its
[services/storage.md](https://github.com/desktopos/DesktopOS/blob/master/services/storage.md#adding-files-from-the-host),
and the OS build regenerates `Data.img`, discarding what was installed, only when the
image's own inputs change.

## Changing upstream

```sh
./ports.py edit doom                       # work/doom: the pinned upstream, the patches as commits
# edit, then commit in work/doom
./ports.py save doom                       # format-patch the commits back into doom/patches
```

`save` refuses uncommitted changes and rewrites the whole patch directory, so reordering,
squashing and dropping commits in `work/<port>` carry over. Delete `work/<port>`
afterwards. Updating an upstream is moving its submodule, then `edit`: `git am` stops on
a patch that no longer applies.

A patch holds its commit's subject, message and diff, without the author, date and place in
the series `git format-patch` puts in its headers, so adding or changing a patch leaves the
others' files as they were; this repository's history records who changed what. `ports.py`
commits patches as its own at a fixed date, so the same patches make the same commits.

## Recipes

`<port>/port.py` defines `UPSTREAM`, the submodule path, or `GCLIENT`, the solution of a
[gclient port](#gclient-ports), `PATCHES`, another port whose patches it applies to the same
upstream, for two ports building it differently (optional; `edit` and `save` refuse such a port
and name the other), `BUNDLE`, the bundle's name,
`USES`, the services the program opens beyond the OS's baseline, of those
[a bundle may use](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#what-a-bundle-may-use) (optional; see
[declared use](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#declared-use)), `JIT`, true for a program
that makes memory executable, as a JIT compiler does (optional; see
[executable memory](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#executable-memory)), `FILES`, the folders it
sees when the desktop opens it, beyond its own data directory, each `"read"` or `"write"`
(optional; see [opened programs](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#opened-programs)), `APPLICATION`, its
[launcher entries](#launcher-entries), `MEDIA`, for a
[media extension](https://github.com/desktopos/DesktopOS/blob/master/library/media/extensions.md), the `reads` and `decodes` lists of its
manifest's `media` section (optional), `ARCHITECTURES`, the
architectures it is built for (optional; every one by default, and `--arch all` and `--all`
skip the others), and `build(port)`. `port`
provides:

- `port.source`, the patched copy of upstream, or a gclient port's solution directory; `port.directory`, the recipe's
  directory; `port.build`, the build directory; `port.architecture`; and `port.sdk`.
- `port.meson(options=..., source=...)` configures `source` (the recipe's directory by
  default) with the SDK's cross file and the given `-D` options, then builds it.
- `port.configure(arguments, source=..., name=...)` runs upstream's configure script, or `source`'s,
  in the build directory with `arguments`, then builds with make (`port.make(targets)`), and returns
  the directory; with `name` it builds in `build/<arch>/<port>-<name>/` instead, so the port's own
  code can then be built with `port.meson`, as ffmpeg-media's is. It is for a
  script that takes a cross compiler on its command line, as FFmpeg's does; `port.tool(name)` gives
  the SDK's `cc`, `c++`, `ar`, `ranlib`, `strip`, `objcopy` and `pkg-config`, and the toolchain's
  `nm`. A new export, new arguments or a changed script start the build over.
- `port.cmake(source, name, options=...)` builds an upstream CMake dependency with
  the SDK toolchain in `build/<arch>/<port>-<name>/` and returns that directory. SDK
  changes clear this dependency build, as they do the port build.
- `port.cargo(manifest=..., features=[...], default_features=True)` builds a cargo package,
  upstream's `Cargo.toml` by default, with the SDK's `desktop-cargo` in `build/<arch>/<port>`,
  and returns the directory its release programs are in. See [Rust ports](#rust-ports).
- `port.go({name: package, ...}, tags=[...], ldflags=[...], cgo=True)` builds each Go program named,
  from the package path given, upstream's module relative, with the SDK's `desktop-go` in
  `build/<arch>/<port>`, and returns that directory. See [Go ports](#go-ports).
  `port.upstream_revision()` is the upstream commit, for a build that records it.
- `port.gn(targets, args={...})` builds a gclient port's GN targets for DesktopOS and returns the
  build directory. See [gclient ports](#gclient-ports).
- `port.stage_gn_tests(tests)` stages test programs a GN build linked as the bundle, the first as
  its program and the others beside it, with what each test's `.runtime_deps` lists: libraries it
  links in `Libraries`, those it loads by path beside it, and data at its path in the build
  directory or the source tree, less the Python test runners and the Rust tests GN runs through
  wrappers.
- `port.stage(program, libraries=[...], shadows=[...], files={...}, links={...})` writes the bundle: `program`, a
  path in the build directory, named after the bundle, each library in its
  `Libraries` under its soname, a `Manifest.json` declaring `USES`, `JIT`, `FILES`, `APPLICATION`
  and `MEDIA` when any is given, and `Icons.icons` when the port has an `icons.json`. A library whose soname the SDK exports would replace the
  system's copy for the whole process, so staging refuses it unless `shadows` names it.
  `files` maps bundle-relative paths to source files for data, license notices or other
  programs, copied with their modes, and `links` maps bundle-relative paths to symbolic link
  targets, relative to the link and inside the bundle. A bundle with links runs only from a
  volume that holds them, which FAT does not.

Upstream's build system comes first. A Meson or CMake project configures with the SDK's
cross or toolchain file unchanged, and autotools or a plain Makefile takes
`CC=desktop-cc`. A recipe writes its own `meson.build` only when upstream's build cannot
be driven that way, as DoomGeneric's cannot. `ports.py` wraps Meson builds, CMake dependency
builds, cargo builds, Go builds and GN builds.

## Rust ports

A Rust port builds with cargo, through the SDK's `desktop-cargo`
([sdk.md](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md#rust)), from the lock file upstream ships, and offline:

- **Vendoring.** `port.cargo` vendors the crates the port's `Cargo.lock` names into
  `build/crates/<port>`, fetching them through cargo's registry cache the first time, which is the
  one step that needs the network. It does so again when the lock file, a crate patch or the SDK's
  libc changes, and a new vendoring or SDK export starts the port's build over, since cargo takes a
  vendored crate never to change.
- **libc.** Each vendored release of libc is replaced with the SDK's, which has DesktopOS's module,
  keeping the release's version and checksum so the build still keeps to the lock file.
- **Crate patches.** `crates/<name>-<version>/*.patch` changes a crates.io crate for every port
  whose lock file names that release. Most only add `desktopos` to a list of operating systems.
  To change one, or make one for a release no patch covers yet:

  ```sh
  ./ports.py crate-edit rustix-1.1.3     # work/crates/rustix-1.1.3: the release, the patches as commits
  # edit, then commit in work/crates/rustix-1.1.3
  ./ports.py crate-save rustix-1.1.3     # format-patch the commits back into crates/rustix-1.1.3
  ```

  `crate-edit` copies the release from cargo's registry cache, where vendoring a port that locks it
  puts it. Delete `work/crates/<name>-<version>` afterwards.

| Crate | Change |
|---|---|
| [chrono-0.4.43](crates/chrono-0.4.43) | Local time from the C library's `localtime_r`, which follows the system's zone; there is no `/etc/localtime` |
| [errno-0.3.14](crates/errno-0.3.14) | errno is `__errno_location()` |
| [rustix-1.1.3](crates/rustix-1.1.3) | ioctl requests are `unsigned long`; no terminal exclusive mode |
| [uzers-0.12.2](crates/uzers-0.12.2) | The Linux fields of `passwd` and `group` |

## Go ports

A Go port builds with the SDK's `desktop-go` ([sdk.md](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md#go)), with
cgo, from the `go.sum` upstream ships, and offline:

- **Vendoring.** `port.go` vendors the modules the port's `go.sum` locks into
  `build/go/vendor/<port>` with `go mod vendor`, fetching them through the module cache in
  `build/go/modules` the first time, which is the one step that needs the network. It does so again
  when `go.mod`, `go.sum`, a module patch or the SDK's `golang.org/x/sys` changes, copies the
  vendored tree into the source copy's `vendor`, and builds with `-mod=vendor`. A new export starts
  the port's build over, since Go's build cache does not track the SDK's libraries and headers.
- **golang.org/x/sys.** Each package of a vendored `golang.org/x/sys` that the SDK's
  `share/go/x-sys` has is replaced with the SDK's, which has DesktopOS's files, keeping the version
  `vendor/modules.txt` names. A port that locks a newer release than the SDK carries is refused: the
  OS's `external/go-sys` moves forward instead
  ([golang.org/x/sys](https://github.com/desktopos/DesktopOS/blob/master/toolchain/README.md#golangorgxsys)).
- **Module patches.** `modules/<module>@<version>/*.patch` changes a Go module for every port
  whose `go.sum` locks that release. Most only add `desktopos` to a list of operating systems. A
  patch changes only what `go mod vendor` copies, so no tests. To change one, or make one for a
  release no patch covers yet:

  ```sh
  ./ports.py module-edit golang.org/x/term@v0.34.0   # work/modules/golang.org/x/term@v0.34.0
  # edit, then commit in work/modules/golang.org/x/term@v0.34.0
  ./ports.py module-save golang.org/x/term@v0.34.0   # format-patch them into modules/golang.org/x/term@v0.34.0
  ```

  `module-edit` copies the release from `build/go/modules`, where vendoring a port that locks it
  puts it. Delete `work/modules/<module>@<version>` afterwards.

| Module | Change |
|---|---|
| [github.com/mattn/go-isatty@v0.0.24](modules/github.com/mattn/go-isatty@v0.0.24) | A terminal is what answers `TIOCGWINSZ`, as on Linux |
| [golang.org/x/term@v0.34.0](modules/golang.org/x/term@v0.34.0) | Terminal modes through `TCGETS` and `TCSETS`, as on Linux |

## gclient ports

Chromium and V8 are checked out with gclient, which fetches a solution and the repositories its
`DEPS` pins, and built with GN, so a port of either names a gclient solution instead of a
submodule. [chromium](chromium/port.py) has the one checkout and builds the browser, and
[base_unittests](base_unittests/port.py), [v8](v8/port.py), [angle](angle/port.py) and
[dawn](dawn/port.py) build from it.

- **The checkout.** `GCLIENT` in the recipe is the solution: `name`, `url`, the `revision` to pin,
  and optional `custom_deps` and `custom_vars`. `ports.py` writes it as `build/gclient/<port>/.gclient`
  and syncs it with `gclient sync --no-history --shallow`, gclient's counterpart of the depth-one
  submodules, again only when the solution changes.
- **Leaving dependencies out.** `custom_deps` set to `None` leaves out a git dependency, but
  gclient still fetches CIPD packages and Cloud Storage objects. So a solution may also name
  `exclude`, `fnmatch` patterns of `DEPS` entries to leave out of every kind, and `hooks`, the
  only hooks of `DEPS` to run. `ports.py` then syncs from `ports.DEPS`, the solution's `DEPS`
  at its revision without them, written beside it and ignored by git; a pattern that matches
  nothing is an error. A dependency left out that is already on disk is deleted, leaving an empty
  directory where the solution's repository tracks one.
- **Fetching what DEPS fetches for other systems.** `fetch` names `DEPS` entries to fetch whatever
  their `condition`, such as one `DEPS` fetches only for Linux; `custom_deps` keeps the condition.
  A name `DEPS` does not have is an error.
- **Sharing a checkout.** `CHECKOUT = "<port>"` in a recipe builds from another port's
  checkout and patches instead of its own, as [base_unittests](base_unittests/port.py),
  [v8](v8/port.py), [angle](angle/port.py) and [dawn](dawn/port.py) do from chromium's.
  gclient and the build scripts come from depot_tools, which `ports.py` clones without history
  into `build/gclient/depot_tools` at `DEPOT_TOOLS_REVISION` and runs with self-updating and
  metrics off.
- **Patches, in place.** A Chromium checkout is tens of gigabytes, too much to copy for every
  build as other ports' upstreams are. So `<port>/patches/<repository>/*.patch` are applied in the
  checkout itself, as commits on a `desktopos` branch of each repository they change, starting
  from the revision gclient checked out, which is tagged `ports-upstream` (again when the solution
  moves to another revision). They are applied again only when a patch changes, and never over
  uncommitted changes or commits that have not been saved. The commits are made from git's objects with a scratch index, as `git am` would make
  them, and the repository then moves from its commits to the new ones, so git rewrites only the
  files whose contents differ and the build recompiles only what changed.
- **Editing.** The checkout is where a gclient port is edited, since its build is the one to test
  with:

  ```sh
  ./ports.py edit chromium --repository src/third_party/perfetto   # also put Perfetto on its desktopos branch
  # edit, commit in build/gclient/chromium/<repository>, build
  ./ports.py save chromium                                         # format-patch every repository back
  ```

  `edit` puts each repository that already has patches, and each one `--repository` names, on
  its `desktopos` branch. `save` writes every such repository's commits back and records them
  as applied, so the next build leaves them alone.
- **Building.** `port.gn(targets, args, labels)` builds in the checkout's `out/<port>-<arch>`,
  since GN keeps a build directory inside the tree its paths are relative to. `labels`, when
  given, are the only targets GN loads, with what they depend on, in place of everything the
  tree's root `BUILD.gn` names, much of which does not build for DesktopOS yet: `ports.py` writes
  a group of them in the build directory and points `gn gen --root-target` at it. It writes
  `args.gn` with `target_os = "desktopos"`, the SDK, the SDK's toolchain, and the toolchain's
  Rust, bindgen and libclang, then the recipe's own arguments, and runs `gn gen` when they change
  and the checkout's own Ninja, with one compile per 2 GiB of memory past 4 GiB (no more than
  there are processors). Depfiles name the sysroot's headers too (`system_headers_in_deps`), so
  a new SDK export recompiles only what reads a header it changed; nothing names the SDK's
  libraries, so the export also removes what the `desktopos` toolchain linked, for Ninja to link
  again. The SDK is recorded before the build runs, so a build that stops partway carries on
  from where it got to. With ccache
  installed, every compile goes through it (`cc_wrapper`), with the cache in `build/ccache`,
  shared by every gclient port, build directory and architecture. Clang modules, which ccache cannot cache, are off
  for the build machine's tools then, as are precompiled headers, which Chromium turns off itself.
  The `desktopos` toolchain
  the patches add to Chromium's `build/` compiles and links with the SDK's clang against the SDK
  as sysroot, while the host tools, such as V8's snapshot generator, build with the checkout's own
  clang as in any Mac build, and so need Xcode itself, not only its Command Line Tools: `gn gen`
  runs `xcodebuild -version`. Rust, for both, is the SDK's rustc, which Chromium's rules run with
  `RUSTC_BOOTSTRAP=1`; the host tools take its prebuilt standard library, and DesktopOS programs
  one compiled from its source ([Rust](chromium/README.md#rust)). bindgen and libclang come from
  `tools/toolchain.py bindgen` in the OS checkout
  ([toolchain](https://github.com/desktopos/DesktopOS/blob/master/toolchain/README.md#bindgen)).

## Launcher entries

The desktop's launcher lists a bundle only through the `application` section of its
`Manifest.json` ([launcher.md](https://github.com/desktopos/DesktopOS/blob/master/apps/shell/launcher.md#application-entries)),
and draws each row, and the caption of each of the program's windows, with an icon from
the bundle's own `Icons.icons`. A port gives both:

- `APPLICATION` in `port.py` is that section, such as
  `{"launch": [{"name": "Doom", "keywords": ["game"], "icon": "doom"}]}`. Every recipe
  declares it; one whose program the launcher should not list declares `None`. It may
  also say `"instances": "single"`, for a program that runs once, whose running instance
  the OS's Open service gives each later opening
  ([open.md](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#single-instances)), and `"opens"`, the file
  types and URL schemes it opens ([open.md](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#handlers)). Staging
  fails when it is missing, malformed, or names an icon `icons.json` does not hold. The
  OS's parser is stricter (lengths, counts, control characters), and a bundle it rejects
  still runs but is not listed, with the reason in the log.
- `icons.json` beside it, with the SVGs in `icons/`, is an icon set manifest in the
  format of the OS's [icons/README.md](https://github.com/desktopos/DesktopOS/blob/master/icons/README.md#manifest), compiled
  at staging with the SDK's `share/mkicons.py`
  ([sdk.md](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md#bundle-icons)). Draw on a 16-unit `viewBox`, the
  size the launcher draws, in the classic colors of the system's own app icons in
  `../DesktopOS/icons/apps`, outlined or on a dark ground so it holds on a light face or
  a dark one.

## License

This repository's own files are under the MIT License, but a patch is under the license of the
code it changes; [LICENSE](LICENSE) has the details. Each upstream is under its own license, and
the bundle built from it carries that license's text.
