# fzf

This port builds [fzf 0.75.0](../external/fzf), the command-line fuzzy finder written in Go, as the
`fzf` bundle for aarch64 and x86_64, with the SDK's `desktop-go` and cgo (see
[Go ports](../README.md#go-ports)). It is built as upstream's Makefile builds a release: with its
version and revision in the program and without a symbol table.

## Building and installing

```sh
./ports.py build fzf --arch all
```

stages `out/<arch>/fzf`:

```
fzf/fzf                  the program
fzf/Licenses/fzf.txt     upstream's LICENSE
```

For a QEMU run, with the machine stopped, `./ports.py install fzf` puts it in the production
build's data volume as `/User/Apps/fzf`. In Terminal it is `fzf`, on the path as
[every installed bundle is](../README.md#installing); for example `ls /Desktop/Tools | fzf`.

## How it is ported

- Its modules come from its `go.sum`, with the SDK's `golang.org/x/sys` in place of the release
  it locks, and the patches in [modules](../modules) for `golang.org/x/term` and
  `github.com/mattn/go-isatty`, which tell a terminal and set its mode as on Linux.
- fzf draws with its own renderer, reading keys from `/dev/tty` and following the window's size
  through `SIGWINCH`, as on any Unix system. Ctrl-C ends it with its status for an interrupt, 130.
- [patches](patches): the `become` action replaces fzf with its command through `exec`, which
  DesktopOS does not have, so fzf runs the command as a child instead, as it does on Windows, and
  exits with its status.

## What doesn't work

- Full screen, its default, draws on Terminal's one screen, since Terminal has no alternate screen
  ([terminal.md](https://github.com/desktopos/DesktopOS/blob/master/services/terminal.md)), so the `become` action's command writes
  below the list fzf leaves there rather than in its place. With `--height`, such as `--height=40%`,
  fzf draws below the prompt and clears what it drew.
- `--tmux` and the popups of other terminal multiplexers: there is no multiplexer, and fzf's proxy
  for them needs a named pipe, which DesktopOS does not have.
- Its shell integration, the key bindings and completion in `shell/`, is not installed as files.
  `fzf --zsh` prints it, which `eval "$(fzf --zsh)"` or oh-my-zsh's `fzf` plugin loads. A `.zshrc`
  that loads it before the first prompt, when the system's zshrc has not yet put the bundle on the
  path, names `/User/Apps/fzf/fzf` or adds `/User/Apps/fzf` to `path` itself. Ctrl-R, Ctrl-T, Alt-C
  and `**` path and directory completion work.
  The completions built on `_fzf_complete`, for `kill`, `ssh`, `telnet`, `export`, `unset` and
  `unalias`, feed fzf through a named pipe made with `mkfifo`, which DesktopOS does not have, so
  they fail with `command not found: mkfifo`.
