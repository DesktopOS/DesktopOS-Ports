#!/usr/bin/env python3
"""Build third-party software for DesktopOS against its SDK, and stage it as bundles.

    ports.py list                              the ports and the bundles they make
    ports.py build doom                        for this machine's architecture: build/<arch>/doom -> out/<arch>/Doom
    ports.py build --all --arch all            every port for both architectures
    ports.py test doom                         build, then run the port's checks on this machine
    ports.py install doom                      build, then put the bundle in the OS's production Data.img
    ports.py install doom --mode test          or the test media's
    ports.py install doom --entry /Home/Doom/doom1.wad doom1.wad
                                               and a file of its own
    ports.py release                           build every released port against an OS release's SDKs and
                                               package the bundles in out/release/<version>
    ports.py edit doom                         work/doom: upstream, with the patches as commits
    ports.py save doom                         work/doom's commits, written back as doom/patches
    ports.py crate-edit rustix-1.1.3           work/crates/rustix-1.1.3: the crate, crates/ as commits
    ports.py crate-save rustix-1.1.3           its commits, written back as crates/rustix-1.1.3
    ports.py module-edit golang.org/x/term@v0.34.0
                                               work/modules/golang.org/x/term@v0.34.0: the Go module,
                                               modules/ as commits
    ports.py module-save golang.org/x/term@v0.34.0
                                               its commits, written back as modules/golang.org/x/term@v0.34.0

The SDK is found in ../DesktopOS/out/<arch>/sdk unless --os or --sdk says otherwise. See README.md."""

from __future__ import annotations

import argparse
import ast
import contextlib
import filecmp
import fnmatch
import gzip
import hashlib
import importlib.util
import json
import os
import platform
import plistlib
import re
import shlex
import shutil
import subprocess
import sys
import sysconfig
import tarfile
import tempfile
from collections.abc import Iterable
from pathlib import Path
from types import ModuleType

ROOT = Path(__file__).resolve().parent
ARCHITECTURES = ("aarch64", "x86_64")
# The build machine's own, which QEMU runs on its processor: what a command that names none is for.
NATIVE = "aarch64" if platform.machine() in ("arm64", "aarch64") else "x86_64"
# Changes to crates.io crates, shared by every Rust port: crates/<name>-<version>/*.patch.
CRATE_PATCHES = ROOT / "crates"
# Changes to Go modules, shared by every Go port: modules/<module path>@<version>/*.patch.
MODULE_PATCHES = ROOT / "modules"
# The module cache Go ports vendor through, which `go mod vendor` fills from the network.
GO_MODULES = ROOT / "build" / "go" / "modules"

# Chromium-family upstreams are gclient checkouts rather than submodules: build/gclient/<port>, with
# depot_tools beside them at a pinned revision, never updating itself.
GCLIENT = ROOT / "build" / "gclient"
DEPOT_TOOLS = GCLIENT / "depot_tools"
DEPOT_TOOLS_URL = "https://chromium.googlesource.com/chromium/tools/depot_tools.git"
DEPOT_TOOLS_REVISION = "472f417d5fd8729a823254281151537d3730e8c6"
# What a patched repository of a gclient checkout is reset to: the revision gclient checked out.
GCLIENT_UPSTREAM = "ports-upstream"
GCLIENT_BRANCH = "desktopos"
# Runtime dependencies of a Chromium test that run it on a build machine, not here: Python test runners, their
# configuration, and the wrapper scripts in bin/.
GN_TEST_RUNNERS = ("../../testing/", "../../build/util/", "../../vpython.toml", "bin/")
# The compiler cache builds use when ccache is installed, shared by every port and architecture.
CCACHE = ROOT / "build" / "ccache"
# Crubit, which generates the C++ bindings to Rust that Chromium calls Rust through, where a Chromium checkout has it
# when its recipe adds it, and build/crubit, where it is built for the build machine with the SDK's Rust.
CRUBIT_SOURCE = Path("third_party") / "rust-toolchain-intermediate" / "crubit"
CRUBIT = ROOT / "build" / "crubit"

# Files a recipe downloads, such as an upstream that is a release archive rather than a submodule (ARCHIVE), each
# fetched once and checked against the SHA-256 the recipe names.
DOWNLOADS = ROOT / "build" / "downloads"
# Linux's source has files whose names differ only in case, which a volume that ignores case cannot hold. A recipe that
# sets CASE_SENSITIVE keeps its source, build and work tree on this disk image, which ports.py makes and attaches
# under /Volumes when it is needed.
CASE_SENSITIVE_IMAGE = ROOT / "build" / "case-sensitive.sparseimage"


def fail(message: str) -> None:
    raise SystemExit(f"ports: {message}")


def run(command: list[str], **keywords) -> subprocess.CompletedProcess:
    result = subprocess.run([str(part) for part in command], check=False, **keywords)
    if result.returncode != 0:
        fail(f"command failed ({result.returncode}): {' '.join(str(part) for part in command)}")
    return result


def find(name: str) -> str:
    found = shutil.which(name) or shutil.which(name, path="/opt/homebrew/bin:/usr/local/bin:/usr/bin:/usr/sbin")
    if not found:
        fail(f"{name} was not found on PATH")
    return found


def homebrew_keg(formula: str) -> Path | None:
    """Where Homebrew keeps what it installed of a formula, which for a program macOS has its own version of is off
    PATH. None where the formula, or Homebrew, is not installed."""
    kegs = (Path(prefix) / "opt" / formula for prefix in ("/opt/homebrew", "/usr/local"))
    return next((keg for keg in kegs if keg.is_dir()), None) if sys.platform == "darwin" else None


def host_tool(name: str, homebrew: str, apt: str) -> Path:
    """A program of the build machine's that a build runs, from the Homebrew formula or the Debian package that has
    it, which the error names when it is missing."""
    if keg := homebrew_keg(homebrew):
        for directory in ("bin", "sbin"):
            if (keg / directory / name).is_file():
                return keg / directory / name
    if found := shutil.which(name) or shutil.which(name, path="/opt/homebrew/bin:/usr/local/bin:/usr/bin:/usr/sbin"):
        return Path(found)
    install = f"brew install {homebrew}" if sys.platform == "darwin" else f"sudo apt install {apt}"
    fail(f"{name} was not found; `{install}`")


def host_llvm() -> tuple[Path, Path]:
    """The build machine's llvm-config, of an LLVM with its headers, and the directory of the pkg-config file of the
    SPIRV-LLVM-Translator built with it: what Mesa builds its own OpenCL compiler with."""
    if sys.platform == "darwin":
        config = host_tool("llvm-config", "llvm", "")
        packages = config.parents[3] / "lib" / "pkgconfig"
        missing = "brew install spirv-llvm-translator"
    else:
        versions = [int(path.parts[3].removeprefix("llvm-")) for path in Path("/usr/lib").glob("llvm-*/include/llvm")]
        version = max(versions, default=22)
        config = Path(f"/usr/lib/llvm-{version}/bin/llvm-config")
        packages = Path("/usr/lib") / (sysconfig.get_config_var("MULTIARCH") or ".") / "pkgconfig"
        packages_needed = f"llvm-{version}-dev libclang-{version}-dev libclang-cpp{version}-dev libclc-{version}-dev"
        missing = f"sudo apt install {packages_needed} libllvmspirvlib-{version}-dev spirv-tools-dev"
    if not config.is_file() or not (packages / "LLVMSPIRVLib.pc").is_file():
        fail(f"building Mesa needs LLVM and the SPIRV-LLVM-Translator; `{missing}`")
    return config, packages


def ports() -> list[str]:
    return sorted(path.parent.name for path in ROOT.glob("*/port.py"))


