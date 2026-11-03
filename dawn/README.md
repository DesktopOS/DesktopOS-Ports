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
leaves its Vulkan backend out on DesktopOS by default while Chromium draws in software. It stages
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

These ran on 2026-11-03 on aarch64, in the UTM machine (UTM 5.0.8, its QEMU `v10.0.12-utm` with
MoltenVK) on an Apple M4 Mac, in the production images of DesktopOS `e33e8fe8`, with the bundle
built against the SDK of `bd4aca5d` (recorded as `bd4aca5d6215-dirty`). Dawn's adapter was
"Virtio-GPU Venus (Apple M4)", Mesa 26.2.2's Venus.

- **The suite, until the GPU stopped answering.** `./dawn_end2end_tests --backend=vulkan
  --test-launcher-jobs=2` listed 10,291 tests. 257 ran before the guest's GPU driver stopped
  answering (below): 243 passed, 8 were skipped by Dawn for features the adapter lacks, 5 crashed
  and 1 hung. None failed. They cover adapters and devices, bind groups, buffers, buffer mapping
  and zero initialization, and the first clip-distance tests. The rest did not run.
- **Crashes.** `BufferViewTest.ArrayLengthFunctions`, `BufferZeroInitTest.ResolveQuerySet` and
  `ClipDistancesTest.UseClipDistances` with 1 to 4 distances build shaders that MoltenVK cannot
  compile ("array type 'float[4]' is not assignable" for the clip distances). The host then
  destroys the test's Venus context, and Venus in the guest aborts the process.
- **A hang.** `BindGroupTests.MaxBindingsPerBindGroupVisibility_ExternalTexture` runs past the
  launcher's timeout, also when it runs alone. Why has not been looked into.
- **The GPU stops answering after the sixth lost context.** In every boot that lost six (the run
  above, two shorter runs of the crashing tests, one of them without the clip-distance test the
  others lost sixth, and [ANGLE's run](../angle/README.md#results)), the sixth Venus context the
  host destroyed left its process waiting, and every later process waited at its first submission,
  with the host idle. A boot that lost one carried on. The cause, read from the OS's virtio-gpu
  driver and not confirmed by instrumenting it: the driver holds a control-queue slot for each
  fenced submission until the host answers it, up to a fixed limit; the host never answers a
  destroyed context's submissions, so each loss keeps its slots, and the context is never closed
  either, since closing waits for them. A boot can therefore run tests only until a handful of
  shaders have failed on the host, so the whole suite cannot run there yet.

A check on 2026-11-03 with the bundle as now built (`--gtest_filter='BasicTests.*:BufferTests.*'`)
passed all 14 tests. RADV on the laptop and x86_64 in the OS have not been tried.

## How it is ported

The change is one patch to Dawn,
[src/third_party/dawn](../chromium/patches/src/third_party/dawn). DesktopOS is a POSIX platform of
its own to Dawn (`DAWN_PLATFORM_IS(DESKTOPOS)`). Its Vulkan backend opens the system's
`libvulkan.so.1` by name alone, which the Loader resolves in the bundle's `Libraries` and then the
system's; the module's and the executable's directories are not searched, since the Loader logs
every path it cannot open. A program's path is its `AT_EXECFN`. SwiftShader and RenderDoc's
in-process capture, neither of which builds for DesktopOS, are off. The port's
`dawn_tests_use_angle` is off, since the tests of Dawn's OpenGL ES backend draw with ANGLE and that
backend is not built here.

None of the Vulkan backend's external memory and semaphore services is built for DesktopOS, so
Dawn cannot import or export images and semaphores, which Chromium's GPU process shares with the
compositor and with Skia.
