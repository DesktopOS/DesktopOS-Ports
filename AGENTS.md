## This repository
- Third-party software built for DesktopOS against its SDK. The OS is the sibling checkout `../DesktopOS`; its own `AGENTS.md` governs work there. README.md describes `ports.py` and the recipe interface.
- The SDK contract is `../DesktopOS/library/sdk.md`, and bundles, with their limitations, are in `../DesktopOS/library/loader.md#application-bundles`.
- There is no compatibility promise. A port builds against the SDK of the OS build it will run on, and an OS change that breaks a port is fixed in the port.

## Porting
- Never modify `external/`. Upstream changes are `<port>/patches/*.patch`, made with `./ports.py edit <port>`, committed in `work/<port>`, and written back with `./ports.py save <port>`. Delete `work/<port>` afterwards. DesktopOS-specific code goes in `<port>/src`.
- Upstream's build system first: Meson and CMake with the SDK's `share/meson-cross.ini` or `share/toolchain.cmake`, autotools or a Makefile with `CC=desktop-cc`. Write a `<port>/meson.build` only when upstream's build cannot be driven that way. Rust packages build with `port.cargo`, through the SDK's `desktop-cargo`. `ports.py` wraps Meson, CMake dependencies and cargo; extend `Port` in `ports.py` rather than scripting another build system in a recipe.
- A crates.io crate that needs a change for DesktopOS gets `crates/<name>-<version>/*.patch`, made with `./ports.py crate-edit <name>-<version>`, committed in `work/crates/<name>-<version>`, and written back with `./ports.py crate-save <name>-<version>`. Never edit `build/crates`. A crate patch belongs to every port that locks that release, so keep it to what DesktopOS needs.
- Upstream's bundled dependencies are built as their own targets of the port. Don't bundle a library the SDK exports; `port.stage` refuses one unless `shadows` names it, and shadowing binds the bundle's copy for every object in the process, system libraries included.
- Every port that a person launches gets a launcher entry and an icon: `APPLICATION` in `port.py` and an `icons.json` with its SVGs in `<port>/icons`, as README.md#launcher-entries describes. Check the row and its icon in the launcher, and the icon in the window's caption, when testing in the OS.
- Keep each port's README current: what the port is, how to build and launch it, how it is ported, what doesn't work and what is unresolved. A README is not a log: no test results, no record of what ran against which OS commit or build, no dates of runs and no history of the port.

## When the fault is in the OS
- If a port shows the SDK is wrong or missing something (a header, an export, a pkg-config package, driver behavior), fix it in `../DesktopOS` (`tools/mksdk.py`, `tools/desktop-cc.py`, or the library itself) rather than working around it in the port. Follow DesktopOS's AGENTS.md for that change, including its headless test runs, re-export with `ninja -C ../DesktopOS/build/<arch> sdk`, and commit each repository separately.
- These look like toolchain bugs and are not:
  - `undefined reference: __dlapi_*` or `mlibc::tcb_available_flag` referenced by libbase.so means a shared library was linked without `-shared`, as a program.
  - Meson's static archives are thin. The SDK exports ordinary ones; a port copying archives out of a Meson build has to convert them (`llvm-ar --format=gnu qcLs out.a thin.a`).
  - The SDK's objects are ThinLTO bitcode. A host `ranlib` strips the bitcode symbol index (an undefined symbol from the port's own static library), so use the SDK's `bin/ranlib`. CMake needs the SDK's toolchain file, which supplies its own `Platform/DesktopOS.cmake`.
  - The driver refuses to run when the LLVM it recorded has changed, as when the toolchain was built again: rebuild the OS and export the SDK again. `desktop-cargo` refuses the same way when Rust was rebuilt.
  - A crate missing from crates.io's libc (`cannot find value X in crate libc`) is the SDK's libc crate, `../DesktopOS/toolchain/patches/libc`, not something to patch here.

## Testing
- `./ports.py test <port> --arch all` builds both architectures and runs the port's host checks. Do this for every change, and `./ports.py build --all --arch all` after an SDK change.
- Then try the port in the OS on the build machine's own architecture, which QEMU runs on its processor: x86_64 on a Linux PC, aarch64 on an Apple silicon Mac. Try it on the other as well only when the change is likely to behave differently between the architectures: assembly or SIMD, a JIT, architecture-specific flags or upstream configuration, or an SDK change that is itself architecture-specific. A change that leaves the bundle's contents alone, such as documentation, needs no build or run. With the machine stopped, `./ports.py install <port>` puts the bundle in `../DesktopOS/out/<arch>/production/Data.img` as `/User/Apps/<Bundle>`; `--entry IMAGE_PATH FILE` adds data such as a game's files under `/Home`. No game data is in this repository; the person supplies it.
- To look at the screen or act on it, use the OS's `tools/drive.py` (its `--help` lists the steps); don't start QEMU by hand. Stage the production media with `../DesktopOS/tools/run.py production <arch> --build-only` before `./ports.py install`, because a build that makes a new `Data.img` discards what was installed in it, then boot with `../DesktopOS/tools/drive.py start <arch> --no-build` so the boot doesn't build again. Step files sent with `drive.py steps` type, press keys, click and take screenshots, and `drive.py stop <arch>` ends the machine. Production boots to the desktop: after `"Desktop shell is ready"`, Super+Space (`meta-spc`) opens the launcher, where typing `Terminal` and Enter starts a terminal; wait for its window before typing a command. zsh has each bundle's folder on its path, after the system's own programs; the panel's launcher resolves a bare name to the system's program of that name first, then to `/User/Apps`.
- One machine at a time uses the images: `drive.py` and `tools/run.py` claim `out/<arch>/production`, and `./ports.py install` refuses a `Data.img` that a running machine has open, so stop the machine before installing.
- Test UI sparingly. Make sure the fundamentals work; the person will report look and feel problems
- Don't commit tests for the ported apps.

## Documentation
- Describe current behavior. Verify names, behavior and limitations against the code before documenting them.
- Don't note what has not been tried, tested or measured, in documentation, comments or anything a user reads. Say what the code does and what is known not to work, in broad strokes; tell the user in chat what you could not test.
- Qualify guarantees, and say where something is assumed rather than known.
- Label proposals as proposals. Don't explain why something changed from the way it used to be.
- Fix existing comments and docs that are out of date when you encounter them.
- Use American spelling.

## Commits
- Commit changes to master once you're done, with a description. Prefer splitting larger work into phases that can be tested and committed separately.
- `ruff format . && ruff check .` before committing Python.
- `origin` is the public repository on GitHub, so a commit is published when `master` is pushed. Never force-push.
