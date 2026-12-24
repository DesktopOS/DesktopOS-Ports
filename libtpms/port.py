"""libtpms: a TPM 2.0 as a library, for the ports that link it. See README.md."""

UPSTREAM = "external/libtpms"

# A library, which other ports link, and no bundle of its own.
BUNDLE = None
APPLICATION = None


def build(port):
    port.library(port.directory, "library", {"upstream": str(port.source)})


def licenses(port):
    """The license files a bundle that links the library carries."""
    return {"Licenses/libtpms.txt": port.source / "LICENSE"}
