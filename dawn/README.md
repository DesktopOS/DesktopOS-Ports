# dawn

This port builds Dawn's end-to-end tests, `dawn_end2end_tests`, as a bundle of the same name: Dawn,
Chromium's WebGPU, drawing with its Vulkan backend over the OS's Vulkan driver, which is
[Venus](../../DesktopOS/ports/mesa/README.md#venus) under UTM and RADV on the laptop's AMD GPU. It
checks the driver stack WebGPU would use before Chromium's GPU process depends on it
([next steps](../chromium/README.md#4-the-gpu-process-and-acceleration)). It is built from the
chromium port's checkout, where its patches are (`CHECKOUT` in [port.py](port.py)), and builds for
aarch64 and x86_64.

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build dawn --arch aarch64         # or x86_64
```

GN loads only `//third_party/dawn/src/dawn/tests:dawn_end2end_tests` and what it depends on. The
build is in `build/gclient/chromium/src/out/dawn-<arch>`, with `dawn_enable_vulkan` set, since Dawn
leaves its Vulkan backend out on DesktopOS by default while Chromium builds no WebGPU. It stages
`out/<arch>/dawn_end2end_tests`:

```
dawn_end2end_tests/dawn_end2end_tests     the tests, stripped (20 MB on aarch64)
dawn_end2end_tests/Libraries/             libtest_trace_processor.so, which they link
dawn_end2end_tests/icudtl.dat             ICU's data
dawn_end2end_tests/Manifest.json          declares devices:gpu
dawn_end2end_tests/Licenses/Chromium.txt  Chromium's LICENSE
```

With the machine stopped, `./ports.py install dawn --arch <arch>` puts it in the production build's
data volume as `/User/Apps/dawn_end2end_tests`. The GPU must have a Vulkan driver: under QEMU that
is the UTM machine, booted with `tools/run.py production aarch64 --graphics vulkan` or driven with
`tools/drive.py run aarch64 --graphics vulkan` (see the OS's
[tools/utm/README.md](../../DesktopOS/tools/utm/README.md)). In Terminal:

```sh
cd /User/Apps/dawn_end2end_tests
./dawn_end2end_tests --backend=vulkan --test-launcher-batch-limit=10 --gtest_filter='BasicTests.*'
```

The test launcher is Chromium's, with its tests in child processes. Chromium's main for these
tests turns batching off (`//gpu/dawn_end2end_tests_main.cc`), so without
`--test-launcher-batch-limit` one child runs every test, and a test that hangs or crashes leaves
the rest to the launcher's retry pass, which runs them one child at a time.

## Results

These ran on 2026-11-04 on aarch64, in the UTM machine (UTM 5.0.8, its QEMU `v10.0.12-utm` with
MoltenVK) on an Apple M4 Mac, in the production images of DesktopOS `a124706ee`, with the bundle
built against the SDK of `bd4aca5d` (recorded as `bd4aca5d6215-dirty`). Dawn's adapter was
"Virtio-GPU Venus (Apple M4)", Mesa 26.2.2's Venus.

- **The whole suite.** `./dawn_end2end_tests --backend=vulkan --test-launcher-jobs=2
  --test-launcher-batch-limit=10` ran all 10,291 tests it listed, in 2 hours 50 minutes: 9,536
  passed, 558 were skipped by Dawn for features the adapter lacks, 81 failed, 99 crashed, 14 timed
  out and 3 failed on exit. These are the launcher's results after its retry pass, which ran the
  301 tests that had not passed, or had not run because their batch crashed, again one per
  process.
- **Failures.** All 81 read back wrong values: 34 depth and depth-stencil copies
  (`DepthCopyTests`, `DepthStencilCopyTests`), 24 immediate-data tests, 10 resource-table tests,
  and 13 sampling, multisampling and depth tests (`TextureSampleCompare2DTest`,
  `DawnLoadResolveTextureTest`, `FragDepthTests`, `MultisampledSamplingTest`,
  `MultisampledInterpolationTest`, `ReadWriteStorageTextureTests`, `SubgroupSizeControlTests`).
  Whether Venus, MoltenVK or Metal gets them wrong has not been looked into.
- **Crashes.** Every crashed test's process aborted (signal 6): 42 workgroup atomic arrays
  (`ShaderAtomicTests.WorkgroupAtomicArray`), 21 timestamp-query tests, 13 compute memory-layout
  tests (`ComputeLayoutMemoryBufferTests`), all 8 `ClipDistancesTest.UseClipDistances`, 8
  resource-table tests, and 7 others, among them `BufferViewTest.ArrayLengthFunctions` and
  `BufferZeroInitTest.ResolveQuerySet`. For those two and the clip distances with 1 to 4
  distances, the host's log on 2026-11-03 showed MoltenVK failing to compile the test's shader
  ("array type 'float[4]' is not assignable" for the clip distances), after which the host ends
  the test's Venus context and Venus in the guest aborts the process. This run's host log was not
  kept, so that the rest crash the same way is assumed.
- **Timeouts and failures on exit.** 14 tests ran past the launcher's timeout: 5 resource-table
  tests, 4 `QueueWriteTextureTests.VaryingArrayBytesPerRow`, 3 texture copies,
  `MultithreadTests.T2BThenMapInParallel` and
  `BindGroupTests.MaxBindingsPerBindGroupVisibility_ExternalTexture`, which also does when it runs
  alone. Whether the others hang or are only slow has not been looked into. 3 tests passed or were
  skipped and their process then aborted in teardown.
- **Ended contexts.** The host ends a Venus context whose commands it cannot carry out, and on
  macOS its virglrenderer does not notice that by itself; the OS's UTM launcher makes it notice
  ([A crashed render worker](../../DesktopOS/tools/utm/README.md#a-crashed-render-worker)), without
  which every program after about the sixth ended context waits forever at its first submission.
  This run's 129 aborts, retries included, did not stop it.

RADV on the laptop and x86_64 in the OS have not been tried.

On 2026-11-05, `./ports.py build --all --arch all` built it for both architectures against SDKs
exported from OS commit `7f48d7bd7` (recorded as `a8593a1af4d5-dirty`, the export of its tree before
the commits), whose toolchain is LLVM 23.1.5 and Rust 1.99.1. It was not run against them.

## How it is ported

The change is one patch to Dawn,
[src/third_party/dawn](../chromium/patches/src/third_party/dawn). DesktopOS is a POSIX platform of
its own to Dawn (`DAWN_PLATFORM_IS(DESKTOPOS)`). Its Vulkan backend opens the system's
`libvulkan.so` by name alone, which the Loader resolves in the bundle's `Libraries` and then the
system's; the module's and the executable's directories are not searched, since the Loader logs
every path it cannot open. A program's path is its `AT_EXECFN`. SwiftShader and RenderDoc's
in-process capture, neither of which builds for DesktopOS, are off. The port's
`dawn_tests_use_angle` is off, since the tests of Dawn's OpenGL ES backend draw with ANGLE and that
backend is not built here.

None of the Vulkan backend's external memory and semaphore services is built for DesktopOS, so
Dawn cannot import or export images and semaphores, which Chromium's GPU process shares with the
compositor and with Skia.