def recipe(name: str) -> ModuleType:
    path = ROOT / name / "port.py"
    if not path.is_file():
        fail(f"no port named {name}; `ports.py list` names them")
    spec = importlib.util.spec_from_file_location(f"port_{name}", path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def upstream(name: str, module: ModuleType) -> Path:
    if hasattr(module, "ARCHIVE"):
        return unpacked_upstream(name, module)
    if hasattr(module, "LINUX"):
        fail(f"{name} is a Linux tool, which has no upstream here")
    path = ROOT / module.UPSTREAM
    if not path.is_dir() or not any(path.iterdir()):
        fail(f"{module.UPSTREAM} is empty; run `git submodule update --init {module.UPSTREAM}`")
    return path


def pinned(path: Path) -> str:
    return run(["git", "-C", path, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()


def download(url: str, sha256: str, name: str | None = None) -> Path:
    """build/downloads/<file>: `url`, fetched once and checked against `sha256`. The file is `name`, or the URL's
    last part, which two downloads may share."""
    DOWNLOADS.mkdir(parents=True, exist_ok=True)
    path = DOWNLOADS / (name or url.rsplit("/", 1)[1])
    if path.is_file() and digest(path) == sha256:
        return path
    partial = path.with_name(path.name + ".partial")
    run(["curl", "--fail", "--location", "--silent", "--show-error", "--output", partial, url])
    if (found := digest(partial)) != sha256:
        partial.unlink()
        fail(f"{url} has the SHA-256 {found}, not the {sha256} its recipe names")
    partial.rename(path)
    return path


def build_root(module: ModuleType) -> Path:
    """Where a port's source copy and build go: build/, or for a recipe that sets CASE_SENSITIVE on a Mac, the
    case-sensitive disk image, attached and first made if need be."""
    if not getattr(module, "CASE_SENSITIVE", False) or sys.platform != "darwin":
        return ROOT / "build"
    if not CASE_SENSITIVE_IMAGE.exists():
        CASE_SENSITIVE_IMAGE.parent.mkdir(parents=True, exist_ok=True)
        # Sparse: it takes only the room its files do, up to the size.
        create = ["hdiutil", "create", "-quiet", "-size", "200g", "-type", "SPARSE", "-fs", "Case-sensitive APFS"]
        run([*create, "-volname", "DesktopOS-Ports", CASE_SENSITIVE_IMAGE])
    attached = plistlib.loads(run(["hdiutil", "info", "-plist"], capture_output=True).stdout)
    entities = None
    for image in attached.get("images", []):
        if Path(image.get("image-path", "")).resolve() == CASE_SENSITIVE_IMAGE.resolve():
            entities = image.get("system-entities", [])
    if entities is None:
        attach = ["hdiutil", "attach", "-nobrowse", "-plist", CASE_SENSITIVE_IMAGE]
        entities = plistlib.loads(run(attach, capture_output=True).stdout).get("system-entities", [])
    for entity in entities:
        if mount := entity.get("mount-point"):
            return Path(mount)
    fail(f"{CASE_SENSITIVE_IMAGE.relative_to(ROOT)} is attached but not mounted")


def unpack(archive: Path, destination: Path) -> None:
    """Unpacks a release archive whose entries are all under one directory into `destination`, without it."""
    shutil.rmtree(destination, ignore_errors=True)
    destination.mkdir(parents=True)
    run(["tar", "-xf", archive, "-C", destination, "--strip-components", "1"])


def unpacked(archive: dict[str, str], tree: Path) -> Path:
    """`tree`: a release archive, given by its `url` and `sha256`, as released, unpacked once for each archive."""
    downloaded = download(archive["url"], archive["sha256"])
    marker = tree.with_name(tree.name + ".json")
    if not tree.is_dir() or not marker.is_file() or marker.read_text() != archive["sha256"]:
        unpack(downloaded, tree)
        marker.write_text(archive["sha256"])
    return tree


def unpacked_upstream(name: str, module: ModuleType) -> Path:
    """<root>/upstream/<port>: the recipe's ARCHIVE."""
    return unpacked(module.ARCHIVE, build_root(module) / "upstream" / name)


def patches(name: str) -> list[Path]:
    return sorted((ROOT / name / "patches").glob("*.patch"))


def patch_owner(name: str, module: ModuleType) -> str:
    """The port whose patches `name` applies: its own, or those of the port its recipe's PATCHES names, for two
    ports of one upstream that build it differently."""
    return getattr(module, "PATCHES", name)


# A patch file holds its commit's subject, message and diff, and not its author, its date or its place in the series:
# this repository's history records who changed what, and a header naming the series' length would change every patch
# whenever one was added. Its hashes have one length, which git otherwise takes from how much of the upstream's history
# the checkout has. The commits ports.py makes of patches are its own, at a fixed date, so applying the same patches
# again makes the same commits.
PATCH_AUTHOR = ("ports.py", "ports@localhost")
PATCH_DATE = "Sat, 1 Jan 2000 00:00:00 +0000"


def write_patches(repository: Path, revisions: str, directory: Path, environment: dict[str, str] | None = None) -> int:
    """Writes the commits `revisions` names in `repository` to `directory` as patch files, numbered in order, and
    returns how many there are."""
    directory.mkdir(parents=True, exist_ok=True)
    export = ["format-patch", "--quiet", "--zero-commit", "--no-signature", "--keep-subject", "--abbrev=10"]
    run(["git", "-C", repository, *export, "-o", directory, revisions], env=environment)
    written = sorted(directory.glob("*.patch"))
    for patch in written:
        patch.write_bytes(without_identity(patch.read_bytes()))
    return len(written)


def without_identity(mail: bytes) -> bytes:
    """A patch git format-patch wrote, without the mbox line it starts with and its From and Date headers."""
    header, separator, rest = mail.partition(b"\n\n")
    kept, dropping = [], False
    for index, line in enumerate(header.split(b"\n")):
        if line[:1] in (b" ", b"\t"):
            if not dropping:
                kept.append(line)
            continue
        dropping = (index == 0 and line.startswith(b"From ")) or line.startswith((b"From:", b"Date:"))
        if not dropping:
            kept.append(line)
    return b"\n".join(kept) + separator + rest


def apply_patches(repository: Path, found: list[Path], environment: dict[str, str] | None = None) -> None:
    """Commits the patches on `repository`'s branch with git am, which stops on one that no longer applies for it to
    be resolved and continued with `git am --continue`."""
    header = f"From: {PATCH_AUTHOR[0]} <{PATCH_AUTHOR[1]}>\nDate: {PATCH_DATE}\n".encode()
    with tempfile.TemporaryDirectory() as scratch:
        mails = []
        for index, patch in enumerate(found):
            mail = Path(scratch) / f"{index:04}.patch"
            mail.write_bytes(header + patch.read_bytes())
            mails.append(mail)
        run(["git", "-C", repository, "am", "--quiet", "--keep", *mails], env=environment)


def sync(source: Path, destination: Path) -> None:
    """Makes `destination` hold what `source` does, rewriting only files whose contents differ, so a build
    of the copy recompiles only what a patch or an upstream update reached. Files keep their modes, so a build's
    own scripts can be run."""
    wanted = set()
    for parent, directories, files in os.walk(source):
        relative = Path(parent).relative_to(source)
        (destination / relative).mkdir(parents=True, exist_ok=True)
        # Symbolic links, to files or directories, broken or not, are copied as links.
        links = [name for name in directories if (Path(parent) / name).is_symlink()]
        for file in [*files, *links]:
            wanted.add(relative / file)
            origin = Path(parent) / file
            target = destination / relative / file
            if origin.is_symlink():
                if not target.is_symlink() or os.readlink(target) != os.readlink(origin):
                    if target.is_symlink() or target.exists():
                        target.unlink()
                    target.symlink_to(os.readlink(origin))
            elif target.is_symlink() or not target.is_file() or not filecmp.cmp(origin, target, shallow=False):
                if target.is_symlink():
                    target.unlink()
                shutil.copyfile(origin, target)
            if not origin.is_symlink() and target.stat().st_mode != origin.stat().st_mode:
                shutil.copymode(origin, target)
    for parent, _, files in os.walk(destination, topdown=False):
        relative = Path(parent).relative_to(destination)
        for file in files:
            if relative / file not in wanted:
                (Path(parent) / file).unlink()
        if not any(Path(parent).iterdir()):
            Path(parent).rmdir()


def patched(name: str, module: ModuleType) -> Path:
    """build/source/<port>: a copy of the upstream with the port's patches applied. An ARCHIVE port's copy is made
    again only when its archive or its patches change, since comparing a tree the size of Linux's takes a while."""
    copy = build_root(module) / "source" / name
    marker = copy.with_name(name + ".json")
    if hasattr(module, "ARCHIVE"):
        found = patches(patch_owner(name, module))
        identity = json.dumps({"archive": module.ARCHIVE["sha256"], "patches": [digest(path) for path in found]})
        if copy.is_dir() and marker.is_file() and marker.read_text() == identity:
            return copy
        marker.unlink(missing_ok=True)
    fresh = copy.with_name(name + ".new")
    shutil.rmtree(fresh, ignore_errors=True)
    shutil.copytree(upstream(name, module), fresh, ignore=shutil.ignore_patterns(".git"), symlinks=True)
    if found := patches(patch_owner(name, module)):
        # The copy is inside this repository, which git apply would otherwise take paths to be relative to.
        environment = dict(os.environ, GIT_CEILING_DIRECTORIES=str(fresh.parent))
        run(["git", "apply", *found], cwd=fresh, env=environment)
    sync(fresh, copy)
    shutil.rmtree(fresh)
    if hasattr(module, "ARCHIVE"):
        marker.write_text(identity)
    return copy


def jobs(gb_each: float, reserved_gb: float) -> int:
    """How many jobs that each take `gb_each` GB of memory to run at once: what fits in the build machine's memory
    past `reserved_gb`, kept for everything else, and no more than the processors this may use."""
    processors = len(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else os.cpu_count() or 1
    memory = os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES") / (1 << 30)
    return max(1, min(processors, int((memory - reserved_gb) / gb_each)))


def compile_jobs() -> int:
    """How many compiles a GN build runs at once: six on a 16 GB Mac, which Ninja's default of a few more jobs than
    processors leaves compressing and swapping memory for most of a build. A compile of Chromium's takes up to 2 GB,
    and the 29 that ran together on a 62 GB machine never took more than 0.9 GB each on average."""
    return jobs(1.5, reserved_gb=7)


def compiler_launcher() -> list[str]:
    """What to put ahead of a compiler that is not the SDK's driver, which puts it there itself: ccache, where it is
    installed. `main` gives it its settings."""
    ccache = shutil.which("ccache") or shutil.which("ccache", path="/opt/homebrew/bin:/usr/local/bin")
    return [ccache] if ccache else []


def use_compiler_cache() -> None:
    """Has every compile this process starts that goes through ccache use CCACHE, and the SDK's driver run its compiles
    through ccache. Where CCACHE has no size yet, it gets a tenth of the disk, from 80 GB to 400."""
    if launcher := compiler_launcher():
        configuration = CCACHE / "ccache.conf"
        if not configuration.is_file():
            CCACHE.mkdir(parents=True, exist_ok=True)
            size = max(80, min(400, shutil.disk_usage(ROOT).total // 10 // 10**9))
            configuration.write_text(f"max_size = {size}G\n")
        os.environ.update(CCACHE_DIR=str(CCACHE), DESKTOP_COMPILER_LAUNCHER=shlex.join(launcher))


def depot_tools() -> dict[str, str]:
    """The environment gclient, GN and the Chromium build scripts run in: depot_tools first on PATH, at
    DEPOT_TOOLS_REVISION, cloned without history the first time, with updates and metrics off."""
    environment = dict(
        os.environ,
        PATH=f"{DEPOT_TOOLS}{os.pathsep}{os.environ.get('PATH', '')}",
        DEPOT_TOOLS_UPDATE="0",
        DEPOT_TOOLS_METRICS="0",
    )
    marker = DEPOT_TOOLS / "python3_bin_reldir.txt"
    if (DEPOT_TOOLS / ".git").is_dir() and pinned(DEPOT_TOOLS) == DEPOT_TOOLS_REVISION and marker.is_file():
        return environment
    if not (DEPOT_TOOLS / ".git").is_dir():
        DEPOT_TOOLS.mkdir(parents=True)
        run(["git", "-C", DEPOT_TOOLS, "init", "--quiet"])
        run(["git", "-C", DEPOT_TOOLS, "remote", "add", "origin", DEPOT_TOOLS_URL])
    run(["git", "-C", DEPOT_TOOLS, "fetch", "--quiet", "--depth", "1", "origin", DEPOT_TOOLS_REVISION])
    run(["git", "-C", DEPOT_TOOLS, "checkout", "--quiet", "--detach", DEPOT_TOOLS_REVISION])
    # Fetches the Python and CIPD clients depot_tools runs everything with. Its last step signs in to
    # Google's services, which fails without credentials and is not needed.
    subprocess.run([DEPOT_TOOLS / "ensure_bootstrap"], env=environment, check=False, stdout=subprocess.DEVNULL)
    if not marker.is_file():
        fail("depot_tools did not bootstrap; run build/gclient/depot_tools/ensure_bootstrap to see why")
    return environment


def gclient_patches(name: str) -> dict[str, list[Path]]:
    """<port>/patches/<repository>/*.patch, by the repository's path in the gclient checkout."""
    directory = ROOT / name / "patches"
    found: dict[str, list[Path]] = {}
    for patch in sorted(directory.rglob("*.patch")):
        found.setdefault(patch.parent.relative_to(directory).as_posix(), []).append(patch)
    return found


def gclient_digest(name: str) -> str:
    digest = hashlib.sha256()
    for repository, files in sorted(gclient_patches(name).items()):
        for patch in files:
            digest.update(f"{repository}/{patch.name}\0".encode() + patch.read_bytes())
    return digest.hexdigest()


def git_output(repository: Path, *arguments: str) -> str:
    return run(["git", "-C", repository, *arguments], capture_output=True, text=True).stdout.strip()


def commit_patches(repository: Path, base: str, patches: list[Path], environment: dict[str, str]) -> str:
    """Commits `patches` on `base` as git am would, and returns the last commit, without a working tree: each is
    applied to a scratch index, so the files of the checkout are left alone until it moves to the result, when git
    rewrites only those that differ. Applying them in the checkout itself returned every patched file to upstream
    and back, which made a build start nearly over whenever one patch changed. The commits are by PATCH_AUTHOR at
    PATCH_DATE, so applying the same patches again makes the same commits."""
    with tempfile.TemporaryDirectory() as scratch:
        index = dict(environment, GIT_INDEX_FILE=os.path.join(scratch, "index"))
        run(["git", "-C", repository, "read-tree", base], env=index)
        parent = git_output(repository, "rev-parse", base)
        for patch in patches:
            message, diff = os.path.join(scratch, "message"), os.path.join(scratch, "diff")
            with open(patch, "rb") as source:
                header = run(
                    ["git", "-C", repository, "mailinfo", "-k", message, diff],
                    stdin=source,
                    capture_output=True,
                    text=True,
                ).stdout
            fields = dict(line.split(": ", 1) for line in header.splitlines() if ": " in line)
            run(["git", "-C", repository, "apply", "--cached", diff], env=index)
            tree = run(["git", "-C", repository, "write-tree"], env=index, capture_output=True, text=True).stdout
            body = Path(message).read_text()
            text = fields.get("Subject", "") + ("\n\n" + body if body.strip() else "\n")
            identity = dict(
                environment,
                GIT_AUTHOR_NAME=PATCH_AUTHOR[0],
                GIT_AUTHOR_EMAIL=PATCH_AUTHOR[1],
                GIT_AUTHOR_DATE=PATCH_DATE,
                GIT_COMMITTER_NAME=PATCH_AUTHOR[0],
                GIT_COMMITTER_EMAIL=PATCH_AUTHOR[1],
                GIT_COMMITTER_DATE=PATCH_DATE,
            )
            parent = run(
                ["git", "-C", repository, "commit-tree", tree.strip(), "-p", parent],
                input=text,
                env=identity,
                capture_output=True,
                text=True,
            ).stdout.strip()
    return parent


def gclient_trimmed(path: Path, spec: dict) -> tuple[str, list[str]]:
    """The solution's DEPS at its revision without the dependencies the recipe's `exclude` patterns match (fnmatch),
    with the dependencies its `fetch` names fetched whatever their condition, and with only the hooks its `hooks`
    names, which the solution is synced with in place of its own: gclient leaves out a git dependency custom_deps
    sets to None, but still fetches CIPD packages and Cloud Storage objects, and custom_deps keeps a dependency's
    condition. Returns the text, and the dependencies it leaves out."""
    tree = ast.parse(git_output(path, "show", f"{spec['revision']}:DEPS"))
    patterns = spec.get("exclude", [])
    fetched = set(spec.get("fetch", []))
    matched = set()
    left = []

    def name(node: ast.expr) -> str | None:
        return node.value if isinstance(node, ast.Constant) else None

    def excluded(node: ast.expr) -> bool:
        found = [pattern for pattern in patterns if fnmatch.fnmatchcase(str(name(node)), pattern)]
        matched.update(found)
        if found:
            left.append(name(node))
        return bool(found)

    for node in tree.body:
        if not (isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name)):
            continue
        variable, value = node.targets[0].id, node.value
        if variable == "deps" and isinstance(value, ast.Dict):
            pairs = [(key, item) for key, item in zip(value.keys, value.values) if not excluded(key)]
            value.keys, value.values = [key for key, _ in pairs], [item for _, item in pairs]
            if unknown := set(patterns) - matched:
                fail(f"GCLIENT exclude matches nothing DEPS names: {', '.join(sorted(unknown))}")
            for key, item in pairs:
                if name(key) in fetched and isinstance(item, ast.Dict):
                    kept = [(k, v) for k, v in zip(item.keys, item.values) if name(k) != "condition"]
                    item.keys, item.values = [k for k, _ in kept], [v for _, v in kept]
                    fetched.discard(name(key))
            if fetched:
                fail(f"GCLIENT fetch names what DEPS does not: {', '.join(sorted(fetched))}")
        elif variable == "recursedeps" and isinstance(value, ast.List):
            # Each entry is a dependency's name, or a name and the file its DEPS is in.
            value.elts = [
                entry for entry in value.elts if not excluded(entry.elts[0] if isinstance(entry, ast.Tuple) else entry)
            ]
        elif variable == "hooks" and "hooks" in spec and isinstance(value, ast.List):
            value.elts = [
                hook
                for hook in value.elts
                if isinstance(hook, ast.Dict)
                and any(
                    isinstance(key, ast.Constant) and key.value == "name" and name(item) in spec["hooks"]
                    for key, item in zip(hook.keys, hook.values)
                )
            ]
    return ast.unparse(tree) + "\n", sorted({entry for entry in left if entry})


def gclient_solution(root: Path, spec: dict) -> tuple[str, list[str]]:
    """Checks the solution's repository out at its revision ahead of gclient, which finds the revision there and
    leaves it, and returns the DEPS file to sync it with: its DEPS less what `exclude` and `hooks` leave out, and
    with what `fetch` names fetched (gclient_trimmed), written beside it as ports.DEPS, and the dependencies it
    leaves out. Fetched at depth one, as gclient would."""
    path = root / spec["name"]
    if not (path / ".git").is_dir():
        path.mkdir(parents=True)
        run(["git", "-C", path, "init", "--quiet"])
        run(["git", "-C", path, "remote", "add", "origin", spec["url"]])
    have = subprocess.run(["git", "-C", path, "cat-file", "-e", f"{spec['revision']}^{{commit}}"], check=False)
    if have.returncode != 0:
        run(["git", "-C", path, "fetch", "--quiet", "--depth", "1", "origin", spec["revision"]])
    if subprocess.run(["git", "-C", path, "rev-parse", "-q", "--verify", "HEAD"], capture_output=True).returncode:
        run(["git", "-C", path, "checkout", "--quiet", "--detach", spec["revision"]])
    trimmed = path / "ports.DEPS"
    text, excluded = gclient_trimmed(path, spec)
    if not trimmed.is_file() or trimmed.read_text() != text:
        trimmed.write_text(text)
    exclude = path / ".git" / "info" / "exclude"
    if "/ports.DEPS" not in exclude.read_text().split():
        exclude.write_text(exclude.read_text() + "/ports.DEPS\n")
    return trimmed.name, excluded


def gclient_checkout(name: str, module: ModuleType) -> Path:
    """build/gclient/<port>: the recipe's GCLIENT solution synced without history, with the port's patches
    applied in place, as commits on a `desktopos` branch in each repository they change. Copying the tree, as
    other ports do, would be tens of gigabytes for Chromium. Synced again when the solution changes and patched
    again when the patches do, refusing to discard a repository's uncommitted changes or unsaved commits."""
    root = GCLIENT / name
    spec = module.GCLIENT
    environment = depot_tools()
    deps_file, excluded = "DEPS", []
    if "exclude" in spec or "hooks" in spec or "fetch" in spec:
        deps_file, excluded = gclient_solution(root, spec)
    solution = {
        "name": spec["name"],
        "url": f"{spec['url']}@{spec['revision']}",
        "deps_file": deps_file,
        "managed": False,
        "custom_deps": spec.get("custom_deps", {}),
        "custom_vars": spec.get("custom_vars", {}),
    }
    text = f"solutions = {json.dumps([solution], indent=2)}\n".replace("null", "None")
    text = text.replace("true", "True").replace("false", "False")
    if deps_file != "DEPS":
        # So a change to what the trimmed DEPS keeps syncs again.
        digest = hashlib.sha256((root / spec["name"] / deps_file).read_bytes()).hexdigest()
        text += f"# {deps_file} {digest}\n"
    marker = root / "ports-gclient.json"
    try:
        state = json.loads(marker.read_text())
    except (OSError, ValueError):
        state = {}
    found = gclient_patches(name)

    def guard(repository: Path, head: str | None) -> None:
        if git_output(repository, "status", "--porcelain", "--untracked-files=no", "--ignore-submodules"):
            fail(f"{repository.relative_to(ROOT)} has uncommitted changes; commit and save them, or discard them")
        if head and git_output(repository, "rev-parse", "HEAD") != head:
            fail(f"{repository.relative_to(ROOT)} has commits `ports.py save {name}` has not written back")

    applied: dict[str, str] = state.get("heads", {})
    if state.get("gclient") != text:
        # gclient checks each repository out at its pinned revision, so patched ones go back there first.
        for repository, head in applied.items():
            guard(root / repository, head)
            run(["git", "-C", root / repository, "checkout", "--quiet", "--detach", GCLIENT_UPSTREAM])
        # gclient leaves an unmanaged solution's own repository where it is, so it moves to the revision here.
        if (root / spec["name"] / ".git").is_dir():
            run(["git", "-C", root / spec["name"], "checkout", "--quiet", "--detach", spec["revision"]])
        root.mkdir(parents=True, exist_ok=True)
        (root / ".gclient").write_text(text)
        run(
            ["gclient", "sync", "--no-history", "--shallow", "--delete_unversioned_trees", "--jobs", "8"],
            cwd=root,
            env=environment,
        )
        # The patches go onto what gclient checked out, which differs from the tagged revision when the solution
        # moved to another release, so each patched repository is tagged again below.
        for repository in sorted({*applied, *found}):
            path = root / repository
            if (path / ".git").exists() and git_output(path, "tag", "--list", GCLIENT_UPSTREAM):
                run(["git", "-C", path, "tag", "--delete", GCLIENT_UPSTREAM], stdout=subprocess.DEVNULL)
        # A dependency the solution leaves out stays on disk if it was fetched from Cloud Storage rather than git,
        # or if it was fetched before the solution left it out. Within the solution's repository, what it tracks
        # stays: a package fetched into a tracked directory is cleaned out of it, and a submodule is left an empty
        # directory, as an unfetched one is, so the repository stays clean.
        left = [path for path, value in solution["custom_deps"].items() if value is None] + excluded
        repository = root / spec["name"]
        for path in left:
            if not (root / path).is_dir():
                continue
            inside = Path(path).relative_to(spec["name"]).as_posix() if path.startswith(spec["name"] + "/") else ""
            tracked = git_output(repository, "ls-files", "--stage", "--", inside) if inside else ""
            if tracked.startswith("160000"):
                shutil.rmtree(root / path)
                (root / path).mkdir()
            elif tracked:
                run(["git", "-C", repository, "clean", "-ffdxq", "--", inside])
            else:
                shutil.rmtree(root / path)
        applied = {}
        state = {"gclient": text}
        marker.write_text(json.dumps(state))

    if state.get("patches") != gclient_digest(name):
        for repository in sorted({*applied, *found}):
            path = root / repository
            if not (path / ".git").exists():
                fail(f"{name}/patches/{repository} names {path.relative_to(ROOT)}, which is not a repository")
            guard(path, applied.get(repository))
            tags = git_output(path, "tag", "--list", GCLIENT_UPSTREAM)
            if not tags:
                if (
                    subprocess.run(["git", "-C", path, "symbolic-ref", "-q", "HEAD"], capture_output=True).returncode
                    == 0
                ):
                    fail(f"{path.relative_to(ROOT)} is on a branch, not at gclient's revision")
                run(["git", "-C", path, "tag", GCLIENT_UPSTREAM])
            if repository in found:
                result = commit_patches(path, GCLIENT_UPSTREAM, found[repository], environment)
                run(["git", "-C", path, "checkout", "--quiet", "-B", GCLIENT_BRANCH, result])
                applied[repository] = result
            else:
                run(["git", "-C", path, "checkout", "--quiet", "--detach", GCLIENT_UPSTREAM])
                run(["git", "-C", path, "branch", "--quiet", "-D", GCLIENT_BRANCH])
                applied.pop(repository, None)
        state.update(patches=gclient_digest(name), heads=applied)
        marker.write_text(json.dumps(state))
    return root / spec["name"]


def checkout_of(name: str, module: ModuleType) -> tuple[str, ModuleType] | None:
    """The gclient port whose checkout `name` builds from, and its recipe: the port itself if it names a GCLIENT
    solution, or the port its CHECKOUT names, so ports of one tree, such as Chromium's tests and its browser, share a
    checkout and its patches. None for a submodule port."""
    if hasattr(module, "GCLIENT"):
        return name, module
    if hasattr(module, "CHECKOUT"):
        owner = recipe(module.CHECKOUT)
        if not hasattr(owner, "GCLIENT"):
            fail(f"{name}'s CHECKOUT names {module.CHECKOUT}, which is not a gclient port")
        return module.CHECKOUT, owner
    return None


def gclient_edit(name: str, module: ModuleType, repositories: list[str]) -> None:
    """Puts each named repository of the checkout, and every one already patched, on its `desktopos` branch, for
    commits that `ports.py save` writes back. The checkout is where a gclient port is edited, since it is the only
    copy and its build is the one to test with."""
    root = GCLIENT / name
    gclient_checkout(name, module)
    marker = root / "ports-gclient.json"
    state = json.loads(marker.read_text())
    heads = state.setdefault("heads", {})
    for repository in repositories:
        path = root / repository
        if not (path / ".git").exists():
            fail(f"{path.relative_to(ROOT)} is not a repository of the checkout")
        if repository in heads:
            continue
        if git_output(path, "status", "--porcelain", "--untracked-files=no", "--ignore-submodules"):
            fail(f"{path.relative_to(ROOT)} has uncommitted changes")
        if not git_output(path, "tag", "--list", GCLIENT_UPSTREAM):
            run(["git", "-C", path, "tag", GCLIENT_UPSTREAM])
        run(["git", "-C", path, "checkout", "--quiet", "-B", GCLIENT_BRANCH, GCLIENT_UPSTREAM])
        heads[repository] = git_output(path, "rev-parse", "HEAD")
    marker.write_text(json.dumps(state))
    for repository in sorted(heads):
        print(f"ports: commit in {(root / repository).relative_to(ROOT)} on {GCLIENT_BRANCH}")


def gclient_save(name: str) -> None:
    """Writes each edited repository's `desktopos` commits back as <port>/patches/<repository>, and records them
    as applied, so the next build does not apply them again."""
    root = GCLIENT / name
    marker = root / "ports-gclient.json"
    state = json.loads(marker.read_text())
    directory = ROOT / name / "patches"
    shutil.rmtree(directory, ignore_errors=True)
    heads = {}
    for relative in sorted(state.get("heads", {})):
        repository = root / relative
        if git_output(repository, "status", "--porcelain", "--untracked-files=no", "--ignore-submodules"):
            fail(f"{repository.relative_to(ROOT)} has uncommitted changes; commit them first")
        output = directory / relative
        count = write_patches(repository, f"{GCLIENT_UPSTREAM}..{GCLIENT_BRANCH}", output)
        if count:
            heads[relative] = git_output(repository, "rev-parse", GCLIENT_BRANCH)
        print(f"ports: wrote {count} patch(es) to {output.relative_to(ROOT)}")
    for empty in sorted(directory.rglob("*"), reverse=True) if directory.is_dir() else []:
        if empty.is_dir() and not any(empty.iterdir()):
            empty.rmdir()
    state.update(patches=gclient_digest(name), heads=heads)
    marker.write_text(json.dumps(state))


def inside(name: str) -> Path:
    """A bundle-relative path, refused if it is absolute or climbs out of the bundle."""
    relative = Path(name)
    if relative.is_absolute() or ".." in relative.parts:
        fail(f"bundle file must have a relative path: {name}")
    return relative


def replace_libc(vendored: Path, source: Path) -> None:
    """Replaces a vendored release of the libc crate with `source`, keeping the release's version and package
    checksum. Its files go unchecked."""
    package = json.loads((vendored / ".cargo-checksum.json").read_text()).get("package")
    version = re.search(r'^version = "([^"]+)"', (vendored / "Cargo.toml").read_text(), re.M).group(1)
    shutil.rmtree(vendored)
    shutil.copytree(source, vendored)
    manifest = vendored / "Cargo.toml"
    text = re.sub(r'^version = "[^"]+"', f'version = "{version}"', manifest.read_text(), count=1, flags=re.M)
    manifest.write_text(text)
    (vendored / ".cargo-checksum.json").write_text(json.dumps({"files": {}, "package": package}))


def module_cache_name(module: str) -> str:
    """A Go module path as the module cache spells it: an upper-case letter as ! and the letter in lower case."""
    return re.sub(r"[A-Z]", lambda match: "!" + match.group(0).lower(), module)


def go_version_key(version: str) -> tuple[int, ...]:
    """A module version's release, for comparing two: v1.2.3 and any suffix after it, as pseudo-versions have."""
    match = re.match(r"v(\d+)\.(\d+)\.(\d+)", version)
    if not match:
        fail(f"{version} is not a Go module version")
    return tuple(int(part) for part in match.groups())


def vendored_modules(listing: Path) -> dict[str, str]:
    """The modules a vendor directory's modules.txt names, with their versions."""
    found = {}
    for line in listing.read_text().splitlines():
        if match := re.match(r"# (\S+) (v\S+)", line):
            found[match.group(1)] = match.group(2)
    return found


def module_patch_directories() -> list[Path]:
    """modules/<module path>@<version>, one for each module release with patches."""
    if not MODULE_PATCHES.is_dir():
        return []
    return sorted(path for path in MODULE_PATCHES.rglob("*@*") if path.is_dir())


def go_environment(**settings: str) -> dict[str, str]:
    """The environment for the toolchain's go: none of the person's own Go settings, which would reach the build."""
    environment = {
        name: value for name, value in os.environ.items() if not name.startswith("GO") and name != "CGO_ENABLED"
    }
    environment.update(GOTOOLCHAIN="local", GOENV="off", **settings)
    return environment


class SDK:
    def __init__(self, path: Path) -> None:
        self.path = path.resolve()
        description = self.path / "share" / "desktop-sdk.json"
        if not description.is_file():
            fail(f"no SDK at {self.path}; export one with `ninja -C {self.path.parent} sdk`")
        self.description = json.loads(description.read_text())
        self.architecture = self.description["architecture"]

    def fingerprint(self) -> str:
        """Changes whenever an export changes a library, a program or the description. Nothing in a port's own
        build tracks the base libraries the driver adds to every link, libraries pkg-config names, or the flags the
        driver adds to every compile."""
        digest = hashlib.sha256()
        files = [
            *(self.path / "lib").rglob("*"),
            *(self.path / "bin").iterdir(),
            self.path / "share" / "desktop-sdk.json",
        ]
        for path in sorted(files):
            if path.is_file():
                status = path.stat()
                digest.update(f"{path.relative_to(self.path)} {status.st_size} {status.st_mtime_ns}\n".encode())
        return digest.hexdigest()

    def exports(self) -> set[str]:
        return {path.name for path in (self.path / "lib").iterdir() if ".so" in path.name}

    def soname(self, library: Path) -> str:
        readelf = Path(self.description["tools"]["ar"]["path"]).with_name("llvm-readelf")
        dynamic = run([readelf, "--dynamic-table", library], capture_output=True, text=True).stdout
        match = re.search(r"Library soname: \[(.+?)\]", dynamic)
        return match.group(1) if match else library.name


class Port:
    """What a recipe's build(port) is given."""

    # What a recipe runs of the build machine's own, beside what the SDK has.
    host_tool = staticmethod(host_tool)
    host_llvm = staticmethod(host_llvm)
    jobs = staticmethod(jobs)
    compiler_launcher = staticmethod(compiler_launcher)

    def __init__(self, name: str, module: ModuleType, sdk: SDK) -> None:
        self.name = name
        self.recipe = module
        self.sdk = sdk
        self.architecture = sdk.architecture
        self.directory = ROOT / name
        # A port whose BUNDLE is None builds a library for other ports, and stages nothing.
        self.bundle = ROOT / "out" / self.architecture / module.BUNDLE if module.BUNDLE else None
        if checkout := checkout_of(name, module):
            # GN keeps its build directory inside the source tree its paths are relative to, one per port, since
            # ports sharing a checkout build with arguments of their own.
            self.source = gclient_checkout(*checkout)
            self.build = self.source / "out" / f"{name}-{self.architecture}"
        elif hasattr(module, "LINUX"):
            # A Linux tool's upstream is an image, which the OS fetches as it is first opened.
            self.source = self.directory
            self.build = build_root(module) / self.architecture / name
        else:
            self.source = patched(name, module)
            self.build = build_root(module) / self.architecture / name

    @property
    def installed(self) -> str:
        """Where the bundle is installed, for the paths a build records."""
        return f"/User/Apps/{self.bundle.name if self.bundle else self.name}"

    @property
    def prefix(self) -> Path:
        """Where library() installs the libraries the port builds: their include, lib and lib/pkgconfig."""
        return self.build.with_name(f"{self.name}-prefix")

    def other(self, name: str) -> Port:
        """Builds another port for the same architecture, once however many ask for it, for a port whose bundle holds
        what the other builds or that builds against it."""
        key = (name, self.architecture)
        if key not in built_for_others:
            port = Port(name, recipe(name), self.sdk)
            port.recipe.build(port)
            built_for_others[key] = port
        return built_for_others[key]

    def license_notices(self, title: str, root: Path, sources: Iterable[Path]) -> str:
        """The license notices `sources` carry, each once with the files it is in, for an upstream whose files hold
        their own rather than sharing a license file. Paths are given relative to `root`."""
        tool = self.sdk.path / "share" / "license_notices.py"
        if not tool.is_file():
            fail(f"{self.sdk.path} has no share/license_notices.py; export the SDK again")
        spec = importlib.util.spec_from_file_location("license_notices", tool)
        assert spec and spec.loader
        collector = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(collector)
        return collector.collect(title, str(root), [str(path) for path in sources])

    def cmake(self, source: Path, name: str, options: dict[str, str] | None = None) -> Path:
        """Builds an upstream CMake dependency with the SDK toolchain, beside the port's Meson build."""
        directory = self.build.with_name(f"{self.name}-{name}")
        marker = directory / "ports-sdk.json"
        current = {"sdk": str(self.sdk.path), "fingerprint": self.sdk.fingerprint()}
        try:
            previous = json.loads(marker.read_text())
        except (OSError, ValueError):
            previous = {}
        if previous != current:
            shutil.rmtree(directory, ignore_errors=True)
        run(
            [
                find("cmake"),
                "-G",
                "Ninja",
                "-S",
                source,
                "-B",
                directory,
                f"-DCMAKE_TOOLCHAIN_FILE={self.sdk.path / 'share' / 'toolchain.cmake'}",
                "-DCMAKE_BUILD_TYPE=Release",
                *[f"-D{key}={value}" for key, value in (options or {}).items()],
            ]
        )
        # Recorded before building, so a build that stops partway carries on from where it got to.
        marker.write_text(json.dumps(current))
        run([find("cmake"), "--build", directory])
        return directory

    def archive(self, name: str, archive: dict[str, str]) -> Path:
        """build/upstream/<port>-<name>: a release archive the port builds beside its upstream, such as a library's,
        given as ARCHIVE is."""
        return unpacked(archive, build_root(self.recipe) / "upstream" / f"{self.name}-{name}")

    def library(self, source: Path, name: str, options: dict[str, str] | None = None, uses: list[Path] = ()) -> Path:
        """Builds a library the SDK does not have with its own Meson build, statically and in
        build/<arch>/<port>-<name>, installs it in the port's `prefix` for what the port builds next to link, and
        returns the prefix. `uses` are the prefixes of other ports whose libraries it needs beside the port's own. A
        new export, or new options, start the build over."""
        directory = self.build.with_name(f"{self.name}-{name}")
        marker = directory / "ports-sdk.json"
        prefixes = [self.prefix, *uses]
        current = {
            "sdk": str(self.sdk.path),
            "fingerprint": self.sdk.fingerprint(),
            "options": options or {},
            "uses": [str(prefix) for prefix in uses],
        }
        try:
            previous = json.loads(marker.read_text())
        except (OSError, ValueError):
            previous = {}
        if previous != current:
            shutil.rmtree(directory, ignore_errors=True)
            directory.mkdir(parents=True)
            packages = [self.sdk.path / "lib" / "pkgconfig", *[prefix / "lib" / "pkgconfig" for prefix in prefixes]]
            lines = ["[properties]", f"pkg_config_libdir = {[str(package) for package in packages]}"]
            # What a build would learn of the C library by running a program.
            lines += [f"{known} = true" for known in ("have_c99_vsnprintf", "have_c99_snprintf", "have_unix98_printf")]
            lines += ["[built-in options]"]
            for language in ("c", "cpp"):
                compiling = [f"-I{prefix / 'include'}" for prefix in prefixes]
                linking = [f"-L{prefix / 'lib'}" for prefix in prefixes]
                lines += [f"{language}_args = {compiling}", f"{language}_link_args = {linking}"]
            cross = directory.with_name(directory.name + ".ini")
            cross.write_text("\n".join(lines) + "\n")
            run(
                [
                    find("meson"),
                    "setup",
                    "--cross-file",
                    self.sdk.path / "share" / "meson-cross.ini",
                    "--cross-file",
                    cross,
                    # The paths a library records are the bundle's, and its package file finds the library from
                    # where the file itself is.
                    f"--prefix={self.installed}",
                    "--libdir=lib",
                    "--buildtype=release",
                    "-Ddefault_library=static",
                    "-Dpkgconfig.relocatable=true",
                    *[f"-D{key}={value}" for key, value in (options or {}).items()],
                    directory,
                    source,
                ]
            )
            # Recorded before building, so a build that stops partway carries on from where it got to.
            marker.write_text(json.dumps(current))
        run([find("ninja"), "-C", directory])
        with tempfile.TemporaryDirectory(dir=directory) as staged:
            run([find("meson"), "install", "-C", directory, "--no-rebuild", "--quiet", "--destdir", staged])
            shutil.copytree(f"{staged}{self.installed}", self.prefix, symlinks=True, dirs_exist_ok=True)
        return self.prefix

    def meson(self, options: dict[str, str] | None = None, source: Path | None = None) -> None:
        """Configures `source` (the port's directory by default) with the SDK's cross file, then builds it."""
        source = source or self.directory
        marker = self.build / "ports-sdk.json"
        try:
            previous = json.loads(marker.read_text())
        except (OSError, ValueError):
            previous = {}
        current = {"sdk": str(self.sdk.path), "fingerprint": self.sdk.fingerprint()}

        # A new export starts the build over, as the CMake builds above do: Meson keeps pkg-config's
        # answers across a reconfigure, so a library the SDK no longer has would stay on the link line.
        configured = (self.build / "build.ninja").is_file() and previous == current
        if not configured:
            shutil.rmtree(self.build, ignore_errors=True)
            run(
                [
                    find("meson"),
                    "setup",
                    "--cross-file",
                    self.sdk.path / "share" / "meson-cross.ini",
                    # Where the bundle is installed, for the paths a build records, rather than the default prefix of
                    # the Meson that runs it.
                    f"--prefix={self.installed}",
                    *[f"-D{key}={value}" for key, value in (options or {}).items()],
                    self.build,
                    source,
                ]
            )
            # Recorded before building, so a build that stops partway carries on from where it got to.
            marker.write_text(json.dumps(current))

        if configured and options:
            run([find("meson"), "configure", *[f"-D{key}={value}" for key, value in options.items()], self.build])
        run([find("ninja"), "-C", self.build])

    def tool(self, name: str) -> Path:
        """One of the SDK's tools, by the name a build system gives it: cc, c++, ar, ranlib, strip, objcopy, nm and
        pkg-config. configure() and make() run with the SDK's bin on PATH, so a build that records how it was
        configured can be given the tool's name alone, which names no directory of this machine."""
        exported = {"cc": "desktop-cc", "c++": "desktop-c++", "pkg-config": "desktop-pkg-config"}
        return self.sdk.path / "bin" / exported.get(name, name)

    def tool_environment(self) -> dict[str, str]:
        """The environment configure() and make() run in: this process's, with the SDK's bin first on PATH."""
        return dict(os.environ, PATH=f"{self.sdk.path / 'bin'}{os.pathsep}{os.environ.get('PATH', '')}")

    def configure(
        self,
        arguments: list[str],
        source: Path | None = None,
        name: str | None = None,
        environment: dict[str, str] | None = None,
    ) -> Path:
        """Runs the configure script of `source` (upstream's by default) in the port's build directory with
        `arguments`, which name the compilers and tools themselves (tool() gives the SDK's), then builds with make,
        and returns the directory. For a configure script that builds out of its source tree and takes a cross
        compiler on its command line, as FFmpeg's does. With `name` it builds in a directory of its own beside the
        port's, as cmake() does, so the port's own code can be built in the port's with meson(). `environment` is
        added to what the script runs in, for one that takes tools there. A new export, new arguments or a changed
        configure script start the build over: nothing in the build tracks the base libraries the driver adds to
        every link, or what configure found."""
        source = source or self.source
        directory = self.build.with_name(f"{self.name}-{name}") if name else self.build
        marker = directory / "ports-sdk.json"
        try:
            previous = json.loads(marker.read_text())
        except (OSError, ValueError):
            previous = {}
        current = {
            "sdk": str(self.sdk.path),
            "fingerprint": self.sdk.fingerprint(),
            "arguments": arguments,
            "environment": environment or {},
            "script": hashlib.sha256((source / "configure").read_bytes()).hexdigest(),
        }
        if previous != current or not (directory / "Makefile").is_file():
            shutil.rmtree(directory, ignore_errors=True)
            directory.mkdir(parents=True)
            run(
                [source / "configure", *arguments],
                cwd=directory,
                env=self.tool_environment() | (environment or {}),
            )
            # Recorded before building, so a build that stops partway carries on from where it got to.
            marker.write_text(json.dumps(current))
        self.make(directory=directory)
        return directory

    def make(self, targets: list[str] = (), directory: Path | None = None) -> None:
        """Runs make in the port's build directory, or `directory`, one job per processor where memory allows."""
        run(
            [find("make"), "-C", directory or self.build, f"-j{jobs(0.5, reserved_gb=2)}", *targets],
            env=self.tool_environment(),
        )

    def cargo(
        self,
        manifest: Path | None = None,
        features: list[str] = (),
        default_features: bool = True,
    ) -> Path:
        """Builds a cargo package, upstream's by default, with the SDK's desktop-cargo, and returns the directory its
        release programs are in. Its crates.io dependencies are vendored from its Cargo.lock into
        build/crates/<port>, with crates/ applied and the SDK's libc in place of crates.io's, and the build itself is
        offline and keeps to the lock file."""
        manifest = manifest or self.source / "Cargo.toml"
        crates = self.vendor(manifest)

        marker = self.build / "ports-sdk.json"
        try:
            previous = json.loads(marker.read_text())
        except (OSError, ValueError):
            previous = {}
        current = {
            "sdk": str(self.sdk.path),
            "fingerprint": self.sdk.fingerprint(),
            "crates": crates.with_name(self.name + ".json").read_text(),
        }
        # A new export or new vendored crates start the build over: cargo tracks the compiler only by its version,
        # not the base libraries every link takes from the SDK, and takes a vendored crate never to change.
        if previous != current:
            shutil.rmtree(self.build, ignore_errors=True)
        self.build.mkdir(parents=True, exist_ok=True)

        command = [
            self.sdk.path / "bin" / "desktop-cargo",
            "build",
            "--release",
            "--locked",
            "--offline",
            "--manifest-path",
            manifest,
            "--target-dir",
            self.build,
            "--config",
            'source.crates-io.replace-with = "ports"',
            "--config",
            f"source.ports.directory = {json.dumps(str(crates))}",
        ]
        if not default_features:
            command.append("--no-default-features")
        if features:
            command += ["--features", ",".join(features)]
        # Recorded before building, so a build that stops partway carries on from where it got to.
        marker.write_text(json.dumps(current))
        # The vendored crates carry the SDK's libc in place of crates.io's; see vendor().
        run(command, env=dict(os.environ, DESKTOP_CARGO_VENDORED_LIBC="1"))
        return self.build / self.sdk.description["triple"] / "release"

    def go(self, programs: dict[str, str], tags: list[str] = (), ldflags: list[str] = (), cgo: bool = True) -> Path:
        """Builds Go programs of a module, upstream's, with the SDK's desktop-go, each `programs` names, from the
        package path it names, and returns the directory they are in. The module's dependencies are vendored from its
        go.sum into build/go/vendor/<port>, with the SDK's golang.org/x/sys in place of the release it locks and
        modules/ applied (see vendor_go()), and the build itself is offline. `tags` and `ldflags` are go build's;
        `cgo` False builds with CGO_ENABLED=0."""
        vendor = self.vendor_go()
        sync(vendor, self.source / "vendor")

        marker = self.build / "ports-sdk.json"
        try:
            previous = json.loads(marker.read_text())
        except (OSError, ValueError):
            previous = {}
        current = {
            "sdk": str(self.sdk.path),
            "fingerprint": self.sdk.fingerprint(),
            "vendor": vendor.with_name(self.name + ".json").read_text(),
        }
        # A new export starts the build over: Go's build cache keys on the compiler, not on the base libraries
        # every link takes from the SDK or the headers cgo compiled against.
        if previous != current:
            shutil.rmtree(self.build, ignore_errors=True)
        self.build.mkdir(parents=True, exist_ok=True)
        marker.write_text(json.dumps(current))

        environment = go_environment(
            GOCACHE=str(self.build / "cache"),
            GOPATH=str(self.build / "path"),
            GOPROXY="off",
            GOFLAGS="-mod=vendor",
        )
        if not cgo:
            environment["CGO_ENABLED"] = "0"
        command = [self.sdk.path / "bin" / "desktop-go", "build", "-trimpath"]
        if tags:
            command += ["-tags", ",".join(tags)]
        if ldflags:
            command += ["-ldflags", " ".join(ldflags)]
        for name, package in programs.items():
            run([*command, "-o", self.build / name, package], cwd=self.source, env=environment)
        return self.build

    def vendor_go(self) -> Path:
        """build/go/vendor/<port>: the modules the port's go.sum locks, vendored by `go mod vendor` through the
        module cache in build/go/modules, the one step that needs the network. A vendored golang.org/x/sys has each
        package the SDK's share/go/x-sys has replaced with the SDK's, which has DesktopOS's files, keeping the
        version modules.txt names, and a port that locks a newer release than the SDK's is refused. Then
        modules/<module>@<version>/*.patch is applied to each module vendored at that version. Done again when go.mod,
        go.sum, a module patch or the SDK's golang.org/x/sys changes."""
        directory = ROOT / "build" / "go" / "vendor" / self.name
        x_sys = self.sdk.path / "share" / "go" / "x-sys"
        digest = hashlib.sha256()
        sums = [self.source / "go.mod", self.source / "go.sum"]
        for path in sorted([*sums, *MODULE_PATCHES.rglob("*.patch"), *x_sys.rglob("*")]):
            if path.is_file():
                digest.update(str(path).encode() + b"\0" + path.read_bytes())
        marker = directory.with_name(self.name + ".json")
        if directory.is_dir() and marker.is_file() and marker.read_text() == digest.hexdigest():
            return directory

        # The toolchain's own go: what is vendored is the same for every system.
        shutil.rmtree(directory, ignore_errors=True)
        go = Path(self.sdk.description["go"]["root"]) / "bin" / "go"
        environment = go_environment(
            GOMODCACHE=str(GO_MODULES), GOPATH=str(ROOT / "build" / "go" / "path"), GOFLAGS="-modcacherw"
        )
        run([go, "mod", "vendor", "-o", directory], cwd=self.source, env=environment)
        versions = vendored_modules(directory / "modules.txt")

        if locked := versions.get("golang.org/x/sys"):
            carried = self.sdk.description["go"]["x-sys"]
            if go_version_key(locked) > go_version_key(carried):
                fail(
                    f"{self.name} locks golang.org/x/sys {locked}, newer than the SDK's {carried}; move the OS's "
                    "external/go-sys forward"
                )
            vendored = directory / "golang.org" / "x" / "sys"
            for package in sorted(path for path in x_sys.iterdir() if path.is_dir()):
                if (vendored / package.name).is_dir():
                    shutil.rmtree(vendored / package.name)
                    shutil.copytree(package, vendored / package.name)

        for patches in module_patch_directories():
            module, version = str(patches.relative_to(MODULE_PATCHES)).rsplit("@", 1)
            if versions.get(module) != version:
                continue
            environment = dict(os.environ, GIT_CEILING_DIRECTORIES=str(directory))
            run(["git", "apply", *sorted(patches.glob("*.patch"))], cwd=directory / module, env=environment)
        marker.write_text(digest.hexdigest())
        return directory

    def upstream_revision(self) -> str:
        """The upstream commit the port builds, for a build that records it, as fzf's does, or an ARCHIVE port's
        archive's SHA-256."""
        if hasattr(self.recipe, "ARCHIVE"):
            return self.recipe.ARCHIVE["sha256"]
        return pinned(upstream(self.name, self.recipe))

    def download(self, url: str, sha256: str, name: str | None = None) -> Path:
        """build/downloads/<file>: a file the build needs besides its upstream, fetched once and checked, and named
        `name` if the URL's last part is not enough to tell it from another's."""
        return download(url, sha256, name)

    def gn(self, targets: list[str], args: dict[str, object] | None = None, labels: list[str] | None = None) -> Path:
        """Builds GN targets of a gclient port for DesktopOS, in the checkout's out/<port>-<arch>, and returns
        that directory. The desktopos toolchain the port's patches add to Chromium's build/ compiles with the SDK's
        clang against the SDK as sysroot. Host tools build with the checkout's own clang, and Rust everywhere
        with the SDK's rustc. Where the checkout has Crubit, the standard library is compiled from the SDK's
        source for everything but the host's build tools, which take the prebuilt one, and Chromium calls Rust
        through Crubit, which this builds first (crubit()); elsewhere, the prebuilt standard library is used
        throughout. `args` are the recipe's own GN arguments. `labels`, when given, are the only targets GN
        defines, with what they depend on, in place of everything the tree's root BUILD.gn names, much of which
        does not build for DesktopOS yet."""
        description = self.sdk.description
        clang = Path(description["tools"]["clang"]["resolved"])
        toolchain = clang.parent.parent
        version = run([clang, "-dumpversion"], capture_output=True, text=True).stdout.strip().split(".")[0]
        rust = description["rust"]
        values = {
            "target_os": "desktopos",
            "target_cpu": {"x86_64": "x64", "aarch64": "arm64"}[self.architecture],
            "desktopos_sdk": str(self.sdk.path),
            "desktopos_clang_base_path": str(toolchain),
            "desktopos_clang_version": version,
            "rust_sysroot_absolute": str(Path(rust["rustc"]).parent.parent),
            # bindgen and the libclang it parses headers with, from `tools/toolchain.py bindgen` in the OS checkout.
            "rust_bindgen_root": str(Path(rust["rustc"]).parent.parent),
            # Only names the compiler to GN, which rebuilds Rust when it changes.
            "rustc_version": hashlib.sha256(json.dumps(rust["identity"], sort_keys=True).encode()).hexdigest()[:16],
            # The toolchain's standard library is built without the profiler runtime.
            "removed_rust_stdlib_libs": ["profiler_builtins"],
            "use_remoteexec": False,
            "use_siso": False,
            # Every header a compile reads in its depfile, the sysroot's too, so that Ninja recompiles what reads an
            # SDK header a new export changed, and only that.
            "system_headers_in_deps": True,
        }
        if (self.source / CRUBIT_SOURCE).is_dir():
            values.update(
                rust_std_from_source=True,
                crubit_root=str(self.crubit()),
                # The standard library compiled from the SDK's source names its files as the SDK's prebuilt one does,
                # rather than by where the OS checkout keeps the source (../DesktopOS/library/sdk.md#file-names).
                rust_std_source_name=rust["source"]["name"],
            )
        values.update(args or {})
        # Every compile through ccache when it is installed, which also turns off precompiled headers. ccache cannot
        # cache a compile that uses Clang modules, which the build machine's tools use with Chromium's libc++, so
        # those are off.
        ccache = compiler_launcher()
        if ccache:
            values["cc_wrapper"] = shlex.join(ccache)
            values["use_clang_modules"] = False

        def literal(value: object) -> str:
            if isinstance(value, bool):
                return "true" if value else "false"
            if isinstance(value, (list, tuple)):
                return "[" + ", ".join(literal(item) for item in value) + "]"
            if isinstance(value, int):
                return str(value)
            return json.dumps(str(value))

        text = "".join(f"{key} = {literal(value)}\n" for key, value in values.items())
        if labels:
            # Recorded with the arguments, so changing them generates the build again.
            text = "".join(f"# ports.py loads {label}\n" for label in labels) + text
        if sys.platform == "darwin":
            # GN finds the macOS SDK the build machine's tools compile against when it generates the build, and
            # names it by version in every compile. Xcode's updates replace it, so the SDK is recorded with the
            # arguments, for an update to generate the build again.
            sdk = [
                run(["xcrun", "--sdk", "macosx", option], capture_output=True, text=True).stdout.strip()
                for option in ("--show-sdk-version", "--show-sdk-build-version")
            ]
            text = f"# ports.py builds with macOS SDK {sdk[0]} ({sdk[1]})\n" + text
        environment = depot_tools()
        # Chromium's Rust rules pass -Z options, which a release compiler takes only with this set.
        environment["RUSTC_BOOTSTRAP"] = "1"
        if ccache:
            # Paths under the checkout hash as relative ones, and the build directory not at all, since the
            # objects name it only as "."; so the build directories of one checkout share their objects. A
            # recently written header is cacheable, as one is after patches are applied.
            environment.update(
                CCACHE_BASEDIR=str(self.source),
                CCACHE_NOHASHDIR="1",
                CCACHE_SLOPPINESS="include_file_ctime,include_file_mtime,time_macros",
            )
        marker = self.build / "ports-sdk.json"
        try:
            previous = json.loads(marker.read_text())
        except (OSError, ValueError):
            previous = {}
        current = {"sdk": str(self.sdk.path), "fingerprint": self.sdk.fingerprint()}
        built = (self.build / "build.ninja").is_file()
        self.build.mkdir(parents=True, exist_ok=True)
        command = ["gn", "gen", self.build]
        if labels:
            # The root GN starts from: a group of the labels, in a build file the build directory holds. Written
            # before every build, since Ninja runs GN again from it.
            root = self.build / "ports-root"
            root.mkdir(exist_ok=True)
            deps = "".join(f"    {json.dumps(label)},\n" for label in labels)
            group = f'group("ports") {{\n  testonly = true\n  deps = [\n{deps}  ]\n}}\n'
            if not (root / "BUILD.gn").is_file() or (root / "BUILD.gn").read_text() != group:
                (root / "BUILD.gn").write_text(group)
            label = "//" + root.relative_to(self.source).as_posix()
            command += [f"--root-target={label}", f"--root-pattern={label}:ports"]
        arguments = self.build / "args.gn"
        if not arguments.is_file() or arguments.read_text() != text or not (self.build / "build.ninja").is_file():
            arguments.write_text(text)
            run(command, cwd=self.source, env=environment)
        ninja = [self.source / "third_party" / "ninja" / "ninja", "-C", self.build, "-j", str(compile_jobs())]
        # Nothing in GN's graph names the SDK's libraries, which every DesktopOS link takes, so a new export removes
        # what the DesktopOS toolchain links, for Ninja to link again. The build machine's tools take nothing from
        # the SDK, and their rules carry their toolchain's name.
        if built and previous != current:
            for rule in ("link", "solink", "solink_module", "rust_bin", "rust_cdylib", "rust_dylib"):
                listing = run([*ninja, "-t", "targets", "rule", rule], capture_output=True, text=True).stdout
                for output in listing.split():
                    (self.build / output).unlink(missing_ok=True)
        # Recorded before building, so a build that stops partway carries on from where it got to.
        marker.write_text(json.dumps(current))
        run([*ninja, *targets], env=environment)
        return self.build

    def crubit(self) -> Path:
        """Builds Crubit's cc_bindings_from_rs from the checkout's copy, for the build machine, and returns
        build/crubit, which is laid out as Chromium's Rust toolchain package holds Crubit: the program in bin/ and
        the support library its bindings include in lib/third_party/crubit. The program is a compiler driver: it
        links the SDK's rustc libraries (rustc-dev), so it is built with the SDK's rustc and runs the SDK's
        librustc_driver, and it is built again whenever the SDK's Rust or Crubit's source changes. Its crates.io
        dependencies are vendored from Crubit's Cargo.lock into build/crates/crubit, and the build is offline."""
        source = self.source / CRUBIT_SOURCE
        rust = self.sdk.description["rust"]
        sysroot = Path(rust["rustc"]).parent.parent
        current = {"rust": rust["identity"], "crubit": git_output(source, "rev-parse", "HEAD")}
        marker = CRUBIT / "ports-crubit.json"
        program = CRUBIT / "bin" / "cc_bindings_from_rs"
        try:
            previous = json.loads(marker.read_text())
        except (OSError, ValueError):
            previous = {}
        if previous == current and program.is_file():
            return CRUBIT

        crates = ROOT / "build" / "crates" / "crubit"
        shutil.rmtree(crates, ignore_errors=True)
        run(
            [
                rust["cargo"],
                "vendor",
                "--locked",
                "--versioned-dirs",
                "--quiet",
                "--manifest-path",
                source / "Cargo.toml",
                crates,
            ],
            stdout=subprocess.DEVNULL,
        )
        target = CRUBIT / "target"
        if previous != current:
            # Cargo knows the compiler only by its version, which a rebuilt rustc keeps.
            shutil.rmtree(target, ignore_errors=True)
        install_name = "-Zosx-rpath-install-name " if sys.platform == "darwin" else ""
        environment = dict(
            os.environ,
            RUSTC=rust["rustc"],
            # Crubit uses rustc's unstable internals and features, which a release compiler gives only with this.
            RUSTC_BOOTSTRAP="1",
            # The program finds librustc_driver in the SDK's Rust, which it is not installed beside.
            RUSTFLAGS=f"{install_name}-Clink-args=-Wl,-rpath,{sysroot / 'lib'}",
        )
        run(
            [
                rust["cargo"],
                "build",
                "--release",
                "--locked",
                "--offline",
                "--package",
                "cc_bindings_from_rs",
                "--bin",
                "cc_bindings_from_rs",
                "--manifest-path",
                source / "Cargo.toml",
                "--target-dir",
                target,
                "--config",
                'source.crates-io.replace-with = "ports"',
                "--config",
                f"source.ports.directory = {json.dumps(str(crates))}",
            ],
            env=environment,
        )
        program.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(target / "release" / program.name, program)
        # Where Chromium's bindings include the support library from, as third_party/crubit/support/...
        support = CRUBIT / "lib" / "third_party" / "crubit"
        shutil.rmtree(support, ignore_errors=True)
        support.mkdir(parents=True)
        for item in ("BUILD.gn", "LICENSE", "crubit.gni", "support"):
            if (source / item).is_dir():
                shutil.copytree(source / item, support / item)
            else:
                shutil.copy2(source / item, support / item)
        marker.write_text(json.dumps(current))
        return CRUBIT

    def split(self, program: str) -> str:
        """Copies `program`, a file in the build directory that its own build linked, to split/ in the build
        directory, stripped, with its debug data in a .dbg file beside it that the copy's debug link names, as the
        SDK's driver leaves the images it links. Returns the copy's path for stage."""
        objcopy = self.sdk.description["tools"]["objcopy"]["resolved"]
        source = self.build / program
        directory = self.build / "split"
        directory.mkdir(exist_ok=True)
        image = directory / source.name
        debug = directory / (source.name + ".dbg")
        run([objcopy, "--only-keep-debug", source, debug])
        run([objcopy, "--strip-debug", "--strip-unneeded", source, image])
        # objcopy records only the debug file's name, which a debugger looks for beside the image.
        run([objcopy, f"--add-gnu-debuglink={debug.name}", image], cwd=directory)
        return str(image.relative_to(self.build))

    def vendor(self, manifest: Path) -> Path:
        """build/crates/<port>: the crates manifest's Cargo.lock names, fetched once, with crates/ applied to them,
        and every release of libc replaced with the SDK's, the crate with DesktopOS's module. Cargo applies no [patch]
        to vendored crates, so the replacement keeps the vendored release's version and package checksum, and the
        lock file still holds. Done again when the lock file, a crate patch or the SDK's libc changes."""
        directory = ROOT / "build" / "crates" / self.name
        lock = manifest.with_name("Cargo.lock")
        if not lock.is_file():
            fail(f"{lock} is missing; a Rust port builds what its lock file names")
        digest = hashlib.sha256(lock.read_bytes())
        libc = self.sdk.path / "share" / "rust" / "libc"
        for path in sorted([*CRATE_PATCHES.glob("*/*.patch"), *libc.rglob("*")]):
            if path.is_file():
                digest.update(str(path).encode() + b"\0" + path.read_bytes())
        marker = directory.with_name(self.name + ".json")
        if directory.is_dir() and marker.is_file() and marker.read_text() == digest.hexdigest():
            return directory

        # The toolchain's own cargo, without desktop-cargo's libc: vendoring fetches what the lock file names.
        shutil.rmtree(directory, ignore_errors=True)
        cargo = self.sdk.description["rust"]["cargo"]
        run(
            [cargo, "vendor", "--locked", "--versioned-dirs", "--quiet", "--manifest-path", manifest, directory],
            stdout=subprocess.DEVNULL,
        )

        for patches in (
            sorted(path for path in CRATE_PATCHES.iterdir() if path.is_dir()) if CRATE_PATCHES.is_dir() else []
        ):
            crate = directory / patches.name
            if not crate.is_dir():
                continue
            environment = dict(os.environ, GIT_CEILING_DIRECTORIES=str(directory))
            run(["git", "apply", *sorted(patches.glob("*.patch"))], cwd=crate, env=environment)
            # Cargo checks a vendored crate's files against the sums recorded when it was fetched. The package's own
            # sum stays, so the lock file still matches it.
            checksums = crate / ".cargo-checksum.json"
            recorded = json.loads(checksums.read_text())
            checksums.write_text(json.dumps({"files": {}, "package": recorded.get("package")}))
        for crate in sorted(directory.glob("libc-*")):
            if re.fullmatch(r"libc-\d+\.\d+\.\d+", crate.name):
                replace_libc(crate, libc)
        marker.write_text(digest.hexdigest())
        return directory

    def stage(
        self,
        program: str | None,
        libraries: list[str] = (),
        shadows: list[str] = (),
        files: dict[str, Path] | None = None,
        links: dict[str, str] | None = None,
    ) -> None:
        """Writes the bundle: `program`, a file in the build directory, named after the bundle, or none for a bundle
        that only holds files another program reads or is a Linux tool (LINUX), whose program is the line that has
        the OS run its command, each of
        `libraries` in its Libraries directory under its soname, a Manifest.json declaring the recipe's
        USES, the services the program opens beyond the OS's baseline, whether it compiles code (JIT),
        FILES, what it sees beyond its own data when the desktop opens it, its APPLICATION, its
        launcher entries, MEDIA, what it reads and decodes as a media extension, TUNNEL, what it is
        started with as a tunnel provider, and LINUX, and Icons.icons compiled from the port's icons.json. A library
        whose soname the SDK exports would replace the system's copy in this bundle, so it is refused
        unless `shadows` names it. `files` are copied in with their modes, and `links` are symbolic links,
        each naming a target relative to the link that stays inside the bundle."""
        staged = self.bundle.with_name(self.bundle.name + ".new")
        shutil.rmtree(staged, ignore_errors=True)
        staged.mkdir(parents=True)
        manifest = {}
        if program:
            shutil.copyfile(self.build / program, staged / self.bundle.name)
            (staged / self.bundle.name).chmod(0o755)
            # Without one the program may open only the baseline and is not in the launcher, the same as
            # declaring nothing.
            manifest["program"] = self.bundle.name
        if tool := dict(getattr(self.recipe, "LINUX", {})):
            if program or not {"image", "command"} <= set(tool) <= {"image", "command", "desktop"}:
                fail(f"{self.name}: LINUX is an 'image' and a 'command', and may say 'desktop', in place of a program")
            (staged / self.bundle.name).write_text("#!/Desktop/Tools/linux --tool\n")
            (staged / self.bundle.name).chmod(0o755)
            manifest["program"] = self.bundle.name
            manifest["linux"] = tool
        if uses := list(getattr(self.recipe, "USES", [])):
            manifest["uses"] = uses
        if getattr(self.recipe, "JIT", False):
            manifest["jit"] = True
        if files_seen := dict(getattr(self.recipe, "FILES", {})):
            manifest["files"] = files_seen
        if application := self.application():
            manifest["application"] = application
        if media := dict(getattr(self.recipe, "MEDIA", {})):
            if set(media) - {"reads", "decodes"}:
                fail(f"{self.name}: MEDIA names lists of 'reads' and 'decodes'")
            manifest["media"] = {key: list(names) for key, names in media.items()}
        if (tunnel := getattr(self.recipe, "TUNNEL", None)) is not None:
            if "network:tunnel" not in manifest.get("uses", []):
                fail(f"{self.name}: TUNNEL needs 'network:tunnel' in USES")
            manifest["tunnel"] = {"arguments": list(tunnel)}
        if "program" in manifest and len(manifest) > 1:
            (staged / "Manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        if (self.directory / "icons.json").is_file():
            self.icons(staged / "Icons.icons")

        exported = self.sdk.exports()
        for library in libraries:
            soname = self.sdk.soname(self.build / library)
            if soname in exported and soname not in shadows:
                fail(f"{library} has the soname {soname}, which the SDK exports; name it in shadows to replace it")
            (staged / "Libraries").mkdir(exist_ok=True)
            shutil.copyfile(self.build / library, staged / "Libraries" / soname)

        for name, source in (files or {}).items():
            destination = staged / inside(name)
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, destination)
            shutil.copymode(source, destination)

        for name, target in (links or {}).items():
            link = inside(name)
            resolved = os.path.normpath(link.parent / target)
            if Path(target).is_absolute() or resolved.startswith(".."):
                fail(f"bundle link {name} must name a target inside the bundle: {target}")
            (staged / link).parent.mkdir(parents=True, exist_ok=True)
            (staged / link).symlink_to(target)

        shutil.rmtree(self.bundle, ignore_errors=True)
        staged.rename(self.bundle)
        print(f"ports: staged {self.bundle.relative_to(ROOT)} against {self.sdk.description['commit']}")

    def stage_gn_tests(self, tests: list[str]) -> None:
        """Stages `tests`, programs a gclient port's GN build linked, as the bundle, the first as its program and the
        others beside it, with what GN lists as their runtime dependencies in <test>.runtime_deps: shared libraries
        they link in Libraries, where the Loader finds a soname, and those they load by path beside them; other
        programs and data from the build directory, and data from the source tree, at the same paths, since a
        DesktopOS test's source and generated data roots are the directory it runs from. Left out are the Python
        runners and their configuration, which run tests on a build machine, and the Rust tests GN runs through
        wrappers (bin/run_<test>)."""
        readelf = Path(self.sdk.description["tools"]["objcopy"]["resolved"]).with_name("llvm-readelf")
        linked = set()
        for test in tests:
            listing = run([readelf, "--needed-libs", self.build / test], capture_output=True, text=True).stdout
            linked.update(line.strip() for line in listing.splitlines()[1:] if line.strip() not in ("", "]"))
        libraries, files = [], {}
        for test in tests:
            entries = (self.build / f"{test}.runtime_deps").read_text().split()
            wrapped = {entry.removeprefix("bin/run_") for entry in entries if entry.startswith("bin/run_")} - set(tests)
            for entry in entries:
                if entry.startswith(GN_TEST_RUNNERS) or entry.endswith(".py"):
                    continue
                path = self.build / entry
                if entry.startswith("./"):
                    name = entry[2:]
                    if name.endswith(".so") and name in linked:
                        libraries.append(self.split(name))
                    elif name.endswith(".so") or (name != tests[0] and name not in wrapped):
                        files[name] = self.build / self.split(name)
                    continue
                relative = Path(entry.removeprefix("../../"))
                if path.is_dir():
                    for item in sorted(path.rglob("*")):
                        if item.is_file():
                            files[str(relative / item.relative_to(path))] = item
                else:
                    files[str(relative)] = path
        files["Licenses/Chromium.txt"] = self.source / "LICENSE"
        self.stage(self.split(tests[0]), libraries=sorted(set(libraries)), files=files)

    def application(self) -> dict | None:
        """The recipe's APPLICATION, the manifest's launcher entries, how many instances run and what it opens,
        checked for what the OS's parser would leave the bundle unlisted over and for icons the port's icons.json
        does not hold, with the recipe's NAME. Every recipe declares APPLICATION, as None for a program the
        launcher should not list, so a port is not left out by omission."""
        if not hasattr(self.recipe, "APPLICATION"):
            fail(f"{self.name}/port.py declares no APPLICATION; see README.md#launcher-entries")
        name = getattr(self.recipe, "NAME", None)
        if name is not None and (
            not isinstance(name, str)
            or not name
            or len(name.encode()) > 64
            or any(ord(character) < 0x20 or ord(character) == 0x7F for character in name)
        ):
            fail(f"{self.name}: NAME is a name of at most 64 bytes, without control characters")
        application = self.recipe.APPLICATION
        if application is None:
            return {"name": name} if name else None
        launch = application.get("launch") if isinstance(application, dict) else None
        if not set(application) <= {"launch", "instances", "opens"} or not isinstance(launch, list) or not launch:
            fail(f"{self.name}: APPLICATION is {{'launch': [entries]}}, and may say 'instances' and 'opens'")
        if application.get("instances", "multiple") not in ("single", "multiple"):
            fail(f"{self.name}: APPLICATION's 'instances' is 'single' or 'multiple'")
        opens = application.get("opens", {})
        if (
            not isinstance(opens, dict)
            or not set(opens) <= {"types", "schemes", "related"}
            or not all(
                isinstance(names, list) and all(isinstance(name, str) for name in names) for names in opens.values()
            )
        ):
            fail(f"{self.name}: APPLICATION's 'opens' names lists of 'types', 'schemes' and 'related' extensions")
        icons = self.directory / "icons.json"
        held = set(json.loads(icons.read_text())["icons"]) if icons.is_file() else set()
        names = set()
        for entry in launch:
            if not isinstance(entry, dict) or not isinstance(entry.get("name"), str) or not entry["name"]:
                fail(f"{self.name}: every launch entry has a name")
            if unknown := set(entry) - {"name", "arguments", "keywords", "icon"}:
                fail(f"{self.name}: launch entry {entry['name']} has unknown keys {sorted(unknown)}")
            if entry["name"] in names:
                fail(f"{self.name}: two launch entries are named {entry['name']}")
            names.add(entry["name"])
            if "icon" in entry and entry["icon"] not in held:
                fail(f"{self.name}: {entry['name']}'s icon {entry['icon']} is not in {self.name}/icons.json")
        return {"name": name, **application} if name else application

    def icons(self, output: Path) -> None:
        """Compiles the port's icons.json, in the format of the OS's icons/README.md, into the bundle's
        icon set with the SDK's compiler."""
        compiler = self.sdk.path / "share" / "mkicons.py"
        if not compiler.is_file():
            fail(f"{self.sdk.path} has no share/mkicons.py; export the SDK again")
        run([sys.executable, "-I", compiler, "--manifest", self.directory / "icons.json", "--output", output])


# The ports Port.other has built, by name and architecture.
built_for_others: dict[tuple[str, str], Port] = {}


def sdk_for(options: argparse.Namespace, architecture: str) -> SDK:
    if options.sdk:
        sdk = SDK(Path(options.sdk))
        if sdk.architecture != architecture:
            fail(f"{options.sdk} is an {sdk.architecture} SDK")
        return sdk
    return SDK(Path(options.os) / "out" / architecture / "sdk")


def selected(options: argparse.Namespace) -> list[str]:
    if options.all:
        return ports()
    if not options.ports:
        fail("name a port, or pass --all")
    return options.ports


def architectures(options: argparse.Namespace) -> list[str]:
    return list(ARCHITECTURES) if options.arch == "all" else [options.arch]


def build(options: argparse.Namespace) -> list[Port]:
    built = []
    for architecture in architectures(options):
        sdk = sdk_for(options, architecture)
        for name in selected(options):
            module = recipe(name)
            supported = getattr(module, "ARCHITECTURES", ARCHITECTURES)
            if architecture not in supported:
                if options.all or options.arch == "all":
                    print(f"ports: {name} is built only for {', '.join(supported)}; skipping {architecture}")
                    continue
                fail(f"{name} is built only for {', '.join(supported)}")
            port = Port(name, module, sdk)
            module.build(port)
            built.append(port)
    return built


def test(options: argparse.Namespace) -> None:
    for port in build(options):
        # A cargo, Go or GN port's tests are programs for DesktopOS, which do not run here: building is its check.
        if (port.build / "meson-info").is_dir():
            run([find("meson"), "test", "-C", port.build, "--print-errorlogs"])


def install(options: argparse.Namespace) -> None:
    """Replaces each bundle in /Apps on a data volume image, which is /User/Apps when the image is the user
    volume, through the OS checkout's mkdesktopfs.py --update, growing the volume when they do not fit. The image
    must not be in use."""
    if options.image and options.arch == "all":
        fail("--image names one architecture's image; pass --arch")
    built = [port for port in build(options) if port.bundle]
    if not built:
        fail("a port that builds a library has no bundle to install; install one that links it")
    tool = Path(options.os) / "tools" / "mkdesktopfs.py"
    if not tool.is_file():
        fail(f"{tool} does not exist; --os names the DesktopOS checkout")

    for architecture in architectures(options):
        image = Path(options.image or Path(options.os) / "out" / architecture / options.mode / "Data.img")
        if not image.is_file():
            fail(f"{image} does not exist; build the OS, or name an image with --image")
        # Writing an image a running machine has open corrupts the volume the machine is writing too.
        if lsof := shutil.which("lsof"):
            users = subprocess.run([lsof, "-t", str(image)], capture_output=True, text=True, check=False).stdout
            if users.strip():
                fail(f"{image} is open in process {', '.join(users.split())}; stop the machine first")

        # A bundle larger than the room left, such as Chromium's tests, grows the volume; the image stays sparse.
        command = [sys.executable, tool, "--update", image, "--grow"]
        here = [port for port in built if port.architecture == architecture]
        if room := sum(getattr(port.recipe, "ROOM", 0) for port in here):
            command += ["--free", str(room)]
        for port in here:
            where = f"/Apps/{port.bundle.name}"
            command += ["--remove", where, "--tree", where, port.bundle]
        for image_path, file in options.entry:
            command += ["--entry", image_path, file]
        run(command)
        print(f"ports: installed {', '.join(port.bundle.name for port in here)} in {image}")


# Where a release's files are published, and the OS release they are for.
REPOSITORY = "DesktopOS/DesktopOS-Ports"
OS_REPOSITORY = "DesktopOS/DesktopOS"

# An OS release's name: the UTC date it was cut, and a count after the first of a day.
OS_RELEASE = re.compile(r"\d{4}\.\d{2}\.\d{2}(\.[1-9]\d*)?")


def released() -> list[str]:
    """The ports a release holds: every one with a bundle whose recipe does not set RELEASE to False."""
    return [name for name in ports() if recipe(name).BUNDLE and getattr(recipe(name), "RELEASE", True)]


@contextlib.contextmanager
def tarball(path: Path):
    """A .tar.gz whose bytes depend only on its entries: the gzip header carries no name and no time."""
    with (
        open(path, "wb") as raw,
        gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0) as packed,
        tarfile.open(fileobj=packed, mode="w", format=tarfile.GNU_FORMAT) as tar,
    ):
        yield tar


def add_tree(tar: tarfile.TarFile, directory: Path, root: str, when: int) -> None:
    """Adds a directory as `root`, in name order, owned by nobody in particular and dated `when`. A file keeps only
    whether it is a program, and a symbolic link its target."""
    found = [directory]
    for parent, directories, files in os.walk(directory):
        found += [Path(parent) / name for name in (*directories, *files)]
    for path in sorted(found):
        entry = tarfile.TarInfo(str(Path(root) / path.relative_to(directory)))
        entry.mtime = when
        if path.is_symlink():
            entry.type, entry.linkname, entry.mode = tarfile.SYMTYPE, os.readlink(path), 0o777
            tar.addfile(entry)
        elif path.is_dir():
            entry.type, entry.mode = tarfile.DIRTYPE, 0o755
            tar.addfile(entry)
        else:
            entry.size = path.stat().st_size
            entry.mode = 0o755 if os.access(path, os.X_OK) else 0o644
            with open(path, "rb") as file:
                tar.addfile(entry, file)


def add_commit(tar: tarfile.TarFile, repository: Path, root: str, seen: set[str]) -> None:
    """Adds what the repository's HEAD holds under `root`, as `git archive` writes it."""
    command = ["git", "-C", str(repository), "archive", "--format=tar", f"--prefix={root}/", "HEAD"]
    with (
        subprocess.Popen(command, stdout=subprocess.PIPE) as process,
        tarfile.open(fileobj=process.stdout, mode="r|") as stream,
    ):
        for member in stream:
            # A submodule's directory is in the archive of the repository that pins it, too.
            if member.name.rstrip("/") in seen:
                continue
            seen.add(member.name.rstrip("/"))
            tar.addfile(member, stream.extractfile(member) if member.isfile() else None)
    if process.returncode != 0:
        fail(f"git archive failed in {repository}")


def digest(path: Path) -> str:
    sha = hashlib.sha256()
    with open(path, "rb") as file:
        while block := file.read(1 << 20):
            sha.update(block)
    return sha.hexdigest()


def summary(module: ModuleType) -> str:
    """What a recipe says its port is: its docstring, without the pointer to its README."""
    return " ".join((module.__doc__ or "").replace("See README.md.", "").split())


def origin(name: str, module: ModuleType) -> dict[str, str]:
    """Where a port's upstream is published and the commit the port builds."""
    if solution := getattr(module, "GCLIENT", None):
        return {"url": solution["url"], "revision": solution["revision"]}
    if archive := getattr(module, "ARCHIVE", None):
        return {"url": archive["url"], "sha256": archive["sha256"]}
    path = upstream(name, module)
    url = git_output(ROOT, "config", "--file", ".gitmodules", f"submodule.{module.UPSTREAM}.url")
    return {"url": url, "revision": pinned(path)}


def release(options: argparse.Namespace) -> None:
    """Builds every released port for both architectures and writes what a release of them publishes to
    out/release/<name>: a .tar.gz of each bundle, the source they were built from, index.json and SHA256SUMS, with
    the release's notes beside the directory. The SDKs must be those of one OS release, exported from its commit,
    and this checkout must have nothing uncommitted; --trial packages whatever is there. Nothing is tagged or
    uploaded: the commands that do that are printed."""
    system = Path(options.os)
    sdks = {architecture: SDK(system / "out" / architecture / "sdk") for architecture in ARCHITECTURES}
    described = [(sdk.description.get("version", ""), sdk.description["commit"]) for sdk in sdks.values()]
    if len(set(described)) != 1 and not options.trial:
        fail(f"the SDKs in {system / 'out'} are of different OS builds; export both from one commit")
    version, built_from = described[0]
    name = options.name or version
    if options.staged and not options.trial:
        fail("--staged packages bundles nothing has checked against the SDKs, so it goes with --trial")
    if not options.trial:
        if not OS_RELEASE.fullmatch(version):
            fail(f"the SDKs are of DesktopOS {version or 'without a version'}, which is not a release; --trial")
        if built_from.endswith("-dirty"):
            fail(f"the SDKs were exported from a checkout with changes ({built_from}); export them from the release")
        if not name.startswith(version):
            fail(f"a release for DesktopOS {version} is named {version}, or {version}-2 for a later set")
        if git_output(ROOT, "status", "--porcelain"):
            fail("this checkout has changes that are not committed")
    head = git_output(ROOT, "rev-parse", "HEAD")
    tagged = subprocess.run(
        ["git", "-C", str(ROOT), "rev-parse", "--verify", "--quiet", f"refs/tags/{name}^{{commit}}"],
        capture_output=True,
        text=True,
        check=False,
    ).stdout.strip()
    if tagged and tagged != head:
        fail(f"the tag {name} names {tagged[:12]}, not this checkout's {head[:12]}")

    names = released()
    if not options.staged:
        options.ports, options.all, options.arch, options.sdk = names, False, "all", None
        build(options)

    bundles: dict[str, dict[str, Path]] = {}
    for port in names:
        module = recipe(port)
        for architecture in getattr(module, "ARCHITECTURES", ARCHITECTURES):
            bundle = ROOT / "out" / architecture / module.BUNDLE
            if not bundle.is_dir():
                fail(f"{bundle.relative_to(ROOT)} is not staged; build {port}")
            bundles.setdefault(port, {})[architecture] = bundle

    # The same check the OS's release media pass: no secret, and nothing that names this machine.
    check = system / "tools" / "releasecheck.py"
    run([sys.executable, check, *[bundle for staged in bundles.values() for bundle in staged.values()]])

    output = ROOT / "out" / "release" / name
    shutil.rmtree(output, ignore_errors=True)
    output.mkdir(parents=True)
    when = int(git_output(ROOT, "log", "-1", "--format=%ct"))

    def asset(path: Path) -> dict[str, object]:
        return {"name": path.name, "size": path.stat().st_size, "sha256": digest(path)}

    listed = []
    for port, staged in bundles.items():
        module = recipe(port)
        files = {}
        for architecture, bundle in staged.items():
            packed = output / f"{module.BUNDLE}-{version}-{architecture}.tar.gz"
            with tarball(packed) as tar:
                add_tree(tar, bundle, module.BUNDLE, when)
            files[architecture] = asset(packed)
            print(f"ports: wrote {packed.relative_to(ROOT)}")
        listed.append(
            {
                "port": port,
                "bundle": module.BUNDLE,
                "summary": summary(module),
                # How a person starts it: from the launcher, or from Terminal by name. A media extension is neither, and
                # nor is a bundle with no program of its own name, such as Linux.
                "launcher": bool(getattr(module, "APPLICATION", None)),
                "command": not getattr(module, "MEDIA", None)
                and all((bundle / module.BUNDLE).is_file() for bundle in staged.values()),
                "extension": bool(getattr(module, "MEDIA", None)),
                "upstream": origin(port, module),
                "files": files,
            }
        )

    # The recipes, the patches and every upstream that is a submodule, as committed. A gclient port's upstream is
    # not here: its recipe names the revision gclient fetches.
    source = output / f"DesktopOS-Ports-{version}-source.tar.gz"
    root = f"DesktopOS-Ports-{version}"
    seen: set[str] = set()
    with tarball(source) as tar:
        add_commit(tar, ROOT, root, seen)
        # Each line starts with the submodule's state, a space when it is at the commit pinned, so the text is taken
        # as git wrote it.
        status = run(["git", "-C", ROOT, "submodule", "status"], capture_output=True, text=True).stdout
        for line in status.splitlines():
            state, path = line[0], line[1:].split()[1]
            if state != " " and not options.trial:
                fail(f"{path} is not at the commit this checkout pins")
            add_commit(tar, ROOT / path, f"{root}/{path}", seen)
    print(f"ports: wrote {source.relative_to(ROOT)}")

    index = {"os": version, "sdk": built_from, "commit": head, "bundles": listed, "source": asset(source)}
    (output / "index.json").write_text(json.dumps(index, indent=2) + "\n")
    sums = "".join(f"{digest(path)}  {path.name}\n" for path in sorted(output.iterdir()))
    (output / "SHA256SUMS").write_text(sums)

    notes = output.with_name(f"{name}.md")
    notes.write_text(release_notes(name, version, listed, source.name))

    where = output.relative_to(ROOT)
    title = f"Ports for DesktopOS {version}"
    print(f"\nports: {name} is in {where}, built at {head[:12]} against the SDK of {built_from}.")
    if options.trial:
        print(f"The notes are {notes.relative_to(ROOT)}. This is a trial, which is not for publishing.")
        return
    print(f"The notes are {notes.relative_to(ROOT)}. To publish, once the bundles have been tried:\n")
    print(f"  git tag -a {name} -m '{title}'")
    print(f"  git push origin {name}")
    print(
        f"  gh release create {name} -R {REPOSITORY} --verify-tag --draft --title '{title}' "
        f"--notes-file {notes.relative_to(ROOT)} {where}/*"
    )
    print(f"  gh release edit {name} -R {REPOSITORY} --draft=false --latest")


def release_notes(name: str, version: str, listed: list[dict], source: str) -> str:
    """The text a release is published with: what it is for, how to install a bundle, and what each one is."""
    base = f"https://github.com/{REPOSITORY}/releases/download/{name}"
    lines = [
        f"Third-party software built for [DesktopOS {version}](https://github.com/{OS_REPOSITORY}/releases/tag/"
        f"{version}). A bundle runs only on the release it was built for.",
        "",
        "## Installing",
        "",
        f"In Terminal on DesktopOS {version}, with the bundle's name in place of `Doom`:",
        "",
        "```sh",
        f"curl -L {base}/Doom-$(uname -r)-$(uname -m).tar.gz | tar -xz -C /User/Apps",
        "```",
        "",
        "`uname -r` is the OS release and `uname -m` the architecture. An application is in the launcher at once, and "
        "a command runs by name from the next prompt. To replace a bundle, remove its folder in `/User/Apps` first.",
        "",
        "## Bundles",
        "",
        "Each name links to the port's notes: what it needs, such as a game's data, and what does not work.",
        "",
        "| Bundle | What it is | Upstream |",
        "|---|---|---|",
    ]
    for entry in listed:
        upstream_of = entry["upstream"]
        kind = " Run it from Terminal." if entry["command"] and not entry["launcher"] else ""
        # An upstream that is an archive is named by its file, and one that is a repository by the commit.
        built = upstream_of["revision"][:12] if "revision" in upstream_of else upstream_of["url"].rsplit("/", 1)[1]
        readme = f"https://github.com/{REPOSITORY}/blob/{name}/{entry['port']}/README.md"
        lines.append(
            f"| [`{entry['bundle']}`]({readme}) | {entry['summary']}{kind} | [{built}]({upstream_of['url']}) |"
        )
    lines += [
        "",
        "## Source",
        "",
        f"`{source}` holds this repository at the release's commit with each upstream it pins as a submodule: the "
        "recipes, the patches and the code they apply to. Chromium's source is not in it: `chromium/port.py` names "
        "the revision `gclient` fetches, and `chromium/patches` what is changed.",
        "",
        "Nor is the source of the programs in the `Linux` and `qemu` bundles, some of which are under the GPL, or of "
        "the GLib in `qemu` and `swtpm`, which is under the LGPL: `Licenses/Source.txt` in the first two says where "
        "each one's is. For at least three years from this release, anyone who asks in [an issue]"
        f"(https://github.com/{REPOSITORY}/issues) is given a complete copy, for no more than the cost of sending it.",
        "",
        "## Checking a download",
        "",
        "```sh",
        "shasum -a 256 -c SHA256SUMS --ignore-missing",
        "```",
        "",
    ]
    return "\n".join(lines)


def work(name: str) -> Path:
    module = recipe(name)
    if getattr(module, "CASE_SENSITIVE", False):
        return build_root(module) / "work" / name
    return ROOT / "work" / name


def shown(path: Path) -> Path:
    """A path as ports.py prints it: relative to this checkout where it is inside it."""
    return path.relative_to(ROOT) if path.is_relative_to(ROOT) else path


def edit(options: argparse.Namespace) -> None:
    for name in options.ports:
        module = recipe(name)
        if checkout := checkout_of(name, module):
            gclient_edit(*checkout, options.repository)
            continue
        if options.repository:
            fail(f"{name} is a submodule port; --repository names a repository of a gclient checkout")
        if (owner := patch_owner(name, module)) != name:
            fail(f"{name} applies {owner}'s patches; edit {owner}")
        tree = work(name)
        if tree.exists():
            fail(f"{shown(tree)} exists; save it, or delete it to start again")
        source = upstream(name, module)
        if hasattr(module, "ARCHIVE"):
            # A repository of the archive's files, with them as one commit tagged as the upstream.
            shutil.copytree(source, tree, symlinks=True)
            environment = dict(
                os.environ,
                GIT_AUTHOR_NAME=PATCH_AUTHOR[0],
                GIT_AUTHOR_EMAIL=PATCH_AUTHOR[1],
                GIT_AUTHOR_DATE=PATCH_DATE,
                GIT_COMMITTER_NAME=PATCH_AUTHOR[0],
                GIT_COMMITTER_EMAIL=PATCH_AUTHOR[1],
                GIT_COMMITTER_DATE=PATCH_DATE,
                GIT_CEILING_DIRECTORIES=str(tree.parent),
            )
            run(["git", "-C", tree, "init", "--quiet", "--initial-branch", "desktopos"], env=environment)
            run(["git", "-C", tree, "add", "--all"], env=environment)
            message = f"Upstream {module.ARCHIVE['url'].rsplit('/', 1)[1]}"
            run(["git", "-C", tree, "commit", "--quiet", "--no-verify", "-m", message], env=environment)
            run(["git", "-C", tree, "tag", GCLIENT_UPSTREAM], env=environment)
        else:
            run(["git", "clone", "--quiet", "--no-checkout", source, tree])
            run(["git", "-C", tree, "checkout", "--quiet", "-b", "desktopos", pinned(source)])
        if found := patches(name):
            apply_patches(tree, found)
        what = getattr(module, "UPSTREAM", None) or module.ARCHIVE["url"]
        print(f"ports: {shown(tree)} holds {what} with {len(found)} patch(es) as commits")


def save(options: argparse.Namespace) -> None:
    for name in options.ports:
        module = recipe(name)
        if checkout := checkout_of(name, module):
            gclient_save(checkout[0])
            continue
        if (owner := patch_owner(name, module)) != name:
            fail(f"{name} applies {owner}'s patches; save {owner}")
        tree = work(name)
        if not tree.is_dir():
            fail(f"{shown(tree)} does not exist; `ports.py edit {name}` makes it")
        status = run(["git", "-C", tree, "status", "--porcelain"], capture_output=True, text=True).stdout
        if status.strip():
            fail(f"{shown(tree)} has uncommitted changes; commit them first")
        directory = ROOT / name / "patches"
        for old in patches(name):
            old.unlink()
        base = GCLIENT_UPSTREAM if hasattr(module, "ARCHIVE") else pinned(upstream(name, module))
        count = write_patches(tree, base, directory)
        print(f"ports: wrote {count} patch(es) to {directory.relative_to(ROOT)}")


def pristine(crate: str) -> Path:
    """A crates.io crate as cargo unpacked it from the registry, which vendoring a port that locks it does."""
    home = Path(os.environ.get("CARGO_HOME", Path.home() / ".cargo"))
    found = sorted(home.glob(f"registry/src/*/{crate}"))
    if not found:
        fail(f"{crate} is not in cargo's registry cache; build a port whose Cargo.lock names it first")
    return found[0]


def crate_edit(options: argparse.Namespace) -> None:
    for crate in options.crates:
        tree = ROOT / "work" / "crates" / crate
        if tree.exists():
            fail(f"{tree.relative_to(ROOT)} exists; save it, or delete it to start again")
        shutil.copytree(pristine(crate), tree, symlinks=True)
        environment = dict(os.environ, GIT_CEILING_DIRECTORIES=str(tree.parent))
        git = ["git", "-C", tree]
        run([*git, "init", "--quiet", "--initial-branch", "desktopos"], env=environment)
        run([*git, "add", "--all"], env=environment)
        run([*git, "commit", "--quiet", "--no-verify", "-m", crate], env=environment)
        run([*git, "tag", "upstream"], env=environment)
        found = sorted((CRATE_PATCHES / crate).glob("*.patch"))
        if found:
            apply_patches(tree, found, environment)
        print(f"ports: {tree.relative_to(ROOT)} holds {crate} with {len(found)} patch(es) as commits")


def crate_save(options: argparse.Namespace) -> None:
    for crate in options.crates:
        tree = ROOT / "work" / "crates" / crate
        if not tree.is_dir():
            fail(f"{tree.relative_to(ROOT)} does not exist; `ports.py crate-edit {crate}` makes it")
        environment = dict(os.environ, GIT_CEILING_DIRECTORIES=str(tree.parent))
        status = run(["git", "-C", tree, "status", "--porcelain"], capture_output=True, text=True, env=environment)
        if status.stdout.strip():
            fail(f"{tree.relative_to(ROOT)} has uncommitted changes; commit them first")
        directory = CRATE_PATCHES / crate
        for old in directory.glob("*.patch"):
            old.unlink()
        count = write_patches(tree, "upstream", directory, environment)
        if not count:
            directory.rmdir()
        print(f"ports: wrote {count} patch(es) to {directory.relative_to(ROOT)}")


def pristine_module(release: str) -> Path:
    """A Go module release, module@version, as the module cache holds it, which vendoring a port that locks it fills."""
    module, _, version = release.rpartition("@")
    path = GO_MODULES / f"{module_cache_name(module)}@{version}"
    if not module or not path.is_dir():
        fail(f"{release} is not in build/go/modules; build a Go port whose go.sum names it first")
    return path


def module_edit(options: argparse.Namespace) -> None:
    for release in options.modules:
        tree = ROOT / "work" / "modules" / release
        if tree.exists():
            fail(f"{tree.relative_to(ROOT)} exists; save it, or delete it to start again")
        shutil.copytree(pristine_module(release), tree, symlinks=True)
        for parent, _, files in os.walk(tree):
            for name in files:
                path = Path(parent) / name
                path.chmod(path.stat().st_mode | 0o200)
        environment = dict(os.environ, GIT_CEILING_DIRECTORIES=str(tree.parent))
        git = ["git", "-C", tree]
        run([*git, "init", "--quiet", "--initial-branch", "desktopos"], env=environment)
        run([*git, "add", "--all"], env=environment)
        run([*git, "commit", "--quiet", "--no-verify", "-m", release], env=environment)
        run([*git, "tag", "upstream"], env=environment)
        found = sorted((MODULE_PATCHES / release).glob("*.patch"))
        if found:
            apply_patches(tree, found, environment)
        print(f"ports: {tree.relative_to(ROOT)} holds {release} with {len(found)} patch(es) as commits")


def module_save(options: argparse.Namespace) -> None:
    for release in options.modules:
        tree = ROOT / "work" / "modules" / release
        if not tree.is_dir():
            fail(f"{tree.relative_to(ROOT)} does not exist; `ports.py module-edit {release}` makes it")
        environment = dict(os.environ, GIT_CEILING_DIRECTORIES=str(tree.parent))
        status = run(["git", "-C", tree, "status", "--porcelain"], capture_output=True, text=True, env=environment)
        if status.stdout.strip():
            fail(f"{tree.relative_to(ROOT)} has uncommitted changes; commit them first")
        directory = MODULE_PATCHES / release
        for old in directory.glob("*.patch"):
            old.unlink()
        count = write_patches(tree, "upstream", directory, environment)
        if not count:
            directory.rmdir()
        print(f"ports: wrote {count} patch(es) to {directory.relative_to(ROOT)}")


def main() -> int:
    # Every compile through the SDK names this checkout's files relative to it, so a bundle names no directory of this
    # machine. See ../DesktopOS/library/sdk.md#file-names.
    os.environ["DESKTOP_SOURCE_ROOT"] = str(ROOT)
    use_compiler_cache()
    # Upstream scripts that ask git for their version, such as FFmpeg's, run in copies under build/ that have no
    # repository of their own, and would otherwise be answered with this checkout's tag and commit.
    ceilings = [str(ROOT / "build"), *filter(None, os.environ.get("GIT_CEILING_DIRECTORIES", "").split(os.pathsep))]
    os.environ["GIT_CEILING_DIRECTORIES"] = os.pathsep.join(ceilings)

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    commands.add_parser("list", help="the ports and the bundles they make")

    for command, text in (
        ("build", "build ports and stage their bundles"),
        ("test", "build, then run checks"),
        ("install", "build, then put the bundles on a data volume image"),
    ):
        parsed = commands.add_parser(command, help=text)
        parsed.add_argument("ports", nargs="*")
        parsed.add_argument("--all", action="store_true", help="every port")
        parsed.add_argument("--arch", default=NATIVE, choices=(*ARCHITECTURES, "all"))
        parsed.add_argument("--os", default=str(ROOT.parent / "DesktopOS"), help="the DesktopOS checkout")
        parsed.add_argument("--sdk", help="an SDK directory, in place of the one --os names")
        if command == "install":
            parsed.add_argument(
                "--mode", default="production", choices=("production", "test"), help="whose data volume to write"
            )
            parsed.add_argument("--image", help="the image to write, in place of the mode's Data.img")
            parsed.add_argument(
                "--entry",
                nargs=2,
                action="append",
                default=[],
                metavar=("IMAGE_PATH", "FILE"),
                help="also place FILE at IMAGE_PATH, such as game data under /Home",
            )

    release_parser = commands.add_parser("release", help="build and package the released ports for an OS release")
    release_parser.add_argument("--os", default=str(ROOT.parent / "DesktopOS"), help="the DesktopOS checkout")
    release_parser.add_argument(
        "--name", help="the release's name, when it is not the first set for its OS release: 2026.12.07-2"
    )
    release_parser.add_argument(
        "--trial", action="store_true", help="package without requiring a clean checkout and an OS release's SDKs"
    )
    release_parser.add_argument(
        "--staged", action="store_true", help="with --trial, package the bundles in out/ without building them"
    )

    edit_parser = commands.add_parser("edit", help="check out upstream with the patches as commits")
    edit_parser.add_argument("ports", nargs="+")
    edit_parser.add_argument(
        "--repository",
        action="append",
        default=[],
        help="for a gclient port, a repository of its checkout to put on the desktopos branch, such as src/v8",
    )
    commands.add_parser("save", help="write them back").add_argument("ports", nargs="+")
    for command, text in (
        ("crate-edit", "check out a crates.io crate with its patches as commits"),
        ("crate-save", "write them back"),
    ):
        commands.add_parser(command, help=text).add_argument("crates", nargs="+", metavar="NAME-VERSION")
    for command, text in (
        ("module-edit", "check out a Go module release with its patches as commits"),
        ("module-save", "write them back"),
    ):
        commands.add_parser(command, help=text).add_argument("modules", nargs="+", metavar="MODULE@VERSION")

    options = parser.parse_args()
    if options.command == "list":
        for name in ports():
            print(f"{name:16} {recipe(name).BUNDLE or '(a library)'}")
    elif options.command == "build":
        build(options)
    else:
        commands_by_name = {
            "test": test,
            "install": install,
            "release": release,
            "edit": edit,
            "save": save,
            "crate-edit": crate_edit,
            "crate-save": crate_save,
            "module-edit": module_edit,
            "module-save": module_save,
        }
        commands_by_name[options.command](options)
    return 0


if __name__ == "__main__":
    sys.exit(main())
