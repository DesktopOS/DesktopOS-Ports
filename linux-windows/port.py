"""linux-windows: the window bridge, which makes Linux programs' windows DesktopOS's, and the session it is in. See
README.md."""

import importlib.util
import json
import os
import posixpath
import re
import shutil
import subprocess
from pathlib import Path

# The library the bridge is a compositor with. 0.20 needs newer libraries than Debian 13 has.
WLROOTS_VERSION = "0.19.3"
ARCHIVE = {
    "url": f"https://gitlab.freedesktop.org/wlroots/wlroots/-/releases/{WLROOTS_VERSION}/downloads/"
    f"wlroots-{WLROOTS_VERSION}.tar.gz",
    "sha256": "5d02693175e5afd9af5f10e3e4976d6e9249dc39a90eb17d23fa5f54b125ccc5",
}
BUNDLE = "LinuxWindows"
# The sysroot's Linux headers have files whose names differ only in case.
CASE_SENSITIVE = True
# Not an application: the linux port puts its files in the system image.
APPLICATION = None
RELEASE = False

# The session's programs and libraries: Debian 13's, which packages.json names, from an archive that keeps every release
# of a package.
DEBIAN = "https://snapshot.debian.org/archive/debian/20260801T000000Z"

# wayland-scanner, of the release the sysroot has.
WAYLAND = {
    "url": "https://gitlab.freedesktop.org/wayland/wayland/-/releases/1.23.1/downloads/wayland-1.23.1.tar.xz",
    "sha256": "864fb2a8399e2d0ec39d56e9d9b753c093775beadc6022ce81f441929a81e5ed",
}

# The port whose functions unpack Debian's packages and make a directory once.
SHARED = "linux-mesa"

TARGET = {"x86_64": "x86_64-linux-gnu", "aarch64": "aarch64-linux-gnu"}
PREFIX = "/usr/lib/desktop/windows"
BRIDGE = "usr/bin/desktop-windows"

# The session's root in the bundle, which the agent runs its programs in.
SESSION = "session"

# What the root has of the packages beside the libraries these load: its programs, the libraries they open by name,
# where LIBRARIES is the target's directory of them, and the files they read. A pattern has to match.
PROGRAMS = (
    "usr/bin/sh",
    "usr/bin/Xwayland",
    "usr/bin/xkbcomp",
    "usr/bin/dbus-daemon",
    "usr/bin/pipewire",
    "usr/bin/pipewire-pulse",
    "usr/bin/wireplumber",
    "usr/bin/resvg",
)
OPENED = (
    "LIBRARIES/libEGL.so.1",
    "LIBRARIES/libGL.so.1",
    "LIBRARIES/libGLESv2.so.2",
    "LIBRARIES/libgcc_s.so.1",
    # Without a GPU, Xwayland has the kinds of picture OpenGL draws from this, and without it no GLX, which Steam and
    # games do not start without. Programs draw with their own.
    "LIBRARIES/dri/swrast_dri.so",
    *(
        f"LIBRARIES/pipewire-0.3/libpipewire-module-{name}.so"
        for name in (
            "access",
            "adapter",
            "client-device",
            "client-node",
            # The sink there is when the sound card cannot be used.
            "fallback-sink",
            "link-factory",
            "metadata",
            "profiler",
            "protocol-native",
            "protocol-pulse",
            "rt",
            "session-manager",
            "spa-device-factory",
            "spa-node-factory",
        )
    ),
    *(
        f"LIBRARIES/spa-0.2/{name}.so"
        for name in (
            "alsa/libspa-alsa",
            "audioconvert/libspa-audioconvert",
            "audiomixer/libspa-audiomixer",
            "support/libspa-support",
        )
    ),
    *(
        f"LIBRARIES/wireplumber-0.5/libwireplumber-module-{name}.so"
        for name in (
            "dbus-connection",
            "default-nodes-api",
            "log-settings",
            "lua-scripting",
            "mixer-api",
            "settings",
            "si-audio-adapter",
            "si-node",
            "si-standard-link",
            "standard-event-source",
        )
    ),
)
# What the GPU's drivers load, where there are any: linux puts them in the image's /usr/lib/desktop/gpu.
DRIVERS = {
    "x86_64": tuple(
        f"LIBRARIES/{name}"
        for name in (
            "libX11-xcb.so.1",
            "libdl.so.2",
            "libpthread.so.0",
            "libvulkan.so.1",
            "libxcb-dri3.so.0",
            "libxcb-present.so.0",
            "libxcb-randr.so.0",
            "libxcb-shm.so.0",
            "libxcb-sync.so.1",
            "libxcb-xfixes.so.0",
            "libxshmfence.so.1",
        )
    )
}
DATA = (
    "usr/share/X11/xkb",
    "usr/share/alsa",
    "usr/share/dbus-1/session.conf",
    "usr/share/pipewire/client.conf",
    "usr/share/pipewire/pipewire.conf",
    "usr/share/pipewire/pipewire-pulse.conf",
    "usr/share/wireplumber/scripts",
    "usr/share/wireplumber/wireplumber.conf",
)
# What the port's own session directory adds, by where it goes.
ADDED = {
    "pipewire.conf": "usr/share/pipewire/pipewire.conf.d/10-desktop.conf",
    "pipewire-pulse.conf": "usr/share/pipewire/pipewire-pulse.conf.d/10-desktop.conf",
    "wireplumber.conf": "usr/share/wireplumber/wireplumber.conf.d/10-desktop.conf",
    # X lets in whoever has the name of the user it runs as.
    "passwd": "etc/passwd",
    "group": "etc/group",
    "notifications.service": "usr/share/dbus-1/services/org.freedesktop.Notifications.service",
    "portal.service": "usr/share/dbus-1/services/org.freedesktop.portal.Desktop.service",
    "tray.service": "usr/share/dbus-1/services/org.kde.StatusNotifierWatcher.service",
}
# Which package each of the sysroot's files is from.
OWNERS = "packages.json"

