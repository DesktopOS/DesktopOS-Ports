# git

This port builds [Git 2.98.0](../external/git), the command line, as the `git` bundle for
aarch64 and x86_64, with upstream's own Meson build.

## Building and installing

```sh
./ports.py build git --arch all
```

stages `out/<arch>/git`, laid out as upstream installs Git with the bundle as its prefix:

```
git/git                                  the program, every builtin command
git/git-upload-pack                      links to git, which another computer's Git runs over SSH,
git/git-receive-pack                     on the bundle's folder in the path
git/git-upload-archive
git/libexec/git-core/git                 links to ../../git, where Git starts itself
git/libexec/git-core/git-upload-pack     and the builtins started by their dashed names
git/libexec/git-core/git-receive-pack
git/libexec/git-core/git-upload-archive
git/libexec/git-core/git-remote-http     the HTTP, HTTPS and FTP remote helper (remote-curl)
git/libexec/git-core/git-remote-https    links to git-remote-http, as are -ftp and -ftps
git/libexec/git-core/git-submodule       the commands written for the shell (see Shell scripts),
git/libexec/git-core/git-merge-octopus   and the rest of upstream's
git/libexec/git-core/git-sh-setup        the shell library they source, with git-sh-i18n
git/libexec/git-core/git-sh-i18n--envsubst  the program that library fills in messages with
git/libexec/git-core/mergetools/         the merge tools mergetool and difftool know by name
git/share/git-core/templates/            what `git init` copies into a new repository
git/etc/gitconfig                        the system configuration: the key agent's credential helper
git/Manifest.json                        declares `network:internet`, `network:local`, `keys:ssh` and `keys:password`, for every program in the bundle
git/Licenses/Git.txt
```

The links are symbolic, so the bundle runs from a desktopfs volume, not from FAT. For a QEMU
run, with the machine stopped, `./ports.py install git` puts it in the production build's data
volume as `/User/Apps/git`.

[port.py](port.py) configures upstream's `meson.build` with the SDK's cross file and turns off
everything the SDK does not export or the system cannot run: Rust, Perl, Python, gettext,
iconv, PCRE2, Expat (so no `git http-push`), gitk, git-gui, gitweb, the tests and contrib. zlib,
libcurl and OpenSSL come from the SDK. The runtime prefix is on, so Git finds its exec path and
templates from where it was started. The default pager is toybox's `more` and the default editor
`vi`, which is Vim.

Two [patches](patches) change Git:

- [Finding the bundle](patches/0001-Find-a-DesktopOS-bundle-s-files-from-the-program-s-p.patch):
  for `host_machine.system() == 'desktopos'`, `meson.build` sets the shell to
  `/bin/zsh`, which leads to the OS's command-line programs, and defines `NO_FORK` and `NO_POSIX_GOODIES`. `exec-cmd.c` reads the
  program's path from `AT_EXECFN`, follows it to the program if it is a symbolic link, as Linux's
  `/proc/self/exe` is followed, and takes the program's own directory as the prefix unless it was
  started from the exec path. Only links to the program itself are followed: the directories on
  the way keep the names it was started by, so `/User/Apps/git` stays that.
- [Starting children](patches/0002-Start-children-with-posix_spawn-where-there-is-no-fo.patch):
  with `NO_FORK`, `start_command()` starts each child with `posix_spawn()`, its standard streams
  set with `dup2` actions and its directory with a `chdir` action. Only ELF images can be
  started, so any other file, a hook script for instance, is run by the shell, as a file
  `execve()` refuses with `ENOEXEC` is elsewhere. The shell is started under the name `sh`, which
  makes zsh emulate one. `sane_execvp()`, which `git notes show` uses, runs the program to its end
  and exits with its status, since no process can become another. `NO_POSIX_GOODIES` makes
  `daemonize()` fail, so automatic maintenance runs in the foreground.

## Running

