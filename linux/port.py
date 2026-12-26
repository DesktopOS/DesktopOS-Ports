"""linux: the Linux that DesktopOS's `linux` command runs programs in, a kernel and a system image. See README.md."""

import gzip
import io
import json
import os
import platform
import shutil
import struct
import subprocess
import sys
import tarfile
from pathlib import Path

ARCHIVE = {
    "url": "https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.11.tar.xz",
    "sha256": "8113b22d40f3b971283e134e5c666b3ad7f3874d9c1e9bbc0356ca3ff6cfc65e",
}
# Linux has files whose names differ only in case.
CASE_SENSITIVE = True
BUNDLE = "Linux"

ARCHITECTURES = ("x86_64", "aarch64")

# Not an application: VmManager reads it.
APPLICATION = None

# Linux's disk and its saved states, which a machine's data volume needs room for.
ROOM = 1 << 30

# The system image's programs: Alpine's root file system as released, until environments of their own exist.
ALPINE = {
    "x86_64": {
        "url": "https://dl-cdn.alpinelinux.org/alpine/v3.25/releases/x86_64/alpine-minirootfs-3.25.1-x86_64.tar.gz",
        "sha256": "b1382140c8e6c1b83d2aa7a1e2f1ea96d049110e9e75f79ea64af63ec0fa5a53",
    },
    "aarch64": {
        "url": "https://dl-cdn.alpinelinux.org/alpine/v3.25/releases/aarch64/alpine-minirootfs-3.25.1-aarch64.tar.gz",
        "sha256": "ec3045bc27d4fdb0a6f4405f7f8a71058477832225c03f853f062e949d442964",
    },
}

# Where Alpine keeps its packages' recipes, by the commit a package was built from, and copies of the archives the
# recipes name.
APORTS = "https://git.alpinelinux.org/aports/tree/main/{origin}?id={commit}"
DISTFILES = "https://distfiles.alpinelinux.org/distfiles/v3.25/"

# The repository a request for source goes to.
REPOSITORY = "https://github.com/DesktopOS/DesktopOS-Ports"

# Docker's engine, which the agent starts for the first connection to it: the static programs Docker releases for Linux,
# but for its command and containerd's, which nothing in Linux runs.
DOCKER_VERSION = "29.10.2"
DOCKER = {
    "x86_64": {
        "url": f"https://download.docker.com/linux/static/stable/x86_64/docker-{DOCKER_VERSION}.tgz",
        "sha256": "6813af07af22b513006ef8c5a06ce9de8e19342274fdd300999ebd11ef5501d9",
    },
    "aarch64": {
        "url": f"https://download.docker.com/linux/static/stable/aarch64/docker-{DOCKER_VERSION}.tgz",
        "sha256": "99b00c61e432feedd1c723fb95c9d8b639e7d46948d527346764f467611d205f",
    },
}
DOCKER_PROGRAMS = ("dockerd", "docker-proxy", "docker-init", "containerd", "containerd-shim-runc-v2", "runc")
# What those have built in that is under the LGPL: Debian 13's, on the day Docker built them, which dockerd's build
# settings give (`go version -m`). It goes with DOCKER_VERSION.
DOCKER_DEBIAN = "https://snapshot.debian.org/archive/debian/20261210T000000Z/pool/main"
DOCKER_LIBRARIES = {
    "glibc, in dockerd, docker-init and runc": f"{DOCKER_DEBIAN}/g/glibc/",
    "libseccomp, in runc": f"{DOCKER_DEBIAN}/libs/libseccomp/",
}
DOCKER_DIRECTORY = "usr/bin"

# musl's <elf.h>, which the kernel's programs for the build machine include and macOS lacks.
MUSL = {
    "url": "https://musl.libc.org/releases/musl-1.2.5.tar.gz",
    "sha256": "a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4",
}

# Where the agent is in the image, which the worker names as the first program.
AGENT = "usr/lib/desktop/agent"

# Where the agent mounts the host's folders shared with Linux, at the same paths as on the host; and the links to the
# home directory in them, as the host's namespace has it, to the opener the agent puts there (agent/links.go), and to
# the time zone (agent/zone.go).
HOST_FOLDERS = ("Desktop", "User", "Volumes")
HOST_LINKS = {
    "Home": "User/Home",
    "usr/local/bin/xdg-open": "/run/desktop/links/xdg-open",
    "usr/local/bin/desktop": "/run/desktop/programs/desktop",
    "etc/localtime": "/run/desktop/localtime",
}

