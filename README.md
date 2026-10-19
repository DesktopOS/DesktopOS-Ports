# DesktopOS ports

Third-party software built for [DesktopOS](../DesktopOS) against its SDK and staged as
application bundles. Nothing here is part of the OS. The SDK, the compiler driver and
the bundle layout are described in the OS checkout's
[library/sdk.md](../DesktopOS/library/sdk.md) and
[library/loader.md](../DesktopOS/library/loader.md#application-bundles).

There is no compatibility promise in either direction: a port is built against the SDK
of the OS build it will run on, and an OS change that breaks a port is fixed here.

| Port | Bundle | Upstream |
|---|---|---|
| [doom](doom/README.md) | `Doom` | [DoomGeneric](external/doomgeneric) |
| [eza](eza/README.md) | `eza` | [eza](external/eza) |
| [git](git/README.md) | `git` | [Git](external/git) |
| [quake3e](quake3e/README.md) | `Quake3` | [Quake3e](external/quake3e) |
| [vnc](vnc/README.md) | `VNC` | [LibVNCServer](external/libvncserver) |

## Layout

```
ports.py
external/<upstream>             one submodule per upstream, never modified
<port>/port.py                  the recipe: how to build and stage the port
<port>/patches/*.patch          changes to upstream, applied to a copy
<port>/src/                     DesktopOS-specific code, such as Doom's adapter
<port>/icons.json, icons/       the bundle's icon set: its manifest and SVGs
<port>/meson.build              only when upstream's build cannot be used
<port>/README.md                the port, and the OS commit it last built and ran against
crates/<name>-<version>/*.patch changes to crates.io crates, for every Rust port that locks them
build/source/<port>/            the patched copy of upstream
build/<arch>/<port>/            the port's build
build/crates/<port>/            a Rust port's crates, vendored from its Cargo.lock
out/<arch>/<Bundle>/            the staged bundles
work/<port>/                    an upstream checkout being edited
work/crates/<name>-<version>/   a crate being edited
```

`build/`, `out/` and `work/` are not tracked.

## Building

```sh
git submodule update --init
./ports.py build doom                      # aarch64
./ports.py build --all --arch all
./ports.py test doom                       # build, then run the port's checks on this machine
```

The SDK comes from `../DesktopOS/build-<arch>-production/sdk`; `--os` names another
checkout, `--build test` the test build's SDK, and `--sdk` an SDK directory directly.
Export one in the OS checkout with `ninja -C build-aarch64-production sdk`.

Each build first copies the upstream into `build/source/<port>` and applies the patches
with `git apply`, rewriting only files whose contents changed, so an incremental build
recompiles only what a patch or an upstream update reached. The port's build directory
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

`install` takes the same options as `build`, and writes the data volume image of the OS
build whose SDK it used, `../DesktopOS/build-<arch>-production/Data.img` by default, or
the one `--image` names. On that volume, which is `/User`, it removes the bundle's old
copy from `/Apps` and places the new one, keeping everything else; `--entry` adds a file
of the port's own, such as game data. It refuses an image another process has open.
It works through the OS checkout's `tools/mkdesktopfs.py --update`, described in its
[services/storage.md](../DesktopOS/services/storage.md#adding-files-from-the-host),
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

## Recipes

`<port>/port.py` defines `UPSTREAM`, the submodule path, `BUNDLE`, the bundle's name,
`USES`, the services the program opens beyond the OS's baseline (optional; see
[declared use](../DesktopOS/library/loader.md#declared-use)), `JIT`, true for a program
that makes memory executable, as a JIT compiler does (optional; see
[executable memory](../DesktopOS/library/loader.md#executable-memory)), `FILES`, the folders it
sees when the desktop opens it, beyond its own data directory, each `"read"` or `"write"`
(optional; see [opened programs](../DesktopOS/library/loader.md#opened-programs)), `APPLICATION`, its
[launcher entries](#launcher-entries), `ARCHITECTURES`, the
architectures it is built for (optional; every one by default, and `--arch all` and `--all`
skip the others), and `build(port)`. `port`
provides:

- `port.source`, the patched copy of upstream; `port.directory`, the recipe's
  directory; `port.build`, the build directory; `port.architecture`; and `port.sdk`.
- `port.meson(options=..., source=...)` configures `source` (the recipe's directory by
  default) with the SDK's cross file and the given `-D` options, then builds it.
- `port.cmake(source, name, options=...)` builds an upstream CMake dependency with
  the SDK toolchain in `build/<arch>/<port>-<name>/` and returns that directory. SDK
  changes clear this dependency build, as they do the port build.
- `port.cargo(manifest=..., features=[...], default_features=True)` builds a cargo package,
  upstream's `Cargo.toml` by default, with the SDK's `desktop-cargo` in `build/<arch>/<port>`,
  and returns the directory its release programs are in. See [Rust ports](#rust-ports).
- `port.stage(program, libraries=[...], shadows=[...], files={...}, links={...})` writes the bundle: `program`, a
  path in the build directory, named after the bundle, each library in its
  `Libraries` under its soname, a `Manifest.json` declaring `USES`, `JIT`, `FILES` and
  `APPLICATION` when any is given, and `Icons.icons` when the port has an `icons.json`. A library whose soname the SDK exports would replace the
  system's copy for the whole process, so staging refuses it unless `shadows` names it.
  `files` maps bundle-relative paths to source files for data, license notices or other
  programs, copied with their modes, and `links` maps bundle-relative paths to symbolic link
  targets, relative to the link and inside the bundle. A bundle with links runs only from a
  volume that holds them, which FAT does not.

Upstream's build system comes first. A Meson or CMake project configures with the SDK's
cross or toolchain file unchanged, and autotools or a plain Makefile takes
`CC=desktop-cc`. A recipe writes its own `meson.build` only when upstream's build cannot
be driven that way, as DoomGeneric's cannot. `ports.py` wraps Meson builds, CMake dependency
builds and cargo builds.

## Rust ports

A Rust port builds with cargo, through the SDK's `desktop-cargo`
([sdk.md](../DesktopOS/library/sdk.md#rust)), from the lock file upstream ships, and offline:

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

## Launcher entries

The desktop's launcher lists a bundle only through the `application` section of its
`Manifest.json` ([launcher.md](../DesktopOS/apps/shell/launcher.md#application-entries)),
and draws each row, and the caption of each of the program's windows, with an icon from
the bundle's own `Icons.icons`. A port gives both:

- `APPLICATION` in `port.py` is that section, such as
  `{"launch": [{"name": "Doom", "keywords": ["game"], "icon": "doom"}]}`. Every recipe
  declares it; one whose program the launcher should not list declares `None`. Staging
  fails when it is missing, malformed, or names an icon `icons.json` does not hold. The
  OS's parser is stricter (lengths, counts, control characters), and a bundle it rejects
  still runs but is not listed, with the reason in the log.
- `icons.json` beside it, with the SVGs in `icons/`, is an icon set manifest in the
  format of the OS's [icons/README.md](../DesktopOS/icons/README.md#manifest), compiled
  at staging with the SDK's `share/mkicons.py`
  ([sdk.md](../DesktopOS/library/sdk.md#bundle-icons)). Draw on a 16-unit `viewBox`, the
  size the launcher draws, in the classic colors of the system's own app icons in
  `../DesktopOS/icons/apps`, outlined or on a dark ground so it holds on a light face or
  a dark one.
