"""swtpm: a TPM 2.0 in software, for QEMU's machines. See README.md."""

UPSTREAM = "external/swtpm"
BUNDLE = "swtpm"

# It serves a socket in the file system, and keeps the TPM's state in a directory it is given.
USES = []

# A command for Terminal.
APPLICATION = None


def build(port):
    glib, libtpms = port.other("glib"), port.other("libtpms")
    packages = [str(library.prefix / "lib" / "pkgconfig") for library in (glib, libtpms)]
    port.meson(options={"upstream": str(port.source), "pkg_config_path": ",".join(packages)})
    port.stage(
        "swtpm",
        files={
            "Licenses/swtpm.txt": port.source / "LICENSE",
            **libtpms.recipe.licenses(libtpms),
            **glib.recipe.licenses(glib),
        },
    )