# Files the image adds to Alpine's: resolv.conf names the agent, which answers names by asking the host.
ADDED_FILES = {"etc/resolv.conf": b"nameserver 127.0.0.53\n"}

# The disk's file system as mke2fs makes it, which the agent writes to an empty disk, and where the agent mounts
# the disk. DISK_SIZE is DesktopOS's kDiskSize (services/vms/vmmanager.h).
DISK_TEMPLATE = "usr/lib/desktop/disk.gz"
DISK_MOUNT = "var/lib/desktop"
DISK_SIZE = 1 << 40
DISK_BLOCK = 4096
# The journal's length in MB. ext4 writes all of it in turn and never discards it, so this is what it keeps of the
# host's space; mke2fs would give a terabyte 1 GB.
DISK_JOURNAL = 64
DISK_UUID = "6c696e75-7800-4000-8000-6465736b746f"
DISK_TIME = 1767225600

# What mke2fs makes, written out rather than taken from the build machine's mke2fs.conf. sparse_super2 keeps two
# copies of the superblock and group descriptors where sparse_super keeps eighteen, and flex groups of 1024 groups,
# where mke2fs's are 16, keep the bitmaps in eight places rather than 512. A new disk then takes 2 MB of the host's
# space in 15 runs, where it would take 12 MB in 545.
MKE2FS_CONF = """[defaults]
	base_features = sparse_super2,large_file,filetype,dir_index,ext_attr
	default_mntopts = acl,user_xattr
	blocksize = 4096
	inode_size = 256
	inode_ratio = 16384
	flex_bg_size = 1024

[fs_types]
	ext4 = {
		features = has_journal,extent,huge_file,flex_bg,metadata_csum,64bit,dir_nlink,extra_isize
	}
"""

# The kernel's names for the architectures, and what the worker starts: on x86_64 the ELF file, without its
# symbols, and on aarch64 the image the arm64 boot protocol loads.
KERNEL_ARCHITECTURE = {"x86_64": "x86_64", "aarch64": "arm64"}
KERNEL_TARGET = {"x86_64": "vmlinux", "aarch64": "Image"}
GOARCH = {"x86_64": "amd64", "aarch64": "arm64"}

# virtio-pmem maps the image in blocks of this size.
IMAGE_ALIGNMENT = 2 << 20

# The ports that build Linux's GPU drivers, by architecture, and where the drivers are in the image, which is where they
# were built to be.
GRAPHICS = {"x86_64": ("linux-mesa", "linux-media-driver")}
GRAPHICS_DIRECTORY = "usr/lib/desktop/gpu"

# The port that builds the window bridge, and where the root the agent runs it and the rest of the session in is.
WINDOWS = "linux-windows"
SESSION_DIRECTORY = "usr/lib/desktop/session"
# Where the agent mounts things in it.
SESSION_MOUNTS = ("dev", "proc", "run", "sys", "tmp", "usr/lib/desktop/gpu")


# The kernel's programs for the build machine are built by its own compiler: the toolchain's clang has no macOS SDK. On
# a Mac its linker links them too, not lld.
HOST_COMPILER = ["HOSTCC=/usr/bin/clang", "HOSTCXX=/usr/bin/clang++"]
if sys.platform == "darwin":
    HOST_COMPILER.append("HOSTLDFLAGS=--ld-path=/usr/bin/ld")


def make(port, environment, arguments):
    subprocess.run(
        [port.host_tool("gmake", "make", "make"), "-C", port.source, *arguments], env=environment, check=True
    )


def host_headers(port, environment, toolchain):
    """The headers the kernel's programs for the build machine include that macOS lacks, in two directories: one
    searched before the system's, with musl's <elf.h> and the port's own <byteswap.h> and <endian.h>, and one after
    it, with Linux's interface for the build machine's processor, as a Linux system installs it. Returns the compiler
    arguments that search them."""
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
    searched = f"-I{first} -idirafter {last}"
    if stamp.is_file() and stamp.read_text() == identity:
        return searched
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
    return searched


