# linux-mesa

This port builds [Mesa 26.3.2](https://mesa3d.org)'s GPU drivers for the programs that run in
DesktopOS's Linux, where they reach the computer's GPU through Linux's virtio-gpu driver
([services/vms.md](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#the-gpu)).
They are programs of Linux's, not of DesktopOS's: the [linux](../linux/README.md) port puts them in
its system image, which mounts them in each environment at `/usr/lib/desktop/gpu`. No release holds
the bundle.

Mesa is the release DesktopOS's own drivers are built from (`external/mesa` there), so move both
together.

## Building

```sh
./ports.py build linux-mesa --arch x86_64
```

stages `out/x86_64/LinuxMesa`:

```
gpu/lib/libvulkan_radeon.so        Vulkan on AMD's GPUs (RADV)
gpu/lib/libvulkan_intel.so         Vulkan on Intel's (ANV)
gpu/lib/libEGL_mesa.so.0           EGL, for libglvnd
gpu/lib/libgbm.so.1, gbm/          libgbm, which libEGL_mesa links, and its backend
gpu/lib/libgallium-26.3.2.so       OpenGL: radeonsi on AMD's GPUs and Zink, over ANV, on Intel's
gpu/lib/dri/radeonsi_drv_video.so  VA-API on AMD's GPUs, the same library
gpu/lib/libintel_virtio.so         what linux-media-driver reaches Intel's GPUs through
gpu/lib32                          the same for 32-bit programs, but for libintel_virtio.so
gpu/share                          the manifests that name the drivers, and libdrm's names of GPUs
Licenses                           the notices of what is compiled in
```

It is built only for x86_64, which the computers with these GPUs are. `./ports.py build linux`
builds it too.

## How it is built

- **For any distribution.** A driver is loaded into a program with its environment's C library, so
  the drivers are built against an old one: the sysroot is Debian 11's development packages, which
  [sysroot.json](sysroot.json) names with their digests, for amd64 and i386, from
  [snapshot.debian.org](https://snapshot.debian.org). They need glibc 2.29. libstdc++, libdrm,
  zlib and zstd are linked in, since an environment may have others or none, and the window system's
  libraries (libxcb, libxshmfence, libwayland-client) are the environment's. LLVM is left out: RADV
  and radeonsi compile shaders with ACO, and there is no software renderer.
- **With the SDK's compilers.** clang and lld build for `x86_64-linux-gnu` against the sysroot, and
  again for `i686-linux-gnu` against its own, for 32-bit games and Windows programs. Each has
  manifests of its own, as a loader takes the first it is given that its program can load. Mesa's
  generators are Python, whose modules the recipe downloads; wayland-scanner is built for the build
  machine from the sysroot's release, and so are `mesa_clc` and `vtn_bindgen2`, which compile ANV's internal
  shaders.
- **The native contexts.** AMD's is upstream's (`-Damdgpu-virtio=true`), unchanged. Intel's is
  DesktopOS's own: upstream's layer speaks i915's, which ANV cannot use for Xe3. The
  [patch](patches) has the layer fall back to xe's, whose client is the file DesktopOS's own Mesa
  uses. The SDK has it and the protocol's header
  ([library/sdk.md](https://github.com/desktopos/DesktopOS/blob/master/library/sdk.md)), so a change
  to the protocol there reaches both.
- **Without libelf.** A [patch](patches) has radeonsi build without it where there is no LLVM, whose
  shaders are what it reads.
- **Without libxcb-keysyms.** Mesa uses it only for a key that starts a trace in an X11 window, and
  environments often lack it, which would keep the Vulkan drivers from loading.
- **Beside an environment's own Mesa.** A [patch](patches) leaves the Vulkan drivers without a
  soname. An environment's manifests name its own drivers without a path, and with the same soname
  the C library would take these for them and list the GPU twice.
  Another gives libgallium's symbols a version, as GNU ld does when Mesa asks for it and lld cannot.
  Without one, these libraries would call the functions of an environment's own libgallium in a
  program that has loaded it, as one that uses GLX has, and crash.
- **One GPU, whatever its bus.** A [patch](patches) has X11's Vulkan swapchains, which Zink draws
  OpenGL into too, compare the X server's GPU with their own by device node before PCI address.
  Linux's virtio GPU has no PCI address, and a program that took it for another GPU would copy each
  frame into a linear buffer.
- **Compression in shared memory.** Xe2 and later GPUs compress what is in memory of a compressed
  type, and ANV offers such types for buffers, including those it exports. A [patch](patches)
  compresses memory that is exported or imported only for an image whose modifier says so, since
  nothing else tells the program at the other end, which would read it as noise.
- **Opening the GPU again.** Linux's virtio GPU gives an open file one context, for as long as the file
  is open. A [patch](patches) lets a library that closed the GPU open it again on the same file, in
  the same context, as Chromium does with VA-API.
- **Decoded video through Zink.** A [patch](patches) has Zink offer, for a video format it imports
  as an image for each plane, the layouts all of those images can have. Without it Zink takes only
  linear frames, and a program could not show what Intel's decoder gives it.
- **Names.** Functions of libdrm_amdgpu that have the names of gallium's are renamed, since both are
  in one library here.

## What doesn't work

- GLX, whose vendor library libglvnd finds by a name the X server gives: it is the environment's own
  Mesa's. On Intel's GPUs, Debian 13's draws with Zink over the Vulkan driver here.
- A program in an environment with musl, or whose glibc is older than 2.29, cannot load the drivers.
- `GBM_BACKENDS_PATH` is read by the libgbm of Mesa 21.3 and later, and `VK_ADD_DRIVER_FILES` by
  Vulkan's loader since 1.3.207, so in Debian 11 neither finds these drivers.
- Intel GPUs have OpenGL through Zink alone: iris does not speak xe's native context.
- VLC 3 imports decoded frames without saying how they are laid out, which Zink cannot take, so on
  Intel GPUs it decodes in software.
- `drirc` files are not read. What Mesa says of each application is compiled in.
