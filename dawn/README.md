# dawn

This port builds Dawn's end-to-end tests, `dawn_end2end_tests`, as a bundle of the same name: Dawn,
Chromium's WebGPU, drawing with its Vulkan backend over the OS's Vulkan driver, which is
[Venus](https://github.com/desktopos/DesktopOS/blob/master/ports/mesa/README.md#venus) under UTM and RADV on the laptop's AMD GPU. It
checks the driver stack that Chromium's WebGPU runs on
([WebGPU](../chromium/README.md#how-it-is-ported)). It is built from the
chromium port's checkout, where its patches are (`CHECKOUT` in [port.py](port.py)), and builds for
aarch64 and x86_64.

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build dawn --arch aarch64         # or x86_64
```

GN loads only `//third_party/dawn/src/dawn/tests:dawn_end2end_tests` and what it depends on. The
build is in `build/gclient/chromium/src/out/dawn-<arch>`. It stages `out/<arch>/dawn_end2end_tests`:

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
[tools/utm/README.md](https://github.com/desktopos/DesktopOS/blob/master/tools/utm/README.md)). In Terminal:

```sh
cd /User/Apps/dawn_end2end_tests
./dawn_end2end_tests --backend=vulkan --test-launcher-batch-limit=10 --gtest_filter='BasicTests.*'
```

The test launcher is Chromium's, with its tests in child processes. Chromium's main for these
tests turns batching off (`//gpu/dawn_end2end_tests_main.cc`), so without
`--test-launcher-batch-limit` one child runs every test, and a test that hangs or crashes leaves
the rest to the launcher's retry pass, which runs them one child at a time.

## Known problems

Over Venus under UTM with MoltenVK on an Apple GPU, most of the suite passes, and Dawn skips the
tests of features the adapter lacks. The rest:

- **Wrong values.** Depth and depth-stencil copies (`DepthCopyTests`, `DepthStencilCopyTests`),
  immediate data, resource tables, and some sampling, multisampling and depth tests
  (`TextureSampleCompare2DTest`, `DawnLoadResolveTextureTest`, `FragDepthTests`,
  `MultisampledSamplingTest`, `MultisampledInterpolationTest`, `ReadWriteStorageTextureTests`,
  `SubgroupSizeControlTests`). Whether Venus, MoltenVK or Metal gets them wrong has not been looked
  into.
- **Crashes.** Workgroup atomic arrays (`ShaderAtomicTests.WorkgroupAtomicArray`), timestamp
  queries, compute memory layouts (`ComputeLayoutMemoryBufferTests`),
  `ClipDistancesTest.UseClipDistances`, resource tables and a few others abort their process. For
  `BufferViewTest.ArrayLengthFunctions`, `BufferZeroInitTest.ResolveQuerySet` and the clip distances
  with 1 to 4 distances, MoltenVK fails to compile the test's shader ("array type 'float[4]' is not
  assignable" for the clip distances), after which the host ends the test's Venus context and Venus
  in the guest aborts the process. That the rest crash the same way is assumed.
- **Timeouts.** Some resource-table tests, `QueueWriteTextureTests.VaryingArrayBytesPerRow`, some
  texture copies, `MultithreadTests.T2BThenMapInParallel` and
  `BindGroupTests.MaxBindingsPerBindGroupVisibility_ExternalTexture`, which also times out when it
  runs alone. Whether the others hang or are only slow has not been looked into.
- **Ended contexts.** The host ends a Venus context whose commands it cannot carry out, and on
  macOS its virglrenderer does not notice that by itself; the OS's UTM launcher makes it notice
  ([A crashed render worker](https://github.com/desktopos/DesktopOS/blob/master/tools/utm/README.md#a-crashed-render-worker)), without
  which every program after about the sixth ended context waits forever at its first submission.

Not tried: RADV on the laptop, and x86_64 in the OS.

## How it is ported

The changes are two patches to Dawn,
[src/third_party/dawn](../chromium/patches/src/third_party/dawn). DesktopOS is a POSIX platform of
its own to Dawn (`DAWN_PLATFORM_IS(DESKTOPOS)`). Its Vulkan backend opens the system's
`libvulkan.so` by name alone, which the Loader resolves in the bundle's `Libraries` and then the
system's; the module's and the executable's directories are not searched, since the Loader logs
every path it cannot open. A program's path is its `AT_EXECFN`. SwiftShader and RenderDoc's
in-process capture, neither of which builds for DesktopOS, are off. The port's
`dawn_tests_use_angle` is off, since the tests of Dawn's OpenGL ES backend draw with ANGLE and that
backend is not built here.

The second patch builds the Vulkan backend's dma-buf and opaque-fd memory services and its fd
semaphore service for DesktopOS, as for Linux and ChromeOS, so Dawn imports dma-bufs
(`SharedTextureMemoryDmaBuf`) and takes and gives sync files (`SharedFenceSyncFD`) where the driver
does. DesktopOS's GPU buffer descriptors stand for dma-bufs and its
[sync files](https://github.com/desktopos/DesktopOS/blob/master/library/gpu/README.md#sync-files) for Linux's, and a sync file is the
only semaphore handle type, as on ChromeOS. That is how Chromium's GPU process shares WebGPU's
images with Dawn on RADV ([WebGPU](../chromium/README.md#how-it-is-ported)); Venus imports no memory
and offers no sync files, so under UTM it shares none.
