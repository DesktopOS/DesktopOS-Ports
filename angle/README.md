# angle

This port builds ANGLE's end-to-end tests, `angle_end2end_tests`, as a bundle of the same name:
ANGLE, Chromium's OpenGL ES and EGL, drawing with its Vulkan backend over the OS's Vulkan driver,
which is [Venus](../../DesktopOS/ports/mesa/README.md#venus) under UTM and RADV on the laptop's AMD
GPU. It checks the driver stack WebGL and Chromium's GL would use before Chromium's GPU process
depends on it ([next steps](../chromium/README.md#4-the-gpu-process-and-acceleration)). It is built
from the chromium port's checkout, where its patches are (`CHECKOUT` in [port.py](port.py)), and
builds for aarch64 and x86_64.

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build angle --arch aarch64        # or x86_64
```

GN loads only `//third_party/angle/src/tests:angle_end2end_tests` and what it depends on. The build
is in `build/gclient/chromium/src/out/angle-<arch>`, with `angle_enable_vulkan` and
`angle_shared_libvulkan` set, since ANGLE leaves its Vulkan backend out on DesktopOS by default
while Chromium draws in software. It stages `out/<arch>/angle_end2end_tests`:

```
angle_end2end_tests/angle_end2end_tests     the tests, stripped (43 MB on aarch64)
angle_end2end_tests/libEGL_test.so          ANGLE's EGL and GLES, which the tests load by path
angle_end2end_tests/libGLESv2_test.so         from their own directory
angle_end2end_tests/libGLESv1_CM_test.so
angle_end2end_tests/lib*_vulkan_secondaries_test.so
angle_end2end_tests/Libraries/              libangle_util.so, which they link
angle_end2end_tests/third_party/angle/...   the tests' expectations
angle_end2end_tests/icudtl.dat              ICU's data
angle_end2end_tests/Manifest.json           declares devices:gpu
angle_end2end_tests/Licenses/Chromium.txt   Chromium's LICENSE
```

With the machine stopped, `./ports.py install angle --arch <arch>` puts it in the production build's
data volume as `/User/Apps/angle_end2end_tests`. The GPU must have a Vulkan driver: under QEMU that
is the UTM machine, booted with `tools/run.py production aarch64 --graphics vulkan` or driven with
`tools/drive.py run aarch64 --graphics vulkan` (see the OS's
[tools/utm/README.md](../../DesktopOS/tools/utm/README.md)). In Terminal:

```sh
cd /User/Apps/angle_end2end_tests
./angle_end2end_tests --bot-mode --max-processes=2 --gtest_filter='ClearTest.*/ES2_Vulkan'
```

`--bot-mode` runs the tests in batches in child processes, which ANGLE's runner starts with
`posix_spawn`, and carries on past a batch that crashes. Without it every test runs in the one
process. The configurations the tests run are ANGLE's Vulkan ones other than SwiftShader's;
`--gtest_list_tests` lists 38,348 tests across them.

## Results

These ran on 2026-11-03 on aarch64, in the UTM machine (UTM 5.0.8, its QEMU `v10.0.12-utm` with
MoltenVK) on an Apple M4 Mac, in the production images of DesktopOS `e33e8fe8`, with the bundle
built against the SDK of `bd4aca5d` (recorded as `bd4aca5d6215-dirty`). ANGLE's system information
named an Apple GPU, which Venus reports from the host.

- **ES 2 and ES 3, until the GPU stopped answering.** `./angle_end2end_tests --bot-mode
  --max-processes=2 --batch-size=64 --gtest_filter='*/ES2_Vulkan:*/ES3_Vulkan'` selected 5,907
  tests. 405 ran before the guest's GPU driver stopped answering: 292 passed, 57 were skipped by
  ANGLE, 52 failed and 4 crashed. The rest did not run.
- **Failures.** 34 tests could not create a window surface with the EGL config they chose
  (`eglCreateWindowSurface` failed with `EGL_BAD_MATCH`): the EGL config, print-info, GPU test
  config, renderer and extension request tests among them. 12 instanced draws of triangle fans
  (`InstancingTest.*TriFan*`) drew wrong pixels; MoltenVK has no triangle fans, which ANGLE emulates
  when the driver says so, and whether Venus passes that on has not been looked into. 6
  multisampled render-to-texture tests (`MSRTTTest`) read back wrong values, and one of them could
  not link its program.
- **Crashes.** `DrawBuffersTest.Gaps`, `BlendWithGaps` and `ClearWithGaps`, and
  `WebGLCompatibilityTest.DrawBuffers` crashed. Each of the run's six lost contexts followed
  MoltenVK failing to compile a fragment shader, after which the host destroys the test's Venus
  context and Venus in the guest aborts the process, as with Dawn's crashes.
- **The GPU stops answering after the sixth lost context.** The sixth context the host destroyed,
  about a minute into the run, left its batch waiting, and every later batch waited at its first
  submission. Dawn's tests stop the same way; [its results](../dawn/README.md#results) describe
  what was tried and the cause read from the OS's virtio-gpu driver.

A check on 2026-11-03 with the bundle as now built (`--gtest_filter='ClearTest.*/ES2_Vulkan'`)
passed all 24 tests. RADV on the laptop and x86_64 in the OS have not been tried.

## How it is ported

The change is one patch to ANGLE,
[src/third_party/angle](../chromium/patches/src/third_party/angle).

- **Platform.** DesktopOS is a POSIX platform of its own to ANGLE (`ANGLE_PLATFORM_DESKTOPOS`), with
  Linux's system utilities. A program's path is its `AT_EXECFN`. The OS's `dladdr` names an object
  by its soname, not its path, so where it gives no path a module's directory is the program's:
  what a program loads by path is installed beside it, as these tests' libraries are.
- **Vulkan.** The backend opens the system's Vulkan loader, as on Android and Fuchsia, and takes the
  Linux Vulkan displays that need no window system: headless, the default, whose windows are
  `VK_EXT_headless_surface`'s; offscreen, for surfaceless contexts; and dma-buf import. System
  information comes from Vulkan, as on Fuchsia. SwiftShader and the Vulkan validation layers, which
  do not build for DesktopOS, are off, as are the GL and WebGPU backends.
- **The tests.** Their windows are the headless display's, as on a Linux machine with neither X11
  nor Wayland. They allow ANGLE's EGL on Vulkan, other than SwiftShader, as on Fuchsia; DesktopOS is
  not Ozone to them, though Chromium is built for Ozone there. The runner starts child processes
  with `posix_spawn`, since DesktopOS has no fork, and its stack traces leave out `addr2line`,
  which needs fork and `/proc/self/maps`; the OS's crash reporter logs a crashed process's threads.
