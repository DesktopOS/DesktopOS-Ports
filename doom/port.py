"""Doom: DoomGeneric with a native window, input and sound adapter. See README.md."""

UPSTREAM = "external/doomgeneric"
BUNDLE = "Doom"


def build(port):
    port.meson(options={"upstream": str(port.source)})
    port.stage("Doom")
