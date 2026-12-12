"""linux: the Linux kernel and system image that DesktopOS's virtual machines run. See README.md."""

import json
import os
import platform
import shutil
import subprocess
import tarfile
from pathlib import Path

ARCHIVE = {
    "url": "https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.8.tar.xz",
    "sha256": "92e118f37ec9971bb20f91144cc5907fac4af7899f60109681ce2462e0e22eec",
}
# Linux has files whose names differ only in case.
CASE_SENSITIVE = True
BUNDLE = "Linux"

ARCHITECTURES = ("x86_64", "aarch64")

# Not an application: the Machines service reads it.
APPLICATION = None

# How DesktopOS will fetch it at first use is not decided, so no release holds it yet.
RELEASE = False

# The system image's programs: Alpine's root file system as released, until environments of their own exist.
ALPINE = {
    "x86_64": {
        "url": "https://dl-cdn.alpinelinux.org/alpine/v3.25/releases/x86_64/alpine-minirootfs-3.25.0-x86_64.tar.gz",
        "sha256": "2ca566adec81d9e0002c2a50366c3a139236bfc9b5763165fd02809613bab568",
    },
    "aarch64": {
        "url": "https://dl-cdn.alpinelinux.org/alpine/v3.25/releases/aarch64/alpine-minirootfs-3.25.0-aarch64.tar.gz",
        "sha256": "d5b86450b26f7c28fd3a9384615e5b7054d1fb16addcabd8444478598dfb7672",
    },
}

# musl's <elf.h>, which the kernel's programs for the build machine include and macOS lacks.
MUSL = {
    "url": "https://musl.libc.org/releases/musl-1.2.5.tar.gz",
    "sha256": "a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4",
}

# Where the agent is in the image, which the monitor names as the first program.
AGENT = "usr/lib/desktop/agent"

# The kernel's names for the architectures, and what the monitor starts: on x86_64 the ELF file, without its
# symbols, and on aarch64 the image the arm64 boot protocol loads.
KERNEL_ARCHITECTURE = {"x86_64": "x86_64", "aarch64": "arm64"}
KERNEL_TARGET = {"x86_64": "vmlinux", "aarch64": "Image"}
GOARCH = {"x86_64": "amd64", "aarch64": "arm64"}

# virtio-pmem maps the image in blocks of this size.
IMAGE_ALIGNMENT = 2 << 20


def tool(name, formula):
    found = shutil.which(name)
    if not found:
        raise SystemExit(f"linux: building the kernel needs {name}; `brew install {formula}`")
    return found


# The toolchain's clang has no macOS SDK, so the kernel's programs for the build machine are built by Apple's, and
# linked by its linker, not lld.
HOST_COMPILER = ["HOSTCC=/usr/bin/clang", "HOSTCXX=/usr/bin/clang++", "HOSTLDFLAGS=--ld-path=/usr/bin/ld"]


def make(port, environment, arguments):
    subprocess.run([tool("gmake", "make"), "-C", port.source, *arguments], env=environment, check=True)


def host_headers(port, environment, toolchain):
    """The headers the kernel's programs for the build machine include that macOS lacks, in two directories: one
    searched before the system's, with musl's <elf.h> and the port's own <byteswap.h> and <endian.h>, and one after
    it, with Linux's interface for the build machine's processor, as a Linux system installs it."""
    directory = port.build / "host"
    stamp = directory / "ports-host.json"
    first, last = directory / "first", directory / "installed" / "include"
    identity = json.dumps(
        {
            "musl": MUSL["sha256"],
            "kernel": ARCHIVE["sha256"],
            "headers": sorted((path.name, path.read_text()) for path in (port.directory / "host").iterdir()),
        }
    )
    if stamp.is_file() and stamp.read_text() == identity:
        return first, last
    shutil.rmtree(directory, ignore_errors=True)
    first.mkdir(parents=True)
    with tarfile.open(port.download(MUSL["url"], MUSL["sha256"])) as archive:
        (first / "elf.h").write_bytes(archive.extractfile("musl-1.2.5/include/elf.h").read())
    for header in (port.directory / "host").iterdir():
        shutil.copyfile(header, first / header.name)
    machine = {"arm64": "arm64", "x86_64": "x86"}[platform.machine()]
    install = [f"O={directory / 'build'}", f"ARCH={machine}", f"LLVM={toolchain}/", *HOST_COMPILER, "headers_install"]
    make(port, environment, [*install, f"INSTALL_HDR_PATH={directory / 'installed'}"])
    stamp.write_text(identity)
    return first, last


