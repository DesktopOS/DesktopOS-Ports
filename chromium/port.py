"""Chromium's base and Mojo, the third step of the Chromium port, as their unit tests. See README.md."""

import subprocess
from pathlib import Path

# Chromium 156.0.8078.47, checked out with gclient.
GCLIENT = {
    "name": "src",
    "url": "https://chromium.googlesource.com/chromium/src.git",
    "revision": "1d17a2e2ee147bb7d6ae2ab6abdb3a2510c17775",
    # What DEPS pins that is not fetched: toolchains the SDK's replace or that build only for Apple systems,
    # prebuilt Google programs, and benchmarks and their data.
    "exclude": [
        "src/third_party/rust-toolchain",
        "src/third_party/swift-format",
        "src/third_party/swift-toolchain",
        "src/third_party/enterprise_companion/*",
        "src/third_party/screen-ai/*",
        "src/third_party/updater/*",
        "src/chrome/test/data/perf/*",
        "src/third_party/crossbench*",
        "src/third_party/jetstream/*",
        "src/third_party/speedometer/*",
        "src/third_party/webpagereplay",
        "src/tools/perf/*",
    ],
    # Crubit, which Chromium's own Rust toolchain package carries built and DEPS does not name, at the revision
    # Chromium builds it from (CRUBIT_REVISION in tools/rust/update_rust.py). ports.py builds it with the SDK's
    # Rust (Port.crubit).
    "custom_deps": {
        "src/third_party/rust-toolchain-intermediate/crubit": (
            "https://chromium.googlesource.com/external/github.com/google/crubit"
            "@a355b02da81bc9f350925c73ec0322ce4d5140f1"
        ),
    },
    # The DEPS hooks that run; every other one is left out. The last three write the version headers the GPU
    # lists, Skia and Dawn include.
    "hooks": ["lastchange", "gpu_lists_version", "lastchange_skia", "lastchange_dawn"],
}
BUNDLE = "base_unittests"

# Unit tests, run from Terminal.
APPLICATION = None

# The bundle's program is the first; the others are programs beside it.
TESTS = ["base_unittests", "mojo_unittests"]

# Runtime dependencies GN lists that are for running the tests on a build machine, not here: the Python test
# runners and their configuration.
NOT_STAGED = ("../../testing/", "../../build/util/", "../../vpython.toml")


def build(port):
    port.gn(
        TESTS,
        labels=["//base:base_unittests", "//mojo:mojo_unittests"],
        args={
            "is_debug": False,
            "is_component_build": False,
            "symbol_level": 1,
            # Blink does not build for DesktopOS yet, so Mojo's tests leave out its variant of their bindings.
            "mojo_blink_bindings": False,
            # These compile code that must fail to compile, and expect the diagnostics worded as Chromium's own
            # clang words them, which the SDK's does not.
            "enable_nocompile_tests": False,
        },
    )

    # A library a test program links goes in Libraries, where the Loader finds a soname. One nothing links is a
    # helper a test loads by path from its own directory (NativeLibraryTest, ImmediateCrashTest), so it goes there.
    readelf = Path(port.sdk.description["tools"]["objcopy"]["resolved"]).with_name("llvm-readelf")
    linked = set()
    for test in TESTS:
        listing = subprocess.run(
            [readelf, "--needed-libs", port.build / test], capture_output=True, text=True, check=True
        ).stdout
        linked.update(line.strip() for line in listing.splitlines()[1:] if line.strip() not in ("", "]"))

    # The tests' runtime dependencies, as GN lists them: programs and libraries from the build directory, and data
    # from the build directory (gen/) and the source tree (../../), which the bundle holds at the same paths, since
    # a DesktopOS test's source and generated data roots are the directory it runs from. The Rust tests
    # base_unittests depends on run through wrappers (bin/run_<test>) and are left out; the tests themselves have
    # wrappers too, but are staged.
    libraries, files = [], {}
    for test in TESTS:
        entries = (port.build / f"{test}.runtime_deps").read_text().split()
        wrapped = {entry.removeprefix("bin/run_") for entry in entries if entry.startswith("bin/run_")} - set(TESTS)
        for entry in entries:
            if entry.startswith(NOT_STAGED) or entry.startswith("bin/"):
                continue
            path = port.build / entry
            if entry.startswith("./"):
                name = entry[2:]
                if name.endswith(".so") and name in linked:
                    libraries.append(port.split(name))
                elif name.endswith(".so") or (name not in TESTS[:1] and name not in wrapped):
                    files[name] = port.build / port.split(name)
                continue
            relative = Path(entry.removeprefix("../../"))
            if path.is_dir():
                for item in sorted(path.rglob("*")):
                    if item.is_file():
                        files[str(relative / item.relative_to(path))] = item
            else:
                files[str(relative)] = path

    files["Licenses/Chromium.txt"] = port.source / "LICENSE"
    port.stage(port.split(TESTS[0]), libraries=sorted(set(libraries)), files=files)
