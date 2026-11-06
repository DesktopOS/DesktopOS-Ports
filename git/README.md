# git

This port builds [Git 2.56.0](../external/git), the command line, as the `git` bundle for
aarch64 and x86_64, with upstream's own Meson build.

## Building and installing

```sh
./ports.py build git --arch all
```

stages `out/<arch>/git`, laid out as upstream installs Git with the bundle as its prefix:

```
git/git                                  the program, every builtin command
git/libexec/git-core/git                 links to ../../git, where Git starts itself
git/libexec/git-core/git-upload-pack     and the builtins started by their dashed names
git/libexec/git-core/git-receive-pack
git/libexec/git-core/git-upload-archive
git/libexec/git-core/git-remote-http     the HTTP, HTTPS and FTP remote helper (remote-curl)
git/libexec/git-core/git-remote-https    links to git-remote-http, as are -ftp and -ftps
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
toybox's `vi`.

Two [patches](patches) change Git:

- [Finding the bundle](patches/0001-Find-a-DesktopOS-bundle-s-files-from-the-program-s-p.patch):
  for `host_machine.system() == 'desktopos'`, `meson.build` sets the shell to
  `/Desktop/Apps/zsh` and defines `NO_FORK` and `NO_POSIX_GOODIES`. `exec-cmd.c` reads the
  program's path from `AT_EXECFN`, and takes the program's own directory as the prefix unless it
  was started from the exec path.
- [Starting children](patches/0002-Start-children-with-posix_spawn-where-there-is-no-fo.patch):
  with `NO_FORK`, `start_command()` starts each child with `posix_spawn()`, its standard streams
  set with `dup2` actions and its directory with a `chdir` action. Only ELF images can be
  started, so any other file, a hook script for instance, is run by the shell, as a file
  `execve()` refuses with `ENOEXEC` is elsewhere. The shell is started under the name `sh`, which
  makes zsh emulate one. `sane_execvp()`, which `git notes show` uses, runs the program to its end
  and exits with its status, since no process can become another. `NO_POSIX_GOODIES` makes
  `daemonize()` fail, so automatic maintenance runs in the foreground.

## Running

zsh does not search bundles, so put the bundle on the path, in `/Home/.zshrc` to keep it:

```sh
path=(/User/Apps/git $path)
```

Then `git` works from Terminal. Other programs should be able to start it as `git`, since the
Loader resolves a bare name to `/User/Apps/git/git` first; that has not been tried. It has no launcher entry: `APPLICATION` is `None`, since a
command run without arguments from the launcher would only print its usage.

Git starts more Git as it works: `git` itself for subcommands, maintenance and aliases, the
helpers in `libexec/git-core`, and zsh for hooks, shell aliases and the local transport. Every
program in the bundle has the bundle's `network:internet` and `network:local` grants, and so does
the ssh it starts for SSH remotes, which can reach no further than git.

## Credentials

SSH remotes sign with the person's keys in the OS's
[key agent](../../DesktopOS/services/keys.md), which ssh reaches through `SSH_AUTH_SOCK`, and HTTPS
remotes take their passwords from it: [src/gitconfig](src/gitconfig), installed as the bundle's
`etc/gitconfig`, which Git reads as its system configuration, sets `credential.helper = desktop`,
and Git starts `/Desktop/Apps/git-credential-desktop`, which the OS provides. The bundle declares
`keys:ssh` and `keys:password`, so ssh and the helper have them as far as whatever started Git
reaches; under a sandbox profile the person is asked before each key's or password's first use
there. A bundle cannot be given `keys:manage`, so the helper keeps a password typed at Git's prompt
only for a login none is kept for, and cannot forget one; `keys keep-password` and
`keys forget-password` do that ([passwords](../../DesktopOS/services/keys.md#passwords)).

## Limitations

- **No shell scripts.** zsh here cannot fork, so subshells, command substitution and background
  jobs fail in hooks and `!` aliases, and Git's own shell-script commands are not installed:
  `git submodule`, `filter-branch`, `mergetool`, `difftool`, `quiltimport`, `request-pull`, and
  the `octopus` and `resolve` merge strategies. The interpreter a script's `#!` names is ignored:
  every script runs in zsh as `sh`.
