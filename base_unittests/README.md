# base_unittests

Chromium's `base_unittests` and `mojo_unittests`, as the `base_unittests` bundle. They test base and
Mojo, the layers the browser is built on ([how they are ported](../chromium/README.md#base-and-mojo)).
The bundle is built from the [chromium](../chromium/README.md) port's checkout, where its patches
are (`CHECKOUT` in [port.py](port.py)), for aarch64 and x86_64. The tests run in child processes.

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

## Known failures

Upstream disables some of the tests, and the port disables those that test what DesktopOS does not
have: permission bits and ACLs, named pipes, `/proc`, access times and the kernel's version (`0015`
in [patches/src](../chromium/patches/src)). Of the rest, all of Mojo's pass, and these of base's
fail:

- **File watching through a symbolic link.** `FilePathWatcherTest.RecursiveWithSymLink` watches
  a link and expects to hear of changes where it leads, which `desktop::vfs::PathWatch` does not
  follow ([how it is ported](../chromium/README.md#base-and-mojo)). It times out on aarch64 and
  passes on x86_64, for a reason not looked into.
- **Unix file semantics the OS doesn't have:**
  - `FD_CLOEXEC`, which isn't kept (`OpenFileNoInheritance`);
  - one large `SetLength` (`FileTest.Length`).
- **Process behavior:**
  - `posix_spawn` refuses to give a child a device stream, such as `/dev/null`, above the
    standard streams (`FDRemapping`, `FDRemappingIncludesStdio`);
  - a missing program fails the launch instead of the child
    (`GetAppOutputWithInvalidExecutableShouldFail`);
  - a working directory set to `/Home`, the home directory, reads back as `/User/Home`, which it
    links to (`CurrentDirectory`);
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

## What is particular to the tests

The tests' source and generated data roots are the directory the program runs from
(`base_paths_posix.cc`). The vendored `small_ctor` crate runs its constructors on DesktopOS as on
Linux, which is how the Rust tests in `base_unittests` register with gtest. Mojo's tests leave out
the Blink variant of their bindings (`mojo_blink_bindings`, a build argument the patches add).
