"""linux-mesa: Mesa's GPU drivers for programs in the Linux that DesktopOS runs. See README.md."""

import io
import json
import os
import posixpath
import shutil
import subprocess
import sys
import tarfile
import zipfile
from pathlib import Path

# The release the host's drivers are built from (external/mesa in DesktopOS), so both ends of the native context
# are one release's.
VERSION = "26.3.2"
ARCHIVE = {
    "url": f"https://archive.mesa3d.org/mesa-{VERSION}.tar.xz",
    "sha256": "a517285df253e605b5f5cb3ed600c2b2d44540e32ce46aa118d244bec89b103d",
}
BUNDLE = "LinuxMesa"
# The sysroot's Linux headers have files whose names differ only in case.
CASE_SENSITIVE = True
# The architecture the host's GPUs with a native context are on.
ARCHITECTURES = ("x86_64",)
# Not an application: the linux port puts its files in the system image.
APPLICATION = None
RELEASE = False

TARGET = "x86_64-linux-gnu"

# Where the drivers are in Linux, in the system image and in every environment, and in the bundle.
PREFIX = "/usr/lib/desktop/gpu"
BUNDLE_DRIVERS = "gpu"

# The C library and the rest the drivers are built against: Debian 11's development packages, which sysroot.json
# names, from an archive that keeps every release of a package.
DEBIAN = "https://snapshot.debian.org/archive/debian/20260801T000000Z"

LIBDRM = {
    "url": "https://dri.freedesktop.org/libdrm/libdrm-2.4.134.tar.xz",
    "sha256": "ac5e74d157830eb8bee44c6a6bf3ad49774ef0dd2a72bdad74a8f20308b52a95",
}
# wayland-scanner, of the release the sysroot has: a later one's output calls functions that release lacks.
WAYLAND = {
    "url": "https://wayland.freedesktop.org/releases/wayland-1.18.0.tar.xz",
    "sha256": "4675a79f091020817a98fd0484e7208c8762242266967f55a67776936c2e294d",
}
WAYLAND_PROTOCOLS = {
    "url": "https://gitlab.freedesktop.org/wayland/wayland-protocols/-/releases/1.49/downloads/"
    "wayland-protocols-1.49.tar.xz",
    "sha256": "ec4c8f74942d6dff7ace8b4ce4764f0ef9ff618a935d974ea77edee2ad240b14",
}

# What Mesa's generators import, each with where its packages are in the archive.
PYTHON = "https://files.pythonhosted.org/packages"
PYTHON_MODULES = {
    "mako": {
        "url": f"{PYTHON}/6d/a0/053d6af3e8f871e0073b4a36732d9e65be77a72e5434c31b94f6af78a6bb/"
        "mako-1.4.3-py3-none-any.whl",
        "sha256": "723296007c870bfd6b3f0c3230dba7198096e5269297ebf5e4eff9e7ffa39d4f",
        "from": "mako",
    },
    "packaging": {
        "url": f"{PYTHON}/ba/7b/5504f91c9c2733f693d7759e50ede5d27119d4da7e5836c46d3b5ff81d56/"
        "packaging-26.4-py3-none-any.whl",
        "sha256": "81383611a09c1bc0b08b76e0fd5829d7c6824c65b27a6aee339da133f4233ea2",
        "from": "packaging",
    },
    "markupsafe": {
        "url": f"{PYTHON}/38/9b/e422a865e1d5d57d0e509b4e0bf1c1a70a7f6382c29a5aa428df994c8bc8/markupsafe-3.0.4.tar.gz",
        "sha256": "2e9ad7dd851bf45fab9f75cbff4cb493fee9979e8d8c7c9c3ee119022518edd6",
        "from": "markupsafe-3.0.4/src/markupsafe",
    },
    "yaml": {
        "url": f"{PYTHON}/e8/84/61687654a726c5a28b92f74c70745ee9bf769167e0222135399fe183abbe/pyyaml-6.0.5.tar.gz",
        "sha256": "0a4ff1cc504d5eb9d6b29df2b701379809d9a98a6d30c09a0ae135feb9b3b5f4",
        "from": "pyyaml-6.0.5/lib/yaml",
    },
}

