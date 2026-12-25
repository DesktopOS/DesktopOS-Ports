"""Claude: Claude Code, Anthropic's coding agent, in a Linux virtual machine of its own. See README.md."""

BUNDLE = "Claude"

# Nothing of Claude Code's is in the bundle, which only says how to run it.
RELEASE = False

# What Claude Code talks to and where npx has it from. Its other hosts are for what works without them.
USES = [
    "network:internet/api.anthropic.com",
    "network:internet/claude.ai",
    "network:internet/platform.claude.com",
    "network:internet/registry.npmjs.org",
]

FILES = {"/Home/Projects": "write"}

APPLICATION = {"launch": [{"name": "Claude", "keywords": ["agent", "code", "ai"], "icon": "claude"}]}

# Opened from the launcher it starts in no folder that Linux sees, so in the projects. npx looks for a newer release
# each time, in place of Claude Code's own updater, and says nothing of npm's own releases.
START = (
    'about=$1; shift; [ "$PWD" = "$HOME" ] && cd /User/Home/Projects 2>/dev/null; '
    "export DISABLE_AUTOUPDATER=1 npm_config_update_notifier=false; "
    'exec npx -y @anthropic-ai/claude-code@latest --append-system-prompt "$about" "$@"'
)

ABOUT = (
    "This Linux runs on DesktopOS. `desktop COMMAND` runs a command there, and `desktop --help` lists what is allowed. "
    "Use it for questions about this computer, its settings and programs. "
    "`desktop Settings propose KEY=VALUE` asks to change a setting."
)

LINUX = {"image": "node:24", "command": ["sh", "-c", START, "claude", ABOUT], "desktop": "Inspect"}


def build(port):
    port.stage(None)
