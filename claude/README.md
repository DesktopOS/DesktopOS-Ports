# Claude

This port runs [Claude Code](https://code.claude.com/docs), Anthropic's coding agent, as the `Claude`
bundle for aarch64 and x86_64. It is a
[Linux tool](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#linux-tools): the
bundle holds a manifest and an icon and nothing of Claude Code's, which npm downloads into a virtual
machine of the bundle's own. Claude Code is under Anthropic's terms, not this repository's license. No
[release](../README.md#releases) of the ports holds the bundle.

## Building and installing

```sh
./ports.py build claude --arch all
```

stages `out/<arch>/Claude`:

```
Claude/Claude           the line that has the OS run it
Claude/Manifest.json    the image, the command, and what it may use
Claude/Icons.icons      its icon
```

It needs the [linux](../linux/README.md) port installed. For a QEMU run, with the machine stopped,
`./ports.py install linux claude` puts both in the production build's data volume.

## Running

Open Claude from the launcher, or in Terminal run `Claude` in a project's folder. The first time, the
OS shows its review sheet and asks in the Terminal before it downloads the `node:24` image, and npx then
downloads Claude Code. Opened from the launcher it starts in `~/Projects`, or in the virtual machine's
own home directory if there is no such folder or it was declined.

To sign in, open the address Claude Code shows, and paste the code the page gives into the Terminal. A
browser on the host does not reach the virtual machine, so the page cannot pass the code on itself. What
it keeps of the sign-in and of your sessions is in the virtual machine, and goes with
`linux --remove /User/Apps/Claude/Claude`.

## What it may do

The review sheet asks about each:

- **The hosts** Claude Code talks to and signs in with, `api.anthropic.com`, `claude.ai` and
  `platform.claude.com`, and `registry.npmjs.org`, which it comes from. Claude Code's
  [network requirements](https://code.claude.com/docs/en/network-config) list more, for features that
  do not work without them, such as connectors. To let it reach another, such as `github.com`, add
  `"network:internet/github.com"` to `uses` in `/User/Apps/Claude/Manifest.json`. The sheet asks about it
  the next time Claude is opened.
- **`~/Projects`**, to read and change. The OS asks about another folder when Claude is run in it.
- **Your settings and what the computer is doing**, to read, with `desktop` under the `Inspect` profile
  ([desktop commands in Linux](https://github.com/desktopos/DesktopOS/blob/master/services/vms.md#desktop-commands-in-linux)).
  What Claude reads, it sends to Anthropic. It can ask you to change a setting, on a sheet that says what
  would change.

## How it is packaged

[port.py](port.py) is the manifest. Its command has npx run the newest `@anthropic-ai/claude-code`, looked
up each time it starts, with Claude Code's own updater turned off, and tells the agent about `desktop` with
`--append-system-prompt`. The arguments Claude is run with follow.