# Libraries linked into the drivers rather than loaded with them, so a program's environment need not have them, and
# one that does is not given the drivers' copy.
STATIC = ("z", "zstd")

# Functions of libdrm_amdgpu that have the names of gallium's. Linux keeps them apart by making libdrm_amdgpu a shared
# library; linked into a driver beside gallium, they need names of their own.
HANDLE_TABLE = ("insert", "remove", "lookup", "fini")

MESA_OPTIONS = {
    "platforms": "x11,wayland",
    # AMD's drivers, and for Intel's Xe3 its Vulkan driver, with OpenGL drawn through it by Zink, since iris does not
    # speak xe's native context.
    "vulkan-drivers": "amd,intel",
    "gallium-drivers": "radeonsi,zink",
    "amdgpu-virtio": "true",
    "intel-virtio-experimental": "true",
    "intel-rt": "disabled",
    "intel-elk": "false",
    # ANV's internal shaders are OpenCL C, compiled by programs built for the build machine.
    "mesa-clc": "system",
    "egl": "enabled",
    "gbm": "enabled",
    "glvnd": "enabled",
    "gles1": "enabled",
    "gles2": "enabled",
    "opengl": "true",
    # GLX needs the vendor's library found by name; see README.md.
    "glx": "disabled",
    "gallium-va": "enabled",
    "video-codecs": "all",
    "llvm": "disabled",
    "build-tests": "false",
    # What drirc.d says of each application is then compiled in, and no drirc file is read.
    "xmlconfig": "disabled",
    "expat": "disabled",
    "zstd": "enabled",
    "shader-cache": "enabled",
    "valgrind": "disabled",
    "libunwind": "disabled",
    "lmsensors": "disabled",
    "android-libbacktrace": "disabled",
    "strip": "true",
}

HOST_OPTIONS = {
    "platforms": "[]",
    "vulkan-drivers": "[]",
    "gallium-drivers": "[]",
    "glx": "disabled",
    "egl": "disabled",
    "gbm": "disabled",
    "opengl": "false",
    "llvm": "enabled",
    "mesa-clc": "enabled",
    # Which is what builds the two programs without a driver that needs them.
    "install-mesa-clc": "true",
    "build-tests": "false",
    "zstd": "disabled",
    "expat": "disabled",
    "xmlconfig": "disabled",
    "valgrind": "disabled",
    "libunwind": "disabled",
    "shader-cache": "disabled",
}

# What the bundle holds of what Mesa installs, beneath PREFIX. The rest is for programs built against this Mesa, and
# for X servers: the DRI drivers.
INSTALLED = (
    "lib/libvulkan_radeon.so",
    "lib/libvulkan_intel.so",
    # What linux-media-driver reaches the GPU through.
    "lib/libintel_virtio.so",
    "lib/libEGL_mesa.so.0",
    "lib/libgallium-*.so",
    "lib/libgbm.so.1",
    "lib/gbm/dri_gbm.so",
    "share/vulkan/icd.d/radeon_icd.x86_64.json",
    "share/vulkan/icd.d/intel_icd.x86_64.json",
    "share/glvnd/egl_vendor.d/50_mesa.json",
)
# The VA-API driver is the same library as gallium, by the name libva looks for.
LINKS = {f"{BUNDLE_DRIVERS}/lib/dri/radeonsi_drv_video.so": f"../libgallium-{VERSION}.so"}


def tool(name, formula):
    """A program of Homebrew's, which keeps one macOS has its own older version of off PATH."""
    for directory in ("/opt/homebrew", "/usr/local"):
        if (path := Path(directory) / "opt" / formula / "bin" / name).is_file():
            return path
    if found := shutil.which(name):
        return Path(found)
    raise SystemExit(f"linux-mesa: building Mesa needs {name}; `brew install {formula}`")


def run(command, **keywords):
    subprocess.run([str(part) for part in command], check=True, **keywords)


