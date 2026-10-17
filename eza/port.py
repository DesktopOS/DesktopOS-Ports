"""eza: a modern replacement for ls, written in Rust. See README.md."""

UPSTREAM = "external/eza"
BUNDLE = "eza"

# A command for Terminal, which the launcher has no use for.
APPLICATION = None


def build(port):
    # Without git, the default feature: it builds libgit2, which nothing here has ported yet.
    release = port.cargo(default_features=False)
    port.stage(release / "eza", files={"Licenses/eza.txt": port.source / "LICENSE.txt"})