def build_kernel(port):
    toolchain = Path(port.sdk.description["tools"]["ar"]["resolved"]).parent
    # The kernel's banner, which /proc/version shows, names whoever built it and their computer otherwise.
    environment = dict(os.environ, KBUILD_BUILD_USER="ports", KBUILD_BUILD_HOST="desktopos")
    output = port.build / "kernel"
    arguments = [
        f"O={output}",
        f"ARCH={KERNEL_ARCHITECTURE[port.architecture]}",
        f"LLVM={toolchain}/",
        "CC=" + " ".join([*port.compiler_launcher(), f"{toolchain}/clang"]),
        *HOST_COMPILER,
    ]
    if sys.platform == "darwin":
        # The kernel's scripts are written for GNU sed.
        sed = port.host_tool("gsed", "gnu-sed", "sed").resolve().parent.parent / "libexec" / "gnubin"
        environment["PATH"] = f"{sed}{os.pathsep}{environment['PATH']}"
        arguments.append(f"HOSTCFLAGS={host_headers(port, environment, toolchain)}")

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
    make(port, environment, [*arguments, f"-j{port.jobs(0.5, reserved_gb=2)}", target])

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


def build_disk_template(port):
    """The disk's file system: mke2fs's on an empty sparse file of DISK_SIZE, kept as its blocks that are not
    zeroes, gzipped. A header, the magic DESKEXT4, the file system's length and its block size, comes first; then
    runs of blocks, each its first block's number, its count and its bytes; then a run of none. The UUID and hash
    seed are fixed. mke2fs is told the disk reads as zeroes, which the host's sparse file does, so it zeroes no inode
    table or journal, and ext4 does not either once mounted."""
    mke2fs = port.host_tool("mke2fs", "e2fsprogs", "e2fsprogs")
    configuration = port.build / "mke2fs.conf"
    configuration.write_text(MKE2FS_CONF)
    disk = port.build / "disk.ext4"
    disk.unlink(missing_ok=True)
    with open(disk, "wb") as file:
        file.truncate(DISK_SIZE)
    # The times, for an mke2fs that takes them from either of these.
    environment = dict(
        os.environ,
        MKE2FS_CONFIG=str(configuration),
        E2FSPROGS_FAKE_TIME=str(DISK_TIME),
        SOURCE_DATE_EPOCH=str(DISK_TIME),
    )
    options = f"root_owner=0:0,hash_seed={DISK_UUID},assume_storage_prezeroed=1,nodiscard"
    command = [
        mke2fs,
        "-q",
        "-F",
        "-t",
        "ext4",
        "-b",
        str(DISK_BLOCK),
        "-J",
        f"size={DISK_JOURNAL}",
        "-U",
        DISK_UUID,
        "-E",
        options,
        disk,
    ]
    subprocess.run(command, env=environment, check=True)

    # Only the extents the file holds are read, and of them only blocks that are not zeroes are kept.
    template = port.build / "disk.gz"
    zeroes = bytes(DISK_BLOCK)
    with open(disk, "rb") as source, gzip.GzipFile(template, "wb", mtime=0) as out:
        out.write(b"DESKEXT4" + struct.pack("<QI", DISK_SIZE, DISK_BLOCK))
        descriptor = source.fileno()
        at = 0
        while True:
            try:
                at = os.lseek(descriptor, at, os.SEEK_DATA)
            except OSError:
                break
            end = os.lseek(descriptor, at, os.SEEK_HOLE)
            at -= at % DISK_BLOCK
            run_start, run = None, []
            for block in range(at // DISK_BLOCK, -(-end // DISK_BLOCK)):
                source.seek(block * DISK_BLOCK)
                data = source.read(DISK_BLOCK).ljust(DISK_BLOCK, b"\0")
                if data == zeroes:
                    if run:
                        out.write(struct.pack("<QI", run_start, len(run)) + b"".join(run))
                        run_start, run = None, []
                    continue
                if not run:
                    run_start = block
                run.append(data)
            if run:
                out.write(struct.pack("<QI", run_start, len(run)) + b"".join(run))
            at = -(-end // DISK_BLOCK) * DISK_BLOCK
        out.write(struct.pack("<QI", 0, 0))
    disk.unlink()
    return template


def add_trees(tar, directories, name):
    """Adds what is in each directory beneath one directory, `name`, with files readable by all and links as they
    are."""
    entry = tarfile.TarInfo(f"./{name}")
    entry.type, entry.mode = tarfile.DIRTYPE, 0o755
    tar.addfile(entry)
    found = {}
    for directory in directories:
        for path in directory.iterdir():
            found.setdefault(path.name, []).append(path)
    for leaf, paths in sorted(found.items()):
        path, inside = paths[0], f"{name}/{leaf}"
        if path.is_dir() and not path.is_symlink():
            add_trees(tar, paths, inside)
            continue
        if len(paths) > 1:
            raise SystemExit(f"linux: two ports have a {inside}")
        entry = tarfile.TarInfo(f"./{inside}")
        if path.is_symlink():
            entry.type, entry.linkname, entry.mode = tarfile.SYMTYPE, os.readlink(path), 0o777
            tar.addfile(entry)
            continue
        entry.size, entry.mode = path.stat().st_size, 0o755 if os.access(path, os.X_OK) else 0o644
        with open(path, "rb") as contents:
            tar.addfile(entry, contents)


def build_image(port, agent, template, graphics, windows):
    """System.img: Alpine's files, the agent, Docker's engine, the disk's template, the session's root, the GPU's
    drivers where there are any and where the disk and the host's folders are mounted, as a read-only EROFS image of
    whole blocks, every file root's."""
    alpine = ALPINE[port.architecture]
    combined = port.build / "image.tar"
    with tarfile.open(port.download(alpine["url"], alpine["sha256"])) as source, tarfile.open(combined, "w") as tar:
        for member in source:
            tar.addfile(member, source.extractfile(member) if member.isfile() else None)
        names = set(source.getnames())
        wanted = {
            *Path(AGENT).parents,
            *Path(DISK_TEMPLATE).parents,
            Path(DISK_MOUNT),
            *Path(DISK_MOUNT).parents,
            *map(Path, HOST_FOLDERS),
            *(Path(SESSION_DIRECTORY, name) for name in SESSION_MOUNTS),
            *Path(SESSION_DIRECTORY, "usr/lib/desktop/gpu").parents,
        }
        for directory in sorted(wanted - {Path(".")}, key=lambda path: len(path.parts)):
            if not {str(directory), f"./{directory}"} & names:
                entry = tarfile.TarInfo(f"./{directory}")
                entry.type, entry.mode = tarfile.DIRTYPE, 0o755
                tar.addfile(entry)
        for name, target in HOST_LINKS.items():
            entry = tarfile.TarInfo(f"./{name}")
            entry.type, entry.linkname, entry.mode = tarfile.SYMTYPE, target, 0o777
            tar.addfile(entry)
        for path, contents in ADDED_FILES.items():
            entry = tarfile.TarInfo(f"./{path}")
            entry.size, entry.mode = len(contents), 0o644
            tar.addfile(entry, io.BytesIO(contents))
        for path, file in ((AGENT, agent), (DISK_TEMPLATE, template)):
            entry = tarfile.TarInfo(f"./{path}")
            entry.size, entry.mode = file.stat().st_size, 0o755 if path == AGENT else 0o644
            with open(file, "rb") as contents:
                tar.addfile(entry, contents)
        docker = DOCKER[port.architecture]
        name = f"docker-{DOCKER_VERSION}-{port.architecture}.tgz"
        with tarfile.open(port.download(docker["url"], docker["sha256"], name)) as engine:
            for program in DOCKER_PROGRAMS:
                member = engine.getmember(f"docker/{program}")
                entry = tarfile.TarInfo(f"./{DOCKER_DIRECTORY}/{program}")
                entry.size, entry.mode = member.size, 0o755
                tar.addfile(entry, engine.extractfile(member))
        if graphics:
            add_trees(tar, [bundle / "gpu" for bundle in graphics], GRAPHICS_DIRECTORY)
        add_trees(tar, [windows / "session"], SESSION_DIRECTORY)

    image = port.build / "System.img"
    image.unlink(missing_ok=True)
    # Uncompressed and with no file's end kept beside its inode, which reading in place needs, and with fixed
    # times and identity, so the same files make the same image. Blocks are the guest's page, which reading in
    # place also needs: mkfs.erofs takes the build machine's otherwise, 16 KB on Apple silicon.
    command = [
        port.host_tool("mkfs.erofs", "erofs-utils", "erofs-utils"),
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


def sources(alpine):
    """Source.txt: where the source of what is under the GPL and the LGPL is, and the written offer of it that version 2
    of the GPL asks for (section 3b) where the source is not beside the program. `alpine` is the fields of the image's
    Alpine packages in its package database."""
    built = {}
    for fields in alpine:
        built.setdefault((fields["o"], fields["c"]), []).append(f"{fields['P']} {fields['V']}")
    recipes = [
        f"{', '.join(packages)}:\n    {APORTS.format(origin=origin, commit=commit)}"
        for (origin, commit), packages in sorted(built.items())
    ]
    return "\n".join(
        [
            "This bundle holds programs under the GNU General Public License and the GNU Lesser General Public",
            "License. This file says where their source is, and offers it.",
            "",
            "An offer of the source",
            "",
            "For at least three years after the release that holds this bundle was published, anyone who asks is",
            "given a complete machine-readable copy of the corresponding source of those programs, for no more than",
            "the cost of sending it. Ask by opening an issue that names the release:",
            f"    {REPOSITORY}/issues",
            "",
            "Linux (Kernel)",
            "",
            f"    {ARCHIVE['url']}",
            f"    SHA-256 {ARCHIVE['sha256']}",
            "with the patches in linux/patches, the configuration in linux/config and the script that builds it,",
            f"linux/port.py, at the release's tag in {REPOSITORY}",
            "",
            "Alpine Linux's packages (System.img)",
            "",
            "Each was built from the recipe and patches at the address after it. The recipe names the archive of the",
            f"source, and Alpine keeps copies of those in {DISTFILES}",
            "",
            *recipes,
            "",
            "Debian's packages (System.img)",
            "",
            "Debian.txt, beside this file, names the directory that holds each one's source.",
            "",
            "Docker's programs (System.img)",
            "",
            "These have libraries under the GNU Lesser General Public License built in. The address after each is the",
            "directory that holds its source.",
            "",
            *(f"{library}:\n    {address}" for library, address in DOCKER_LIBRARIES.items()),
            "",
        ]
    )


def licenses(port, image_tar, bundles):
    """The licenses of what the bundle holds: Linux's, a list of the Alpine packages in the image, each with the
    license its package names, Docker's engine's, and those of the bundles whose files it has. With them is where its
    source is."""
    found = {
        "Licenses/Linux.txt": port.source / "COPYING",
        "Licenses/GPL-2.0.txt": port.source / "LICENSES" / "preferred" / "GPL-2.0",
        "Licenses/Linux-syscall-note.txt": port.source / "LICENSES" / "exceptions" / "Linux-syscall-note",
        "Licenses/Apache-2.0.txt": port.source / "LICENSES" / "dual" / "Apache-2.0",
        "Licenses/MIT.txt": port.source / "LICENSES" / "preferred" / "MIT",
    }
    docker = port.build / "Docker.txt"
    docker.write_text(
        f"The system image holds Docker Engine {DOCKER_VERSION}'s programs for Linux, as Docker releases them:\n\n"
        "dockerd and docker-proxy (Moby): Apache-2.0\n"
        "containerd and containerd-shim-runc-v2: Apache-2.0\n"
        "runc: Apache-2.0\n"
        "docker-init (tini): MIT\n"
    )
    found["Licenses/Docker.txt"] = docker
    with tarfile.open(image_tar) as tar:
        database = tar.extractfile("./lib/apk/db/installed").read().decode()
    lines = ["The system image holds these Alpine Linux packages, each under the license named.", ""]
    alpine = []
    for package in database.split("\n\n"):
        fields = dict(line.split(":", 1) for line in package.splitlines() if len(line) > 2 and line[1] == ":")
        if "P" in fields:
            alpine.append(fields)
            lines.append(f"{fields['P']} {fields.get('V', '')}: {fields.get('L', 'unknown')}")
    listing = port.build / "Alpine.txt"
    listing.write_text("\n".join(lines) + "\n")
    found["Licenses/Alpine.txt"] = listing
    offer = port.build / "Source.txt"
    offer.write_text(sources(alpine))
    found["Licenses/Source.txt"] = offer
    for bundle in bundles:
        found.update({f"Licenses/{path.name}": path for path in sorted((bundle / "Licenses").iterdir())})
    return found


def build(port):
    kernel = build_kernel(port)
    agent = build_agent(port)
    graphics = [port.other(name).bundle for name in GRAPHICS.get(port.architecture, ())]
    windows = port.other(WINDOWS).bundle
    image = build_image(port, agent, build_disk_template(port), graphics, windows)
    found = licenses(port, port.build / "image.tar", [*graphics, windows])
    files = {"Kernel": kernel, "System.img": image, **found}
    port.stage(None, files=files)
