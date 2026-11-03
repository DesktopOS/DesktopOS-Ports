"""Dawn, Chromium's WebGPU, as its end-to-end tests over the OS's Vulkan drivers. See README.md."""

# Built from the chromium port's checkout, where its patches are.
CHECKOUT = "chromium"
BUNDLE = "dawn_end2end_tests"

# Unit tests, run from Terminal.
APPLICATION = None

# The GPU, through the Vulkan driver the system's loader opens.
USES = ["devices:gpu"]


def build(port):
    port.gn(
        [BUNDLE],
        labels=["//third_party/dawn/src/dawn/tests:dawn_end2end_tests"],
        args={
            "is_debug": False,
            "is_component_build": False,
            "symbol_level": 1,
            "enable_nocompile_tests": False,
            # The Vulkan backend, off by default on DesktopOS while Chromium draws in software.
            "dawn_enable_vulkan": True,
            # ANGLE, which the tests of Dawn's OpenGL ES backend draw with. That backend is off on DesktopOS.
            "dawn_tests_use_angle": False,
        },
    )
    port.stage_gn_tests([BUNDLE])