- **Not built:** commands written in Perl or Python (`send-email`, `svn`, `p4`), `http-push`,
  `grep -P`, translations, and re-encoding of commit messages (no iconv).
- **Signals.** Git cannot end its children, since `kill()` reaches only its own process; one Git
  would end at exit runs to its end. Ctrl-C in Terminal ends the program without running its
  handlers ([zsh](../../DesktopOS/ports/zsh/README.md#foreground-control)), so Git's cleanup does
  not run and a lock file such as `.git/index.lock` can be left behind. Not tried.
- No manual pages are installed; `git <command> -h` prints usage.

## Testing

On 2026-10-16, against SDKs and production builds of OS commit `657a179d`, which moves names
between directories ([files.md](../../DesktopOS/services/files.md#renaming-and-moving)):
`./ports.py build --all --arch all` and `./ports.py test git --arch all` passed. In QEMU 11.1.2,
started and driven as below with the output read from Terminal's screen, a zsh script pushed a
commit from a repository in `/Home` to a bare repository beside it, ran `git mv a sub/a`,
committed and pushed again, then cloned the bare repository. On aarch64 and x86_64 both pushes
and `mv` succeeded, `fsck` of the bare repository found nothing, the clone held `sub/a` with a
commit recording the rename, and the work tree was clean.

On 2026-10-15, `./ports.py build --all --arch all` and `./ports.py test git --arch all` passed
against SDKs exported from OS commit `8b4ef04c`. `./ports.py test git` builds the port; it has no
host checks (upstream's tests are off, and need a POSIX shell to run).

The runs were the same day, against production builds of that commit in QEMU 11.1.1 with the
usual user-mode network, started from `qemu-command.txt` with `-display none` and QMP, and driven
by QMP keys and screenshots. A zsh script installed as `/Home/gittest.zsh` (not committed) was run
from Terminal with its output written to a file, which was read back from `Data.img` with
`mkdesktopfs.py --read`.

- **aarch64**: `git --version` and `--exec-path` (`/User/Apps/git/libexec/git-core`);
  `config --global`; `init`; `add`, `commit -m`, `diff`, `status --short`, `log`; `switch -c`
  and a fast-forward `merge`; a `pre-commit` hook ran in the work tree, and one exiting 1
  refused the commit; a `!` alias and a plain alias; `notes add` and `notes show`; `clone` of a
  local repository; `gc` and `fsck`; `clone` of `https://github.com/octocat/Hello-World.git`;
  `fetch` and `pull` with a merge from the local clone's origin; `stash` and `stash pop`;
  `rebase`; `mv` within a directory. Interactively: `log` in color, `help -a` paged by `more`
  and left with `q`, and `commit` without `-m` opening `vi`, whose message was committed.
  `submodule` is not a command, as described above.
- **x86_64**, which QEMU emulates: the same script, with the same results. The interactive
  checks were not repeated.

On 2026-10-30, against an aarch64 production build of OS commit `5fe16281`, which keeps passwords
in the key agent, `./ports.py test git --arch all` passed, and, driven with the OS's
`tools/drive.py`, `git credential fill` given `protocol=https` and `host=example.com` printed the
login `keys keep-password` had kept, from a full-access terminal and from
`sandbox Agent -- zsh -c '...'` once the sheet that asked was answered Allow.

Not tried: SSH remotes, pushing to a server, and anything large.

On 2026-10-19, `./ports.py build --all --arch all` and `./ports.py test --all --arch all` passed
against SDKs exported from OS commit `e3de0de1`, the first that opens applications from the desktop
with a narrowed file view. git runs from a terminal, which an opened view does not narrow; it was
not run.

On 2026-10-20, `./ports.py test git --arch all` passed against SDKs exported from OS commit
`29e9e4a1`, which grants the internet and the local network as separate scopes. In a production
aarch64 run of that commit in QEMU 11.1.2, `git clone https://github.com/octocat/Hello-World`
from Terminal exited 0 with the repository's `README`. A remote on the local network was not tried.

On 2026-11-05, `./ports.py build --all --arch all` built it for both architectures against SDKs
exported from OS commit `7f48d7bd7` (recorded as `a8593a1af4d5-dirty`, the export of its tree before
the commits), whose toolchain is LLVM 23.1.5 and Rust 1.99.1. It was not run against them.