def members(deb):
    """The files of a Debian package, as a tar archive: its data.tar, out of the ar archive a package is."""
    with open(deb, "rb") as file:
        if file.read(8) != b"!<arch>\n":
            raise SystemExit(f"linux-mesa: {deb.name} is not a Debian package")
        while header := file.read(60):
            name, size = header[:16].decode().strip().rstrip("/"), int(header[48:58])
            data = file.read(size)
            file.read(size % 2)
            if name.startswith("data.tar"):
                return tarfile.open(fileobj=io.BytesIO(data))
    raise SystemExit(f"linux-mesa: {deb.name} holds no files")


def unpack_deb(deb, sysroot):
    """Unpacks a package's headers, libraries and pkg-config files. A link to an absolute path is made one within the
    sysroot."""
    with members(deb) as tar:
        for member in tar:
            name = posixpath.normpath(member.name)
            if name.startswith(("..", "/")) or not name.startswith(("usr/include", "usr/lib", "usr/share", "lib")):
                continue
            path = sysroot / name
            if member.isdir():
                path.mkdir(parents=True, exist_ok=True)
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            if not path.parent.resolve().is_relative_to(sysroot.resolve()):
                raise SystemExit(f"linux-mesa: {deb.name} has a file outside the sysroot: {member.name}")
            path.unlink(missing_ok=True)
            if member.issym():
                target = member.linkname
                if target.startswith("/"):
                    target = posixpath.relpath(target, "/" + posixpath.dirname(name))
                path.symlink_to(target)
            elif member.isfile():
                path.write_bytes(tar.extractfile(member).read())


def made(directory, identity, make):
    """Makes `directory` with make(directory), once for each `identity`."""
    marker = directory.with_name(directory.name + ".json")
    text = json.dumps(identity, sort_keys=True)
    if directory.is_dir() and marker.is_file() and marker.read_text() == text:
        return directory
    marker.unlink(missing_ok=True)
    shutil.rmtree(directory, ignore_errors=True)
    directory.mkdir(parents=True)
    make(directory)
    marker.write_text(text)
    return directory


def unpack(archive, destination):
    run(["tar", "-xf", archive, "-C", destination, "--strip-components", "1"])


def python_modules(port, directory):
    for name, module in PYTHON_MODULES.items():
        archive = port.download(module["url"], module["sha256"])
        prefix = module["from"] + "/"
        if archive.suffix == ".whl":
            with zipfile.ZipFile(archive) as wheel:
                files = {entry: wheel.read(entry) for entry in wheel.namelist() if entry.startswith(prefix)}
        else:
            with tarfile.open(archive) as tar:
                files = {entry.name: tar.extractfile(entry).read() for entry in tar if entry.isfile()}
        for entry, contents in files.items():
            if entry.startswith(prefix) and entry.endswith(".py") and ".." not in entry.split("/"):
                path = directory / name / entry.removeprefix(prefix)
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(contents)


def make_sysroot(port, packages, sysroot):
    for package in packages.values():
        unpack_deb(port.download(f"{DEBIAN}/{package['path']}", package["sha256"]), sysroot)
    libraries = sysroot / "usr" / "lib" / TARGET
    for name in STATIC:
        (libraries / f"lib{name}.so").unlink()


def libdrm_source(port, directory):
    unpack(port.download(LIBDRM["url"], LIBDRM["sha256"]), directory)
    header = directory / "amdgpu" / "handle_table.h"
    renames = [f"#define handle_table_{name} amdgpu_handle_table_{name}\n" for name in HANDLE_TABLE]
    header.write_text("".join(renames) + header.read_text())


def wayland_scanner(port, sysroot, directory):
    """wayland-scanner for the build machine, which generates the code Mesa speaks Wayland's protocols with."""
    source = directory / "source"
    source.mkdir()
    unpack(port.download(WAYLAND["url"], WAYLAND["sha256"]), source)
    (directory / "config.h").write_text("")
    shutil.copyfile(sysroot / "usr" / "include" / "wayland-version.h", directory / "wayland-version.h")
    files = [source / "src" / "scanner.c", source / "src" / "wayland-util.c"]
    run(["/usr/bin/clang", "-O2", "-w", f"-I{directory}", "-o", directory / "wayland-scanner", *files, "-lexpat"])


