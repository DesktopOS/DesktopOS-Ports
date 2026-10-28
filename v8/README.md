# v8

This port builds V8's `d8` shell as the `d8` bundle, the first step of the
[Chromium port](../chromium/README.md). It builds and runs for aarch64 and x86_64.

V8 is 15.6.75.19, the revision Chromium 156.0.8078.47 pins (`392e44423f46d75904da712fadea4c7d5d97967f`),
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
  clang predefines for C++ on Linux and mlibc needs for its extensions, and asks for an 8 MiB
  main-thread stack with `-z stack-size`, as Fuchsia's config does. DesktopOS programs use the SDK's
  libc++ with Chromium's extensive hardening, its compiler-rt, and no Chromium clang plugins.
  Rust takes the SDK's rustc through `rust_sysroot_absolute` and compiles the standard library
  from its source, as Chromium does ([Rust](../chromium/README.md#rust)), which needed: the
  DesktopOS triples among the known ones, no `profiler_builtins`, no `rustfmt` for bindgen's
  output, no check against Chromium's pinned Rust, and no function merging in the allocator shim,
  whose empty weak functions Mach-O would otherwise make local. On 2026-10-26, on aarch64, `d8`
  built that way printed a `Temporal.PlainDate` sum, which V8 computes in Rust. The clang-24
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
  enabled for x86_64. On aarch64, V8 enables it only on Linux, Windows and macOS, so WebAssembly
  checks its bounds in code there. Metagen's
  instance-type harvest is off, since it parses headers with a libclang that does not know the
  target, and off in the host toolchains too, so `mksnapshot` agrees with the target; Torque's
  output is used instead.
- **abseil, `third_party/abseil-cpp`.** DesktopOS has `mmap` and `sched_yield`, and `GetTID` is
  `gettid`.

Built inside Chromium's tree, V8 does not use PartitionAlloc (`v8_enable_partition_alloc` is off
whenever `build_with_chromium` is), so its array buffers come from malloc.

## What was tried

On 2026-10-28, `d8` built against the SDK of DesktopOS `d5a75f40` on x86_64, and of `9a7409f2` on
aarch64 (recorded as `b4d4e786-dirty`, the export of its tree before the commit), ran in the
production images of DesktopOS `d5a75f40` with 4 GB and 4 processors: aarch64 under
Hypervisor.framework on the Apple silicon Mac, x86_64 under QEMU's TCG with the build's Haswell
CPU. A script run with `--allow-natives-syntax --expose-gc` printed, on both, `42 15.6.75.19`,
Maglev code for an optimized function (status 41), a WebAssembly load in bounds and
`RuntimeError: memory access out of bounds` for one past the end, `Intl.NumberFormat("de-DE")`, a
`Temporal.PlainDate` sum, `gc()` after allocating 200 arrays, and a number a `Worker` sent back.
WebAssembly's trap handler was on on x86_64 and off on aarch64, where V8 checks bounds in code. A
loop of 3×10⁸ iterations took 429 ms on aarch64 and 3,527 ms on x86_64; with `--jitless`, 3×10⁷
took 337 ms and 6,141 ms, about 8 and 17 times longer per iteration.

### mjsunit

V8's runner cannot start a program in DesktopOS, so the suite ran in three steps. On the Mac,
`tools/run-tests.py --variants=default --random-seed=1234` was given a command prefix that
recorded each command it would run instead of running it, along with the variables a test's
`// Environment Variables:` line sets. In DesktopOS, a Python script ran those commands with the
staged `d8`, from a copy of `test/mjsunit` and the `tools` modules its tests import, four at a
time, keeping each one's status and output. Back on the Mac, `run-tests.py` ran again with a prefix
that played each command's recorded result back, so V8's own status files judged them.

On aarch64, the 9,110 tests of the default variant took 328 seconds. 9,096 had the outcome the
status files expect. Ten more failed only because that run did not yet pass on the time zone and
locale variables they ask for, and passed when run again with them. The rest:

- `regress/regress-rab-proto-oob` makes an ArrayBuffer of 4 GiB and one byte, which Linux leaves
  untouched. The OS ended `d8` for want of memory, after it owned 954,144 pages (3.6 GiB).
- `wasm/interrupt-worker-with-perf`, which runs with `--prof`, faulted writing past a mapping in
  the C library's `memcpy`, in both runs.
- `compiler/regress-turbolev-phi-unregistered`, `maglev/regress-526294991` and
  `regress/regress-1158124` passed when run alone, in 3.5 to 7.5 seconds, but timed out after 120
  seconds when four tests ran at once. Why has not been looked into.

On x86_64, the 9,128 tests, run with the variables from the start, took about 15 minutes under
TCG, and 9,126 had the expected outcome. `regress/regress-rab-proto-oob` was ended for want of
memory as on aarch64, and `maglev/regress-464612781` timed out after 300 seconds. The profiler
test and the three that timed out on aarch64 passed. Once, after 8,750 tests, the kernel
stopped with "Page fault at 0xfffffe802e3a0018 (error 2)" as a `d8` that had aborted, as tests
expect some to, was ending; the 378 tests left ran again without it. What the kernel was doing has
not been looked into.

The results below are from 2026-10-22, built against the x86_64 production SDK of DesktopOS
`998be657` (staging recorded `810ef881-dirty`), and from the standalone V8 checkout, against
DesktopOS `56c51312` on 2026-10-21 with 1 GB, with the JIT timing from the build before, against
`40d2e6b5`.

- `d8 -e 'print(6*7, version())'` printed `42 15.6.75.19`. V8 froze its flags after
  initialization, as it does by default: `OS::SetDataReadOnly` makes their page of the image
  read-only with `mprotect` and stops the shell if that fails.
- WebAssembly's trap handler is on (`%IsWasmTrapHandlerEnabled()`) on x86_64: 1,000 loads past
  the end of a one-page memory each trapped as `RuntimeError`, in 486 ms altogether, about half a
  millisecond per fault. With `--no-wasm-trap-handler`, which checks bounds in code, the same
  1,000 took 60 ms. Out-of-bounds accesses are rare; the handler saves the checks on the rest.

Not working or not tried yet:

- That a fault outside WebAssembly still crashes the shell, as the handler declining it should,
  was not tried.
- Whether the V8 sandbox got its full reservation, rather than falling back to a partially
  reserved one, was not checked, and test262 has not been run. The stripped shell is 82 MB on
  x86_64, where the standalone V8 checkout's was 46 MB; the difference has not been looked into.
