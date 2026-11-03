"""Chromium's base and Mojo, the third step of the Chromium port, as their unit tests. See README.md."""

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

    port.stage_gn_tests(TESTS)
