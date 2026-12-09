"""V8's d8 shell, the first step of the Chromium port. See README.md."""

# V8 at the revision Chromium 156.0.8078.149 pins, built from the chromium port's checkout, where its patches are.
CHECKOUT = "chromium"
BUNDLE = "d8"

# For work on the OS and the Chromium port, a shell for trying the engine: no release holds it.
RELEASE = False

# V8 compiles JavaScript and WebAssembly to machine code.
JIT = True

# A command for Terminal, which the launcher has no use for.
APPLICATION = None


def build(port):
    port.gn(
        ["d8"],
        labels=["//v8:d8"],
        args={
            "is_debug": False,
            "is_component_build": False,
            "symbol_level": 1,
            # The snapshot is linked into d8, so the bundle is the program alone.
            "v8_use_external_startup_data": False,
            "icu_use_data_file": False,
        },
    )
    port.stage(port.split("d8"), files={"Licenses/V8.txt": port.source / "v8" / "LICENSE"})
