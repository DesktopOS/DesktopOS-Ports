# DesktopOS ports

Third-party software built for [DesktopOS](https://github.com/desktopos/DesktopOS) against its SDK
and staged as application bundles. None of it is part of the OS. The SDK, the compiler driver and
the bundle layout are described in the OS repository's
[library/sdk.md](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md) and
[library/loader.md](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#application-bundles).

There is no compatibility promise in either direction. A port is built against the SDK of the OS
build it will run on, and when an OS change breaks a port, the port is fixed here.

| Port | Bundle | Upstream |
|---|---|---|
| [angle](angle/README.md) | `angle_end2end_tests` | [ANGLE](https://chromium.googlesource.com/angle/angle), from chromium's checkout |
| [base_unittests](base_unittests/README.md) | `base_unittests` | [Chromium](https://chromium.googlesource.com/chromium/src.git), from chromium's checkout |
| [chromium](chromium/README.md) | `Chromium` | [Chromium](https://chromium.googlesource.com/chromium/src.git), a [gclient checkout](#gclient-ports) |
| [claude](claude/README.md) | `Claude` | None, [Claude Code](https://code.claude.com/docs) as a [Linux tool](#linux-tools) |
| [dawn](dawn/README.md) | `dawn_end2end_tests` | [Dawn](https://dawn.googlesource.com/dawn), from chromium's checkout |
| [docker](docker/README.md) | `docker` | [Docker CLI](external/docker-cli) |
| [doom](doom/README.md) | `Doom` | [DoomGeneric](external/doomgeneric) |
| [eza](eza/README.md) | `eza` | [eza](external/eza) |
| [ffmpeg](ffmpeg/README.md) | `ffmpeg` | [FFmpeg](external/ffmpeg) |
| [ffmpeg-media](ffmpeg-media/README.md) | `FFmpegMedia` | [FFmpeg](external/ffmpeg), as a media extension |
| [fzf](fzf/README.md) | `fzf` | [fzf](external/fzf) |
| [git](git/README.md) | `git` | [Git](external/git) |
| [glib](glib/README.md) | None, a library other ports link | [GLib](https://gitlab.gnome.org/GNOME/glib), a release archive |
| [libtpms](libtpms/README.md) | None, a library other ports link | [libtpms](external/libtpms) |
| [linux](linux/README.md) | `Linux` | [Linux](https://kernel.org), a release archive, and [Alpine Linux](https://alpinelinux.org)'s root file system |
| [linux-media-driver](linux-media-driver/README.md) | `LinuxMediaDriver` | [Intel's media driver](https://github.com/intel/media-driver), a release archive, for Linux |
| [linux-mesa](linux-mesa/README.md) | `LinuxMesa` | [Mesa](https://mesa3d.org), a release archive, for Linux |
| [linux-windows](linux-windows/README.md) | `LinuxWindows` | [wlroots](https://gitlab.freedesktop.org/wlroots/wlroots), a release archive, and [Debian](https://www.debian.org)'s packages, for Linux |
| [qemu](qemu/README.md) | `qemu` | [QEMU](https://www.qemu.org), a release archive |
| [quake3e](quake3e/README.md) | `Quake3` | [Quake3e](external/quake3e) |
| [swtpm](swtpm/README.md) | `swtpm` | [swtpm](external/swtpm) |
| [tailscale](tailscale/README.md) | `tailscale` | [Tailscale](external/tailscale) |
| [v8](v8/README.md) | `d8` | [V8](https://chromium.googlesource.com/v8/v8.git), from chromium's checkout |
| [vnc](vnc/README.md) | `VNC` | [LibVNCServer](external/libvncserver) |

## Layout

What the repository tracks:

```
ports.py
external/<upstream>              one submodule per upstream, never modified
<port>/port.py                   the recipe: how to build and stage the port
<port>/patches/*.patch           changes to upstream, applied to a copy
<port>/patches/<repository>/     a gclient port's changes, per repository of its checkout
<port>/src/                      DesktopOS-specific code, such as Doom's adapter
<port>/icons.json, icons/        the bundle's icon set: its manifest and SVGs
<port>/meson.build               only when upstream's build cannot be used
<port>/README.md                 the port: building, running, how it is ported, what is unresolved
crates/<name>-<version>/*.patch  changes to crates.io crates, for every Rust port that locks them
modules/<module>@<version>/      changes to Go modules, for every Go port that locks them
.githooks/pre-push               the check of what a push publishes (see Pushing)
```

What `ports.py` makes, which is not tracked:

```
build/source/<port>/             the patched copy of upstream
build/<arch>/<port>/             the port's build
build/crates/<port>/             a Rust port's crates, vendored from its Cargo.lock
build/go/modules/                the Go module cache Go ports vendor through
build/go/vendor/<port>/          a Go port's modules, vendored from its go.sum
build/gclient/<port>/            a gclient port's checkout, patched in place
build/gclient/depot_tools/       depot_tools at the revision ports.py pins
build/ccache/                    the compiler cache, with its settings in ccache.conf
out/<arch>/<Bundle>/             the staged bundles
work/<port>/                     an upstream checkout being edited
work/crates/<name>-<version>/    a crate being edited
work/modules/<module>@<version>/ a Go module being edited
```

## Building

The ports build on the machines [the OS builds
on](https://github.com/desktopos/DesktopOS#build-it), a Mac or an x86_64 Linux PC, with what its build
uses installed, and a few of them use more. On a Mac:

```sh
brew install bison make gnu-sed erofs-utils e2fsprogs
```

On Ubuntu:

```sh
sudo apt install bison flex bc erofs-utils e2fsprogs
```

Then:

```sh
git submodule update --init
./ports.py build doom                      # for the build machine's own architecture
./ports.py build --all --arch all
./ports.py test doom                       # build, then run the port's checks on this machine
```

Ports build against the SDK in `../DesktopOS/out/<arch>/sdk`. Export it from the OS checkout with
`ninja -C build/aarch64 sdk`; one SDK serves both of the OS build's modes. `--os` names another OS
checkout, and `--sdk` names an SDK directory directly.

`ports.py` names this checkout as the SDK's source root, so what the SDK's drivers compile names
the port's files relative to it, and a bundle names no directory of the machine that built it
([file names](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md#file-names)). A
Meson build's prefix is `/User/Apps/<Bundle>`, where the bundle is installed.

Each build copies the upstream into `build/source/<port>` and applies the port's patches with
`git apply`. Only files whose contents changed are rewritten, so an incremental build recompiles
just what a patch or an upstream update reached. Files keep their modes, so upstream's build
scripts still run.

The port's build directory is configured once, with the SDK's cross file. It is configured again
when the SDK path changes, and cleaned when the SDK's libraries, programs or description change,
because nothing in a port's own build tracks the base libraries the compiler driver adds to every
link or the flags it adds to every compile.

After an OS change, `./ports.py build --all --arch all` finds the ports it broke.

### The compiler cache

With ccache installed, every port's C and C++ compiles go through it, so building again what was built
before, as after `build/<arch>/<port>` is deleted or an SDK export that changed nothing the port reads,
takes a fraction of the time. The ports, their build directories and both architectures share one cache,
`build/ccache`. `ports.py` sizes it when it makes it, at a tenth of the disk but no less than 80 GB and
no more than 400 GB; change `max_size` in `build/ccache/ccache.conf` for another size.

## Installing

To install a bundle, copy it from `out/<arch>` into `/User/Apps`. A bundle anywhere else on a
volume runs by its path. In Terminal an installed bundle's programs run by name: before every
prompt, the system's
[zshrc](https://github.com/desktopos/DesktopOS/blob/master/ports/zsh/README.md#persistent-state)
puts each bundle's folder on the path, after the system's own programs. A running system can fetch
a [released](#releases) bundle itself. For a QEMU machine, `install` puts the bundle in the data
volume image.
Stop the machine first:

```sh
./ports.py install doom                    # build, then replace /Apps/Doom in Data.img
./ports.py install doom --entry /Home/Doom/doom1.wad doom1.wad
```

`install` takes the same options as `build`. It writes a data volume image of the OS build whose
SDK it used. By default that is the production media's,
`../DesktopOS/out/<arch>/production/Data.img`; `--mode test` picks the test media's, and `--image`
names any other. The image is the machine's `/User` volume. `install` replaces the bundle's old
copy in `/Apps` and keeps everything else, and `--entry` adds a file of the port's own, such as
game data. It refuses an image another process has open. When the bundles no longer fit, or leave
less free than the ports' `ROOM` adds up to, it grows the volume with room to spare, and the image
stays sparse.

`install` works through the OS checkout's `tools/mkdesktopfs.py --update --grow`
([services/storage.md](https://github.com/desktopos/DesktopOS/blob/master/services/storage.md#adding-files-from-the-host)).
The OS build makes `Data.img` again only when the image's own inputs change, and that discards
what was installed.

## Releases

A release is a set of bundles built for one OS release, because a bundle runs only on the OS build
whose SDK it was built against. It is named for that OS release, such as `2026.12.07`, and a later
set for the same OS release adds a count, `2026.12.07-2`. Its files are on this repository's
[releases page](https://github.com/DesktopOS/DesktopOS-Ports/releases):

| File | Contents |
|---|---|
| `<Bundle>-<OS release>-<arch>.tar.gz` | One bundle, as the folder `<Bundle>` |
| `DesktopOS-Ports-<OS release>-source.tar.gz` | This repository at the release's commit, with every upstream that is a submodule. A gclient port's upstream is not in it, nor one that is an archive; its recipe names the revision or the archive |
| `index.json` | The OS release, the commits of the SDK and of this repository, and each bundle's port, upstream revision or archive, files, sizes and SHA-256 digests |
| `SHA256SUMS` | The digests of the other files, for `shasum -a 256 -c` |

On DesktopOS, one line in Terminal installs a bundle of the running release, here Doom:

```sh
curl -L https://github.com/DesktopOS/DesktopOS-Ports/releases/download/$(uname -r)/Doom-$(uname -r)-$(uname -m).tar.gz | tar -xz -C /User/Apps
```

`uname -r` prints the OS release and `uname -m` the architecture. An application is in the
launcher at once, and a command runs by name from the next prompt. Remove a bundle's folder before
unpacking a newer copy over it.

The `Linux` and `qemu` bundles hold programs under the GPL whose source is not in the source archive.
`Licenses/Source.txt` in each says where each one's is, and it and the release's notes offer a copy to
anyone who asks for three years, which takes keeping one ([linux](linux/README.md#source)).

`./ports.py release` makes a release's files:

```sh
./ports.py release                         # out/release/<OS release>/ and out/release/<OS release>.md
./ports.py release --name 2026.12.07-2     # a later set for the same OS release
./ports.py release --trial --staged        # package what is in out/, whatever it was built against
```

It reads the OS release from the two SDKs' `share/desktop-sdk.json`, and refuses SDKs that are not
both exported from one release's commit, as the OS's `tools/release.py` exports them
([releases](https://github.com/desktopos/DesktopOS/blob/master/building.md#releases)), and a
checkout with anything uncommitted. Then it

1. builds every port for both architectures, except those whose recipe sets `RELEASE = False`;
2. runs the OS's `tools/releasecheck.py` over the bundles, which refuses a secret or anything that
   names the machine that built them;
3. writes the files above, and the release's notes beside their directory. An archive's entries are
   in name order, owned by nobody in particular and dated the checkout's commit, so the same bundle
   packs to the same bytes;
4. prints the commands that tag the commit and publish the files as a draft. It runs none of them.

`--trial` skips the requirements on the SDKs and the checkout, for trying the packaging, and with
it `--staged` skips the builds.

## Changing upstream

```sh
./ports.py edit doom                       # work/doom: the pinned upstream, the patches as commits
# edit, then commit in work/doom
./ports.py save doom                       # format-patch the commits back into doom/patches
```

`save` refuses uncommitted changes. It rewrites the whole patch directory, so reordering,
squashing and dropping commits in `work/<port>` all carry over. Delete `work/<port>` afterwards.

To update an upstream, move its submodule and then run `edit`. `git am` stops on the first patch
that no longer applies.

A patch file holds its commit's subject, message and diff. The author, the date and the place in
the series that `git format-patch` puts in its headers are left out, so adding or changing one
patch leaves the other files as they were. This repository's history records who changed what.
`ports.py` commits patches under its own name at a fixed date, so the same patches always make the
same commits.

## Recipes

`<port>/port.py` defines these names, and a `build(port)` function that builds and stages the
port:

| Name | Required | Meaning |
|---|---|---|
| `UPSTREAM` | Yes, unless the port is a [gclient port](#gclient-ports) or a [Linux tool](#linux-tools), or names an `ARCHIVE` | The upstream's submodule path |
| `ARCHIVE` | No | An upstream that is a release archive rather than a submodule: its `url` and `sha256`. It is downloaded once to `build/downloads` and unpacked; `edit` makes its work tree a repository of the archive's files |
| `CASE_SENSITIVE` | No | True for an upstream with files whose names differ only in case. On a Mac its source, build and work tree are then on a case-sensitive disk image, `build/case-sensitive.sparseimage`, which `ports.py` makes and attaches at `/Volumes/DesktopOS-Ports` |
| `GCLIENT`, `CHECKOUT` | For a gclient port | The gclient solution, or the port whose checkout this one builds from |
| `BUNDLE` | Yes | The bundle's name, or `None` for a port that builds a library for others. Such a port stages nothing, and `install` and [releases](#releases) leave it out |
| `APPLICATION` | Yes | The bundle's [launcher entries](#launcher-entries), or `None` |
| `NAME` | No | What the desktop calls the program where its first launcher entry's name is not that, or it has none: its manifest's [`application` name](https://github.com/desktopos/DesktopOS/blob/master/apps/shell/launcher.md#application-entries) |
| `PATCHES` | No | Another port whose patches this one applies to the same upstream, for two ports that build it differently. `edit` and `save` refuse such a port and name the other |
| `USES` | No | The services the program opens beyond the OS's baseline, out of those [a bundle may use](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#what-a-bundle-may-use). See [declared use](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#declared-use) |
| `JIT` | No | True for a program that makes memory executable, as a JIT compiler does. See [executable memory](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#executable-memory) |
| `FILES` | No | The folders the program sees when the desktop opens it, beyond its own data directory, each `"read"` or `"write"`. See [opened programs](https://github.com/desktopos/DesktopOS/blob/master/library/loader.md#opened-programs) |
| `MEDIA` | No | For a [media extension](https://github.com/desktopos/DesktopOS/blob/master/library/media/extensions.md), the `reads` and `decodes` lists of its manifest's `media` section |
| `TUNNEL` | No | For a [tunnel provider](https://github.com/desktopos/DesktopOS/blob/master/services/network.md#providers), the arguments the system starts it with, a list that may be empty. `USES` then has `network:tunnel` |
| `LINUX` | For a [Linux tool](#linux-tools) | Its manifest's `linux` section |
| `ARCHITECTURES` | No | The architectures the port is built for. The default is all of them, and `--arch all` and `--all` skip a port on the others |
| `RELEASE` | No | False for a port no [release](#releases) holds, such as a test program |
| `ROOM` | No | Bytes `install` leaves free on the data volume, for what the program writes there |

The `port` passed to `build` provides:

- `port.source` is the patched copy of upstream, or a gclient port's solution directory.
  `port.directory` is the recipe's directory and `port.build` the build directory.
  `port.architecture` and `port.sdk` are the architecture and the SDK being built for.
- `port.meson(options=..., source=...)` configures `source` (the recipe's directory by default)
  with the SDK's cross file and the given `-D` options, then builds it.
- `port.archive(name, {"url": ..., "sha256": ...})` unpacks a release archive the port builds beside
  its upstream, such as a library's, in `build/upstream/<port>-<name>`, and returns that directory.
- `port.library(source, name, options=..., uses=[...])` builds a library the SDK does not have with
  its own Meson build, statically, and installs it in `port.prefix`, `build/<arch>/<port>-prefix`,
  which it returns. What the port builds after finds it there with pkg-config. `uses` are the
  prefixes of other ports whose libraries it needs. A new SDK export or new options start the build
  over.
- `port.configure(arguments, source=..., name=..., environment=...)` runs upstream's configure
  script, or `source`'s, in the build directory with `arguments`, builds with make, and returns the
  directory. It is for a script that takes a cross compiler on its command line, as FFmpeg's does. With
  `name` it builds in `build/<arch>/<port>-<name>/`, so the port's own code can then be built with
  `port.meson`, as ffmpeg-media's is. `environment` is added to what the script runs in. A new SDK
  export, new arguments or a changed script start the build over. `port.make(targets)` runs make
  again for the targets named.
- `port.tool(name)` gives the SDK's `cc`, `c++`, `ar`, `ranlib`, `nm`, `strip`, `objcopy` and
  `pkg-config`. `port.configure` and `port.make` run with the SDK's `bin` first on `PATH`, so a
  build that records its configuration, as FFmpeg's does, can be given each tool's name alone.
- `port.cmake(source, name, options=...)` builds an upstream CMake dependency with the SDK
  toolchain in `build/<arch>/<port>-<name>/` and returns that directory. An SDK change clears this
  build, as it does the port's.
- `port.cargo(manifest=..., features=[...], default_features=True)` builds a cargo package,
  upstream's `Cargo.toml` by default, with the SDK's `desktop-cargo` in `build/<arch>/<port>`,
  and returns the directory its release programs are in. See [Rust ports](#rust-ports).
- `port.go({name: package, ...}, tags=[...], ldflags=[...], cgo=True)` builds each Go program
  named, from the package path given relative to upstream's module, with the SDK's `desktop-go`
  in `build/<arch>/<port>`, and returns that directory. See [Go ports](#go-ports).
- `port.upstream_revision()` is the upstream commit, for a build that records it, or an
  `ARCHIVE`'s SHA-256.
- `port.download(url, sha256)` fetches a file the build needs besides its upstream to
  `build/downloads`, once, and fails if its SHA-256 is not the one given.
- `port.other(name)` builds another port for the same architecture, once, and returns it as a `port`,
  whose `bundle` and `build` directories then hold what it made, for a port that builds against
  another or holds what it builds.
- `port.license_notices(title, root, sources)` returns the text of the notices the source files carry,
  each once with the files it is in, for an upstream with no one license file.
- `port.gn(targets, args={...}, labels=[...])` builds a gclient port's GN targets for DesktopOS
  and returns the build directory. See [gclient ports](#gclient-ports).
- `port.stage_gn_tests(tests)` stages test programs a GN build linked as the bundle. The first is
  the bundle's program and the others go beside it. With each goes what its `.runtime_deps` lists:
  libraries it links in `Libraries`, libraries it loads by path beside it, and data at its path in
  the build directory or the source tree. The Python test runners, and the Rust tests GN runs
  through wrappers, are left out.
- `port.stage(program, libraries=[...], shadows=[...], files={...}, links={...})` writes the
  bundle:
  - `program`, a path in the build directory, is copied in under the bundle's name. It is `None`
    for a bundle of files another program reads, which has no manifest, and for a
    [Linux tool](#linux-tools).
  - Each library goes in `Libraries` under its soname. A library whose soname the SDK exports
    would replace the system's copy for the whole process, so staging refuses it unless `shadows`
    names it.
  - `Manifest.json` is written when the recipe gives any of `USES`, `JIT`, `FILES`, `APPLICATION`,
    `MEDIA`, `TUNNEL` and `LINUX`, and `Icons.icons` when the port has an `icons.json`.
  - `files` maps bundle-relative paths to source files, for data, license notices or other
    programs. They are copied with their modes.
  - `links` maps bundle-relative paths to symbolic link targets, each relative to the link and
    inside the bundle. A bundle with links runs only from a volume that holds them, which FAT
    does not.

Use upstream's build system where possible. A Meson or CMake project configures with the SDK's
cross or toolchain file unchanged, and autotools or a plain Makefile takes `CC=desktop-cc`. A
recipe writes its own `meson.build` only when upstream's build cannot be driven that way, as
DoomGeneric's cannot. `ports.py` wraps Meson builds, CMake dependency builds, cargo builds, Go
builds and GN builds.

## Rust ports

A Rust port builds with cargo, through the SDK's `desktop-cargo`
([sdk.md](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md#rust)), from the lock
file upstream ships, and offline:

- **Vendoring.** `port.cargo` vendors the crates the port's `Cargo.lock` names into
  `build/crates/<port>`. The first time, it fetches them through cargo's registry cache, which is
  the one step that needs the network. It vendors again when the lock file, a crate patch or the
  SDK's libc changes. A new vendoring or a new SDK export starts the port's build over, because
  cargo assumes a vendored crate never changes.
- **libc.** Each vendored release of libc is replaced with the SDK's, which has DesktopOS's
  module. The replacement keeps the release's version and checksum, so the build still keeps to
  the lock file.
- **Crate patches.** `crates/<name>-<version>/*.patch` changes a crates.io crate for every port
  whose lock file names that release. Most only add `desktopos` to a list of operating systems.
  To change one, or make one for a release no patch covers yet:

  ```sh
  ./ports.py crate-edit rustix-1.1.3     # work/crates/rustix-1.1.3: the release, the patches as commits
  # edit, then commit in work/crates/rustix-1.1.3
  ./ports.py crate-save rustix-1.1.3     # format-patch the commits back into crates/rustix-1.1.3
  ```

  `crate-edit` copies the release from cargo's registry cache, where vendoring a port that locks
  it puts it. Delete `work/crates/<name>-<version>` afterwards.

| Crate | Change |
|---|---|
| [chrono-0.4.43](crates/chrono-0.4.43) | Local time from the C library's `localtime_r`, which follows the system's zone; there is no `/etc/localtime` |
| [errno-0.3.14](crates/errno-0.3.14) | errno is `__errno_location()` |
| [rustix-1.1.3](crates/rustix-1.1.3) | ioctl requests are `unsigned long`; no terminal exclusive mode |
| [uzers-0.12.2](crates/uzers-0.12.2) | The Linux fields of `passwd` and `group` |

## Go ports

A Go port builds with the SDK's `desktop-go`
([sdk.md](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md#go)), with cgo, from
the `go.sum` upstream ships, and offline:

- **Vendoring.** `port.go` vendors the modules the port's `go.sum` locks into
  `build/go/vendor/<port>` with `go mod vendor`. The first time, it fetches them through the
  module cache in `build/go/modules`, which is the one step that needs the network. It vendors
  again when `go.mod`, `go.sum`, a module patch or the SDK's `golang.org/x/sys` changes. It then
  copies the vendored tree into the source copy's `vendor` and builds with `-mod=vendor`. A new
  SDK export starts the port's build over, because Go's build cache does not track the SDK's
  libraries and headers.
- **golang.org/x/sys.** Each package of a vendored `golang.org/x/sys` that the SDK's
  `share/go/x-sys` has is replaced with the SDK's, which has DesktopOS's files. The version
  `vendor/modules.txt` names is kept. A port that locks a newer release than the SDK carries is
  refused, and the OS's `external/go-sys` moves forward instead
  ([golang.org/x/sys](https://github.com/desktopos/DesktopOS/blob/master/toolchain/README.md#golangorgxsys)).
- **Module patches.** `modules/<module>@<version>/*.patch` changes a Go module for every port
  whose `go.sum` locks that release. Most only add `desktopos` to a list of operating systems. A
  patch changes only what `go mod vendor` copies, so it cannot change tests. To change one, or
  make one for a release no patch covers yet:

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
| [github.com/moby/sys/signal@v0.7.1](modules/github.com/moby/sys/signal@v0.7.1) | DesktopOS's signals by name, numbered as Linux's are |
| [github.com/moby/sys/user@v0.5.1](modules/github.com/moby/sys/user@v0.5.1) | Users and groups looked up in `/etc/passwd` and `/etc/group`, as on other Unix systems |
| [github.com/sirupsen/logrus@v1.10.2](modules/github.com/sirupsen/logrus@v1.10.2) | A terminal is what answers `TCGETS`, as on Linux |
| [github.com/tailscale/wireguard-go@v0.0.0-20261204003109-5d2f71d36889](modules/github.com/tailscale/wireguard-go@v0.0.0-20261204003109-5d2f71d36889) | The stand-in for the configuration socket's error codes, as on Solaris |
| [golang.org/x/term@v0.34.0](modules/golang.org/x/term@v0.34.0) | Terminal modes through `TCGETS` and `TCSETS`, as on Linux |

## gclient ports

Chromium and V8 are checked out with gclient, which fetches a solution and the repositories its
`DEPS` pins, and are built with GN. A port of either names a gclient solution in place of a
submodule. [chromium](chromium/port.py) has the one checkout and builds the browser, and
[base_unittests](base_unittests/port.py), [v8](v8/port.py), [angle](angle/port.py) and
[dawn](dawn/port.py) build from it.

### The checkout

`GCLIENT` in the recipe is the solution: `name`, `url`, the `revision` to pin, and optional
`custom_deps` and `custom_vars`. `ports.py` writes it as `build/gclient/<port>/.gclient` and syncs
it with `gclient sync --no-history --shallow`, gclient's counterpart of the depth-one submodules.
It syncs again only when the solution changes.

gclient and the build scripts come from depot_tools, which `ports.py` clones without history into
`build/gclient/depot_tools` at `DEPOT_TOOLS_REVISION` and runs with self-updating and metrics off.

A solution can also say what to fetch:

- `custom_deps` set to `None` leaves out a git dependency, but gclient still fetches CIPD packages
  and Cloud Storage objects.
- `exclude` is a list of `fnmatch` patterns of `DEPS` entries to leave out, of every kind. A
  pattern that matches nothing is an error. A dependency that is left out but already on disk is
  deleted, leaving an empty directory where the solution's repository tracks one.
- `hooks` lists the only hooks of `DEPS` to run.
- `fetch` names `DEPS` entries to fetch whatever their `condition`, such as one that `DEPS`
  fetches only for Linux. (`custom_deps` keeps the condition.) A name `DEPS` does not have is an
  error.

With `exclude`, `hooks` or `fetch`, `ports.py` syncs from `ports.DEPS`, which is the solution's
`DEPS` at its revision with those changes, written beside it and ignored by git.

`CHECKOUT = "<port>"` in a recipe builds from another port's checkout and patches in place of its
own, as base_unittests, v8, angle and dawn do from chromium's.

### Patches

A Chromium checkout is tens of gigabytes, too much to copy for every build as other ports'
upstreams are. So `<port>/patches/<repository>/*.patch` are applied in the checkout itself, as
commits on a `desktopos` branch of each repository they change. The branch starts from the
revision gclient checked out, which is tagged `ports-upstream`, and again from the new revision
when the solution moves.

Patches are applied again only when one changes, and never over uncommitted changes or commits
that have not been saved. Applying them rewrites only the files whose contents differ, so the
build recompiles only what changed.

### Editing

A gclient port is edited in its checkout, since that is the build to test with:

```sh
./ports.py edit chromium --repository src/third_party/perfetto   # also put Perfetto on its desktopos branch
# edit, commit in build/gclient/chromium/<repository>, build
./ports.py save chromium                                         # format-patch every repository back
```

`edit` puts each repository that already has patches, and each one `--repository` names, on its
`desktopos` branch. `save` writes every such repository's commits back and records them as
applied, so the next build leaves them alone.

### Building

`port.gn(targets, args, labels)` builds in the checkout's `out/<port>-<arch>`, because GN keeps a
build directory inside the tree its paths are relative to.

- **Targets.** `labels`, when given, are the only targets GN loads, along with what they depend
  on. They take the place of everything the tree's root `BUILD.gn` names, much of which does not
  build for DesktopOS. `ports.py` writes a group of them in the build directory and points
  `gn gen --root-target` at it.
- **Arguments.** `ports.py` writes `args.gn` with `target_os = "desktopos"`, the SDK, the SDK's
  toolchain, and the toolchain's Rust, bindgen and libclang, followed by the recipe's own
  arguments. It runs `gn gen` when they change.
- **Ninja.** The build runs the checkout's own Ninja, with one compile per 1.5 GB of memory past
  7 GB, and no more than there are processors.
- **SDK changes.** Depfiles name the sysroot's headers too (`system_headers_in_deps`), so a new
  SDK export recompiles only what reads a header it changed. Nothing names the SDK's libraries, so
  a new export also removes what the `desktopos` toolchain linked, and Ninja links it again. The
  SDK is recorded before the build runs, so a build that stops partway carries on from where it
  got to.
- **ccache.** With ccache installed, every compile goes through it (`cc_wrapper`) and shares [the
  ports' cache](#the-compiler-cache). Clang modules, which ccache cannot cache, are then off for the build machine's tools, as are
  precompiled headers, which Chromium turns off itself.
- **Compilers.** The `desktopos` toolchain that the patches add to Chromium's `build/` compiles
  and links with the SDK's clang, against the SDK as sysroot. The host tools, such as V8's
  snapshot generator, build with the checkout's own clang, as in any build for the build machine's
  own system. On a Mac they need Xcode itself and not only its Command Line Tools, because `gn gen`
  runs `xcodebuild -version`. On Linux they build against Debian's sysroot, which the checkout has.
- **Rust.** Both use the SDK's rustc, which Chromium's rules run with `RUSTC_BOOTSTRAP=1`. The
  host tools take its prebuilt standard library, and DesktopOS programs take one compiled from its
  source ([Rust](chromium/README.md#rust)). bindgen and libclang come from
  `tools/toolchain.py bindgen` in the OS checkout
  ([toolchain](https://github.com/desktopos/DesktopOS/blob/master/toolchain/README.md#bindgen)).

## Linux tools

A port with `LINUX` builds nothing. Its bundle is a
[Linux tool](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#linux-tools): a manifest
with a `linux` section, which has the OS run a command from an image in a virtual machine of the
bundle's own. `LINUX` is that section, with the `image`, the `command` and perhaps the `desktop`
profile. `USES` and `FILES` say what the virtual machine reaches, out of what a Linux tool may declare.
The recipe stages it with `port.stage(None)`, and `edit` and `save` have nothing to work on. It runs only with the
[linux](linux/README.md) port installed.

## Launcher entries

The desktop's launcher lists a bundle only through the `application` section of its
`Manifest.json`
([launcher.md](https://github.com/desktopos/DesktopOS/blob/master/apps/shell/launcher.md#application-entries)).
It draws each row, and the caption of each of the program's windows, with an icon from the
bundle's own `Icons.icons`. A port supplies both.

`APPLICATION` in `port.py` is the manifest's `application` section, such as
`{"launch": [{"name": "Doom", "keywords": ["game"], "icon": "doom"}]}`. Every recipe declares it,
and one whose program the launcher should not list declares `None`. It may also give:

- `"instances": "single"`, for a program that runs once. The OS's Open service gives each later
  opening to the running instance
  ([open.md](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#single-instances)).
- `"opens"`, the file types and URL schemes the program opens
  ([open.md](https://github.com/desktopos/DesktopOS/blob/master/services/open.md#handlers)).

Staging fails when `APPLICATION` is missing or malformed, or names an icon `icons.json` does not
hold. The OS's parser is stricter about lengths, counts and control characters. A bundle it
rejects still runs but is not listed, and the log says why.

`icons.json` beside the recipe, with the SVGs in `icons/`, is an icon set manifest in the format
of the OS's
[icons/README.md](https://github.com/desktopos/DesktopOS/blob/master/icons/README.md#manifest).
Staging compiles it with the SDK's `share/mkicons.py`
([sdk.md](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md#bundle-icons)). Draw
on a 16-unit `viewBox`, the size the launcher draws, in the classic colors of the system's own
app icons in `../DesktopOS/icons/apps`. Outline the icon or put it on a dark ground, so that it
holds on a light face or a dark one.

## Pushing

`master` is public on GitHub. Before a push publishes anything, `.githooks/pre-push` runs the OS
repository's [tools/pushcheck.py](https://github.com/desktopos/DesktopOS/blob/master/tools/pushcheck.py)
over every object the push adds: it refuses private keys, access tokens, files GitHub refuses or
warns about, and the strings on its private deny list, and says how to get past a finding. It
needs the OS checkout beside this one, as `ports.py` does, and refuses the push without it. A clone
enables the hook once:

```sh
git config core.hooksPath .githooks
```

## License

This repository's own files are under the MIT License, but a patch is under the license of the
code it changes; [LICENSE](LICENSE) has the details. Each upstream is under its own license, and
the bundle built from it carries that license's text.