def protocol(port, directory):
    """A directory of headers with the host's side of xe's native context, from the SDK: its protocol, and Mesa's
    client of it."""
    shutil.rmtree(directory, ignore_errors=True)
    for name, source in {
        "gpu/xe_native.h": port.sdk.path / "include" / "gpu" / "xe_native.h",
        "mesa/xe_virtio_desktop.c": port.sdk.path / "share" / "mesa" / "xe_virtio_desktop.c",
    }.items():
        (directory / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, directory / name)
    return directory


def host_tools(port, environment, build):
    """mesa_clc and vtn_bindgen2 for the build machine, with Homebrew's LLVM and SPIRV-LLVM-Translator, as the host's
    Mesa builds them. Returns the directory they are in."""
    config = tool("llvm-config", "llvm")
    packages = config.parents[3] / "lib" / "pkgconfig"
    if not (packages / "LLVMSPIRVLib.pc").is_file():
        raise SystemExit(
            "linux-mesa: building Mesa needs the SPIRV-LLVM-Translator; `brew install spirv-llvm-translator`"
        )
    native = build.with_name(build.name + ".ini")
    native.write_text(
        "[binaries]\nc = '/usr/bin/clang'\ncpp = '/usr/bin/clang++'\nobjc = '/usr/bin/clang'\n"
        f"llvm-config = '{config}'\n"
    )
    environment = dict(environment, PKG_CONFIG_PATH=str(packages))
    marker = build / "ports-tools.json"
    identity = json.dumps([ARCHIVE["sha256"], str(config.resolve()), HOST_OPTIONS])
    if not marker.is_file() or marker.read_text() != identity:
        shutil.rmtree(build, ignore_errors=True)
        command = [shutil.which("meson"), "setup", "--wrap-mode=nofallback", "--native-file", native]
        command += [f"-D{name}={value}" for name, value in HOST_OPTIONS.items()]
        run([*command, build, port.source], env=environment)
        marker.write_text(identity)
    programs = [f"src/compiler/{program}" for program in ("clc/mesa_clc", "spirv/vtn_bindgen2")]
    run([shutil.which("ninja"), "-C", build, *programs], env=environment)
    return build / "src" / "compiler"


def cross_file(port, path, toolchain, sysroot, scanner, own_headers):
    """Meson's description of the target. The compilers are the SDK's, with the sysroot's GCC 10 headers and
    libstdc++, which is linked into each driver. Errors and messages that name a source name it from the tree."""
    common = [f"--target={TARGET}", f"--sysroot={sysroot}"]
    flags = [f"-ffile-prefix-map={port.source}/=", f"-ffile-prefix-map={port.build}/=build/", f"-I{own_headers}"]
    links = ["-static-libstdc++", "-static-libgcc", "-Wl,-rpath,$ORIGIN:$ORIGIN/..", "-Wl,--build-id=none"]
    # What is linked in stays inside, where no other library of the program's finds it in place of its own.
    links.append("-Wl,--exclude-libs," + ":".join(f"lib{name}.a" for name in ("drm", "drm_amdgpu", "stdc++", *STATIC)))
    own = sysroot / PREFIX.lstrip("/")
    libraries = [own / "lib" / "pkgconfig", own / "share" / "pkgconfig"]
    libraries += [sysroot / "usr" / "lib" / TARGET / "pkgconfig", sysroot / "usr" / "share" / "pkgconfig"]
    path.write_text(
        "[binaries]\n"
        f"c = {[str(toolchain / 'clang'), *common]!r}\n"
        f"cpp = {[str(toolchain / 'clang++'), *common]!r}\n"
        "c_ld = 'lld'\ncpp_ld = 'lld'\n"
        f"ar = '{toolchain / 'llvm-ar'}'\nranlib = '{toolchain / 'llvm-ranlib'}'\nnm = '{toolchain / 'llvm-nm'}'\n"
        f"strip = '{toolchain / 'llvm-strip'}'\nobjcopy = '{toolchain / 'llvm-objcopy'}'\n"
        # Programs of the build machine's, which Meson and Mesa look for here.
        f"pkg-config = 'pkg-config'\nwayland-scanner = '{scanner}'\nbison = '{tool('bison', 'bison')}'\n"
        "[built-in options]\n"
        f"c_args = {flags!r}\ncpp_args = {flags!r}\n"
        f"c_link_args = {links!r}\ncpp_link_args = {links!r}\n"
        "[properties]\nneeds_exe_wrapper = true\n"
        f"sys_root = '{sysroot}'\n"
        f"pkg_config_libdir = {[str(entry) for entry in libraries]!r}\n"
        "[host_machine]\nsystem = 'linux'\ncpu_family = 'x86_64'\ncpu = 'x86_64'\nendian = 'little'\n"
    )


