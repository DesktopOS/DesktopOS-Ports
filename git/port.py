"""git: the version control system's command line. See README.md."""

UPSTREAM = "external/git"
BUNDLE = "git"

# HTTP and SSH remotes, on the internet or the local network, with the person's SSH keys and
# passwords from the key agent. The ssh and credential helper it starts are bounded by these.
USES = ["network:internet", "network:local", "keys:ssh", "keys:password"]

# A command for Terminal, which the launcher has no use for.
APPLICATION = None

# Builtins that are started by their dashed names: the local and SSH transports run
# git-upload-pack and git-receive-pack through the shell, as the other side of a connection.
DASHED = ["git", "git-upload-pack", "git-receive-pack", "git-upload-archive"]

# The remote helpers are one program, upstream's remote-curl, under the name of each protocol.
REMOTES = ["git-remote-https", "git-remote-ftp", "git-remote-ftps"]


def build(port):
    # Everything the SDK does not export is off rather than left to what Meson finds on this
    # machine. Rust has no DesktopOS target, and neither Perl nor Python runs Git's scripts here.
    port.meson(
        source=port.source,
        options={
            "rust": "disabled",
            "tests": "false",
            "perl": "disabled",
            "python": "disabled",
            "gettext": "disabled",
            "iconv": "disabled",
            "pcre2": "disabled",
            "expat": "disabled",
            "gitk": "disabled",
            "git_gui": "disabled",
            "gitweb": "disabled",
            "contrib": "[]",
            "curl": "enabled",
            "zlib_backend": "zlib",
            "csprng_backend": "getentropy",
            "runtime_prefix": "true",
            "default_pager": "more",
        },
    )

    # As upstream installs it, with the bundle as the prefix: the exec path holds Git's own
    # programs and the dashed names, the templates are where `git init` looks for them.
    exec_path = "libexec/git-core"
    # etc/gitconfig, where Git with a runtime prefix reads its system configuration: the key agent's
    # credential helper.
    files = {
        f"{exec_path}/git-remote-http": port.build / "git-remote-http",
        "etc/gitconfig": port.directory / "src" / "gitconfig",
        "Licenses/Git.txt": port.source / "COPYING",
    }
    templates = port.build / "templates"
    for path in sorted(templates.rglob("*")):
        if path.is_file():
            files[f"share/git-core/templates/{path.relative_to(templates)}"] = path
    links = {f"{exec_path}/{name}": "../../git" for name in DASHED}
    links.update({f"{exec_path}/{name}": "git-remote-http" for name in REMOTES})
    port.stage("git", files=files, links=links)
