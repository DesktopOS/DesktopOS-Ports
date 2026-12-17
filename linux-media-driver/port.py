"""linux-media-driver: Intel's video driver for programs in the Linux that DesktopOS runs. See README.md."""

import json
import shutil
from pathlib import Path

# The release the host's is (external/media-driver and external/gmmlib in DesktopOS).
VERSION = "26.4.4"
ARCHIVE = {
    "url": f"https://github.com/intel/media-driver/archive/refs/tags/intel-media-{VERSION}.tar.gz",
    "sha256": "f72b39f325046c811d257fa9cdf239f0f91bfdce357586bd6aa7759b685067d3",
}
# The library it lays out surfaces with.
GMMLIB_VERSION = "22.10.2"
GMMLIB = {
    "url": f"https://github.com/intel/gmmlib/archive/refs/tags/intel-gmmlib-{GMMLIB_VERSION}.tar.gz",
    "sha256": "94d0038ef92bb65b86d08f004197c56f8d81f82f9ac7a25c202a88afd653a30b",
}
# VA-API's headers, of the release the host's driver is built against: the sysroot's are too old for this driver.
LIBVA = {
    "url": "https://github.com/intel/libva/releases/download/2.24.1/libva-2.24.1.tar.bz2",
    "sha256": "eec6050b52876f229bd35e9df17cd31a06785e18e6f7990c445b584628483d67",
}
BUNDLE = "LinuxMediaDriver"
ARCHITECTURES = ("x86_64",)
# Not an application: the linux port puts its files in the system image.
APPLICATION = None
RELEASE = False

# The port whose C library and compilers' arguments this is built with, and whose library it reaches the GPU through.
DRIVERS = "linux-mesa"

# Each library keeps to its own functions: the driver has a drmIoctl of its own, which a program's libdrm would
# otherwise stand in for.
LINKS = (
    "-fuse-ld=lld -static-libstdc++ -static-libgcc -Wl,--build-id=none -Wl,-Bsymbolic -Wl,--exclude-libs,libstdc++.a"
)

# The GPUs and features the host's build has: Panther Lake's media, which Wildcat Lake's is, and Meteor, Arrow and
# Lunar Lake's, whose code it builds on.
MEDIA_DRIVER_DEFINITIONS = {
    "ENABLE_KERNELS": "ON",
    "ENABLE_NONFREE_KERNELS": "ON",
    "BUILD_CMRTLIB": "OFF",
    "MEDIA_RUN_TEST_SUITE": "OFF",
    "MEDIA_BUILD_FATAL_WARNINGS": "OFF",
    "INSTALL_DRIVER_SYSCONF": "OFF",
    "GEN8": "OFF",
    "GEN9": "OFF",
    "GEN11": "OFF",
    "GEN12": "OFF",
    "BMG": "OFF",
    "NVL": "OFF",
    "CRI": "OFF",
    # What the driver names after its version, which it would read from the repository it is in.
    "GIT_COMMIT": f"intel-media-{VERSION}",
}


def toolchain_file(path, launcher, compilers, mesa, sysroot, gmm, sources):
    """CMake's description of the target, which is linux-mesa's: the SDK's compilers with its sysroot."""
    target, prefix = mesa.recipe.TARGET, mesa.recipe.PREFIX
    flags = " ".join(f"-ffile-prefix-map={source}/=" for source in sources)
    libraries = [f"{sysroot}/usr/lib/{target}/pkgconfig", f"{sysroot}/usr/share/pkgconfig", f"{gmm}/lib/pkgconfig"]
    path.write_text(
        "set(CMAKE_SYSTEM_NAME Linux)\nset(CMAKE_SYSTEM_PROCESSOR x86_64)\n"
        f'set(CMAKE_SYSROOT "{sysroot}")\n'
        f'set(CMAKE_C_COMPILER "{compilers / "clang"}")\nset(CMAKE_CXX_COMPILER "{compilers / "clang++"}")\n'
        f'set(CMAKE_C_COMPILER_LAUNCHER "{";".join(launcher)}")\n'
        f'set(CMAKE_CXX_COMPILER_LAUNCHER "{";".join(launcher)}")\n'
        f"set(CMAKE_C_COMPILER_TARGET {target})\nset(CMAKE_CXX_COMPILER_TARGET {target})\n"
        f'set(CMAKE_AR "{compilers / "llvm-ar"}")\nset(CMAKE_RANLIB "{compilers / "llvm-ranlib"}")\n'
        f'set(CMAKE_STRIP "{compilers / "llvm-strip"}")\n'
        f'set(CMAKE_C_FLAGS_INIT "{flags}")\nset(CMAKE_CXX_FLAGS_INIT "{flags}")\n'
        f'set(CMAKE_SHARED_LINKER_FLAGS_INIT "{LINKS}")\nset(CMAKE_EXE_LINKER_FLAGS_INIT "{LINKS}")\n'
        "set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)\n"
        "set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)\nset(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)\n"
        # The sysroot's packages give its own directories, which the compilers search already; gmmlib's gives its own.
        f'set(ENV{{PKG_CONFIG_LIBDIR}} "{":".join(libraries)}")\n'
        # Beside the other drivers, and the libraries they share one level up.
        'set(CMAKE_BUILD_WITH_INSTALL_RPATH ON)\nset(CMAKE_INSTALL_RPATH "$ORIGIN;$ORIGIN/..")\n'
        f'set(CMAKE_INSTALL_PREFIX "{prefix}" CACHE PATH "")\n'
    )


