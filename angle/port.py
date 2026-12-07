"""ANGLE, Chromium's OpenGL ES, as its end-to-end tests over the OS's Vulkan drivers. See README.md."""

# Built from the chromium port's checkout, where its patches are.
CHECKOUT = "chromium"
BUNDLE = "angle_end2end_tests"

# For work on the OS and the Chromium port, tests: no release holds it.
RELEASE = False

# Unit tests, run from Terminal.
APPLICATION = None

# The GPU, through the Vulkan driver the system's loader opens.
USES = ["devices:gpu"]


def build(port):
    port.gn(
        [BUNDLE],
        labels=["//third_party/angle/src/tests:angle_end2end_tests"],
        args={
            "is_debug": False,
            "is_component_build": False,
            "symbol_level": 1,
            "enable_nocompile_tests": False,
            # The tests' windows are the headless display's, VK_EXT_headless_surface's, rather than the DesktopOS
            # windows the display has by default.
            "angle_vulkan_display_mode": "headless",
        },
    )
    port.stage_gn_tests([BUNDLE])