`git` works from Terminal: the bundle is on the path, as
[every installed bundle is](../README.md#installing). A symbolic link to the program in another
directory on the path, such as `/Home/bin/git` made by `ln -s /User/Apps/git/git /Home/bin/git`,
works as well, since Git follows it to the bundle. A copy of the program does not: Git looks for
`libexec/git-core` and `share/git-core` beside the program it was started as, so a copy cannot find
its remote helpers (`git: 'remote-https' is not a git command`), its shell scripts or its
templates. Other programs can start it as `git` without the bundle on their path, since the Loader
resolves a bare name to `/User/Apps/git/git` first. It has no launcher entry: `APPLICATION` is
`None`, since a command run without arguments from the launcher would only print its usage.

Git starts more Git as it works: `git` itself for subcommands, maintenance and aliases, the
helpers in `libexec/git-core`, and zsh for its shell-script commands, hooks, shell aliases and the
local transport. Every program in the bundle has the bundle's `network:internet` and
`network:local` grants, and so does the ssh it starts for SSH remotes, which can reach no further
than git.

## Serving repositories

With Remote Login on ([SSH](https://github.com/desktopos/DesktopOS/blob/master/services/ssh.md)),
another computer clones from and pushes to a repository here as
`git clone laptop:/Home/project`. Its Git runs `git-upload-pack` or `git-receive-pack` here, which
the session finds in the bundle. They have the network and keys the bundle declares as far as the
key's sandbox profile allows them, and read and write the files that profile shows.

## Shell scripts

Upstream's commands written for the shell are installed in `libexec/git-core` as upstream installs
them: `git submodule`, `filter-branch`, `mergetool`, `quiltimport` and `request-pull`, the
`octopus` and `resolve` merge strategies, `difftool`'s helper, and the library they source. Git
runs each, as it runs hooks and `!` aliases, in zsh under the name `sh`, which makes zsh emulate
one; the interpreter a script's `#!` names is ignored. `git clone --recurse-submodules` and
`git pull --recurse-submodules` run `git submodule` too.

zsh here cannot fork, so it runs a subshell, a command substitution and a command in the
background in the shell itself, to completion
([zsh](https://github.com/desktopos/DesktopOS/blob/master/ports/zsh/README.md#subshells)). Scripts written for a forking shell mostly
cannot tell, but a parameter a subshell assigns without declaring it stays assigned once the
subshell is done, `&` waits for the command, and `>(...)` is refused.

The tools `mergetool` and `difftool` know by name, in `mergetools/`, are programs the system does
not have, and it has no `diff`, so a tool has to be given as a command: `git difftool -x <command>`,
or `difftool.<tool>.cmd` and `mergetool.<tool>.cmd` in the configuration.

## Credentials

SSH remotes sign with the person's keys in the OS's
[key agent](https://github.com/desktopos/DesktopOS/blob/master/services/keys.md), which ssh reaches through `SSH_AUTH_SOCK`, and HTTPS
remotes take their passwords from it: [src/gitconfig](src/gitconfig), installed as the bundle's
`etc/gitconfig`, which Git reads as its system configuration, sets `credential.helper = desktop`,
and Git starts `git-credential-desktop`, which the OS provides in `/Desktop/Tools`. The bundle declares
`keys:ssh` and `keys:password`, so ssh and the helper have them as far as whatever started Git
reaches; under a sandbox profile the person is asked before each key's or password's first use
there. A bundle cannot be given `keys:manage`, so the helper keeps a password typed at Git's prompt
only for a login none is kept for, and cannot forget one; `keys keep-password` and
`keys forget-password` do that ([passwords](https://github.com/desktopos/DesktopOS/blob/master/services/keys.md#passwords)).

## Limitations

- **Shell scripts** run in a zsh that cannot fork; see [Shell scripts](#shell-scripts).
- **Not built:** commands written in Perl or Python (`send-email`, `svn`, `p4`), `http-push`,
  `grep -P`, translations, and re-encoding of commit messages (no iconv).
- **Signals.** Git cannot end its children, since `kill()` reaches only its own process; one Git
  would end at exit runs to its end. Ctrl-C in Terminal ends the program without running its
  handlers ([zsh](https://github.com/desktopos/DesktopOS/blob/master/ports/zsh/README.md#jobs)), so Git's cleanup does
  not run and a lock file such as `.git/index.lock` can be left behind.
- No manual pages are installed; `git <command> -h` prints usage.