def cmake(run, source, build, toolchain, definitions, inputs, targets=()):
    """Configures a CMake build, or leaves one configured the same way, and builds it."""
    marker = build / "ports-options.json"
    identity = json.dumps([toolchain.read_text(), definitions, [Path(path).read_bytes().hex() for path in inputs]])
    if not marker.is_file() or marker.read_text() != identity:
        shutil.rmtree(build, ignore_errors=True)
        command = [shutil.which("cmake"), "-G", "Ninja", "-S", source, "-B", build, "-DCMAKE_BUILD_TYPE=Release"]
        command += [
            f"-DCMAKE_TOOLCHAIN_FILE={toolchain}",
            *(f"-D{name}={value}" for name, value in definitions.items()),
        ]
        run(command)
        marker.write_text(identity)
    run([shutil.which("ninja"), "-C", build, *targets])


def build(port):
    mesa = port.other(DRIVERS)
    run, made, unpack = mesa.recipe.run, mesa.recipe.made, mesa.recipe.unpack
    sysroot = mesa.build / "sysroot"
    layer = mesa.bundle / "gpu" / "lib" / "libintel_virtio.so"
    compilers = Path(port.sdk.description["tools"]["ar"]["resolved"]).parent
    work = port.build
    work.mkdir(parents=True, exist_ok=True)

    gmm_source = made(work / "gmmlib", GMMLIB, lambda to: unpack(port.download(GMMLIB["url"], GMMLIB["sha256"]), to))
    toolchain, gmm_installed = work / "toolchain.cmake", work / "gmmlib-installed"
    toolchain_file(toolchain, port.compiler_launcher(), compilers, mesa, sysroot, gmm_installed, [port.source, work])

    definitions = {"CMAKE_INSTALL_PREFIX": str(gmm_installed), "RUN_TEST_SUITE": "OFF"}
    cmake(run, gmm_source, work / "build-gmmlib", toolchain, definitions, [])
    shutil.rmtree(gmm_installed, ignore_errors=True)
    run([shutil.which("cmake"), "--install", work / "build-gmmlib"])
    gmm = (gmm_installed / "lib" / "libigdgmm.so.12").resolve()

    libva = made(work / "libva", LIBVA, lambda to: unpack(port.download(LIBVA["url"], LIBVA["sha256"]), to))
    # The layer is linked by its path, since it has no package.
    definitions = {
        **MEDIA_DRIVER_DEFINITIONS,
        "LIBVA_INSTALL_PATH": str(libva),
        "CMAKE_SHARED_LINKER_FLAGS": f"{LINKS} {layer}",
    }
    cmake(run, port.source, work / "build-driver", toolchain, definitions, [layer, gmm], ["iHD_drv_video"])

    built = work / "build-driver" / "media_driver" / "iHD_drv_video.so"
    stripped = work / "stripped"
    stripped.mkdir(exist_ok=True)
    for library, name in ((built, "iHD_drv_video.so"), (gmm, "libigdgmm.so.12")):
        run([compilers / "llvm-strip", "--strip-unneeded", "-o", stripped / name, library])
    port.stage(
        None,
        files={
            "gpu/lib/dri/iHD_drv_video.so": stripped / "iHD_drv_video.so",
            "gpu/lib/libigdgmm.so.12": stripped / "libigdgmm.so.12",
            "Licenses/media-driver.txt": port.source / "LICENSE.md",
            "Licenses/gmmlib.txt": gmm_source / "LICENSE.md",
        },
    )
