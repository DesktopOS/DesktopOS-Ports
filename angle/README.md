# angle

This port builds ANGLE's end-to-end tests, `angle_end2end_tests`, as a bundle of the same name:
ANGLE, Chromium's OpenGL ES and EGL, drawing with its Vulkan backend over the OS's Vulkan driver,
which is [Venus](https://github.com/desktopos/DesktopOS/blob/master/ports/mesa/README.md#venus) under UTM and RADV on the laptop's AMD
GPU. It checks the driver stack WebGL and Chromium's GL would use before Chromium's GPU process
depends on it ([next steps](../chromium/README.md#3-the-gpu-process-and-acceleration)). It is built
from the chromium port's checkout, where its patches are (`CHECKOUT` in [port.py](port.py)), and
builds for aarch64 and x86_64.

## Building and installing

```sh
../DesktopOS/tools/toolchain.py bindgen     # once, in the OS checkout: bindgen and libclang
./ports.py build angle --arch aarch64        # or x86_64
```

GN loads only `//third_party/angle/src/tests:angle_end2end_tests` and what it depends on. The build
is in `build/gclient/chromium/src/out/angle-<arch>`. ANGLE's Vulkan backend, which the browser
draws WebGL with too, opens the system's Vulkan loader. It stages `out/<arch>/angle_end2end_tests`:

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
[tools/utm/README.md](https://github.com/desktopos/DesktopOS/blob/master/tools/utm/README.md)). In Terminal:

```sh
cd /User/Apps/angle_end2end_tests
./angle_end2end_tests --bot-mode --max-processes=2 --gtest_filter='ClearTest.*/ES2_Vulkan'
```

`--bot-mode` runs the tests in batches in child processes, which ANGLE's runner starts with
`posix_spawn`, and carries on past a batch that crashes. Without it every test runs in the one
process. The configurations the tests run are ANGLE's Vulkan ones other than SwiftShader's.
ANGLE's runner stops starting tests after its hundredth failure and then writes no results file;
`--max-failures=100000` lets a whole run finish.

## Known problems

Over Venus under UTM with MoltenVK on an Apple GPU:

- **ES 3 is not offered.** ANGLE's Vulkan backend offers ES 3 only on a device that reports
  `VK_EXT_provoking_vertex`'s `provokingVertexLast`, and MoltenVK does not offer the extension for
  the M4, so the ES 3 tests fail to make their context (`eglCreateContext` fails with
  `EGL_BAD_MATCH`) or their window surface. UTM's KosmicKrisp offers it.
- **Window surfaces.** Many tests cannot create a window surface with the EGL config they choose
  (`eglCreateWindowSurface` fails with `EGL_BAD_MATCH`): among them the EGL config, sync,
  context-sharing, print-info, GPU test config and renderer tests.
- **Drawing.** Instanced draws of triangle fans (`InstancingTest.*TriFan*`) draw wrong pixels.
  MoltenVK has no triangle fans, which ANGLE emulates when the driver says so; whether Venus passes
  that on has not been looked into. Multisampled render-to-texture tests (`MSRTTTest`) fail when
  ANGLE initializes an image's memory (`VK_ERROR_FEATURE_NOT_PRESENT`).
- **Crashes.** MoltenVK fails to build some pipelines, most often because Metal refuses a fragment
  shader's outputs ("invalid return type ... for fragment function"), as in `DrawBuffersTest` and
  GLSL tests that write `gl_FragData`. The host then ends the test's Venus context and Venus in the
  guest aborts the process, as with [Dawn's crashes](../dawn/README.md#known-problems).

Not tried: RADV on the laptop, and x86_64 in the OS.

## How it is ported

The change is one patch to ANGLE,
[src/third_party/angle](../chromium/patches/src/third_party/angle).

- **Platform.** DesktopOS is a POSIX platform of its own to ANGLE (`ANGLE_PLATFORM_DESKTOPOS`), with
  Linux's system utilities. A program's path is its `AT_EXECFN`. The OS's `dladdr` names an object
  by its soname, not its path, so where it gives no path a module's directory is the program's:
  what a program loads by path is installed beside it, as these tests' libraries are.
- **Vulkan.** The backend opens the system's Vulkan loader, as on Android and Fuchsia. Its default
  display is DesktopOS's own, whose windows are DesktopOS windows, a channel to one standing for the
  native window, presented through `VK_DESKTOP_window_surface`
  ([the Mesa port](https://github.com/desktopos/DesktopOS/blob/master/ports/mesa/README.md#windows)) where the loader offers it; the
  browser draws its windows through it. Its BGRA and BGRX configs draw into windows: a window
  surface with alpha is presented premultiplied, for the compositor to blend over what is beneath
  it, and one without is opaque. It also takes the Linux Vulkan displays that need no window
  system: headless, whose windows are `VK_EXT_headless_surface`'s, and which these tests ask for
  (`angle_vulkan_display_mode` in [port.py](port.py)); offscreen, for surfaceless contexts; and
  dma-buf import. System
  information comes from Vulkan, as on Fuchsia. SwiftShader and the Vulkan validation layers, which
  do not build for DesktopOS, are off, as are the GL and WebGPU backends.
- **The tests.** Their windows are the headless display's, as on a Linux machine with neither X11
  nor Wayland. They allow ANGLE's EGL on Vulkan, other than SwiftShader, as on Fuchsia; DesktopOS is
  not Ozone to them, though Chromium is built for Ozone there. The runner starts child processes
  with `posix_spawn`, since DesktopOS has no fork, and its stack traces leave out `addr2line`,
  which needs fork and `/proc/self/maps`; the OS's crash reporter logs a crashed process's threads.