WLROOTS_OPTIONS = {
    "default_library": "static",
    "werror": "false",
    "renderers": "gles2",
    "backends": "",
    "allocators": "gbm",
    "session": "disabled",
    "color-management": "disabled",
    "libliftoff": "disabled",
    "xwayland": "enabled",
    "xcb-errors": "disabled",
    "examples": "false",
}


def shared(port):
    """linux-mesa's recipe, for its functions: the port itself is built for one architecture."""
    path = port.directory.parent / SHARED / "port.py"
    spec = importlib.util.spec_from_file_location("linux_mesa_recipe", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run(command, **keywords):
    subprocess.run([str(part) for part in command], check=True, **keywords)


def unpack_package(deb, root, tools):
    """Unpacks a package's files, and returns their names. A link to an absolute path is made one within the root."""
    names = []
    with tools.members(deb) as tar:
        for member in tar:
            name = posixpath.normpath(member.name)
            if name.startswith(("..", "/")) or name == ".":
                continue
            if name in ("bin", "sbin", "lib", "lib64"):
                continue
            # What a package still has outside /usr, which Debian's own links lead to.
            if name.split("/")[0] in ("bin", "sbin", "lib", "lib64"):
                name = f"usr/{name}"
            path = root / name
            if member.isdir():
                path.mkdir(parents=True, exist_ok=True)
                continue
            path.parent.mkdir(parents=True, exist_ok=True)
            if not path.parent.resolve().is_relative_to(root.resolve()):
                raise SystemExit(f"linux-windows: {deb.name} has a file outside the root: {member.name}")
            path.unlink(missing_ok=True)
            if member.issym():
                target = member.linkname
                if target.startswith("/"):
                    target = posixpath.relpath(target, "/" + posixpath.dirname(name))
                path.symlink_to(target)
            elif member.islnk():
                os.link(root / posixpath.normpath(member.linkname), path)
            elif member.isfile():
                path.write_bytes(tar.extractfile(member).read())
                path.chmod(0o755 if member.mode & 0o100 else 0o644)
            names.append(name)
    return names


def make_sysroot(port, packages, tools, sysroot):
    for name in ("bin", "sbin", "lib", "lib64"):
        (sysroot / "usr" / name).mkdir(parents=True)
        (sysroot / name).symlink_to(f"usr/{name}")
    owners = {}
    for name, package in packages.items():
        deb = port.download(f"{DEBIAN}/{package['path']}", package["sha256"])
        owners.update(dict.fromkeys(unpack_package(deb, sysroot, tools), name))
    (sysroot / OWNERS).write_text(json.dumps(owners))


def wayland_scanner(port, sysroot, tools, directory):
    """wayland-scanner for the build machine."""
    source = directory / "source"
    source.mkdir()
    tools.unpack(port.download(WAYLAND["url"], WAYLAND["sha256"]), source)
    (directory / "config.h").write_text("")
    shutil.copyfile(sysroot / "usr" / "include" / "wayland-version.h", directory / "wayland-version.h")
    files = [source / "src" / "scanner.c", source / "src" / "wayland-util.c"]
    run(["/usr/bin/clang", "-O2", "-w", f"-I{directory}", "-o", directory / "wayland-scanner", *files, "-lexpat"])
    (directory / "wayland-scanner.pc").write_text(
        f"wayland_scanner={directory / 'wayland-scanner'}\n\nName: wayland-scanner\nDescription: wayland-scanner\n"
        f"Version: {WAYLAND['url'].split('/')[-1].removeprefix('wayland-').removesuffix('.tar.xz')}\n"
    )


def cross_file(port, path, toolchain, sysroot, scanner, installed):
    """Meson's description of the target, with the SDK's compilers."""
    target = TARGET[port.architecture]
    common = [f"--target={target}", f"--sysroot={sysroot}"]
    flags = [f"-ffile-prefix-map={port.source}/=", f"-ffile-prefix-map={port.directory}/=", "-fno-plt"]
    flags += [f"-ffile-prefix-map={port.build}/=build/"]
    links = ["-Wl,--build-id=none", "-Wl,--as-needed", "-Wl,-z,relro,-z,now"]
    libraries = [installed / PREFIX.lstrip("/") / "lib" / "pkgconfig"]
    libraries += [sysroot / "usr" / "lib" / target / "pkgconfig", sysroot / "usr" / "share" / "pkgconfig"]
    path.write_text(
        "[binaries]\n"
        f"c = {[*port.compiler_launcher(), str(toolchain / 'clang'), *common]!r}\n"
        "c_ld = 'lld'\n"
        f"ar = '{toolchain / 'llvm-ar'}'\nranlib = '{toolchain / 'llvm-ranlib'}'\nnm = '{toolchain / 'llvm-nm'}'\n"
        f"strip = '{toolchain / 'llvm-strip'}'\n"
        f"pkg-config = 'pkg-config'\nwayland-scanner = '{scanner}'\n"
        "[built-in options]\n"
        f"c_args = {flags!r}\nc_link_args = {links!r}\n"
        "[properties]\nneeds_exe_wrapper = true\n"
        f"sys_root = '{sysroot}'\n"
        f"pkg_config_libdir = {[str(entry) for entry in libraries]!r}\n"
        f"[host_machine]\nsystem = 'linux'\ncpu_family = '{port.architecture}'\ncpu = '{port.architecture}'\n"
        "endian = 'little'\n"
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


def build_bridge(port, tools, toolchain, sysroot):
    """The bridge, with wlroots linked into it."""
    work = port.build
    scanner = tools.made(work / "scanner", WAYLAND, lambda to: wayland_scanner(port, sysroot, tools, to))
    scanner = scanner / "wayland-scanner"
    environment = dict(os.environ)
    # Meson finds lld, and the compilers' own lookups of it, on PATH.
    environment["PATH"] = f"{toolchain}{os.pathsep}{environment['PATH']}"
    native, cross = work / "native.ini", work / "cross.ini"
    native.write_text(
        f"[binaries]\nc = '/usr/bin/clang'\nwayland-scanner = '{scanner}'\n"
        f"[built-in options]\npkg_config_path = '{scanner.parent}'\n"
    )
    installed = work / "installed"
    cross_file(port, cross, toolchain, sysroot, scanner, installed)
    files = (native, cross)
    # pkg-config puts the sysroot before every directory it names, so wlroots is installed within it as well.
    meson(port, environment, port.source, work / "build-wlroots", files, WLROOTS_OPTIONS, installed)
    within = sysroot / PREFIX.lstrip("/")
    within.unlink(missing_ok=True)
    within.parent.mkdir(parents=True, exist_ok=True)
    within.symlink_to(installed / PREFIX.lstrip("/"))
    # The SDK's other headers are DesktopOS's own, and not for a program of Linux's.
    protocol = work / "protocol" / "vms" / "bridge.h"
    protocol.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(port.sdk.path / "include" / "vms" / "bridge.h", protocol)
    options = {"desktop": protocol.parent.parent}
    meson(port, environment, port.directory / "src", work / "build-windows", files, options, installed)
    bridge = work / "desktop-windows"
    shutil.copyfile(installed / PREFIX.lstrip("/") / "bin" / "desktop-windows", bridge)
    run([toolchain / "llvm-strip", "--strip-all", bridge])
    bridge.chmod(0o755)
    return bridge


def needed(toolchain, files):
    """The libraries each of `files`, programs and libraries, names as those it loads."""
    command = [str(toolchain / "llvm-readelf"), "--dynamic-table", "--elf-output-style=LLVM", *map(str, files)]
    printed = subprocess.run(command, check=True, capture_output=True, text=True).stdout
    return {line.split("[")[1].split("]")[0] for line in printed.splitlines() if "NEEDED" in line}


def session_files(port, toolchain, sysroot, bridge):
    """The session's root, as files and links: the bridge, what is wanted of the packages, and every library those
    load."""
    libraries = f"usr/lib/{TARGET[port.architecture]}"
    files, links, waiting = {BRIDGE: bridge}, {}, [bridge]

    def add(name):
        path = sysroot / name
        if name in files or name in links:
            return
        if path.is_symlink():
            links[name] = os.readlink(path)
            add(posixpath.normpath(posixpath.join(posixpath.dirname(name), links[name])))
        elif path.is_dir():
            for child in sorted(path.iterdir()):
                add(f"{name}/{child.name}")
        elif path.is_file():
            files[name] = path
            with open(path, "rb") as file:
                if file.read(4) == b"\x7fELF":
                    waiting.append(path)
        else:
            raise SystemExit(f"linux-windows: Debian's packages have no {name}")

    for name in (*PROGRAMS, *OPENED, *DRIVERS.get(port.architecture, ()), *DATA):
        add(name.replace("LIBRARIES", libraries))
    while waiting:
        found, waiting[:] = needed(toolchain, waiting), []
        for name in sorted(found):
            # PipeWire's modules load each other from where they are.
            beside = f"{libraries}/pipewire-0.3/{name}"
            add(beside if (sysroot / beside).is_file() else f"{libraries}/{name}")
    # The dynamic loader, at the path programs name.
    loader = {"x86_64": "usr/lib64/ld-linux-x86-64.so.2", "aarch64": "usr/lib/ld-linux-aarch64.so.1"}
    add(loader[port.architecture])
    for name, place in ADDED.items():
        files[place] = port.directory / "session" / name
    links.update({"bin": "usr/bin", "lib": "usr/lib", "lib64": "usr/lib64"})
    return files, links


def licenses(port, sysroot, files, sources):
    """wlroots's license, and each Debian package's own whose files the root has, followed by those they name.
    `sources` is packages.json's entry for each package, whose directory in the archive holds its source too."""
    owners = json.loads((sysroot / OWNERS).read_text())
    taken = {path.relative_to(sysroot).as_posix() for path in files.values() if path.is_relative_to(sysroot)}
    packages = {owners[name] for name in taken}
    texts, common = {}, set()
    for package in sorted(packages):
        text = (sysroot / "usr" / "share" / "doc" / package / "copyright").read_text(errors="replace")
        texts.setdefault(text, []).append(package)
        common.update(re.findall(r"/usr/share/common-licenses/([A-Za-z0-9.-]*[A-Za-z0-9])", text))
    addresses = [f"{package}: {DEBIAN}/{Path(sources[package]['path']).parent}/" for package in sorted(packages)]
    parts = [
        "The session's programs and libraries are of these packages of Debian 13's. The directory after each holds its "
        "source, and its license is below.\n\n" + "\n".join(addresses)
    ]
    parts += [f"{', '.join(names)}\n\n{text.strip()}" for text, names in texts.items()]
    for name in sorted(common):
        path = sysroot / "usr" / "share" / "common-licenses" / name
        if path.is_file():
            parts.append(f"/usr/share/common-licenses/{name}\n\n{path.read_text().strip()}")
    debian = port.build / "Debian.txt"
    debian.write_text(f"\n\n{'-' * 80}\n\n".join(parts) + "\n")
    return {"Licenses/wlroots.txt": port.source / "LICENSE", "Licenses/Debian.txt": debian}


def build(port):
    tools = shared(port)
    toolchain = Path(port.sdk.description["tools"]["ar"]["resolved"]).parent
    work = port.build
    work.mkdir(parents=True, exist_ok=True)
    packages = json.loads((port.directory / "packages.json").read_text())[port.architecture]
    recipe = Path(__file__).read_text()
    unpacking = recipe[recipe.index("def unpack_package(") : recipe.index("def wayland_scanner(")]
    sysroot = tools.made(
        work / "sysroot", [DEBIAN, packages, unpacking], lambda to: make_sysroot(port, packages, tools, to)
    )
    bridge = build_bridge(port, tools, toolchain, sysroot)
    files, links = session_files(port, toolchain, sysroot, bridge)
    port.stage(
        None,
        files={f"{SESSION}/{name}": path for name, path in files.items()} | licenses(port, sysroot, files, packages),
        links={f"{SESSION}/{name}": target for name, target in links.items()},
    )