def meson(port, environment, source, build, files, options, destination):
    """Configures `source` for the target, or leaves a build already configured the same way, builds it, and installs
    it beneath `destination`."""
    marker = build / "ports-options.json"
    arguments = [f"-D{name}={value}" for name, value in options.items()]
    identity = json.dumps(
        {
            "toolchain": port.sdk.description["tools"].get("cc", None),
            "files": [Path(file).read_text() for file in files],
            # What made() says the sysroot was made of: meson keeps what it found there.
            "sysroot": (port.build / "sysroot.json").read_text(),
            "arguments": arguments,
        }
    )
    if not marker.is_file() or marker.read_text() != identity:
        shutil.rmtree(build, ignore_errors=True)
        native, cross = files
        command = [shutil.which("meson"), "setup", "--wrap-mode=nofallback", f"--prefix={PREFIX}", "--libdir=lib"]
        command += ["--buildtype=release", "--native-file", native, "--cross-file", cross]
        run([*command, *arguments, build, source], env=environment)
        marker.write_text(identity)
    run([shutil.which("ninja"), "-C", build], env=environment)
    run([shutil.which("meson"), "install", "-C", build, "--quiet", "--destdir", destination], env=environment)


def drivers(installed, work):
    """The bundle's drivers, by their places in it."""
    root = installed / PREFIX.lstrip("/")
    files = {}
    for pattern in INSTALLED:
        found = sorted(root.glob(pattern))
        if not found:
            raise SystemExit(f"linux-mesa: Mesa installed no {pattern}")
        files.update({f"{BUNDLE_DRIVERS}/{path.relative_to(root)}": path for path in found})
    # The loader would look for a bare name where an environment keeps its own libraries.
    name = "share/glvnd/egl_vendor.d/50_mesa.json"
    vendor = json.loads((root / name).read_text())
    vendor["ICD"]["library_path"] = f"{PREFIX}/lib/{vendor['ICD']['library_path']}"
    manifest = work / "50_mesa.json"
    manifest.write_text(json.dumps(vendor, indent=2) + "\n")
    files[f"{BUNDLE_DRIVERS}/{name}"] = manifest
    # libdrm's names for AMD's GPUs, which it reads from where it was built to be installed.
    files[f"{BUNDLE_DRIVERS}/share/libdrm/amdgpu.ids"] = work / "libdrm" / "data" / "amdgpu.ids"
    return files


