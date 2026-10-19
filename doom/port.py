"""Doom: DoomGeneric with a native window, input and sound adapter. See README.md."""

UPSTREAM = "external/doomgeneric"
BUNDLE = "Doom"

# A window, and sound and music through the Audio service.
USES = ["windows", "audio"]

# Where it finds WADs and keeps its configuration and saves, which it makes if missing.
FILES = {"/Home/Doom": "write"}

# The launcher's row, with the icon from icons.json.
APPLICATION = {
    "launch": [{"name": "Doom", "keywords": ["game", "shooter", "fps", "wad"], "icon": "doom"}],
}


def build(port):
    adlmidi = port.directory.parent / "external" / "libadlmidi"
    library = port.cmake(
        adlmidi,
        "adlmidi",
        options={
            "libADLMIDI_STATIC": "ON",
            "libADLMIDI_SHARED": "OFF",
            "WITH_EMBEDDED_BANKS": "OFF",
            "WITH_MIDI_SEQUENCER": "ON",
            "WITH_HQ_RESAMPLER": "OFF",
            "WITH_XMI_SUPPORT": "OFF",
            "USE_DOSBOX_EMULATOR": "ON",
            "USE_NUKED_EMULATOR": "OFF",
            "USE_OPAL_EMULATOR": "OFF",
            "USE_JAVA_EMULATOR": "OFF",
            "USE_ESFMU_EMULATOR": "OFF",
            "USE_MAME_EMULATOR": "OFF",
            "USE_YMFM_EMULATOR": "OFF",
        },
    )
    port.meson(
        options={
            "upstream": str(port.source),
            "adlmidi": str(adlmidi),
            "adlmidi_library": str(library / "libADLMIDI.a"),
        }
    )
    licenses = {
        "Doom.txt": port.source / "LICENSE",
        "libADLMIDI.txt": adlmidi / "LICENSE",
        "libADLMIDI-GPL.txt": adlmidi / "LICENSE.GPL-3.txt",
        "libADLMIDI-LGPL.txt": adlmidi / "LICENSE.LGPL-2.1.txt",
    }
    for component in ("midiseq", "models", "wopl", "chips"):
        licenses[f"{component}.txt"] = adlmidi / "src" / component / "LICENSE.txt"
    licenses["dosbox.txt"] = adlmidi / "src" / "chips" / "dosbox" / "LICENSE"
    licenses["structures.txt"] = adlmidi / "src" / "structures" / "LICENSE"
    port.stage("Doom", files={f"Licenses/{name}": path for name, path in licenses.items()})
