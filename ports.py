#!/usr/bin/env python3
"""Build third-party software for DesktopOS against its SDK, and stage it as bundles.

    ports.py list                              the ports and the bundles they make
    ports.py build doom                        build/aarch64/doom -> out/aarch64/Doom
    ports.py build --all --arch all            every port for both architectures
    ports.py build doom --build test           against a test build's SDK
    ports.py test doom                         build, then run the port's checks on this machine
    ports.py install doom                      build, then put the bundle in the OS build's Data.img
    ports.py install doom --entry /Home/Doom/doom1.wad doom1.wad
                                               and a file of its own
    ports.py edit doom                         work/doom: upstream, with the patches as commits
    ports.py save doom                         work/doom's commits, written back as doom/patches

The SDK is found in ../DesktopOS/build-<arch>-production/sdk unless --os, --build or --sdk says
otherwise. See README.md."""

from __future__ import annotations

import argparse
import filecmp
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from types import ModuleType

ROOT = Path(__file__).resolve().parent
ARCHITECTURES = ("aarch64", "x86_64")


def fail(message: str) -> None:
    raise SystemExit(f"ports: {message}")


def run(command: list[str], **keywords) -> subprocess.CompletedProcess:
    result = subprocess.run([str(part) for part in command], check=False, **keywords)
    if result.returncode != 0:
        fail(f"command failed ({result.returncode}): {' '.join(str(part) for part in command)}")
    return result


def find(name: str) -> str:
    found = shutil.which(name) or shutil.which(name, path="/opt/homebrew/bin:/usr/local/bin:/usr/bin")
    if not found:
        fail(f"{name} was not found on PATH")
    return found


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
    path = ROOT / module.UPSTREAM
    if not path.is_dir() or not any(path.iterdir()):
        fail(f"{module.UPSTREAM} is empty; run `git submodule update --init {module.UPSTREAM}`")
    return path


