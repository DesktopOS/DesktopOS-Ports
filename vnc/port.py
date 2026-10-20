"""VNC: a VNC client built on LibVNCServer's libvncclient. See README.md."""

UPSTREAM = "external/libvncserver"
BUNDLE = "VNC"

# Servers on the local network or the internet, whose names need lookups, and a window.
USES = ["network:local", "network:internet", "windows"]

# The launcher's row, with the icon from icons.json. The window asks for the server.
APPLICATION = {
    "launch": [{"name": "VNC", "keywords": ["remote desktop", "screen sharing", "viewer"], "icon": "vnc"}],
}


def build(port):
    # The client and server libraries, statically, with the SDK's zlib, libjpeg-turbo and OpenSSL. Every
    # optional dependency the SDK does not export is off, rather than left to whatever CMake finds.
    library = port.cmake(
        port.source,
        "libvncserver",
        options={
            # Upstream asks for CMake 3.4, older than CMake 4 accepts.
            "CMAKE_POLICY_VERSION_MINIMUM": "3.5",
            "BUILD_SHARED_LIBS": "OFF",
            "LIBVNCSERVER_INSTALL": "OFF",
            "WITH_ZLIB": "ON",
            "WITH_JPEG": "ON",
            "WITH_OPENSSL": "ON",
            "WITH_THREADS": "ON",
            "WITH_GNUTLS": "OFF",
            "WITH_GCRYPT": "OFF",
            "WITH_LZO": "OFF",
            "WITH_PNG": "OFF",
            "WITH_SDL": "OFF",
            "WITH_GTK": "OFF",
            "WITH_QT": "OFF",
            "WITH_XCB": "OFF",
            "WITH_FFMPEG": "OFF",
            "WITH_SYSTEMD": "OFF",
            "WITH_SASL": "OFF",
            "WITH_LIBSSHTUNNEL": "OFF",
            "WITH_WEBSOCKETS": "OFF",
            "WITH_EXAMPLES": "OFF",
            "WITH_TESTS": "OFF",
        },
    )
    port.meson(options={"upstream": str(port.source), "libvncserver_build": str(library)})
    port.stage("VNC", files={"Licenses/LibVNCServer.txt": port.source / "COPYING"})
