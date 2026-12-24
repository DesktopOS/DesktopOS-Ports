"""glib: GLib's core library, for the ports that link it. See README.md."""

ARCHIVE = {
    "url": "https://download.gnome.org/sources/glib/2.90/glib-2.90.3.tar.xz",
    "sha256": "03210c169b2e5f122fd7e12070c7423f4fbf9139cecdeb9c6a11ef4d46773574",
}

PCRE2 = {
    "url": "https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.50/pcre2-10.50.tar.bz2",
    "sha256": "7fab184d17d8f24f52deb4eb3782af7484541913cbc75295c5d292b1cf9e1a1d",
}

# A library, which other ports link, and no bundle of its own.
BUNDLE = None
APPLICATION = None


def build(port):
    pcre2 = port.archive("pcre2", PCRE2)
    port.library(pcre2, "pcre2", {"grep": "false", "test": "false"})
    port.library(port.directory / "src", "compatibility")
    port.library(
        port.source,
        "glib",
        {
            "glib_only": "true",
            "tests": "false",
            "nls": "disabled",
            "introspection": "disabled",
            "xattr": "false",
            "libmount": "disabled",
            "selinux": "disabled",
            "man-pages": "disabled",
            "dtrace": "disabled",
            "systemtap": "disabled",
            "sysprof": "disabled",
            "libelf": "disabled",
            "glib_debug": "disabled",
        },
    )


def licenses(port):
    """The license files a bundle that links the library carries."""
    return {
        "Licenses/GLib.txt": port.source / "COPYING",
        "Licenses/PCRE2.txt": port.archive("pcre2", PCRE2) / "LICENCE.md",
    }