def pinned(path: Path) -> str:
    return run(["git", "-C", path, "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()


def patches(name: str) -> list[Path]:
    return sorted((ROOT / name / "patches").glob("*.patch"))


def sync(source: Path, destination: Path) -> None:
    """Makes `destination` hold what `source` does, rewriting only files whose contents differ, so a build
    of the copy recompiles only what a patch or an upstream update reached."""
    wanted = set()
    for parent, _, files in os.walk(source):
        relative = Path(parent).relative_to(source)
        (destination / relative).mkdir(parents=True, exist_ok=True)
        for file in files:
            wanted.add(relative / file)
            target = destination / relative / file
            if not target.is_file() or not filecmp.cmp(Path(parent) / file, target, shallow=False):
                shutil.copyfile(Path(parent) / file, target)
    for parent, _, files in os.walk(destination, topdown=False):
        relative = Path(parent).relative_to(destination)
        for file in files:
            if relative / file not in wanted:
                (Path(parent) / file).unlink()
        if not any(Path(parent).iterdir()):
            Path(parent).rmdir()


def patched(name: str, module: ModuleType) -> Path:
    """build/source/<port>: a copy of the upstream with the port's patches applied."""
    copy = ROOT / "build" / "source" / name
    fresh = copy.with_name(name + ".new")
    shutil.rmtree(fresh, ignore_errors=True)
    shutil.copytree(upstream(name, module), fresh, ignore=shutil.ignore_patterns(".git"), symlinks=True)
    if found := patches(name):
        # The copy is inside this repository, which git apply would otherwise take paths to be relative to.
        environment = dict(os.environ, GIT_CEILING_DIRECTORIES=str(fresh.parent))
        run(["git", "apply", *found], cwd=fresh, env=environment)
    sync(fresh, copy)
    shutil.rmtree(fresh)
    return copy


def inside(name: str) -> Path:
    """A bundle-relative path, refused if it is absolute or climbs out of the bundle."""
    relative = Path(name)
    if relative.is_absolute() or ".." in relative.parts:
        fail(f"bundle file must have a relative path: {name}")
    return relative


class SDK:
    def __init__(self, path: Path) -> None:
        self.path = path.resolve()
        description = self.path / "share" / "desktop-sdk.json"
        if not description.is_file():
            fail(f"no SDK at {self.path}; export one with `ninja -C {self.path.parent} sdk`")
        self.description = json.loads(description.read_text())
        self.architecture = self.description["architecture"]

    def fingerprint(self) -> str:
        """Changes whenever an export changes a library or the description. Nothing in a port's own build
        tracks the base libraries the driver adds to every link, or libraries pkg-config names."""
        digest = hashlib.sha256()
        for path in sorted([*(self.path / "lib").rglob("*"), self.path / "share" / "desktop-sdk.json"]):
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

    def __init__(self, name: str, module: ModuleType, sdk: SDK) -> None:
        self.name = name
        self.recipe = module
        self.sdk = sdk
        self.architecture = sdk.architecture
        self.directory = ROOT / name
        self.build = ROOT / "build" / self.architecture / name
        self.bundle = ROOT / "out" / self.architecture / module.BUNDLE
        self.source = patched(name, module)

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
        run([find("cmake"), "--build", directory])
        marker.write_text(json.dumps(current))
        return directory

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
                    *[f"-D{key}={value}" for key, value in (options or {}).items()],
                    self.build,
                    source,
                ]
            )

        if configured and options:
            run([find("meson"), "configure", *[f"-D{key}={value}" for key, value in options.items()], self.build])
        run([find("ninja"), "-C", self.build])
        marker.write_text(json.dumps(current))

    def stage(
        self,
        program: str,
        libraries: list[str] = (),
        shadows: list[str] = (),
        files: dict[str, Path] | None = None,
        links: dict[str, str] | None = None,
    ) -> None:
        """Writes the bundle: `program`, a file in the build directory, named after the bundle, each of
        `libraries` in its Libraries directory under its soname, a Manifest.json declaring the recipe's
        USES, the services the program opens beyond the OS's baseline, whether it compiles code (JIT), and
        its APPLICATION, its launcher entries, and Icons.icons compiled from the port's icons.json. A library whose soname the SDK
        exports would replace the system's copy in this bundle, so it is refused unless `shadows` names
        it. `files` are copied in with their modes, and `links` are symbolic links, each naming a
        target relative to the link that stays inside the bundle."""
        staged = self.bundle.with_name(self.bundle.name + ".new")
        shutil.rmtree(staged, ignore_errors=True)
        staged.mkdir(parents=True)
        shutil.copyfile(self.build / program, staged / self.bundle.name)
        (staged / self.bundle.name).chmod(0o755)

        # Without one the program may open only the baseline and is not in the launcher, the same as
        # declaring nothing.
        manifest = {"program": self.bundle.name}
        if uses := list(getattr(self.recipe, "USES", [])):
            manifest["uses"] = uses
        if getattr(self.recipe, "JIT", False):
            manifest["jit"] = True
        if application := self.application():
            manifest["application"] = application
        if len(manifest) > 1:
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

    def application(self) -> dict | None:
        """The recipe's APPLICATION, the manifest's launcher entries, checked for what the OS's parser
        would leave the bundle unlisted over and for icons the port's icons.json does not hold. Every
        recipe declares it, as None for a program the launcher should not list, so a port is not left
        out by omission."""
        if not hasattr(self.recipe, "APPLICATION"):
            fail(f"{self.name}/port.py declares no APPLICATION; see README.md#launcher-entries")
        application = self.recipe.APPLICATION
        if application is None:
            return None
        launch = application.get("launch") if isinstance(application, dict) else None
        if set(application) != {"launch"} or not isinstance(launch, list) or not launch:
            fail(f"{self.name}: APPLICATION is {{'launch': [entries]}}")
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
        return application

    def icons(self, output: Path) -> None:
        """Compiles the port's icons.json, in the format of the OS's icons/README.md, into the bundle's
        icon set with the SDK's compiler."""
        compiler = self.sdk.path / "share" / "mkicons.py"
        if not compiler.is_file():
            fail(f"{self.sdk.path} has no share/mkicons.py; export the SDK again")
        run([sys.executable, "-I", compiler, "--manifest", self.directory / "icons.json", "--output", output])


def sdk_for(options: argparse.Namespace, architecture: str) -> SDK:
    if options.sdk:
        sdk = SDK(Path(options.sdk))
        if sdk.architecture != architecture:
            fail(f"{options.sdk} is an {sdk.architecture} SDK")
        return sdk
    suffix = "-production" if options.build == "production" else ""
    return SDK(Path(options.os) / f"build-{architecture}{suffix}" / "sdk")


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
        run([find("meson"), "test", "-C", port.build, "--print-errorlogs"])