def build_kernel(port):
    toolchain = Path(port.sdk.description["tools"]["ar"]["resolved"]).parent
    environment = dict(os.environ)
    # The kernel's scripts are written for GNU sed.
    sed = Path(tool("gsed", "gnu-sed")).resolve().parent.parent / "libexec" / "gnubin"
    environment["PATH"] = f"{sed}{os.pathsep}{environment['PATH']}"

    first, last = host_headers(port, environment, toolchain)
    output = port.build / "kernel"
    arguments = [
        f"O={output}",
        f"ARCH={KERNEL_ARCHITECTURE[port.architecture]}",
        f"LLVM={toolchain}/",
        *HOST_COMPILER,
        f"HOSTCFLAGS=-I{first} -idirafter {last}",
    ]

    fragment = port.directory / "config" / f"{port.architecture}.config"
    stamp = output / "ports-config.json"
    identity = json.dumps({"fragment": fragment.read_text(), "arguments": arguments})
    if not stamp.is_file() or stamp.read_text() != identity:
        output.mkdir(parents=True, exist_ok=True)
        make(port, dict(environment, KCONFIG_ALLCONFIG=str(fragment)), [*arguments, "allnoconfig"])
        if missing := unset_options(fragment, output / ".config"):
            raise SystemExit(f"linux: the configuration lacks {', '.join(missing)}; check what they depend on")
        stamp.write_text(identity)
    target = KERNEL_TARGET[port.architecture]
    make(port, environment, [*arguments, f"-j{os.cpu_count() or 1}", target])

    kernel = port.build / "Kernel"
    if target == "vmlinux":
        subprocess.run([toolchain / "llvm-objcopy", "--strip-all", output / "vmlinux", kernel], check=True)
    else:
        shutil.copyfile(output / "arch" / "arm64" / "boot" / target, kernel)
    return kernel


def unset_options(fragment, configuration):
    """The options the fragment turns on that the configuration does not have, as when one depends on an option
    the fragment leaves off."""
    have = set(configuration.read_text().splitlines())
    wanted = [line for line in fragment.read_text().splitlines() if line.startswith("CONFIG_") and "=n" not in line]
    return [line.split("=")[0] for line in wanted if line not in have]


def build_agent(port):
    go = Path(port.sdk.description["go"]["root"]) / "bin" / "go"
    environment = {name: value for name, value in os.environ.items() if not name.startswith("GO")}
    environment.update(
        GOOS="linux",
        GOARCH=GOARCH[port.architecture],
        CGO_ENABLED="0",
        GOTOOLCHAIN="local",
        GOENV="off",
        GOFLAGS="-mod=mod",
        GOPROXY="off",
        GOCACHE=str(port.build / "go-cache"),
        GOPATH=str(port.build / "go-path"),
    )
    agent = port.build / "agent"
    command = [go, "build", "-trimpath", "-ldflags=-s -w", "-o", agent, "."]
    subprocess.run(command, cwd=port.directory / "agent", env=environment, check=True)
    return agent


def build_image(port, agent):
    """System.img: Alpine's files and the agent, as a read-only EROFS image of whole blocks, every file root's."""
    alpine = ALPINE[port.architecture]
    combined = port.build / "image.tar"
    with tarfile.open(port.download(alpine["url"], alpine["sha256"])) as source, tarfile.open(combined, "w") as tar:
        for member in source:
            tar.addfile(member, source.extractfile(member) if member.isfile() else None)
        directories = Path(AGENT).parents
        for directory in reversed([path for path in directories if str(path) != "."]):
            if str(directory) not in source.getnames() and f"./{directory}" not in source.getnames():
                entry = tarfile.TarInfo(f"./{directory}")
                entry.type, entry.mode = tarfile.DIRTYPE, 0o755
                tar.addfile(entry)
        entry = tarfile.TarInfo(f"./{AGENT}")
        entry.size, entry.mode = agent.stat().st_size, 0o755
        with open(agent, "rb") as file:
            tar.addfile(entry, file)

    image = port.build / "System.img"
    image.unlink(missing_ok=True)
    # Uncompressed and with no file's end kept beside its inode, which reading in place needs, and with fixed
    # times and identity, so the same files make the same image. Blocks are the guest's page, which reading in
    # place also needs: mkfs.erofs takes the build machine's otherwise, 16 KiB on Apple silicon.
    command = [
        tool("mkfs.erofs", "erofs-utils"),
        "--quiet",
        "-b",
        "4096",
        "-Enoinline_data",
        "-T0",
        "-U",
        "00000000-0000-0000-0000-000000000000",
    ]
    subprocess.run([*command, "--tar=f", image, combined], check=True)
    size = image.stat().st_size
    with open(image, "r+b") as file:
        file.truncate(-(-size // IMAGE_ALIGNMENT) * IMAGE_ALIGNMENT)
    return image


def licenses(port, image_tar):
    """The licenses of what the bundle holds: Linux's, and a list of the Alpine packages in the image, each with
    the license its package names."""
    found = {
        "Licenses/Linux.txt": port.source / "COPYING",
        "Licenses/GPL-2.0.txt": port.source / "LICENSES" / "preferred" / "GPL-2.0",
        "Licenses/Linux-syscall-note.txt": port.source / "LICENSES" / "exceptions" / "Linux-syscall-note",
    }
    with tarfile.open(image_tar) as tar:
        database = tar.extractfile("./lib/apk/db/installed").read().decode()
    lines = ["The system image holds these Alpine Linux packages, each under the license named.", ""]
    for package in database.split("\n\n"):
        fields = dict(line.split(":", 1) for line in package.splitlines() if len(line) > 2 and line[1] == ":")
        if "P" in fields:
            lines.append(f"{fields['P']} {fields.get('V', '')}: {fields.get('L', 'unknown')}")
    listing = port.build / "Alpine.txt"
    listing.write_text("\n".join(lines) + "\n")
    found["Licenses/Alpine.txt"] = listing
    return found


def build(port):
    kernel = build_kernel(port)
    agent = build_agent(port)
    image = build_image(port, agent)
    files = {"Kernel": kernel, "System.img": image, **licenses(port, port.build / "image.tar")}
    port.stage(None, files=files)
