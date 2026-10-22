# v8

This port builds V8's `d8` shell as the `d8` bundle for x86_64, the first step of the Chromium port
the OS checkout proposes in [ports/chromium](../../DesktopOS/ports/chromium/README.md). The
Chromium steps build for x86_64 alone for now (`ARCHITECTURES` in [port.py](port.py)).

V8 is 15.6.75.19, the revision Chromium 156.0.8078.47 pins (`392e44423f46d75904da712fadea4c7d5d97967f`),
checked out with gclient as a [gclient port](../README.md#gclient-ports) and built with its own GN
build for `target_os = "desktopos"`.

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build v8 --arch x86_64
```

The first build syncs `build/gclient/v8`, about 3.5 GB without history, and builds in
`build/gclient/v8/v8/out/desktopos-x86_64`, about 2,500 steps. It stages `out/x86_64/d8`:

```
d8/d8                  the shell, stripped (46 MB), with V8's snapshot and ICU's data linked in
d8/Manifest.json       declares jit
d8/Licenses/V8.txt     V8's LICENSE
```

Its debug data, `split/d8.dbg` in the build directory, which the shell's debug link names, stays
out of the bundle: it is 160 MB, and QEMU's data volume is 64 MiB.

For a QEMU run, with the machine stopped, `./ports.py install v8 --arch x86_64` puts it in the
production build's data volume as `/User/Apps/d8`. In Terminal, run `/User/Apps/d8/d8`.

## How it is ported

The changes are [patches](patches) to three repositories of the checkout. They follow
Chromium's Fuchsia port, the one supported platform built, as DesktopOS is, on handles and
address-space reservations; DesktopOS is otherwise a Unix (`is_posix`, `V8_OS_POSIX`).

- **Chromium's build, `v8/build`.** A `desktopos` OS (`is_desktopos`, `BUILDFLAG(IS_DESKTOPOS)`)
  and toolchain, `//build/toolchain/desktopos`, which compiles and links with the SDK's clang,
  its triple and `-march=x86-64-v3`, against the SDK as sysroot. Host tools keep the checkout's
  clang: GN declares every toolchain in the default toolchain's context, so `clang_base_path`
  stays Chromium's and `current_clang_base_path` names the SDK's toolchain where a config needs the
  compiler of the OS being built. `build/config/desktopos:compiler` defines `_GNU_SOURCE`, which
  clang predefines for C++ on Linux and mlibc needs for its extensions, and asks for an 8 MiB
  main-thread stack with `-z stack-size`, as Fuchsia's config does. DesktopOS programs use the SDK's
  libc++ with Chromium's extensive hardening, its compiler-rt, and no Chromium clang plugins.
  Rust takes the SDK's rustc and prebuilt standard library through `rust_sysroot_absolute`, which
  needed: the DesktopOS triples among the known ones, no `profiler_builtins`, no `rustfmt` for
  bindgen's output, no check against Chromium's pinned Rust, and no function merging in the
  allocator shim, whose empty weak functions Mach-O would otherwise make local. The clang-24
  warning `-Wno-stringop-overread` is left out.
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
  enabled for x86_64, the architecture built so far. Metagen's
  instance-type harvest is off, since it parses headers with a libclang that does not know the
  target; Torque's output is used instead.
- **abseil, `v8/third_party/abseil-cpp`.** DesktopOS has `mmap` and `sched_yield`, and `GetTID` is
  `gettid`.

[port.py](port.py) builds with PartitionAlloc off (`v8_enable_partition_alloc = false`): it has no
DesktopOS backend yet, which Chromium's `base` will need, with Fuchsia's as the template.

## What was tried

Last built against the x86_64 production SDK and images of DesktopOS `56c51312`, on
2026-10-21, and run in QEMU with 1 GB and the build's `qemu-command.txt`
(`./ports.py install v8 --arch x86_64`, then Terminal). The JIT timing below is from the
previous build, against `40d2e6b5`; the rest was repeated against `56c51312`.

- `d8 -e 'print(6*7, version())'` printed `42 15.6.75.19`. V8 froze its flags after
  initialization, as it does by default: `OS::SetDataReadOnly` makes their page of the image
  read-only with `mprotect` and stops the shell if that fails.
- A script run with `--allow-natives-syntax --expose-gc` printed the expected results for:
  a function optimized with `%OptimizeFunctionOnNextCall`, which reported Maglev code (status
  bits 1, 8 and 32); a WebAssembly module's load in bounds, and out of bounds trapping as
  `RuntimeError: memory access out of bounds`; `Intl.NumberFormat("de-DE")` and
  `Intl.DateTimeFormat` from ICU's data; `Temporal.PlainDate`, from the Rust crates; the date;
  `gc()` after allocating 200 arrays; and a `Worker` posting a message back.
- A loop of 3×10⁸ iterations took 4,433 ms; with `--jitless`, 3×10⁷ took 12,487 ms, about 28
  times longer per iteration, so the JIT compiles and runs code.
- WebAssembly's trap handler is on (`%IsWasmTrapHandlerEnabled()`): 1,000 loads past the end of
  a one-page memory each trapped as `RuntimeError`, in 486 ms altogether, about half a
  millisecond per fault. With `--no-wasm-trap-handler`, which checks bounds in code, the same
  1,000 took 60 ms. Out-of-bounds accesses are rare; the handler saves the checks on the rest.

Not working or not tried yet:

- That a fault outside WebAssembly still crashes the shell, as the handler declining it should,
  was not tried.
- Whether the V8 sandbox got its full reservation, rather than falling back to a partially
  reserved one, was not checked. The sampler (`--prof`), aarch64, and V8's own test suites
  (mjsunit, test262) have not been run.