def licenses(port, work, sysroot):
    """The notices of the sources the drivers are compiled from, and the licenses of the libraries linked into them
    from Debian's packages."""
    build = work / "build-mesa"
    targets = [
        "src/amd/vulkan/libvulkan_radeon.so",
        "src/intel/vulkan/libvulkan_intel.so",
        "src/intel/dev/libintel_virtio.so",
        f"src/gallium/targets/dri/libgallium-{VERSION}.so",
        "src/egl/libEGL_mesa.so.0.0.0",
        "src/gbm/libgbm.so.1.0.0",
        "src/gbm/backends/dri/dri_gbm.so",
    ]
    command = [shutil.which("ninja"), "-C", build, "-t", "inputs", *targets]
    listed = subprocess.run([str(part) for part in command], check=True, capture_output=True, text=True).stdout
    sources = {Path(os.path.normpath(build / line)) for line in listed.splitlines()}
    sources = sorted(path for path in sources if path.suffix in (".c", ".cc", ".cpp", ".h", ".hpp") and path.is_file())
    mesa = work / "Mesa.txt"
    mesa.write_text(
        port.license_notices("Mesa", port.source, [path for path in sources if path.is_relative_to(port.source)])
    )
    libdrm = work / "libdrm"
    files = [path for name in (".", "amdgpu") for path in (libdrm / name).glob("*.[ch]")]
    notices = work / "libdrm.txt"
    notices.write_text(port.license_notices("libdrm", libdrm, files))
    documents = sysroot / "usr" / "share" / "doc"
    return {
        "Licenses/Mesa.txt": mesa,
        "Licenses/libdrm.txt": notices,
        "Licenses/libstdc++.txt": documents / "gcc-10-base" / "copyright",
        "Licenses/zlib.txt": documents / "zlib1g-dev" / "copyright",
        "Licenses/zstd.txt": documents / "libzstd-dev" / "copyright",
    }


def build(port):
    toolchain = Path(port.sdk.description["tools"]["ar"]["resolved"]).parent
    work = port.build
    work.mkdir(parents=True, exist_ok=True)

    packages = json.loads((port.directory / "sysroot.json").read_text())
    recipe = Path(__file__).read_text()
    unpacking = recipe[recipe.index("def members(") : recipe.index("def libdrm_source(")]
    sysroot = made(work / "sysroot", [DEBIAN, packages, STATIC, unpacking], lambda to: make_sysroot(port, packages, to))
    modules = made(work / "python", PYTHON_MODULES, lambda to: python_modules(port, to))
    scanner = made(work / "scanner", WAYLAND, lambda to: wayland_scanner(port, sysroot, to)) / "wayland-scanner"

    environment = dict(os.environ, PYTHONPATH=str(modules), PYTHONDONTWRITEBYTECODE="1")
    # Meson finds lld, and the compilers' own lookups of it, on PATH.
    environment["PATH"] = f"{toolchain}{os.pathsep}{environment['PATH']}"
    native, cross = work / "native.ini", work / "cross.ini"
    programs = host_tools(port, environment, work / "build-host")
    native.write_text(
        "[binaries]\nc = '/usr/bin/clang'\ncpp = '/usr/bin/clang++'\n"
        f"python3 = '{sys.executable}'\n"
        f"mesa_clc = '{programs / 'clc' / 'mesa_clc'}'\nvtn_bindgen2 = '{programs / 'spirv' / 'vtn_bindgen2'}'\n"
    )
    cross_file(port, cross, toolchain, sysroot, scanner, protocol(port, work / "protocol"))

    # What the drivers are built with that the sysroot lacks, or has an older release of.
    libdrm = made(work / "libdrm", [LIBDRM, HANDLE_TABLE], lambda to: libdrm_source(port, to))
    protocols = made(
        work / "wayland-protocols",
        WAYLAND_PROTOCOLS,
        lambda to: unpack(port.download(WAYLAND_PROTOCOLS["url"], WAYLAND_PROTOCOLS["sha256"]), to),
    )
    drm_options = {
        "default_library": "static",
        "b_staticpic": "true",
        "amdgpu": "enabled",
        **{
            name: "disabled"
            for name in ("intel", "radeon", "nouveau", "vmwgfx", "cairo-tests", "man-pages", "valgrind")
        },
        "udev": "false",
        "tests": "false",
    }
    meson(port, environment, libdrm, work / "build-libdrm", (native, cross), drm_options, sysroot)
    files = (native, cross)
    meson(port, environment, protocols, work / "build-wayland-protocols", files, {"tests": "false"}, sysroot)

    installed = work / "installed"
    shutil.rmtree(installed, ignore_errors=True)
    meson(port, environment, port.source, work / "build-mesa", files, MESA_OPTIONS, installed)
    port.stage(None, files={**drivers(installed, work), **licenses(port, work, sysroot)}, links=LINKS)
