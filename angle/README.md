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

These ran on 2026-11-04 on aarch64, in the UTM machine (UTM 5.0.8, its QEMU `v10.0.12-utm` with
MoltenVK 1.4.2) on an Apple M4 Mac, in the production images of DesktopOS `5e6c2bf34`, with the
bundle built against the SDK of `bd4aca5d` (recorded as `bd4aca5d6215-dirty`). ANGLE's system
information named an Apple GPU, which Venus reports from the host.

- **ES 2 and ES 3.** `./angle_end2end_tests --bot-mode --max-processes=2 --batch-size=64
  --max-failures=100000 --gtest_filter='*/ES2_Vulkan:*/ES3_Vulkan'` ran all 5,907 tests it
  selected in 14 minutes. Without `--max-failures`, ANGLE's runner stops starting tests after its
  hundredth failure and writes no results file.
- **ES 2:** of 1,860 tests, 1,367 passed, 260 were skipped by ANGLE, 192 failed, 38 crashed and 3
  ran past ANGLE's 60-second limit (`MaxTextureSizeTest.RenderToTexture`,
  `OcclusionQueriesTest.ExcessiveNumberOfQueries`, `Texture2DTest.ManySupersedingTextureUpdates`).
- **ES 3 is not offered.** Of the 4,047 ES 3 tests, ANGLE skipped 43, and the other 4,004 failed
  to make their context (`eglCreateContext` failed with `EGL_BAD_MATCH`) or their window
  surface. ANGLE's Vulkan backend offers ES 3 only on a device that reports
  `VK_EXT_provoking_vertex`'s `provokingVertexLast`, and the host's MoltenVK does not offer the
  extension for the M4: on 2026-11-04 a program on the Mac, opening UTM 5.0.8's MoltenVK 1.4.2
  directly, found it among the extensions MoltenVK lists for itself but not among the M4 device's,
  with `MVK_CONFIG_USE_METAL_PRIVATE_API` set or not. UTM's KosmicKrisp offers it, with
  `provokingVertexLast`, and with KosmicKrisp as the host's driver ANGLE offered ES 3 to Chromium
  ([chromium](../chromium/README.md#results)).
- **ES 2 failures.** 135 tests could not create a window surface with the EGL config they chose
  (`eglCreateWindowSurface` failed with `EGL_BAD_MATCH`): among them the EGL config, sync,
  context-sharing, print-info, GPU test config and renderer tests. 24 instanced draws of triangle
  fans (`InstancingTest.*TriFan*`) drew wrong pixels; MoltenVK has no triangle fans, which ANGLE
  emulates when the driver says so, and whether Venus passes that on has not been looked into. 23
  multisampled render-to-texture tests (`MSRTTTest`) failed when ANGLE initialized an image's
  memory (`VK_ERROR_FEATURE_NOT_PRESENT`). The other 10 got wrong values back: 4 state-change
  tests, and 2 each of `QCOMTextureLodBiasTest`, `SimpleOperationTest` and `TimerQueriesTest`.
- **Crashes.** 14 `DrawBuffersTest` tests, 11 GLSL tests that write `gl_FragData` or a
  matrix-array varying, 7 `CopyTexImageTest` conversions, 2 `WebGLCompatibilityTest` draw-buffer
  tests and 4 others crashed. The host's log shows MoltenVK failing to build 37 pipelines, 35 for
  their fragment shader and 2 for their vertex shader, most often (30 times) because Metal refused
  a fragment shader's outputs ("invalid return type ... for fragment function"). The host then
  ends the test's Venus context and Venus in the guest aborts the process, as with
  [Dawn's crashes](../dawn/README.md#results).

RADV on the laptop and x86_64 in the OS have not been tried.

On 2026-11-05, `./ports.py build --all --arch all` built it for both architectures against SDKs
exported from OS commit `7f48d7bd7` (recorded as `a8593a1af4d5-dirty`, the export of its tree before
the commits), whose toolchain is LLVM 23.1.5 and Rust 1.99.1. It was not run against them.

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
  ([the Mesa port](../../DesktopOS/ports/mesa/README.md#windows)) where the loader offers it; the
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
