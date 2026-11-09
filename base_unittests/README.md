# base_unittests

Chromium's `base_unittests` and `mojo_unittests`, as the `base_unittests` bundle. They test base and
Mojo, the layers the browser is built on ([how they are ported](../chromium/README.md#base-and-mojo)).
The bundle is built from the [chromium](../chromium/README.md) port's checkout, where its patches
are (`CHECKOUT` in [port.py](port.py)), for aarch64 and x86_64, and on both its tests run in child
processes ([results](#results)).

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build base_unittests --arch aarch64     # or x86_64
```

GN loads only the two tests and what they depend on (`labels` in [port.py](port.py)), not the
whole tree. The build is in `build/gclient/chromium/src/out/base_unittests-<arch>`. It stages
`out/<arch>/base_unittests`:

```
base_unittests/base_unittests      the program, stripped
base_unittests/mojo_unittests      Mojo's tests, beside it
base_unittests/test_child_process  a program base's tests launch
base_unittests/Libraries/          shared libraries the tests link
base_unittests/Licenses/           upstream's license
base_unittests/lib*.so             libraries the tests load by path, beside the program
base_unittests/icudtl.dat          ICU's data
base_unittests/base, mojo, gen ... test data, at the paths the tests look for it
```

The staging, `port.stage_gn_tests`, follows GN's `.runtime_deps` for each test, less the Python
runners. A DesktopOS test's source and generated data roots are the directory it runs from, as a
Fuchsia test's are its package.

For a QEMU run, with the machine stopped, `./ports.py install base_unittests --arch <arch>` puts the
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
times (`0015` in [patches/src](../chromium/patches/src)), which also leaves out a test of the kernel's
version.

Mojo's handle passing takes time in proportion to the files passed: its test passed 64, 128, 255
and 512 files in 49, 95, 190 and 434 ms on aarch64, and in 436, 840, 1,664 and 3,210 ms on
x86_64.

What fails, by cause:

- **File watching through a symbolic link.** `FilePathWatcherTest.RecursiveWithSymLink` watches
  a link and expects to hear of changes where it leads, which `desktop::vfs::PathWatch` does not
  follow ([how it is ported](../chromium/README.md#base-and-mojo)). It timed out on aarch64; why it passed on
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

On 2026-10-26, on aarch64 built against the SDK of DesktopOS `8f2aa3c6`, the 117 tests
`base_unittests '--gtest_filter=*Rust*:*rust*:JSONReaderTest*:*JsonReader*:*JSONParser*'` runs
passed, base's Rust tests and its test of Crubit's bindings (`RustCcBindingsFromRs`) among them.

## What is particular to the tests

The tests' source and generated data roots are the directory the program runs from
(`base_paths_posix.cc`). The vendored `small_ctor` crate runs its constructors on DesktopOS as on
Linux, which is how the Rust tests in `base_unittests` register with gtest. Mojo's tests leave out
the Blink variant of their bindings (`mojo_blink_bindings`, a build argument the patches add).
