"""Chromium's base and Mojo, as their unit tests. See README.md."""

# Built from the chromium port's checkout, where its patches are.
CHECKOUT = "chromium"
BUNDLE = "base_unittests"

# For work on the OS and the Chromium port, tests: no release holds it.
RELEASE = False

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
            # Mojo's tests leave out the Blink variant of their bindings, so this build does not need Blink's WTF.
            "mojo_blink_bindings": False,
            # These compile code that must fail to compile, and expect the diagnostics worded as Chromium's own
            # clang words them, which the SDK's does not.
            "enable_nocompile_tests": False,
        },
    )

    port.stage_gn_tests(TESTS)
