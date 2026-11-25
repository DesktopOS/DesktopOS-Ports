"""fzf: a command-line fuzzy finder, written in Go. See README.md."""

UPSTREAM = "external/fzf"
BUNDLE = "fzf"

# A command for Terminal, which the launcher has no use for.
APPLICATION = None

VERSION = "0.75.0"


def build(port):
    # As upstream's Makefile builds a release: its version and revision in the program, without symbols.
    revision = port.upstream_revision()[:8]
    port.go(
        {"fzf": "."},
        ldflags=["-s", "-w", f"-X main.version={VERSION}", f"-X main.revision={revision}"],
    )
    port.stage("fzf", files={"Licenses/fzf.txt": port.source / "LICENSE"})