def install(options: argparse.Namespace) -> None:
    """Replaces each bundle in /Apps on a data volume image, which is /User/Apps when the image is the user
    volume, through the OS checkout's mkdesktopfs.py --update. The image must not be in use."""
    if options.image and options.arch == "all":
        fail("--image names one architecture's image; pass --arch")
    built = build(options)
    tool = Path(options.os) / "tools" / "mkdesktopfs.py"
    if not tool.is_file():
        fail(f"{tool} does not exist; --os names the DesktopOS checkout")

    for architecture in architectures(options):
        suffix = "-production" if options.build == "production" else ""
        image = Path(options.image or Path(options.os) / f"build-{architecture}{suffix}" / "Data.img")
        if not image.is_file():
            fail(f"{image} does not exist; build the OS, or name an image with --image")
        # Writing an image a running machine has open corrupts the volume the machine is writing too.
        if lsof := shutil.which("lsof"):
            users = subprocess.run([lsof, "-t", str(image)], capture_output=True, text=True, check=False).stdout
            if users.strip():
                fail(f"{image} is open in process {', '.join(users.split())}; stop the machine first")

        command = [sys.executable, tool, "--update", image]
        here = [port for port in built if port.architecture == architecture]
        for port in here:
            where = f"/Apps/{port.bundle.name}"
            command += ["--remove", where, "--tree", where, port.bundle]
        for image_path, file in options.entry:
            command += ["--entry", image_path, file]
        run(command)
        print(f"ports: installed {', '.join(port.bundle.name for port in here)} in {image}")


def work(name: str) -> Path:
    return ROOT / "work" / name


def edit(options: argparse.Namespace) -> None:
    for name in options.ports:
        module = recipe(name)
        tree = work(name)
        if tree.exists():
            fail(f"{tree.relative_to(ROOT)} exists; save it, or delete it to start again")
        source = upstream(name, module)
        run(["git", "clone", "--quiet", "--no-checkout", source, tree])
        run(["git", "-C", tree, "checkout", "--quiet", "-b", "desktopos", pinned(source)])
        if found := patches(name):
            run(["git", "-C", tree, "am", "--quiet", *found])
        print(f"ports: {tree.relative_to(ROOT)} holds {module.UPSTREAM} with {len(found)} patch(es) as commits")


def save(options: argparse.Namespace) -> None:
    for name in options.ports:
        module = recipe(name)
        tree = work(name)
        if not tree.is_dir():
            fail(f"{tree.relative_to(ROOT)} does not exist; `ports.py edit {name}` makes it")
        status = run(["git", "-C", tree, "status", "--porcelain"], capture_output=True, text=True).stdout
        if status.strip():
            fail(f"{tree.relative_to(ROOT)} has uncommitted changes; commit them first")
        directory = ROOT / name / "patches"
        for old in patches(name):
            old.unlink()
        directory.mkdir(exist_ok=True)
        base = pinned(upstream(name, module))
        run(["git", "-C", tree, "format-patch", "--quiet", "--zero-commit", "--no-signature", "-o", directory, base])
        print(f"ports: wrote {len(patches(name))} patch(es) to {directory.relative_to(ROOT)}")


def main() -> int:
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
        parsed.add_argument("--arch", default="aarch64", choices=(*ARCHITECTURES, "all"))
        parsed.add_argument("--os", default=str(ROOT.parent / "DesktopOS"), help="the DesktopOS checkout")
        parsed.add_argument("--build", default="production", choices=("production", "test"), help="which OS build")
        parsed.add_argument("--sdk", help="an SDK directory, in place of the one --os and --build name")
        if command == "install":
            parsed.add_argument("--image", help="the image to write, in place of the OS build's Data.img")
            parsed.add_argument(
                "--entry",
                nargs=2,
                action="append",
                default=[],
                metavar=("IMAGE_PATH", "FILE"),
                help="also place FILE at IMAGE_PATH, such as game data under /Home",
            )

    for command, text in (("edit", "check out upstream with the patches as commits"), ("save", "write them back")):
        commands.add_parser(command, help=text).add_argument("ports", nargs="+")

    options = parser.parse_args()
    if options.command == "list":
        for name in ports():
            print(f"{name:16} {recipe(name).BUNDLE}")
    elif options.command == "build":
        build(options)
    else:
        {"test": test, "install": install, "edit": edit, "save": save}[options.command](options)
    return 0


if __name__ == "__main__":
    sys.exit(main())
