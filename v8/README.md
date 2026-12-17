# v8

This port builds V8's `d8` shell as the `d8` bundle, the first step of the
[Chromium port](../chromium/README.md). It builds and runs for aarch64 and x86_64.

V8 is 15.6.75.103, the revision Chromium 156.0.8078.149 pins (`bfe0ff5d14bacfdacfa7ddac798c0c8469ec364e`),
built for `target_os = "desktopos"` from the chromium port's gclient checkout
([the checkout](../chromium/README.md#the-checkout)), where its patches are (`CHECKOUT` in
[port.py](port.py)).

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build v8 --arch x86_64           # or aarch64
```

The first build syncs `build/gclient/chromium` if the chromium port has not, and builds in
`build/gclient/chromium/src/out/v8-<arch>`, about 6,450 steps, with GN loading only `//v8:d8` and
what it depends on. It stages `out/<arch>/d8`:

```
d8/d8                  the shell, stripped (77 MB on aarch64, 82 MB on x86_64), with V8's snapshot
                       and ICU's data linked in
d8/Manifest.json       declares jit
d8/Licenses/V8.txt     V8's LICENSE
```

Its debug data, `split/d8.dbg` in the build directory, which the shell's debug link names, stays
out of the bundle.

For a QEMU run, with the machine stopped, `./ports.py install v8 --arch <arch>` puts it in the
production build's data volume as `/User/Apps/d8`. In Terminal, run `/User/Apps/d8/d8`.

## How it is ported

The changes are patches to two repositories of the chromium port's checkout:
[src](../chromium/patches/src), for Chromium's `build/` and abseil, and
[src/v8](../chromium/patches/src/v8). They follow
Chromium's Fuchsia port, the one supported platform built, as DesktopOS is, on handles and
address-space reservations; DesktopOS is otherwise a Unix (`is_posix`, `V8_OS_POSIX`).

- **Chromium's build, `build`.** A `desktopos` OS (`is_desktopos`, `BUILDFLAG(IS_DESKTOPOS)`)
  and toolchain, `//build/toolchain/desktopos`, which compiles and links with the SDK's clang,
  its triple (and `-march=x86-64-v3` on x86_64), against the SDK as sysroot. Host tools keep the checkout's
  clang: GN declares every toolchain in the default toolchain's context, so `clang_base_path`
  stays Chromium's and `current_clang_base_path` names the SDK's toolchain where a config needs the
  compiler of the OS being built. `build/config/desktopos:compiler` defines `_GNU_SOURCE`, which
  clang predefines for C++ on Linux and mlibc needs for its extensions, and asks for an 8 MB
  main-thread stack with `-z stack-size`, as Fuchsia's config does. DesktopOS programs use the SDK's
  libc++ with Chromium's extensive hardening, its compiler-rt, and no Chromium clang plugins.
  Rust takes the SDK's rustc through `rust_sysroot_absolute` and compiles the standard library
  from its source, as Chromium does ([Rust](../chromium/README.md#rust)), which needed: the
  DesktopOS triples among the known ones, no `profiler_builtins`, no `rustfmt` for bindgen's
  output, no check against Chromium's pinned Rust, and no function merging in the allocator shim,
  whose empty weak functions Mach-O would otherwise make local. The clang-24 warning
  `-Wno-stringop-overread` is left out.
- **V8, `v8`.** `V8_OS_DESKTOPOS` in `v8config.h` and `src/base/platform/platform-desktopos.cc`,
  modeled on `platform-fuchsia.cc`: memory is placed in reservations with `vmarReserve`,
  `vmarAlloc`, `vmarProtect`, `vmarDecommit` and `vmarFree`, and shared memory is a pageset mapped
  with `vmarMap`. DesktopOS reservations are not nested, so `OS::Allocate` uses one 1 TB
  reservation of its own where Fuchsia uses the root VMAR, a sub-reservation is a range of its
  parent's, and every reservation is recorded so the `OS::` calls, given only an address, find
  it. A reservation that is never to be executable, such as the sandbox's, keeps a handle without
  `kExecute`, so the kernel refuses executable memory in it. The sampler suspends the profiled
  thread and reads its registers, as Fuchsia's does, instead of signalling it. Stack traces are
  left to the Loader's crash report, as Fuchsia's are to its crash logger. WebAssembly's trap
  handler is V8's POSIX one, as on Linux, since the C library delivers faults to `sigaction`
  handlers with Linux's `siginfo_t` and `ucontext_t` and resumes the context they leave; it is
  enabled for x86_64. On aarch64, V8 enables it only on Linux, Windows and macOS, so WebAssembly
  checks its bounds in code there. Metagen's
  instance-type harvest is off, since it parses headers with a libclang that does not know the
  target, and off in the host toolchains too, so `mksnapshot` agrees with the target; Torque's
  output is used instead.
- **abseil, `third_party/abseil-cpp`.** DesktopOS has `mmap` and `sched_yield`, and `GetTID` is
  `gettid`.

Built inside Chromium's tree, V8 does not use PartitionAlloc (`v8_enable_partition_alloc` is off
whenever `build_with_chromium` is), so its array buffers come from malloc.

## Running mjsunit

V8's runner cannot start a program in DesktopOS, so the suite takes three steps. On the build
machine,
`tools/run-tests.py --variants=default` is given a command prefix that records each command it would
run instead of running it, along with the variables a test's `// Environment Variables:` line sets.
In DesktopOS, a script runs those commands with the staged `d8`, from a copy of `test/mjsunit` and
the `tools` modules its tests import, keeping each one's status and output. Back on the build
machine,
`run-tests.py` runs again with a prefix that plays each command's recorded result back, so V8's own
status files judge them. The prefixes and the script are not in this repository.

## Known problems

The default variant of mjsunit has the outcomes V8's status files expect, but for:

- `regress/regress-rab-proto-oob` makes a resizable ArrayBuffer of 4 GB and one byte and shrinks
  it, and V8 zeroes the bytes it gives up with `memset` (`BackingStore::ResizeInPlace` in
  `src/objects/backing-store.cc`), writing every page. With 4 GB the OS ends `d8` for want of
  memory; with 8 GB the test passes.
- `maglev/regress-464612781` runs past its 300-second limit on x86_64 under TCG.

Not tried or not checked:

- that a fault outside WebAssembly still crashes the shell, as the handler declining it should;
- whether the V8 sandbox gets its full reservation, rather than falling back to a partially reserved
  one;
- test262;
- why the stripped shell is 82 MB on x86_64, where the standalone V8 checkout's was 46 MB.
